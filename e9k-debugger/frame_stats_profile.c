/*
 * Profile a stretch of recorded frames (see frame_stats_profile.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "frame_stats_profile.h"

#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "analyse.h"
#include "debugger.h"
#include "input_journal.h"
#include "libretro_host.h"
#include "machine.h"
#include "module.h"
#include "profile.h"
#include "runtime.h"
#include "state_buffer.h"
#include "time_travel.h"

#define FRAME_STATS_PROFILE_MAX_FRAMES 30000u   /* 10 minutes of PAL frames */
#define FRAME_STATS_PROFILE_MAX_OWN_BREAKS 200000ul   /* a hook's own breakpoints in one replay */

static int
frame_stats_profile_compare(const void *a, const void *b)
{
    const frame_stats_profile_entry_t *x = (const frame_stats_profile_entry_t *)a;
    const frame_stats_profile_entry_t *y = (const frame_stats_profile_entry_t *)b;
    if (x->cycles != y->cycles) {
        return x->cycles < y->cycles ? 1 : -1;
    }
    return x->samples < y->samples ? 1 : (x->samples > y->samples ? -1 : 0);
}

static int
frame_stats_profile_fail(char *err, size_t errCap, const char *why)
{
    if (err && errCap) {
        snprintf(err, errCap, "%s", why);
    }
    return 0;
}

static int
frame_stats_profile_corePaused(void)
{
    int paused = 0;
    if (libretro_host_debugIsPaused(&paused)) {
        return paused;
    }
    return 1;
}

static int frame_stats_replayDepth;   /* frame_stats_isReplaying */

int
frame_stats_isReplaying(void)
{
    return frame_stats_replayDepth > 0;
}

struct frame_stats_replay_job {
    frame_stats_replay_hooks_t hooks;
    int haveHooks;
    uint64_t from;
    uint64_t want;           /* to + 1 */
    uint64_t back;           /* the frame to come back to */
    uint64_t guard;          /* runtime_runNextFrame calls left before giving up */
    unsigned long ownBreaks;
    int replayWas;
    int done;                /* reached `want`, stopped by a breakpoint, or out of guard */
};

frame_stats_replay_job_t *
frame_stats_replayBegin(uint64_t from, uint64_t to, const frame_stats_replay_hooks_t *hooks, char *err, size_t errCap)
{
    if (err && errCap) {
        err[0] = '\0';
    }
    if (!debugger.libretro.enabled) {
        frame_stats_profile_fail(err, errCap, "no core loaded");
        return NULL;
    }
    module_refresh();   /* names for what the replay finds */
    if (to < from || to - from >= FRAME_STATS_PROFILE_MAX_FRAMES) {
        frame_stats_profile_fail(err, errCap, "give at most 30000 frames");
        return NULL;
    }
    state_buffer_info_t info;
    state_buffer_getInfo(&info);
    if (info.count < 2 || from < info.oldestFrameNo || to > info.newestFrameNo) {
        frame_stats_profile_fail(err, errCap, "those frames are not in the time-travel history");
        return NULL;
    }
    frame_stats_replay_job_t *job = (frame_stats_replay_job_t *)calloc(1, sizeof(*job));
    if (!job) {
        frame_stats_profile_fail(err, errCap, "out of memory");
        return NULL;
    }
    if (hooks) {
        job->hooks = *hooks;
        job->haveHooks = 1;
    }
    job->from = from;
    job->want = to + 1;

    /* paused where we are, so we can come back */
    if (!frame_stats_profile_corePaused()) {
        (void)libretro_host_debugPause();
    }
    machine_setRunning(&debugger.machine, 0);
    debugger_clearFrameStep();
    job->back = debugger.frameCounter;

    /* replay on for this run, or running on from the seek would drop the recorded frames */
    job->replayWas = input_journal_getReplay();
    input_journal_setReplay(1);
    frame_stats_replayDepth++;
    uint64_t restored = 0;
    const char *seekErr = time_travel_seek(from, &restored);
    if (seekErr) {
        input_journal_setReplay(job->replayWas);
        frame_stats_replayDepth--;
        frame_stats_profile_fail(err, errCap, seekErr);
        free(job);
        return NULL;
    }
    if (job->haveHooks && job->hooks.start && !job->hooks.start(job->hooks.user, err, errCap)) {
        input_journal_setReplay(job->replayWas);
        (void)time_travel_seek(job->back, &restored);
        frame_stats_replayDepth--;
        free(job);
        return NULL;
    }
    job->guard = (job->want > debugger.frameCounter ? job->want - debugger.frameCounter : 0) * 2 + 16;
    return job;
}

int
frame_stats_replayStep(frame_stats_replay_job_t *job, uint64_t maxFrames, uint32_t budgetMs)
{
    if (!job || job->done) {
        return 0;
    }
    /* frames run here, with recorded inputs, until past `to` (or a breakpoint stops it) */
    (void)libretro_host_debugResume();
    uint32_t t0 = SDL_GetTicks();
    uint64_t ran = 0;
    while (debugger.frameCounter < job->want && job->guard > 0) {
        if (ran >= maxFrames || (budgetMs && ran > 0 && SDL_GetTicks() - t0 >= budgetMs)) {
            break;
        }
        job->guard--;
        uint64_t before = debugger.frameCounter;
        runtime_runNextFrame();
        if (debugger.frameCounter == before && frame_stats_profile_corePaused()) {
            if (job->haveHooks && job->hooks.onBreak && job->ownBreaks < FRAME_STATS_PROFILE_MAX_OWN_BREAKS &&
                job->hooks.onBreak(job->hooks.user)) {
                job->ownBreaks++;
                job->guard++;
                (void)libretro_host_debugResume();   /* steps over the breakpoint it stopped on */
                continue;
            }
            job->done = 1;   /* stopped by a breakpoint or watchpoint */
            break;
        }
        ran++;
        if (job->haveHooks && job->hooks.frame) {
            job->hooks.frame(job->hooks.user, debugger.frameCounter - 1);
        }
    }
    if (debugger.frameCounter >= job->want || job->guard == 0) {
        job->done = 1;
    }
    if (!frame_stats_profile_corePaused()) {
        (void)libretro_host_debugPause();
    }
    machine_setRunning(&debugger.machine, 0);
    return job->done ? 0 : 1;
}

void
frame_stats_replayProgress(const frame_stats_replay_job_t *job, uint64_t *outDone, uint64_t *outTotal)
{
    uint64_t total = job ? job->want - job->from : 0;
    uint64_t done = 0;
    if (job && debugger.frameCounter > job->from) {
        done = debugger.frameCounter - job->from;
        if (done > total) {
            done = total;
        }
    }
    if (outDone) {
        *outDone = done;
    }
    if (outTotal) {
        *outTotal = total;
    }
}

int
frame_stats_replayEnd(frame_stats_replay_job_t *job, uint64_t *outReached, char *err, size_t errCap)
{
    if (!job) {
        return 0;
    }
    if (!frame_stats_profile_corePaused()) {
        (void)libretro_host_debugPause();
    }
    uint64_t reached = debugger.frameCounter;
    int complete = reached >= job->want;
    if (job->haveHooks && job->hooks.finish) {
        job->hooks.finish(job->hooks.user);
    }
    uint64_t back = job->back;
    uint64_t restored = 0;
    (void)time_travel_seek(back, &restored);
    if (restored < back && back - restored <= 4) {
        /* the frame we were on is newer than the history's newest: run up to it, with its inputs */
        (void)libretro_host_debugResume();
        int steps = 8;
        while (debugger.frameCounter < back && steps-- > 0) {
            uint64_t was = debugger.frameCounter;
            runtime_runNextFrame();
            if (debugger.frameCounter == was && frame_stats_profile_corePaused()) {
                break;
            }
        }
        if (!frame_stats_profile_corePaused()) {
            (void)libretro_host_debugPause();
        }
    }
    machine_setRunning(&debugger.machine, 0);
    debugger_clearFrameStep();
    input_journal_setReplay(job->replayWas);   /* back where we were, as the user's setting has it */
    frame_stats_replayDepth--;
    if (outReached) {
        *outReached = reached;
    }
    if (!complete && err && errCap) {
        snprintf(err, errCap, "stopped early at frame %llu (breakpoint or watchpoint)", (unsigned long long)reached);
    }
    free(job);
    return complete;
}

int
frame_stats_replayFrames(uint64_t from, uint64_t to, const frame_stats_replay_hooks_t *hooks, uint64_t *outReached,
                         char *err, size_t errCap)
{
    if (outReached) {
        *outReached = from;
    }
    frame_stats_replay_job_t *job = frame_stats_replayBegin(from, to, hooks, err, errCap);
    if (!job) {
        return 0;
    }
    while (frame_stats_replayStep(job, UINT64_MAX, 0)) {
    }
    (void)frame_stats_replayEnd(job, outReached, err, errCap);
    return 1;
}

typedef struct {
    analyse_profile_sample_entry *entries;
    size_t count;
} frame_stats_profile_run_t;

static int
frame_stats_profile_runStart(void *user, char *err, size_t errCap)
{
    (void)user;
    profile_uiReset(NULL, NULL);
    profile_uiToggle(NULL, NULL);
    if (!debugger.geo.profilerEnabled) {
        return frame_stats_profile_fail(err, errCap, "the core has no profiler");
    }
    return 1;
}

static void
frame_stats_profile_runFrame(void *user, uint64_t ended)
{
    (void)user;
    (void)ended;
    profile_drainStream();
}

static void
frame_stats_profile_runFinish(void *user)
{
    frame_stats_profile_run_t *run = (frame_stats_profile_run_t *)user;
    profile_drainAll();
    profile_uiToggle(NULL, NULL);
    profile_drainAll();
    if (!analyse_profileSnapshot(&run->entries, &run->count)) {
        run->entries = NULL;
        run->count = 0;
    }
}

int
frame_stats_profileFramesRaw(uint64_t from, uint64_t to, analyse_profile_sample_entry **outEntries, size_t *outCount,
                             char *err, size_t errCap)
{
    *outEntries = NULL;
    *outCount = 0;
    if (debugger.geo.profilerEnabled) {
        return frame_stats_profile_fail(err, errCap, "the profiler is running: stop it first");
    }
    frame_stats_profile_run_t run = { NULL, 0 };
    frame_stats_replay_hooks_t hooks = { frame_stats_profile_runStart, frame_stats_profile_runFrame,
                                         frame_stats_profile_runFinish, &run, NULL };
    if (!frame_stats_replayFrames(from, to, &hooks, NULL, err, errCap)) {
        return 0;
    }
    *outEntries = run.entries;
    *outCount = run.count;
    return 1;
}

void
frame_stats_profileFree(analyse_profile_sample_entry *entries)
{
    if (entries) {
        analyse_profileSnapshotFree(entries);
    }
}

void
frame_stats_profileKey(uint32_t pc, const char *location, const char *file, int line, int group, char *out, size_t cap)
{
    if (group == FRAME_STATS_PROFILE_GROUP_LINE && file && *file && line > 0) {
        const char *base = file;
        for (const char *c = file; *c; ++c) {
            if (*c == '/' || *c == '\\') {
                base = c + 1;
            }
        }
        snprintf(out, cap, "%s:%d", base, line);
        return;
    }
    if (group == FRAME_STATS_PROFILE_GROUP_PC || group == FRAME_STATS_PROFILE_GROUP_LINE) {
        snprintf(out, cap, "$%06X", (unsigned)pc);
        return;
    }
    char desc[160];
    if (module_describeAddrEx(pc, desc, (int)sizeof(desc), NULL)) {
        char *cut = strchr(desc, '+');
        if (cut) {
            *cut = '\0';
        }
        if (group == FRAME_STATS_PROFILE_GROUP_FUNCTION) {
            cut = strchr(desc, '.');
            if (cut && cut != desc) {
                *cut = '\0';   /* locals fold into their routine */
            }
        }
        snprintf(out, cap, "%s", desc);
    } else if (location && *location) {
        snprintf(out, cap, "%s", location);
    } else {
        snprintf(out, cap, "$%06X", (unsigned)pc);
    }
}

int
frame_stats_profileFrames(uint64_t from, uint64_t to, frame_stats_profile_entry_t *out, int max,
                          unsigned long long *outTotalSamples, char *err, size_t errCap)
{
    if (outTotalSamples) {
        *outTotalSamples = 0;
    }
    analyse_profile_sample_entry *entries = NULL;
    size_t count = 0;
    if (!frame_stats_profileFramesRaw(from, to, &entries, &count, err, errCap)) {
        return -1;
    }
    frame_stats_profile_entry_t *groups =
        count ? (frame_stats_profile_entry_t *)calloc(count, sizeof(*groups)) : NULL;
    size_t groupCount = 0;
    unsigned long long totalSamples = 0, totalCycles = 0;
    for (size_t i = 0; groups && i < count; ++i) {
        char key[96];
        frame_stats_profileKey(entries[i].pc & 0x00ffffffu, entries[i].location, entries[i].file, entries[i].line,
                               FRAME_STATS_PROFILE_GROUP_FUNCTION, key, sizeof(key));
        totalSamples += entries[i].samples;
        totalCycles += entries[i].cycles;
        size_t g = 0;
        while (g < groupCount && strcmp(groups[g].name, key) != 0) {
            g++;
        }
        if (g == groupCount) {
            snprintf(groups[g].name, sizeof(groups[g].name), "%s", key);
            groupCount++;
        }
        groups[g].samples += entries[i].samples;
        groups[g].cycles += entries[i].cycles;
    }
    frame_stats_profileFree(entries);
    if (totalCycles == 0) {
        for (size_t g = 0; g < groupCount; ++g) {
            groups[g].cycles = groups[g].samples;   /* sort and share by samples */
        }
        totalCycles = totalSamples;
    }
    if (groupCount > 1) {
        qsort(groups, groupCount, sizeof(*groups), frame_stats_profile_compare);
    }
    int n = 0;
    for (size_t g = 0; g < groupCount && n < max; ++g) {
        out[n] = groups[g];
        out[n].pct = totalCycles ? 100.0 * (double)groups[g].cycles / (double)totalCycles : 0.0;
        n++;
    }
    free(groups);
    if (outTotalSamples) {
        *outTotalSamples = totalSamples;
    }
    return n;
}

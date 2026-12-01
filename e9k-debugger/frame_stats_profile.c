/*
 * Profile a stretch of recorded frames (see frame_stats_profile.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "frame_stats_profile.h"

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
    return -1;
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

int
frame_stats_profileFramesRaw(uint64_t from, uint64_t to, analyse_profile_sample_entry **outEntries, size_t *outCount,
                             char *err, size_t errCap)
{
    *outEntries = NULL;
    *outCount = 0;
    if (err && errCap) {
        err[0] = '\0';
    }
    if (!debugger.libretro.enabled) {
        return frame_stats_profile_fail(err, errCap, "no core loaded");
    }
    if (to < from || to - from >= FRAME_STATS_PROFILE_MAX_FRAMES) {
        return frame_stats_profile_fail(err, errCap, "give at most 30000 frames");
    }
    if (debugger.geo.profilerEnabled) {
        return frame_stats_profile_fail(err, errCap, "the profiler is running: stop it first");
    }
    state_buffer_info_t info;
    state_buffer_getInfo(&info);
    if (info.count < 2 || from < info.oldestFrameNo || to > info.newestFrameNo) {
        return frame_stats_profile_fail(err, errCap, "those frames are not in the time-travel history");
    }

    /* paused where we are, so we can come back */
    if (!frame_stats_profile_corePaused()) {
        (void)libretro_host_debugPause();
    }
    machine_setRunning(&debugger.machine, 0);
    debugger_clearFrameStep();
    uint64_t back = debugger.frameCounter;

    /* replay on for this run, or running on from the seek would drop the recorded frames */
    int replayWas = input_journal_getReplay();
    input_journal_setReplay(1);
    uint64_t restored = 0;
    const char *seekErr = time_travel_seek(from, &restored);
    if (seekErr) {
        input_journal_setReplay(replayWas);
        return frame_stats_profile_fail(err, errCap, seekErr);
    }
    profile_uiReset(NULL, NULL);
    profile_uiToggle(NULL, NULL);
    if (!debugger.geo.profilerEnabled) {
        input_journal_setReplay(replayWas);
        (void)time_travel_seek(back, &restored);
        return frame_stats_profile_fail(err, errCap, "the core has no profiler");
    }

    /* replay: frames run here, with recorded inputs, until past `to` (or a breakpoint stops it) */
    (void)libretro_host_debugResume();
    uint64_t want = to + 1;
    uint64_t guard = (want - debugger.frameCounter) * 2 + 16;
    while (debugger.frameCounter < want && guard-- > 0) {
        uint64_t before = debugger.frameCounter;
        runtime_runNextFrame();
        profile_drainStream();
        if (debugger.frameCounter == before && frame_stats_profile_corePaused()) {
            break;   /* stopped by a breakpoint or watchpoint */
        }
    }
    if (!frame_stats_profile_corePaused()) {
        (void)libretro_host_debugPause();
    }
    uint64_t reached = debugger.frameCounter;
    profile_drainAll();
    profile_uiToggle(NULL, NULL);
    profile_drainAll();

    analyse_profile_sample_entry *entries = NULL;
    size_t count = 0;
    if (!analyse_profileSnapshot(&entries, &count)) {
        entries = NULL;
        count = 0;
    }
    *outEntries = entries;
    *outCount = count;

    input_journal_setReplay(replayWas);   /* back where we were, as the user's setting has it */
    (void)time_travel_seek(back, &restored);
    if (reached < want && err && errCap) {
        snprintf(err, errCap, "stopped early at frame %llu (breakpoint or watchpoint)", (unsigned long long)reached);
    }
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

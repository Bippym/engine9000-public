/*
 * Time travel: seek, rewind and replay (see time_travel.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "time_travel.h"

#include "debugger.h"
#include "input_journal.h"
#include "libretro_host.h"
#include "machine.h"
#include "runtime.h"
#include "state_buffer.h"

static struct {
    int seekPending;      /* drop the history after seekFrame when execution moves on */
    uint64_t seekFrame;
    int replaying;        /* walking along the recorded frames after a seek */
    uint64_t replayEnd;   /* the newest recorded frame when the seek happened */
    uint64_t liveCount;   /* input_journal_getLiveCount() at the seek */
    const time_travel_observer_t *observer;
} time_travel;

void
time_travel_setObserver(const time_travel_observer_t *observer)
{
    time_travel.observer = observer;
}

static void
time_travel_stopReplay(void)
{
    time_travel.replaying = 0;
    state_buffer_setReplayUntil(0, 0);
}

/* After the machine was restored to `frame`: with input replay on, keep the recorded frames after
 * it and walk along them as the program re-runs (nothing is re-captured until it passes the old
 * end, or a new input changes the timeline). Otherwise drop them once execution moves on.
 * Returns 1 when a replay started. */
static int
time_travel_afterRestore(uint64_t frame)
{
    state_buffer_info_t info;
    input_journal_seek(frame);
    if (time_travel.observer && time_travel.observer->seeked) {
        time_travel.observer->seeked(frame);
    }
    state_buffer_getInfo(&info);
    if (input_journal_getReplay() && info.count > 0 && info.newestFrameNo > frame) {
        time_travel.replaying = 1;
        time_travel.replayEnd = info.newestFrameNo;
        time_travel.liveCount = input_journal_getLiveCount();
        time_travel.seekPending = 0;
        state_buffer_setReplayUntil(1, info.newestFrameNo);
        return 1;
    }
    time_travel_stopReplay();
    return 0;
}

const char *
time_travel_seek(uint64_t want, uint64_t *outRestored)
{
    if (state_buffer_isRollingPaused()) {
        return "history is off (\"history on\" starts it)";
    }
    state_buffer_info_t info;
    state_buffer_getInfo(&info);
    if (info.count == 0) {
        return "history is empty (run some frames first)";
    }
    uint64_t target = 0;
    if (!state_buffer_findNearestFrameNo(want, &target)) {
        target = info.oldestFrameNo;   /* before the start of the history: the oldest we have */
    }
    debugger_clearFrameStep();
    if (!state_buffer_restoreFrameNo(target)) {
        return "could not restore that frame";
    }
    /* Show the frame: run one frame with the history frozen (so the frame counter and history
     * stay put), then pause and put the machine back exactly on the target. A paused core
     * renders nothing, so it runs unpaused for that one frame. */
    state_buffer_setPaused(1);
    debugger.frameCounter = target;
    /* the inputs held at that moment, before the core reads them for that frame */
    input_journal_seek(target);
    (void)libretro_host_debugResume();
    runtime_executeFrame(DEBUGGER_RUNMODE_RESTORE, (int)target);
    if (libretro_host_debugPause()) {
        machine_setRunning(&debugger.machine, 0);
    }
    state_buffer_setPaused(0);
    e9k_debug_watchbreak_t shown;
    (void)libretro_host_debugConsumeWatchbreak(&shown);   /* a watchpoint in the frame run for display is no stop */
    if (!state_buffer_restoreFrameNo(target)) {
        return "could not restore that frame";
    }
    debugger.frameCounter = target;
    if (!time_travel_afterRestore(target)) {
        time_travel.seekFrame = target;
        time_travel.seekPending = 1;
    }
    if (outRestored) {
        *outRestored = target;
    }
    return NULL;
}

void
time_travel_beforeFrame(uint64_t frame)
{
    if (time_travel.observer && time_travel.observer->beforeFrame) {
        time_travel.observer->beforeFrame(frame);
    }
    if (time_travel.seekPending) {
        time_travel.seekPending = 0;
        (void)state_buffer_trimAfterFrameNo(time_travel.seekFrame);
    }
    if (time_travel.replaying) {
        if (input_journal_getLiveCount() != time_travel.liveCount) {
            /* a new input: from here on it is a new timeline, so the recorded future goes */
            time_travel_stopReplay();
            if (frame > 0) {
                (void)state_buffer_trimAfterFrameNo(frame - 1);
            }
        } else if (frame > time_travel.replayEnd + 1) {
            time_travel_stopReplay();   /* past the old end: recording carries on as normal */
        }
    }
    input_journal_replayFrame(frame);
}

int
time_travel_uiSeeked(uint64_t frame)
{
    if (!input_journal_getReplay()) {
        return 0;   /* replay off: the seek bar and frame step behave as upstream */
    }
    time_travel.seekPending = 0;
    /* The UI ran a frame to show the picture: put the machine back exactly on `frame`. */
    (void)state_buffer_restoreFrameNo(frame);
    return time_travel_afterRestore(frame);
}

float
time_travel_positionPercent(void)
{
    state_buffer_info_t info;
    state_buffer_getInfo(&info);
    if (info.count < 2 || info.newestFrameNo <= info.oldestFrameNo) {
        return -1.0f;
    }
    uint64_t frame = debugger.frameCounter;
    if (frame <= info.oldestFrameNo) {
        return 0.0f;
    }
    if (frame >= info.newestFrameNo) {
        return 1.0f;
    }
    return (float)((double)(frame - info.oldestFrameNo) / (double)(info.newestFrameNo - info.oldestFrameNo));
}

void
time_travel_setHistory(int enabled)
{
    if (enabled && !state_buffer_isRollingPaused()) {
        return;   /* already on */
    }
    time_travel.seekPending = 0;
    time_travel_stopReplay();
    if (!enabled) {
        state_buffer_setRollingPaused(1);
    } else {
        state_buffer_setRollingPaused(0);   /* starts an empty history */
        input_journal_reset();
    }
}

void
time_travel_clearHistory(void)
{
    time_travel.seekPending = 0;
    time_travel_stopReplay();
    state_buffer_clearCurrent();
    input_journal_reset();
}

void
time_travel_reset(void)
{
    time_travel.seekPending = 0;
    time_travel_stopReplay();
    input_journal_reset();
}

/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * See COPYING for license details
 */

#include "time_travel.h"

#include "debugger.h"
#include "input_journal.h"
#include "libretro_host.h"
#include "machine.h"
#include "runtime.h"
#include "state_buffer.h"

static struct {
    int seekPending;      /* a seek left the frames after seekFrame in the history */
    uint64_t seekFrame;
} time_travel;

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
    (void)libretro_host_debugResume();
    runtime_executeFrame(DEBUGGER_RUNMODE_RESTORE, (int)target);
    if (libretro_host_debugPause()) {
        machine_setRunning(&debugger.machine, 0);
    }
    state_buffer_setPaused(0);
    (void)state_buffer_restoreFrameNo(target);
    debugger.frameCounter = target;
    input_journal_seek(target);
    time_travel.seekFrame = target;
    time_travel.seekPending = 1;
    if (outRestored) {
        *outRestored = target;
    }
    return NULL;
}

void
time_travel_beforeFrame(uint64_t frame)
{
    if (time_travel.seekPending) {
        time_travel.seekPending = 0;
        (void)state_buffer_trimAfterFrameNo(time_travel.seekFrame);
    }
    input_journal_replayFrame(frame);
}

void
time_travel_uiSeeked(uint64_t frame)
{
    time_travel.seekPending = 0;   /* the UI trims the history itself */
    input_journal_seek(frame);
}

void
time_travel_setHistory(int enabled)
{
    if (!enabled) {
        time_travel.seekPending = 0;
        state_buffer_setRollingPaused(1);
    } else if (state_buffer_isRollingPaused()) {
        state_buffer_setRollingPaused(0);   /* starts an empty history */
    }
}

void
time_travel_clearHistory(void)
{
    time_travel.seekPending = 0;
    state_buffer_clearCurrent();
}

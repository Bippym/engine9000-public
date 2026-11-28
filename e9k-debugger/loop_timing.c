/*
 * Main loop timing (see loop_timing.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "loop_timing.h"

#include <stdio.h>
#include <string.h>
#include <SDL.h>

#include "console_cmd_internal.h"
#include "debug.h"

typedef struct {
    uint64_t start;
    uint32_t passes;
    uint32_t frames;
    uint32_t maxFramesPerPass;
    uint32_t slowPasses;
    uint64_t maxPassTicks;
    double dropped;
    uint64_t sum[LOOP_TIMING_PHASE_COUNT];
    uint64_t max[LOOP_TIMING_PHASE_COUNT];
    uint32_t audioUnderruns;
    uint32_t audioOverflows;
} loop_timing_window_t;

static struct {
    loop_timing_window_t cur;
    loop_timing_report_t last;
    int haveLast;
    uint64_t passStart;
    uint64_t mark;
    uint32_t passFrames;
    uint64_t passPhase[LOOP_TIMING_PHASE_COUNT];
    double frameTime;
    double audioQueuedMs;
    double freq;
} loop_timing;

static void
loop_timing_closeWindow(uint64_t now)
{
    loop_timing_window_t *w = &loop_timing.cur;
    loop_timing_report_t *r = &loop_timing.last;
    double toMs = 1000.0 / loop_timing.freq;
    memset(r, 0, sizeof(*r));
    r->seconds = (double)(now - w->start) / loop_timing.freq;
    r->passes = w->passes;
    r->frames = w->frames;
    r->maxFramesPerPass = w->maxFramesPerPass;
    r->slowPasses = w->slowPasses;
    r->maxPassMs = (double)w->maxPassTicks * toMs;
    r->droppedMs = w->dropped * 1000.0;
    for (int i = 0; i < LOOP_TIMING_PHASE_COUNT; ++i) {
        r->avgMs[i] = w->passes ? (double)w->sum[i] * toMs / (double)w->passes : 0.0;
        r->maxMs[i] = (double)w->max[i] * toMs;
    }
    r->audioUnderruns = w->audioUnderruns;
    r->audioOverflows = w->audioOverflows;
    r->audioQueuedMs = loop_timing.audioQueuedMs;
    loop_timing.haveLast = 1;
    memset(w, 0, sizeof(*w));
    w->start = now;
}

void
loop_timing_passBegin(void)
{
    uint64_t now = SDL_GetPerformanceCounter();
    if (loop_timing.freq <= 0.0) {
        loop_timing.freq = (double)SDL_GetPerformanceFrequency();
        loop_timing.cur.start = now;
    } else if (loop_timing.passStart) {
        loop_timing_window_t *w = &loop_timing.cur;
        uint64_t passTicks = now - loop_timing.passStart;
        w->passes++;
        w->frames += loop_timing.passFrames;
        if (loop_timing.passFrames > w->maxFramesPerPass) {
            w->maxFramesPerPass = loop_timing.passFrames;
        }
        if (passTicks > w->maxPassTicks) {
            w->maxPassTicks = passTicks;
        }
        if (loop_timing.frameTime > 0.0 &&
            (double)passTicks / loop_timing.freq > loop_timing.frameTime) {
            w->slowPasses++;
        }
        for (int i = 0; i < LOOP_TIMING_PHASE_COUNT; ++i) {
            w->sum[i] += loop_timing.passPhase[i];
            if (loop_timing.passPhase[i] > w->max[i]) {
                w->max[i] = loop_timing.passPhase[i];
            }
        }
        if ((double)(now - w->start) >= loop_timing.freq) {
            loop_timing_closeWindow(now);
        }
    }
    loop_timing.passStart = now;
    loop_timing.mark = now;
    loop_timing.passFrames = 0;
    memset(loop_timing.passPhase, 0, sizeof(loop_timing.passPhase));
}

void
loop_timing_mark(void)
{
    loop_timing.mark = SDL_GetPerformanceCounter();
}

void
loop_timing_phaseEnd(loop_timing_phase_t phase)
{
    uint64_t now = SDL_GetPerformanceCounter();
    if (phase >= 0 && phase < LOOP_TIMING_PHASE_COUNT && loop_timing.mark) {
        loop_timing.passPhase[phase] += now - loop_timing.mark;
    }
    loop_timing.mark = now;
}

void
loop_timing_addTicks(loop_timing_phase_t phase, uint64_t ticks)
{
    if (phase >= 0 && phase < LOOP_TIMING_PHASE_COUNT) {
        loop_timing.passPhase[phase] += ticks;
    }
}

void
loop_timing_addFrames(uint32_t frames)
{
    loop_timing.passFrames += frames;
}

void
loop_timing_addDropped(double seconds)
{
    loop_timing.cur.dropped += seconds;
}

void
loop_timing_addAudioUnderrun(void)
{
    loop_timing.cur.audioUnderruns++;
}

void
loop_timing_addAudioOverflow(void)
{
    loop_timing.cur.audioOverflows++;
}

void
loop_timing_setAudioQueuedMs(double ms)
{
    loop_timing.audioQueuedMs = ms;
}

void
loop_timing_setFrameTime(double seconds)
{
    loop_timing.frameTime = seconds;
}

int
loop_timing_getReport(loop_timing_report_t *out)
{
    if (!loop_timing.haveLast || !out) {
        return 0;
    }
    *out = loop_timing.last;
    return 1;
}

int
console_cmd_looptime_command(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    static const char *names[LOOP_TIMING_PHASE_COUNT] = {
        "events", "emu", "remote", "draw", "present", "aux"
    };
    loop_timing_report_t r;
    if (!loop_timing_getReport(&r)) {
        debug_printf("looptime: no data yet");
        return 1;
    }
    double fps = r.seconds > 0.0 ? (double)r.frames / r.seconds : 0.0;
    double pps = r.seconds > 0.0 ? (double)r.passes / r.seconds : 0.0;
    debug_printf("looptime: %.1f emulated fps, %.1f passes/s, up to %u frames/pass, %u slow passes, longest %.1f ms, dropped %.0f ms",
                 fps, pps, (unsigned)r.maxFramesPerPass, (unsigned)r.slowPasses, r.maxPassMs, r.droppedMs);
    char line[512];
    size_t len = 0;
    for (int i = 0; i < LOOP_TIMING_PHASE_COUNT; ++i) {
        int n = snprintf(line + len, sizeof(line) - len, "%s%s %.2f/%.1f", i ? ", " : "",
                         names[i], r.avgMs[i], r.maxMs[i]);
        if (n < 0 || (size_t)n >= sizeof(line) - len) {
            break;
        }
        len += (size_t)n;
    }
    debug_printf("looptime: ms per pass avg/max: %s", line);
    debug_printf("looptime: audio %u underruns, %u overflows, %.0f ms queued",
                 (unsigned)r.audioUnderruns, (unsigned)r.audioOverflows, r.audioQueuedMs);
    return 1;
}

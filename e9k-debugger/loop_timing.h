/*
 * Main loop timing: where each pass of runtime_runLoop() spends its time,
 * and how many emulated frames it runs per second of real time.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdint.h>

typedef enum {
    LOOP_TIMING_EVENTS,  /* SDL events, settings, pause handling */
    LOOP_TIMING_EMU,     /* emulated frames (core, history, stats) */
    LOOP_TIMING_REMOTE,  /* remote control and profiler streams */
    LOOP_TIMING_DRAW,    /* building the UI frame */
    LOOP_TIMING_PRESENT, /* SDL_RenderPresent of the main window (waits for vsync) */
    LOOP_TIMING_AUX,     /* extra windows */
    LOOP_TIMING_PHASE_COUNT
} loop_timing_phase_t;

typedef struct {
    double seconds;          /* length of the window reported */
    uint32_t passes;
    uint32_t frames;         /* emulated frames run in the window */
    uint32_t maxFramesPerPass;
    uint32_t slowPasses;     /* passes longer than one emulated frame */
    double maxPassMs;
    double droppedMs;        /* real time given up because the loop fell too far behind */
    double avgMs[LOOP_TIMING_PHASE_COUNT];
    double maxMs[LOOP_TIMING_PHASE_COUNT];
    uint32_t audioUnderruns; /* audio queue ran dry */
    uint32_t audioOverflows; /* audio queue too full, samples dropped */
    double audioQueuedMs;    /* audio queued at the end of the window */
} loop_timing_report_t;

/* Called at the top of each pass (closes the previous one). */
void
loop_timing_passBegin(void);

/* Time the next phase: loop_timing_phaseEnd(phase) adds the time since the last mark. */
void
loop_timing_mark(void);

void
loop_timing_phaseEnd(loop_timing_phase_t phase);

/* Add measured time to a phase without moving the mark. */
void
loop_timing_addTicks(loop_timing_phase_t phase, uint64_t ticks);

void
loop_timing_addFrames(uint32_t frames);

void
loop_timing_addDropped(double seconds);

void
loop_timing_addAudioUnderrun(void);

void
loop_timing_addAudioOverflow(void);

void
loop_timing_setAudioQueuedMs(double ms);

/* The emulated frame time, used to count slow passes. */
void
loop_timing_setFrameTime(double seconds);

/* The last completed window (about one second). Returns 0 when none yet. */
int
loop_timing_getReport(loop_timing_report_t *out);

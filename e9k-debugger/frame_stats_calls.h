/*
 * Per-frame call tree: replay a game frame from the time-travel history with the Amiga core's call log on and
 * work out where its time went, routine by routine: time inside each routine including what it called
 * (inclusive) and on its own (self), calls, the call tree, and a timeline of every call on the raster for a flame
 * chart. Returns are matched to calls by stack pointer, so routines left some other way do not throw it off;
 * interrupts appear as their own entries. Names come from symbol modules (module watch), so any assembler or
 * compiler works.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

enum {
    FRAME_STATS_CALL_FN_ROUTINE = 0,   /* entered by JSR/BSR */
    FRAME_STATS_CALL_FN_IMPLICIT,      /* already running when the capture began (named by the code it was in) */
    FRAME_STATS_CALL_FN_EXCEPTION      /* an interrupt or trap handler */
};

typedef struct frame_stats_call_fn {
    uint32_t entry;              /* the routine's address (implicit: an address inside it) */
    uint8_t kind;
    uint8_t vector;              /* exceptions */
    char name[96];
    uint64_t inclusive, self;    /* colour clocks */
    uint32_t calls;
} frame_stats_call_fn_t;

typedef struct frame_stats_call_node {
    int fn;
    int parent;                  /* -1: top level */
    int firstChild, nextSibling; /* -1: none */
    int depth;
    uint64_t inclusive, self;
    uint32_t calls;
} frame_stats_call_node_t;

typedef struct frame_stats_call_span {
    int node;
    float start, end;            /* raster lines from line 0 of the capture's first frame */
} frame_stats_call_span_t;

typedef struct frame_stats_calls {
    uint64_t from, to;           /* the video frames covered */
    uint64_t total;              /* colour clocks covered */
    int linesPerFrame;
    double clocksPerLine;
    double lineMs;
    frame_stats_call_fn_t *fns;
    int fnCount;
    frame_stats_call_node_t *nodes;
    int nodeCount;
    frame_stats_call_span_t *spans;   /* every call finished in the frames, in the order they ended */
    size_t spanCount;
    int spansCut;                /* more calls than kept for the timeline */
    uint32_t events, dropped;    /* call log events read, and dropped by the core (its buffer was full) */
    uint32_t unmatched;          /* returns to code the capture had not seen called (fine at the start) */
    int maxDepth;
} frame_stats_calls_t;

/* Replay from..to (at most 50 frames) and build its call tree. Returns 1 (a note in `err` when worth knowing),
 * or 0 with a reason in `err` (no core call log, frames not in the history). */
int
frame_stats_captureCalls(uint64_t from, uint64_t to, frame_stats_calls_t *out, char *err, size_t errCap);

void
frame_stats_callsFree(frame_stats_calls_t *calls);

/* Functions by inclusive time, most first: fills `order` with fn indices, returns how many. */
int
frame_stats_callsByInclusive(const frame_stats_calls_t *calls, int *order, int max);

/* A frame spec as "stats calls" takes it: "<frame>" (the video frames of the game frame shown at or after it),
 * "<from>-<to>", "#<n>" (episode n's slowest game frame); `normal` picks a normal game frame just before
 * episode n instead. */
int
frame_stats_callsResolve(const char *arg, int normal, uint64_t *outFrom, uint64_t *outTo, int *outEpisode, char *err,
                         size_t errCap);

/* Inclusive time of the function named `name` in `calls`, colour clocks (0 when it did not run). */
uint64_t
frame_stats_callsInclusiveOf(const frame_stats_calls_t *calls, const char *name, uint32_t *outCalls);

/* The core has the call log (the Amiga core from this branch). */
int
frame_stats_callsAvailable(void);

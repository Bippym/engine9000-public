/*
 * Profile a stretch of recorded frames: seek back to its start in the time-travel history, replay it
 * (recorded inputs included) with the sampling profiler on, and return where the CPU spent its time,
 * grouped by function. Used to explain a slowdown episode.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "analyse.h"

typedef struct frame_stats_profile_entry {
    char name[96];                 /* module symbol (locals folded in), source location, or $PC */
    unsigned long long samples;
    unsigned long long cycles;
    double pct;                    /* of cycles (of samples when the core reports no cycles) */
} frame_stats_profile_entry_t;

/* Profile frames from..to (inclusive), then go back to the frame it started on (paused). Fills the
 * busiest `max` functions; returns how many, or -1 with a reason in `err`. */
int
frame_stats_profileFrames(uint64_t from, uint64_t to, frame_stats_profile_entry_t *out, int max,
                          unsigned long long *outTotalSamples, char *err, size_t errCap);

/* The same replay, handing back every sampled address (pc, samples, cycles, location, source file and
 * line, source text); free with frame_stats_profileFree. Returns 1, or 0 with a reason in `err`
 * (`err` also notes a replay a breakpoint cut short). */
int
frame_stats_profileFramesRaw(uint64_t from, uint64_t to, analyse_profile_sample_entry **outEntries, size_t *outCount,
                             char *err, size_t errCap);

void
frame_stats_profileFree(analyse_profile_sample_entry *entries);

/* Replay frames from..to (inclusive) from the time-travel history with recorded inputs, then go back to
 * the frame it started on (paused). `start` runs after the seek (0: give up, with a reason in `err`),
 * `frame` after each frame with the frame that ended, `finish` after the last one. `onBreak` (optional)
 * runs when a breakpoint stops the replay part-way through a frame: 1 means it was the hook's own
 * (the replay carries on), 0 stops the replay there. Returns 1 (`err` notes a replay a breakpoint cut
 * short), or 0 with a reason in `err`. */
typedef struct frame_stats_replay_hooks {
    int (*start)(void *user, char *err, size_t errCap);
    void (*frame)(void *user, uint64_t ended);
    void (*finish)(void *user);
    void *user;
    int (*onBreak)(void *user);
} frame_stats_replay_hooks_t;

int
frame_stats_replayFrames(uint64_t from, uint64_t to, const frame_stats_replay_hooks_t *hooks, uint64_t *outReached,
                         char *err, size_t errCap);

/* Inside frame_stats_replayFrames: the frames running are recorded ones replayed (the live video recorder skips
 * them). */
int
frame_stats_isReplaying(void);

enum {
    FRAME_STATS_PROFILE_GROUP_FUNCTION = 0,   /* module symbol, locals folded into their routine */
    FRAME_STATS_PROFILE_GROUP_LABEL,          /* module symbol, locals kept */
    FRAME_STATS_PROFILE_GROUP_LINE,           /* source file:line */
    FRAME_STATS_PROFILE_GROUP_PC,
    FRAME_STATS_PROFILE_GROUPS
};

/* The name an address is grouped under. */
void
frame_stats_profileKey(uint32_t pc, const char *location, const char *file, int line, int group, char *out, size_t cap);

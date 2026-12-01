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

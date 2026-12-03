/*
 * Slowdown report: the frame-statistics recording written out as JSON (for scripts and comparing two
 * runs) and a self-contained HTML page (summary, a chart of the whole recording, and each slowdown
 * episode ranked by frames lost, with its bus table against the frames around it, a chart, a picture
 * of its slowest frame, the blits of that frame and optionally a profile).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>

typedef struct frame_stats_report_options {
    int shots;       /* pictures of the slowest frame of this many episodes (the worst first; needs history) */
    int profile;     /* profile this many episodes (the worst first): each is replayed from the history */
    int blits;       /* list the blits of this many episodes' slowest game frame (Amiga; replayed from the history) */
    int calls;       /* time per routine in this many episodes' slowest game frame against a normal one (Amiga) */
} frame_stats_report_options_t;

/* Writes <base>.json, <base>.html and <base>_shots/ (a .html or .json ending on `path` is dropped).
 * Pictures and profiles seek around in the history and come back to the frame it started on.
 * Returns 1, or 0 with a reason in `err`. `outBase` gets the base path written. */
int
frame_stats_writeReport(const char *path, const frame_stats_report_options_t *options, char *outBase, size_t outCap,
                        char *err, size_t errCap);

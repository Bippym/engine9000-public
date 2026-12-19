/*
 * Video export: replay a stretch of the time-travel history and write its pictures and sound to a file
 * (video_writer.c does the writing).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

typedef struct video_export_result {
    uint64_t frames;        /* pictures written */
    uint64_t samples;       /* stereo sound frames written */
    int width;              /* the core's picture size (the first frame's) */
    int height;
    int outWidth;           /* the file's picture size (0 for PNGs: the core's) */
    int outHeight;
    double fps;
    double seconds;         /* how long the export took */
    char kind[16];          /* "mp4", "png", "wav", ... */
} video_export_result_t;

/* Replay frames from..to (inclusive) from the history, sound muted, and write them to `path` (file types and
 * `scale` as video_writer_open), then go back to the frame we were on (paused). Returns 1 (`err` notes a
 * replay a breakpoint cut short), or 0 with a reason in `err`. */
int
video_export_range(uint64_t from, uint64_t to, const char *path, int scale, video_export_result_t *out,
                   char *err, size_t errCap);

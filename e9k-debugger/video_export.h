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
 * `scale` as video_writer_open), then go back to the frame we were on (paused). Blocks until done (remote, and
 * the console headless). Returns 1 (`err` notes a replay a breakpoint cut short), or 0 with a reason in `err`. */
int
video_export_range(uint64_t from, uint64_t to, const char *path, int scale, video_export_result_t *out,
                   char *err, size_t errCap);

/* The same as a job the main loop runs a step at a time (video_export_poll), so the window keeps drawing. While
 * it runs the emulator stays paused for the user: no frames run but the job's, live input is dropped. `done`
 * runs from video_export_poll when it ends: ok, cancelled, the result and a reason or note in `err`. Refused
 * (0, reason in `err`) while an export runs, while `video record` is on, or for frames not in the history. */
typedef void (*video_export_done_cb)(int ok, int cancelled, const char *path, const video_export_result_t *r,
                                     const char *err, void *user);

int
video_export_begin(uint64_t from, uint64_t to, const char *path, int scale, video_export_done_cb done, void *user,
                   char *err, size_t errCap);

/* An export job is running (started, not yet finished or cancelled). */
int
video_export_isBusy(void);

/* From runtime_runLoop each pass: runs the job's frames for up to ~40 ms, or finishes it. Returns 1 while a job
 * runs (the loop then runs no frames of its own). */
int
video_export_poll(void);

/* Stop the job at the next poll: the writer is aborted (part files removed) and the machine goes back to the
 * frame it was on. Returns 0 when none runs. */
int
video_export_cancel(void);

typedef struct video_export_progress {
    int active;
    int finishing;          /* every frame replayed: writing the file */
    int cancelling;
    uint64_t from;
    uint64_t to;
    uint64_t done;          /* frames replayed */
    uint64_t total;
    double elapsed;         /* seconds */
    double eta;             /* seconds left, estimated (-1: not yet known) */
    char path[1024];
} video_export_progress_t;

void
video_export_getProgress(video_export_progress_t *out);

/* The last job's outcome (0 when none has ended): ok, cancelled, its file, result and reason/note. */
typedef struct video_export_last {
    int ended;
    int ok;
    int cancelled;
    uint64_t from;
    uint64_t to;
    char path[1024];
    char err[512];
    video_export_result_t result;
} video_export_last_t;

void
video_export_getLast(video_export_last_t *out);

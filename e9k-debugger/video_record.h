/*
 * Live video recording: while it is on, every emulated frame's picture and sound go to a video file (through
 * video_writer.c's writer thread, so the game does not wait for the encoder).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

typedef struct video_record_status {
    int active;
    char path[4096];
    char kind[16];          /* "mp4", "png", "wav", ... */
    uint64_t frames;        /* video frames so far (held ones included) */
    uint64_t held;          /* pictures the writer was behind for: the one before shown again */
    uint64_t lost;          /* pictures left out (the sound runs ahead of the picture by these) */
    uint64_t samples;       /* stereo sound frames */
    int queued;             /* pictures waiting for the writer thread */
    int width;
    int height;
    int outWidth;
    int outHeight;
    double fps;
    double elapsed;         /* real seconds since it started */
    double seconds;         /* length of the video: frames / fps */
} video_record_status_t;

/* Start recording to `path` (NULL or "": a `videos` folder beside the saves folder, <game>-<YYYYMMDD-HHMMSS>.mp4,
 * or a folder of PNGs + audio.wav there without ffmpeg). File types and `scale` as video_writer_open. Returns 1,
 * or 0 with a reason in `err`. */
int
video_record_start(const char *path, int scale, char *err, size_t errCap);

/* Stop and finish the file (for video files ffmpeg joins picture and sound, which takes a moment). `out` gets the
 * final figures. Returns 1, or 0 with a reason in `err` (not recording, or the writer failed). */
int
video_record_stop(video_record_status_t *out, char *err, size_t errCap);

int
video_record_isActive(void);

/* The running recording (active 0 when none). `err` gets the writer's error once it failed. */
void
video_record_getStatus(video_record_status_t *out, char *err, size_t errCap);

/* Hooks from runtime_executeFrame around each frame the core runs forward (not restores, not replays of the
 * history: those are already recorded). The sound between them is recorded; the picture once the frame ended. */
void
video_record_frameBegin(void);

void
video_record_frameEnd(void);

/* The core is going away (quit or another game): finish the file so it plays. */
void
video_record_coreUnloading(void);

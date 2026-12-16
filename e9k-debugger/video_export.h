/*
 * Video export: replay a stretch of the time-travel history and write its pictures and sound to a file.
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

/* Replay frames from..to (inclusive) from the history, sound muted, and write them to `path`, then go back to
 * the frame we were on (paused). The path picks the output:
 *   .mp4 .mkv .mov .webm .gif   a video through ffmpeg (H.264/VP9 with the sound; GIF has none)
 *   .wav                        the sound only
 *   a folder (ends in / or \, or exists), or no extension: frame_000000.png ... and audio.wav in it
 * Video files repeat each pixel a whole number of times so none is lost (lines doubled for an Amiga
 * frame of hires pixels on single lines), times `scale` (1-8; 0: the smallest giving 540 lines or more),
 * then the width is set from the core's aspect so pixels come out the right shape. Returns 1, or 0 with a reason in `err`. */
int
video_export_range(uint64_t from, uint64_t to, const char *path, int scale, video_export_result_t *out,
                   char *err, size_t errCap);

/* The ffmpeg in use: `video ffmpeg <path>`, $E9K_FFMPEG, ffmpeg beside the exe, or ffmpeg on the PATH.
 * Returns NULL when none answers. */
const char *
video_export_ffmpegPath(void);

/* Use this ffmpeg (NULL or "": look again). Saved in the settings as comp.config.ffmpeg. */
void
video_export_setFfmpegPath(const char *path);

/* The ffmpeg set with video_export_setFfmpegPath ("" when none: e9k looks for one). */
const char *
video_export_ffmpegSetting(void);

/* Is the path's output one that needs ffmpeg? */
int
video_export_needsFfmpeg(const char *path);

/*
 * Video writer: pictures and sound, frame by frame, into a video file (through ffmpeg), a WAV file or a folder
 * of PNGs. Used by the range export (video_export.c) and meant for a live recorder.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

typedef struct video_writer video_writer_t;

typedef struct video_writer_info {
    uint64_t frames;        /* pictures written */
    uint64_t samples;       /* stereo sound frames written */
    int width;              /* the pictures' size (the first one's) */
    int height;
    int outWidth;           /* the file's picture size (0 for PNGs and WAV) */
    int outHeight;
    double fps;
    char kind[16];          /* "mp4", "png", "wav", ... */
} video_writer_info_t;

/* Start a file. The path picks the output:
 *   .mp4 .mkv .mov .webm .gif   a video through ffmpeg (H.264/VP9 with the sound; GIF has none)
 *   .wav                        the sound only
 *   a folder (ends in / or \, or exists), or no extension: frame_000000.png ... and audio.wav in it
 * Video files repeat each pixel a whole number of times so none is lost (lines doubled for an Amiga frame of
 * hires pixels on single lines), times `scale` (1-8; 0: the smallest giving 540 lines or more), then the width
 * is set from `aspect` (the picture's display aspect, 0: square pixels). `sampleRate` 0: no sound.
 * Returns NULL with a reason in `err`. */
video_writer_t *
video_writer_open(const char *path, int scale, double fps, float aspect, int sampleRate, char *err, size_t errCap);

/* One picture, XRGB8888. A picture of another size than the first is scaled to it. Returns 0 once failed. */
int
video_writer_addFrame(video_writer_t *w, const uint8_t *data, int width, int height, size_t pitch);

/* Stereo int16 sound frames. */
void
video_writer_addAudio(video_writer_t *w, const int16_t *data, size_t frames);

int
video_writer_failed(const video_writer_t *w);

/* Finish the file (for video: join picture and sound) and free the writer. Returns 1, or 0 with a reason. */
int
video_writer_close(video_writer_t *w, video_writer_info_t *out, char *err, size_t errCap);

/* Stop and throw away what was written (part files, a video or WAV file; PNGs stay), and free the writer. */
void
video_writer_abort(video_writer_t *w);

/* The ffmpeg in use: `video ffmpeg <path>`, $E9K_FFMPEG, ffmpeg beside the exe, or ffmpeg on the PATH.
 * Returns NULL when none answers. */
const char *
video_writer_ffmpegPath(void);

/* Use this ffmpeg (NULL or "": look again). Saved in the settings as comp.config.ffmpeg. */
void
video_writer_setFfmpegPath(const char *path);

/* The ffmpeg set with video_writer_setFfmpegPath ("" when none: e9k looks for one). */
const char *
video_writer_ffmpegSetting(void);

/* Is the path's output one that needs ffmpeg? */
int
video_writer_needsFfmpeg(const char *path);

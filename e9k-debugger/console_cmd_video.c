/*
 * Console `video`: export a stretch of the time-travel history as a video, PNGs or WAV (video_export.c), or
 * record live (video_record.c).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "console_cmd_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#include "debug.h"
#include "debugger.h"
#include "frame_stats_ui.h"
#include "state_buffer.h"
#include "video_export.h"
#include "video_export_ui.h"
#include "video_record.h"
#include "video_writer.h"

#define CONSOLE_CMD_VIDEO_USAGE "video export <from> <to>|<from>-<to>|loop [<file|folder>] [scale=N] | cancel\nvideo record on [<file|folder>] [scale=N] | off | (status)\nvideo ffmpeg [<path>|auto]"

static int
console_cmd_video_frame(const char *text, uint64_t *out)
{
    char *end = NULL;
    unsigned long long v = strtoull(text, &end, 10);
    if (!text[0] || end == text || *end) {
        return 0;
    }
    *out = (uint64_t)v;
    return 1;
}

static void
console_cmd_video_status(void)
{
    const char *ffmpeg = video_writer_ffmpegPath();
    debug_printf("video: ffmpeg %s", ffmpeg ? ffmpeg : "not found (video files need it; PNGs and WAV do not)");
    state_buffer_info_t info;
    state_buffer_getInfo(&info);
    if (info.count >= 2) {
        debug_printf("video: history holds frames %llu-%llu", (unsigned long long)info.oldestFrameNo,
                     (unsigned long long)info.newestFrameNo);
    } else {
        debug_printf("video: the history is empty (history on, then play the part to export)");
    }
    if (video_record_isActive()) {
        debug_printf("video: recording live (video record for its figures)");
    }
    video_export_progress_t p;
    video_export_getProgress(&p);
    if (p.active) {
        debug_printf("video: exporting frames %llu-%llu to %s: %llu/%llu done (video export cancel)",
                     (unsigned long long)p.from, (unsigned long long)p.to, p.path, (unsigned long long)p.done,
                     (unsigned long long)p.total);
    }
    uint64_t a = 0;
    uint64_t b = 0;
    if (frame_stats_ui_getLoop(&a, &b, NULL)) {
        debug_printf("video: stats loop range %llu-%llu (video export loop <file>)", (unsigned long long)a,
                     (unsigned long long)b);
    }
}

static int
console_cmd_video_runExport(uint64_t from, uint64_t to, const char *path, int scale)
{
    char err[512];
    if (!debugger.cliHeadless) {
        /* a job the main loop runs, with a progress window: the window keeps drawing */
        if (!video_export_ui_start(from, to, path, scale, err, sizeof(err))) {
            debug_error("video: %s", err);
            return 0;
        }
        debug_printf("video: exporting frames %llu-%llu to %s (video export cancel, or Esc, stops it)",
                     (unsigned long long)from, (unsigned long long)to, path);
        return 1;
    }
    if (video_writer_needsFfmpeg(path) && video_writer_ffmpegPath()) {
        debug_printf("video: writing frames %llu-%llu to %s...", (unsigned long long)from, (unsigned long long)to,
                     path);
    }
    video_export_result_t r;
    int ok = video_export_range(from, to, path, scale, &r, err, sizeof(err));
    video_export_ui_printResult(ok, 0, path, &r, err);
    return ok;
}

static void
console_cmd_video_recordStatus(void)
{
    video_record_status_t st;
    char err[512];
    video_record_getStatus(&st, err, sizeof(err));
    if (!st.active) {
        debug_printf("video: not recording (video record on [<file>] [scale=N])");
        return;
    }
    debug_printf("video: recording %s: %llu frames (%.2f s of video) in %.1f s%s", st.path,
                 (unsigned long long)st.frames, st.seconds, st.elapsed, st.samples ? ", with sound" : "");
    if (st.held || st.lost || st.queued) {
        debug_printf("video: writer %d queued, %llu held (the picture before repeated), %llu lost", st.queued,
                     (unsigned long long)st.held, (unsigned long long)st.lost);
    }
    if (err[0]) {
        debug_error("video: %s", err);
    }
}

static void
console_cmd_video_record(int argc, char **argv)
{
    if (argc < 3 || strcmp(argv[2], "status") == 0) {
        console_cmd_video_recordStatus();
        return;
    }
    if (strcmp(argv[2], "off") == 0 || strcmp(argv[2], "stop") == 0) {
        if (!video_record_isActive()) {
            debug_printf("video: not recording");
            return;
        }
        debug_printf("video: finishing the recording...");
        video_record_status_t st;
        char err[512];
        if (!video_record_stop(&st, err, sizeof(err))) {
            debug_error("video: %s", err);
            return;
        }
        debug_printf("video: wrote %s: %llu frames, %.2f s%s, recorded in %.1f s", st.path,
                     (unsigned long long)st.frames, st.seconds, st.samples ? " with sound" : "", st.elapsed);
        if (st.held || st.lost) {
            debug_printf("video: the writer fell behind: %llu pictures held (the one before repeated), %llu lost",
                         (unsigned long long)st.held, (unsigned long long)st.lost);
        }
        return;
    }
    if (strcmp(argv[2], "on") != 0 && strcmp(argv[2], "start") != 0) {
        debug_error("video: usage: video record on [<file|folder>] [scale=N] | off | status");
        return;
    }
    const char *path = NULL;
    int scale = 0;
    for (int i = 3; i < argc; ++i) {
        if (strncmp(argv[i], "scale=", 6) == 0) {
            scale = atoi(argv[i] + 6);
        } else if (!path) {
            path = argv[i];
        } else {
            debug_error("video: unknown option %s", argv[i]);
            return;
        }
    }
    char err[512];
    if (!video_record_start(path, scale, err, sizeof(err))) {
        debug_error("video: %s", err);
        return;
    }
    video_record_status_t st;
    video_record_getStatus(&st, NULL, 0);
    debug_printf("video: recording to %s (video record off to finish)", st.path);
}

int
console_cmd_video_command(int argc, char **argv)
{
    if (argc < 2) {
        console_cmd_video_status();
        return 1;
    }
    if (strcmp(argv[1], "ffmpeg") == 0) {
        if (argc >= 3) {
            video_writer_setFfmpegPath(strcmp(argv[2], "auto") == 0 ? NULL : argv[2]);
        }
        const char *ffmpeg = video_writer_ffmpegPath();
        if (ffmpeg) {
            debug_printf("video: ffmpeg %s", ffmpeg);
        } else {
            debug_error("video: no ffmpeg answers%s", argc >= 3 ? " there" : "");
        }
        return 1;
    }
    if (strcmp(argv[1], "record") == 0) {
        console_cmd_video_record(argc, argv);
        return 1;
    }
    if (strcmp(argv[1], "export") != 0) {
        debug_error("video: usage: " CONSOLE_CMD_VIDEO_USAGE);
        return 1;
    }
    if (argc > 2 && (strcmp(argv[2], "cancel") == 0 || strcmp(argv[2], "stop") == 0)) {
        if (video_export_cancel()) {
            debug_printf("video: cancelling the export");
        } else {
            debug_printf("video: no export is running");
        }
        return 1;
    }
    if (video_export_isBusy()) {
        debug_error("video: an export is running (video export cancel)");
        return 1;
    }
    uint64_t from = 0;
    uint64_t to = 0;
    int next = 2;
    if (argc > 2 && strcmp(argv[2], "loop") == 0) {
        if (!frame_stats_ui_getLoop(&from, &to, NULL)) {
            debug_error("video: no stats loop range (Shift+drag in the chart, I/O keys, or stats loop <from> <to>)");
            return 1;
        }
        next = 3;
    } else if (argc > 2 && strchr(argv[2], '-')) {
        char a[32];
        const char *dash = strchr(argv[2], '-');
        size_t n = (size_t)(dash - argv[2]);
        if (n == 0 || n >= sizeof(a)) {
            debug_error("video: usage: " CONSOLE_CMD_VIDEO_USAGE);
            return 1;
        }
        memcpy(a, argv[2], n);
        a[n] = '\0';
        if (!console_cmd_video_frame(a, &from) || !console_cmd_video_frame(dash + 1, &to)) {
            debug_error("video: usage: " CONSOLE_CMD_VIDEO_USAGE);
            return 1;
        }
        next = 3;
    } else if (argc > 3 && console_cmd_video_frame(argv[2], &from) && console_cmd_video_frame(argv[3], &to)) {
        next = 4;
    } else {
        debug_error("video: usage: " CONSOLE_CMD_VIDEO_USAGE);
        return 1;
    }
    const char *path = next < argc ? argv[next] : NULL;
    char picked[PATH_MAX];
    if (!path) {
        if (debugger.cliHeadless) {
            debug_error("video: give a file (.mp4 .mkv .mov .webm .gif .wav) or a folder for PNGs");
            return 1;
        }
        static const char *filters[] = { "*.mp4", "*.mkv", "*.mov", "*.webm", "*.gif", "*.wav" };
        char name[64];
        snprintf(name, sizeof(name), "e9k-%llu-%llu.%s", (unsigned long long)from, (unsigned long long)to,
                 video_writer_ffmpegPath() ? "mp4" : "wav");
        const char *got = debugger_platform_saveFileDialog("Export video", name, 6, filters,
                                                           "Video (.mp4 .mkv .mov .webm .gif) or sound (.wav)");
        if (!got || !*got) {
            return 1;
        }
        snprintf(picked, sizeof(picked), "%s", got);
        path = picked;
    }
    int scale = 0;
    for (int i = next + 1; i < argc; ++i) {
        if (strncmp(argv[i], "scale=", 6) == 0) {
            scale = atoi(argv[i] + 6);
        } else {
            debug_error("video: unknown option %s", argv[i]);
            return 1;
        }
    }
    (void)console_cmd_video_runExport(from, to, path, scale);
    return 1;
}

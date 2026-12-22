/*
 * Live video recording (see video_record.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "video_record.h"

#include <SDL.h>
#include <ctype.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#include "debug.h"
#include "debugger.h"
#include "frame_stats_profile.h"
#include "libretro_host.h"
#include "video_export.h"
#include "video_writer.h"

static struct {
    video_writer_t *w;
    char path[PATH_MAX];
    uint32_t startTicks;
    int inFrame;                /* between frameBegin and frameEnd: the sound is the recording's */
    uint64_t frameAtBegin;
#ifndef _WIN32
    void (*oldPipe)(int);
#endif
} video_record;

static void
video_record_audioTap(void *user, const int16_t *data, size_t frames)
{
    (void)user;
    if (video_record.w && video_record.inFrame) {
        video_writer_addAudio(video_record.w, data, frames);
    }
}

int
video_record_isActive(void)
{
    return video_record.w != NULL;
}

/* <dir of the saves folder>/videos, or ./videos */
static void
video_record_defaultDir(char *out, size_t cap)
{
    const char *save = libretro_host_getSaveDir();
    char parent[PATH_MAX] = "";
    if (save && *save) {
        snprintf(parent, sizeof(parent), "%s", save);
        size_t n = strlen(parent);
        while (n > 1 && (parent[n - 1] == '/' || parent[n - 1] == '\\')) {
            parent[--n] = '\0';
        }
        char *slash = strrchr(parent, '/');
        char *back = strrchr(parent, '\\');
        if (back && (!slash || back > slash)) {
            slash = back;
        }
        if (slash) {
            slash[slash == parent ? 1 : 0] = '\0';
        } else {
            parent[0] = '\0';
        }
    }
    if (!parent[0] || !debugger_platform_pathJoin(out, cap, parent, "videos")) {
        snprintf(out, cap, "videos");
    }
}

/* the content's file name without folder or extension, safe for a file name */
static void
video_record_gameName(char *out, size_t cap)
{
    const char *rom = libretro_host_getRomPath();
    const char *base = rom && *rom ? rom : "e9k";
    const char *slash = strrchr(base, '/');
    const char *back = strrchr(base, '\\');
    if (back && (!slash || back > slash)) {
        slash = back;
    }
    if (slash) {
        base = slash + 1;
    }
    size_t n = 0;
    for (const char *p = base; *p && n + 1 < cap; ++p) {
        unsigned char c = (unsigned char)*p;
        out[n++] = (isalnum(c) || c == '-' || c == '_' || c == '.') ? (char)c : '_';
    }
    out[n] = '\0';
    char *dot = strrchr(out, '.');
    if (dot && dot != out) {
        *dot = '\0';
    }
    if (!out[0]) {
        snprintf(out, cap, "e9k");
    }
}

static int
video_record_defaultPath(char *out, size_t cap, char *err, size_t errCap)
{
    char dir[PATH_MAX];
    video_record_defaultDir(dir, sizeof(dir));
    (void)debugger_platform_makeDir(dir);
    char game[128];
    video_record_gameName(game, sizeof(game));
    char stamp[32];
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    if (!tm || !strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", tm)) {
        snprintf(stamp, sizeof(stamp), "%lld", (long long)now);
    }
    char name[256];
    /* without ffmpeg: a folder of PNGs and audio.wav */
    snprintf(name, sizeof(name), "%s-%s%s", game, stamp, video_writer_ffmpegPath() ? ".mp4" : "");
    if (!debugger_platform_pathJoin(out, cap, dir, name)) {
        snprintf(err, errCap, "path too long: %s", dir);
        return 0;
    }
    return 1;
}

int
video_record_start(const char *path, int scale, char *err, size_t errCap)
{
    if (err && errCap) {
        err[0] = '\0';
    }
    if (video_record.w) {
        snprintf(err, errCap, "already recording to %s (video record off first)", video_record.path);
        return 0;
    }
    if (!debugger.libretro.enabled) {
        snprintf(err, errCap, "no core loaded");
        return 0;
    }
    if (video_export_isBusy()) {
        snprintf(err, errCap, "a video export is running (one sound tap): wait for it or video export cancel");
        return 0;
    }
    char chosen[PATH_MAX];
    if (path && *path) {
        snprintf(chosen, sizeof(chosen), "%s", path);
    } else if (!video_record_defaultPath(chosen, sizeof(chosen), err, errCap)) {
        return 0;
    }
    video_writer_options_t opt;
    memset(&opt, 0, sizeof(opt));
    opt.scale = scale;
    opt.fps = libretro_host_getTimingFps();
    opt.aspect = libretro_host_getDisplayAspect();
    opt.sampleRate = libretro_host_getTimingSampleRate();
    opt.preset = "veryfast";
    opt.threaded = 1;
    opt.queueFrames = 16;
    opt.waitMs = 10;
    video_writer_t *w = video_writer_openOptions(chosen, &opt, err, errCap);
    if (!w) {
        return 0;
    }
#ifndef _WIN32
    video_record.oldPipe = signal(SIGPIPE, SIG_IGN);   /* an ffmpeg that quits must not take e9k with it */
#endif
    video_record.w = w;
    snprintf(video_record.path, sizeof(video_record.path), "%s", chosen);
    video_record.startTicks = SDL_GetTicks();
    video_record.inFrame = 0;
    libretro_host_setAudioTap(video_record_audioTap, NULL);
    return 1;
}

static void
video_record_fill(video_record_status_t *out, const video_writer_info_t *info)
{
    out->frames = info->frames;
    out->held = info->held;
    out->lost = info->lost;
    out->samples = info->samples;
    out->queued = info->queued;
    out->width = info->width;
    out->height = info->height;
    out->outWidth = info->outWidth;
    out->outHeight = info->outHeight;
    out->fps = info->fps;
    out->seconds = info->fps > 0.0 ? (double)info->frames / info->fps : 0.0;
    snprintf(out->kind, sizeof(out->kind), "%s", info->kind);
    snprintf(out->path, sizeof(out->path), "%s", video_record.path);
    out->elapsed = (double)(SDL_GetTicks() - video_record.startTicks) / 1000.0;
}

void
video_record_getStatus(video_record_status_t *out, char *err, size_t errCap)
{
    if (err && errCap) {
        err[0] = '\0';
    }
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!video_record.w) {
        return;
    }
    video_writer_info_t info;
    video_writer_progress(video_record.w, &info, err, errCap);
    out->active = 1;
    video_record_fill(out, &info);
}

int
video_record_stop(video_record_status_t *out, char *err, size_t errCap)
{
    if (err && errCap) {
        err[0] = '\0';
    }
    if (out) {
        memset(out, 0, sizeof(*out));
    }
    if (!video_record.w) {
        snprintf(err, errCap, "not recording");
        return 0;
    }
    libretro_host_setAudioTap(NULL, NULL);
    video_writer_t *w = video_record.w;
    video_record.w = NULL;
    video_record.inFrame = 0;
    video_writer_info_t info;
    memset(&info, 0, sizeof(info));
    int ok = video_writer_close(w, &info, err, errCap);
#ifndef _WIN32
    signal(SIGPIPE, video_record.oldPipe);
#endif
    if (out) {
        video_record_fill(out, &info);
    }
    return ok;
}

void
video_record_frameBegin(void)
{
    if (!video_record.w || frame_stats_isReplaying()) {
        return;
    }
    video_record.inFrame = 1;
    video_record.frameAtBegin = debugger.frameCounter;
}

void
video_record_frameEnd(void)
{
    if (!video_record.inFrame) {
        return;
    }
    video_record.inFrame = 0;
    if (!video_record.w || debugger.frameCounter == video_record.frameAtBegin) {
        return;   /* stopped part-way through by a breakpoint: the picture comes when the frame ends */
    }
    const uint8_t *data = NULL;
    int width = 0;
    int height = 0;
    size_t pitch = 0;
    if (!libretro_host_getFrame(&data, &width, &height, &pitch)) {
        data = NULL;
    }
    if (!data) {
        return;
    }
    if (!video_writer_addFrame(video_record.w, data, width, height, pitch)) {
        /* the writer failed: stop, keep what was written if the file can be finished */
        char why[512];
        video_writer_progress(video_record.w, &(video_writer_info_t){0}, why, sizeof(why));
        video_record_status_t st;
        char err[512];
        (void)video_record_stop(&st, err, sizeof(err));
        debug_error("video: recording stopped: %s", why[0] ? why : (err[0] ? err : "the writer failed"));
    }
}

void
video_record_coreUnloading(void)
{
    if (!video_record.w) {
        return;
    }
    video_record_status_t st;
    char err[512];
    if (video_record_stop(&st, err, sizeof(err))) {
        debug_printf("video: recording stopped (core unloaded): %s, %llu frames, %.2f s", st.path,
                     (unsigned long long)st.frames, st.seconds);
    } else {
        debug_error("video: recording stopped (core unloaded): %s", err);
    }
}

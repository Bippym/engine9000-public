/*
 * Video export (see video_export.h).
 *
 * Frames are replayed from the time-travel history (frame_stats_replayFrames), so the file is exact: every
 * frame, the recorded inputs, the sound in step, however long the encoding takes. video_writer.c writes them.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "video_export.h"

#include <SDL.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>

#include "frame_stats_profile.h"
#include "libretro_host.h"
#include "state_buffer.h"
#include "video_record.h"
#include "video_writer.h"

static void
video_export_audioTap(void *user, const int16_t *data, size_t frames)
{
    video_writer_addAudio((video_writer_t *)user, data, frames);
}

static int
video_export_start(void *user, char *err, size_t errCap)
{
    (void)err;
    (void)errCap;
    libretro_host_setAudioTap(video_export_audioTap, user);
    return 1;
}

static void
video_export_frame(void *user, uint64_t ended)
{
    (void)ended;
    video_writer_t *w = (video_writer_t *)user;
    if (video_writer_failed(w)) {
        return;
    }
    const uint8_t *data = NULL;
    int width = 0;
    int height = 0;
    size_t pitch = 0;
    if (!libretro_host_getFrame(&data, &width, &height, &pitch)) {
        data = NULL;   /* a WAV still counts the frame */
    }
    (void)video_writer_addFrame(w, data, width, height, pitch);
}

static void
video_export_finish(void *user)
{
    (void)user;
    libretro_host_setAudioTap(NULL, NULL);
}

int
video_export_range(uint64_t from, uint64_t to, const char *path, int scale, video_export_result_t *out,
                   char *err, size_t errCap)
{
    if (out) {
        memset(out, 0, sizeof(*out));
    }
    if (err && errCap) {
        err[0] = '\0';
    }
    if (to < from) {
        uint64_t t = from;
        from = to;
        to = t;
    }
    if (video_record_isActive()) {
        /* both want the core's sound; the replay would also go into the recording */
        snprintf(err, errCap, "a live recording is running: video record off first");
        return 0;
    }
    state_buffer_info_t hist;
    state_buffer_getInfo(&hist);
    if (hist.count < 2 || from < hist.oldestFrameNo || to > hist.newestFrameNo) {
        snprintf(err, errCap, "those frames are not in the time-travel history");   /* before the file is touched */
        return 0;
    }
    video_writer_t *w = video_writer_open(path, scale, libretro_host_getTimingFps(), libretro_host_getDisplayAspect(),
                                          libretro_host_getTimingSampleRate(), err, errCap);
    if (!w) {
        return 0;
    }

#ifndef _WIN32
    void (*oldPipe)(int) = signal(SIGPIPE, SIG_IGN);   /* an ffmpeg that quits must not take e9k with it */
#endif
    int mutedWas = libretro_host_getAudioSuppressed();
    libretro_host_setAudioSuppressed(1);
    uint32_t t0 = SDL_GetTicks();

    frame_stats_replay_hooks_t hooks;
    memset(&hooks, 0, sizeof(hooks));
    hooks.start = video_export_start;
    hooks.frame = video_export_frame;
    hooks.finish = video_export_finish;
    hooks.user = w;
    char replayErr[256] = "";
    int ok = frame_stats_replayFrames(from, to, &hooks, NULL, replayErr, sizeof(replayErr));
    libretro_host_setAudioTap(NULL, NULL);

    video_writer_info_t info;
    memset(&info, 0, sizeof(info));
    if (!ok) {
        video_writer_abort(w);
        snprintf(err, errCap, "%s", replayErr[0] ? replayErr : "replay failed");
    } else if (!video_writer_close(w, &info, err, errCap)) {
        ok = 0;
    } else if (replayErr[0]) {
        snprintf(err, errCap, "%s", replayErr);   /* written, but cut short by a breakpoint */
    }

    libretro_host_setAudioSuppressed(mutedWas);
#ifndef _WIN32
    signal(SIGPIPE, oldPipe);
#endif

    if (out) {
        out->frames = info.frames;
        out->samples = info.samples;
        out->width = info.width;
        out->height = info.height;
        out->outWidth = info.outWidth;
        out->outHeight = info.outHeight;
        out->fps = info.fps;
        out->seconds = (double)(SDL_GetTicks() - t0) / 1000.0;
        snprintf(out->kind, sizeof(out->kind), "%s", info.kind);
    }
    return ok;
}

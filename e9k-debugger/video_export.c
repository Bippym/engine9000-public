/*
 * Video export (see video_export.h).
 *
 * Frames are replayed from the time-travel history (frame_stats_replayBegin/Step/End), so the file is exact:
 * every frame, the recorded inputs, the sound in step, however long the encoding takes. video_writer.c writes
 * them. One job at a time: the GUI runs it a step per main-loop pass (video_export_poll), remote and headless
 * console run it to the end in one call (video_export_range).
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

#define VIDEO_EXPORT_STEP_MS 40u   /* replay per main-loop pass: the window draws at about 20 fps meanwhile */
#define VIDEO_EXPORT_QUEUE 32      /* pictures queued for the writer thread (ffmpeg can take seconds to start) */

typedef enum {
    VIDEO_EXPORT_IDLE = 0,
    VIDEO_EXPORT_REPLAYING,
    VIDEO_EXPORT_FINISHING,     /* every frame replayed: the file is written on the next poll */
} video_export_phase_t;

static struct {
    video_export_phase_t phase;
    int cancel;
    frame_stats_replay_job_t *replay;
    video_writer_t *writer;
    uint64_t from;
    uint64_t to;
    char path[1024];
    uint32_t t0;
    int mutedWas;
#ifndef _WIN32
    void (*oldPipe)(int);
#endif
    video_export_done_cb done;
    void *user;
    video_export_last_t last;
} video_export;

int
video_export_isBusy(void)
{
    return video_export.phase != VIDEO_EXPORT_IDLE;
}

int
video_export_begin(uint64_t from, uint64_t to, const char *path, int scale, video_export_done_cb done, void *user,
                   char *err, size_t errCap)
{
    if (err && errCap) {
        err[0] = '\0';
    }
    if (to < from) {
        uint64_t t = from;
        from = to;
        to = t;
    }
    if (video_export_isBusy()) {
        snprintf(err, errCap, "a video export is running: video export cancel first");
        return 0;
    }
    if (video_record_isActive()) {
        /* both want the core's sound; the replay would also go into the recording */
        snprintf(err, errCap, "a live recording is running: video record off first");
        return 0;
    }
    if (!path || !*path) {
        snprintf(err, errCap, "no file given");
        return 0;
    }
    state_buffer_info_t hist;
    state_buffer_getInfo(&hist);
    if (hist.count < 2 || from < hist.oldestFrameNo || to > hist.newestFrameNo) {
        snprintf(err, errCap, "those frames are not in the time-travel history");   /* before the file is touched */
        return 0;
    }
    /* a writer thread, so ffmpeg starting or falling behind does not stop the window: the job replays only as
     * many frames as the queue has room for; addFrame waits (never repeats a picture) when it is full */
    video_writer_options_t opt;
    memset(&opt, 0, sizeof(opt));
    opt.scale = scale;
    opt.fps = libretro_host_getTimingFps();
    opt.aspect = libretro_host_getDisplayAspect();
    opt.sampleRate = libretro_host_getTimingSampleRate();
    opt.threaded = 1;
    opt.queueFrames = VIDEO_EXPORT_QUEUE;
    opt.waitMs = 24 * 60 * 60 * 1000;
    video_writer_t *w = video_writer_openOptions(path, &opt, err, errCap);
    if (!w) {
        return 0;
    }

#ifndef _WIN32
    video_export.oldPipe = signal(SIGPIPE, SIG_IGN);   /* an ffmpeg that quits must not take e9k with it */
#endif
    video_export.mutedWas = libretro_host_getAudioSuppressed();
    libretro_host_setAudioSuppressed(1);
    video_export.t0 = SDL_GetTicks();

    frame_stats_replay_hooks_t hooks;
    memset(&hooks, 0, sizeof(hooks));
    hooks.start = video_export_start;
    hooks.frame = video_export_frame;
    hooks.finish = video_export_finish;
    hooks.user = w;
    frame_stats_replay_job_t *job = frame_stats_replayBegin(from, to, &hooks, err, errCap);
    if (!job) {
        libretro_host_setAudioTap(NULL, NULL);
        video_writer_abort(w);
        libretro_host_setAudioSuppressed(video_export.mutedWas);
#ifndef _WIN32
        signal(SIGPIPE, video_export.oldPipe);
#endif
        if (err && errCap && !err[0]) {
            snprintf(err, errCap, "replay failed");
        }
        return 0;
    }
    libretro_host_setLiveInputBlocked(1);   /* paused for the user until the job ends */
    video_export.phase = VIDEO_EXPORT_REPLAYING;
    video_export.cancel = 0;
    video_export.replay = job;
    video_export.writer = w;
    video_export.from = from;
    video_export.to = to;
    snprintf(video_export.path, sizeof(video_export.path), "%s", path);
    video_export.done = done;
    video_export.user = user;
    return 1;
}

static void
video_export_end(void)
{
    char err[512] = "";
    uint64_t reached = 0;
    int complete = frame_stats_replayEnd(video_export.replay, &reached, err, sizeof(err));   /* seeks back */
    video_export.replay = NULL;
    libretro_host_setAudioTap(NULL, NULL);
    libretro_host_setLiveInputBlocked(0);

    int cancelled = video_export.cancel;
    int ok = 1;
    video_writer_info_t info;
    memset(&info, 0, sizeof(info));
    if (cancelled) {
        video_writer_abort(video_export.writer);
        ok = 0;
        snprintf(err, sizeof(err), "cancelled at frame %llu of %llu-%llu", (unsigned long long)reached,
                 (unsigned long long)video_export.from, (unsigned long long)video_export.to);
    } else {
        char closeErr[512] = "";
        if (!video_writer_close(video_export.writer, &info, closeErr, sizeof(closeErr))) {
            ok = 0;
            snprintf(err, sizeof(err), "%s", closeErr);
        } else if (!complete && !err[0]) {
            snprintf(err, sizeof(err), "stopped early at frame %llu", (unsigned long long)reached);
        }
    }
    video_export.writer = NULL;
    libretro_host_setAudioSuppressed(video_export.mutedWas);
#ifndef _WIN32
    signal(SIGPIPE, video_export.oldPipe);
#endif

    video_export_last_t *last = &video_export.last;
    memset(last, 0, sizeof(*last));
    last->ended = 1;
    last->ok = ok;
    last->cancelled = cancelled;
    last->from = video_export.from;
    last->to = video_export.to;
    snprintf(last->path, sizeof(last->path), "%s", video_export.path);
    snprintf(last->err, sizeof(last->err), "%s", err);
    video_export_result_t *r = &last->result;
    r->frames = info.frames;
    r->samples = info.samples;
    r->width = info.width;
    r->height = info.height;
    r->outWidth = info.outWidth;
    r->outHeight = info.outHeight;
    r->fps = info.fps;
    r->seconds = (double)(SDL_GetTicks() - video_export.t0) / 1000.0;
    snprintf(r->kind, sizeof(r->kind), "%s", info.kind);

    video_export.phase = VIDEO_EXPORT_IDLE;
    video_export_done_cb done = video_export.done;
    void *user = video_export.user;
    video_export.done = NULL;
    video_export.user = NULL;
    if (done) {
        done(ok, cancelled, last->path, r, last->err, user);
    }
}

/* One step: replay frames for up to budgetMs (0: all of them), or finish. */
static void
video_export_step(uint32_t budgetMs)
{
    if (video_export.phase == VIDEO_EXPORT_IDLE) {
        return;
    }
    if (video_export.phase == VIDEO_EXPORT_FINISHING && budgetMs && !video_export.cancel) {
        video_writer_info_t info;
        video_writer_progress(video_export.writer, &info, NULL, 0);
        if (info.queued > 0 && !video_writer_failed(video_export.writer)) {
            return;   /* let the writer thread catch up while the window draws */
        }
    }
    if (video_export.cancel || video_export.phase == VIDEO_EXPORT_FINISHING) {
        video_export_end();
        return;
    }
    uint64_t room = UINT64_MAX;
    if (budgetMs) {
        video_writer_info_t info;
        video_writer_progress(video_export.writer, &info, NULL, 0);
        room = info.queued < VIDEO_EXPORT_QUEUE ? (uint64_t)(VIDEO_EXPORT_QUEUE - info.queued) : 0;
        if (room == 0) {
            return;   /* the writer is behind: let the window draw, try again next pass */
        }
    }
    libretro_host_setLiveInputBlocked(0);   /* the journal's recorded inputs go through the same calls */
    int more = frame_stats_replayStep(video_export.replay, room, budgetMs);
    libretro_host_setLiveInputBlocked(1);
    if (!more || video_writer_failed(video_export.writer)) {
        video_export.phase = VIDEO_EXPORT_FINISHING;
        if (!budgetMs) {
            video_export_end();
        }
    }
}

int
video_export_poll(void)
{
    if (!video_export_isBusy()) {
        return 0;
    }
    video_export_step(VIDEO_EXPORT_STEP_MS);
    return 1;
}

int
video_export_cancel(void)
{
    if (!video_export_isBusy()) {
        return 0;
    }
    video_export.cancel = 1;
    return 1;
}

void
video_export_getProgress(video_export_progress_t *out)
{
    memset(out, 0, sizeof(*out));
    out->eta = -1.0;
    if (!video_export_isBusy()) {
        return;
    }
    out->active = 1;
    out->finishing = video_export.phase == VIDEO_EXPORT_FINISHING;
    out->cancelling = video_export.cancel;
    out->from = video_export.from;
    out->to = video_export.to;
    frame_stats_replayProgress(video_export.replay, &out->done, &out->total);
    if (out->finishing) {
        out->done = out->total;
    }
    out->elapsed = (double)(SDL_GetTicks() - video_export.t0) / 1000.0;
    if (out->done >= 10 && out->done < out->total) {
        out->eta = out->elapsed / (double)out->done * (double)(out->total - out->done);
    } else if (out->done >= out->total) {
        out->eta = 0.0;
    }
    snprintf(out->path, sizeof(out->path), "%s", video_export.path);
}

void
video_export_getLast(video_export_last_t *out)
{
    *out = video_export.last;
}

typedef struct {
    int ok;
    video_export_result_t r;
    char err[512];
} video_export_wait_t;

static void
video_export_waitDone(int ok, int cancelled, const char *path, const video_export_result_t *r, const char *err,
                      void *user)
{
    (void)cancelled;
    (void)path;
    video_export_wait_t *w = (video_export_wait_t *)user;
    w->ok = ok;
    w->r = *r;
    snprintf(w->err, sizeof(w->err), "%s", err ? err : "");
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
    video_export_wait_t wait;
    memset(&wait, 0, sizeof(wait));
    if (!video_export_begin(from, to, path, scale, video_export_waitDone, &wait, err, errCap)) {
        return 0;
    }
    while (video_export_isBusy()) {
        video_export_step(0);
    }
    if (out) {
        *out = wait.r;
    }
    if (err && errCap) {
        snprintf(err, errCap, "%s", wait.err);
    }
    return wait.ok;
}

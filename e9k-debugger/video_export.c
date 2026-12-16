/*
 * Video export (see video_export.h).
 *
 * Frames are replayed from the time-travel history (frame_stats_replayFrames), so the file is exact: every
 * frame, the recorded inputs, the sound in step, however long the encoding takes. Video files go through an
 * ffmpeg process: the pictures are piped to it raw while the sound goes to a WAV file, then a second ffmpeg
 * run puts the two together (one pipe cannot carry both).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "video_export.h"

#include <SDL.h>
#include <SDL_image.h>
#include <ctype.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "debugger.h"
#include "frame_stats_profile.h"
#include "libretro_host.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifdef _WIN32
#define VIDEO_EXPORT_POPEN_WRITE "wb"
#define VIDEO_EXPORT_FFMPEG_NAME "ffmpeg.exe"
#else
#define VIDEO_EXPORT_POPEN_WRITE "w"
#define VIDEO_EXPORT_FFMPEG_NAME "ffmpeg"
#endif

enum {
    VIDEO_EXPORT_KIND_FFMPEG = 0,
    VIDEO_EXPORT_KIND_PNG,
    VIDEO_EXPORT_KIND_WAV
};

typedef struct video_export_job {
    int kind;
    int gif;
    char ext[8];
    char path[PATH_MAX];
    char videoTmp[PATH_MAX];
    char wavPath[PATH_MAX];
    char logPath[PATH_MAX];
    const char *ffmpeg;
    int scale;
    double fps;
    float aspect;
    int rate;
    FILE *pipe;
    FILE *wav;
    uint64_t wavBytes;
    int width;
    int height;
    int outWidth;
    int outHeight;
    uint8_t *buf;
    uint64_t frames;
    uint64_t samples;
    int failed;
    char err[512];
} video_export_job_t;

static char video_export_ffmpegSet[PATH_MAX];
static char video_export_ffmpegFound[PATH_MAX];
static int video_export_ffmpegLooked;

static void
video_export_fail(video_export_job_t *job, const char *fmt, const char *arg)
{
    if (job->failed) {
        return;
    }
    job->failed = 1;
    snprintf(job->err, sizeof(job->err), fmt, arg ? arg : "");
}

static const char *
video_export_ext(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *back = strrchr(path, '\\');
    if (back && (!slash || back > slash)) {
        slash = back;
    }
    const char *dot = strrchr(path, '.');
    if (!dot || (slash && dot < slash) || dot[1] == '\0') {
        return "";
    }
    return dot + 1;
}

static int
video_export_isDir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && (st.st_mode & S_IFDIR) != 0;
}

static int
video_export_kindOf(const char *path, char *ext, size_t extCap)
{
    size_t len = strlen(path);
    const char *e = video_export_ext(path);
    snprintf(ext, extCap, "%s", e);
    for (char *p = ext; *p; ++p) {
        *p = (char)tolower((unsigned char)*p);
    }
    if (len == 0 || path[len - 1] == '/' || path[len - 1] == '\\' || video_export_isDir(path) || !ext[0]) {
        return VIDEO_EXPORT_KIND_PNG;
    }
    if (strcmp(ext, "wav") == 0) {
        return VIDEO_EXPORT_KIND_WAV;
    }
    if (strcmp(ext, "mp4") == 0 || strcmp(ext, "mkv") == 0 || strcmp(ext, "mov") == 0 || strcmp(ext, "webm") == 0 ||
        strcmp(ext, "gif") == 0) {
        return VIDEO_EXPORT_KIND_FFMPEG;
    }
    return -1;
}

int
video_export_needsFfmpeg(const char *path)
{
    char ext[8];
    return path && video_export_kindOf(path, ext, sizeof(ext)) == VIDEO_EXPORT_KIND_FFMPEG;
}

/* A command line for popen: the program quoted, and on Windows the whole line quoted once more, as cmd /c
 * takes the outer quotes off. */
static void
video_export_command(char *out, size_t cap, const char *program, const char *args)
{
#ifdef _WIN32
    snprintf(out, cap, "\"\"%s\" %s\"", program, args);
#else
    snprintf(out, cap, "\"%s\" %s", program, args);
#endif
}

static int
video_export_ffmpegAnswers(const char *program)
{
    char cmd[PATH_MAX + 64];
#ifdef _WIN32
    video_export_command(cmd, sizeof(cmd), program, "-hide_banner -version 2>nul");
#else
    video_export_command(cmd, sizeof(cmd), program, "-hide_banner -version 2>/dev/null");
#endif
    FILE *fp = popen(cmd, "r");
    if (!fp) {
        return 0;
    }
    char line[256];
    int sawVersion = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "ffmpeg version", 14) == 0) {
            sawVersion = 1;
        }
    }
    return pclose(fp) == 0 && sawVersion;
}

void
video_export_setFfmpegPath(const char *path)
{
    snprintf(video_export_ffmpegSet, sizeof(video_export_ffmpegSet), "%s", path ? path : "");
    video_export_ffmpegLooked = 0;
    video_export_ffmpegFound[0] = '\0';
}

const char *
video_export_ffmpegSetting(void)
{
    return video_export_ffmpegSet;
}

const char *
video_export_ffmpegPath(void)
{
    if (video_export_ffmpegLooked) {
        return video_export_ffmpegFound[0] ? video_export_ffmpegFound : NULL;
    }
    video_export_ffmpegLooked = 1;
    const char *tries[4] = { NULL, NULL, NULL, NULL };
    int n = 0;
    if (video_export_ffmpegSet[0]) {
        tries[n++] = video_export_ffmpegSet;
    } else {
        const char *env = getenv("E9K_FFMPEG");
        if (env && *env) {
            tries[n++] = env;
        }
        static char beside[PATH_MAX];
        char exeDir[PATH_MAX];
        if (debugger_platform_getExeDir(exeDir, sizeof(exeDir)) &&
            debugger_platform_pathJoin(beside, sizeof(beside), exeDir, VIDEO_EXPORT_FFMPEG_NAME) &&
            debugger_platform_isExecutableFile(beside)) {
            tries[n++] = beside;
        }
        tries[n++] = "ffmpeg";
    }
    for (int i = 0; i < n; ++i) {
        if (video_export_ffmpegAnswers(tries[i])) {
            snprintf(video_export_ffmpegFound, sizeof(video_export_ffmpegFound), "%s", tries[i]);
            return video_export_ffmpegFound;
        }
    }
    return NULL;
}

static void
video_export_wavHeader(FILE *fp, int rate, uint64_t dataBytes)
{
    uint32_t data = dataBytes > 0xffffffd0u ? 0xffffffd0u : (uint32_t)dataBytes;
    uint8_t h[44];
    uint32_t byteRate = (uint32_t)rate * 4u;
    memcpy(h, "RIFF", 4);
    uint32_t riff = data + 36u;
    for (int i = 0; i < 4; ++i) h[4 + i] = (uint8_t)(riff >> (8 * i));
    memcpy(h + 8, "WAVEfmt ", 8);
    h[16] = 16; h[17] = 0; h[18] = 0; h[19] = 0;
    h[20] = 1; h[21] = 0;           /* PCM */
    h[22] = 2; h[23] = 0;           /* stereo */
    for (int i = 0; i < 4; ++i) h[24 + i] = (uint8_t)((uint32_t)rate >> (8 * i));
    for (int i = 0; i < 4; ++i) h[28 + i] = (uint8_t)(byteRate >> (8 * i));
    h[32] = 4; h[33] = 0;           /* block align */
    h[34] = 16; h[35] = 0;          /* bits */
    memcpy(h + 36, "data", 4);
    for (int i = 0; i < 4; ++i) h[40 + i] = (uint8_t)(data >> (8 * i));
    fwrite(h, 1, sizeof(h), fp);
}

static void
video_export_audioTap(void *user, const int16_t *data, size_t frames)
{
    video_export_job_t *job = (video_export_job_t *)user;
    if (!job->wav || job->failed || !data || frames == 0) {
        return;
    }
    /* WAV is little-endian, as is every machine e9k runs on */
    if (fwrite(data, sizeof(int16_t) * 2, frames, job->wav) != frames) {
        video_export_fail(job, "could not write the sound to %s", job->wavPath);
        return;
    }
    job->wavBytes += (uint64_t)frames * 4u;
    job->samples += frames;
}

/* The ffmpeg arguments that scale the picture. Pixels are first repeated a whole number of times so none is
 * lost (an Amiga frame of 720x287 is hires pixels on single lines: its lines are doubled), times `scale`
 * (0: the smallest giving 540 lines or more), then the width is set from the core's aspect (sizes even, as
 * yuv420p needs). */
static void
video_export_scaleFilter(video_export_job_t *job, char *out, size_t cap)
{
    double par = 1.0;   /* pixel width / height */
    if (job->aspect > 0.1f && job->width > 0 && job->height > 0) {
        par = (double)job->aspect * (double)job->height / (double)job->width;
    }
    int fx = par > 1.0 ? (int)(par + 0.5) : 1;
    int fy = par < 1.0 ? (int)(1.0 / par + 0.5) : 1;
    int s = job->scale;
    if (s <= 0) {
        s = 1;
        while (job->height * fy * s < 540 && s < 8) {
            s++;
        }
    }
    job->scale = s;
    int w0 = job->width * fx * s;
    int h0 = job->height * fy * s;
    int h = h0 & ~1;
    int w = w0 & ~1;
    if (job->aspect > 0.1f) {
        w = ((int)((double)h * job->aspect + 1.0)) & ~1;
    }
    job->outWidth = w;
    job->outHeight = h;
    if (w == w0 && h == h0) {
        snprintf(out, cap, "scale=%d:%d:flags=neighbor", w0, h0);
    } else {
        snprintf(out, cap, "scale=%d:%d:flags=neighbor,scale=%d:%d:flags=bicubic", w0, h0, w, h);
    }
}

static int
video_export_openPipe(video_export_job_t *job)
{
    char filter[256];
    video_export_scaleFilter(job, filter, sizeof(filter));
    char args[PATH_MAX * 3];
    const char *target = job->gif ? job->path : job->videoTmp;
    char codec[256];
    if (job->gif) {
        snprintf(codec, sizeof(codec), "-vf \"%s,split[a][b];[a]palettegen[p];[b][p]paletteuse\" -loop 0", filter);
    } else if (strcmp(job->ext, "webm") == 0) {
        snprintf(codec, sizeof(codec), "-vf \"%s\" -c:v libvpx-vp9 -crf 28 -b:v 0 -pix_fmt yuv420p", filter);
    } else {
        snprintf(codec, sizeof(codec), "-vf \"%s\" -c:v libx264 -preset medium -crf 16 -pix_fmt yuv420p", filter);
    }
    snprintf(args, sizeof(args),
             "-hide_banner -loglevel error -y -f rawvideo -pix_fmt bgr0 -s %dx%d -framerate %.6f -i - %s \"%s\" 2>\"%s\"",
             job->width, job->height, job->fps, codec, target, job->logPath);
    char cmd[sizeof(args) + PATH_MAX + 16];
    video_export_command(cmd, sizeof(cmd), job->ffmpeg, args);
    job->pipe = popen(cmd, VIDEO_EXPORT_POPEN_WRITE);
    if (!job->pipe) {
        video_export_fail(job, "could not start %s", job->ffmpeg);
        return 0;
    }
    return 1;
}

/* The first line ffmpeg wrote to its log, for an error. */
static void
video_export_logReason(video_export_job_t *job, const char *what)
{
    char line[256] = "";
    FILE *fp = fopen(job->logPath, "r");
    if (fp) {
        while (fgets(line, sizeof(line), fp)) {
            size_t n = strlen(line);
            while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
                line[--n] = '\0';
            }
            if (n > 0) {
                break;
            }
        }
        fclose(fp);
    }
    job->failed = 1;
    if (line[0]) {
        snprintf(job->err, sizeof(job->err), "ffmpeg (%s): %s", what, line);
    } else {
        snprintf(job->err, sizeof(job->err), "ffmpeg (%s) failed", what);
    }
}

static void
video_export_framePng(video_export_job_t *job, const uint8_t *data, int w, int h, size_t pitch)
{
    char name[64];
    char file[PATH_MAX];
    snprintf(name, sizeof(name), "frame_%06llu.png", (unsigned long long)job->frames);
    if (!debugger_platform_pathJoin(file, sizeof(file), job->path, name)) {
        video_export_fail(job, "path too long: %s", job->path);
        return;
    }
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormatFrom((void *)data, w, h, 32, (int)pitch,
                                                              SDL_PIXELFORMAT_XRGB8888);
    if (!surface) {
        video_export_fail(job, "%s", SDL_GetError());
        return;
    }
    if (IMG_SavePNG(surface, file) != 0) {
        video_export_fail(job, "could not write %s", file);
    }
    SDL_FreeSurface(surface);
}

static void
video_export_frame(void *user, uint64_t ended)
{
    (void)ended;
    video_export_job_t *job = (video_export_job_t *)user;
    if (job->failed || job->kind == VIDEO_EXPORT_KIND_WAV) {
        if (!job->failed) {
            job->frames++;
        }
        return;
    }
    const uint8_t *data = NULL;
    int w = 0;
    int h = 0;
    size_t pitch = 0;
    if (!libretro_host_getFrame(&data, &w, &h, &pitch) || !data || w <= 0 || h <= 0) {
        return;
    }
    if (job->kind == VIDEO_EXPORT_KIND_PNG) {
        if (job->frames == 0) {
            job->width = w;
            job->height = h;
        }
        video_export_framePng(job, data, w, h, pitch);
        if (!job->failed) {
            job->frames++;
        }
        return;
    }
    if (!job->pipe) {
        job->width = w;
        job->height = h;
        job->buf = (uint8_t *)malloc((size_t)w * (size_t)h * 4u);
        if (!job->buf) {
            video_export_fail(job, "out of memory", NULL);
            return;
        }
        if (!video_export_openPipe(job)) {
            return;
        }
    }
    /* the file keeps the first frame's size: a frame of another size (a mode change) is scaled to it */
    uint8_t *dst = job->buf;
    for (int y = 0; y < job->height; ++y) {
        int sy = (h == job->height) ? y : (int)((int64_t)y * h / job->height);
        const uint32_t *src = (const uint32_t *)(data + (size_t)sy * pitch);
        uint32_t *row = (uint32_t *)(dst + (size_t)y * (size_t)job->width * 4u);
        if (w == job->width) {
            memcpy(row, src, (size_t)w * 4u);
        } else {
            for (int x = 0; x < job->width; ++x) {
                row[x] = src[(int64_t)x * w / job->width];
            }
        }
    }
    size_t bytes = (size_t)job->width * (size_t)job->height * 4u;
    if (fwrite(job->buf, 1, bytes, job->pipe) != bytes) {
        video_export_fail(job, "ffmpeg stopped taking pictures", NULL);
        return;
    }
    job->frames++;
}

static int
video_export_start(void *user, char *err, size_t errCap)
{
    video_export_job_t *job = (video_export_job_t *)user;
    int wantSound = job->kind != VIDEO_EXPORT_KIND_FFMPEG || !job->gif;
    if (wantSound && job->rate > 0) {
        job->wav = fopen(job->wavPath, "wb");
        if (!job->wav) {
            snprintf(err, errCap, "could not write %s", job->wavPath);
            return 0;
        }
        video_export_wavHeader(job->wav, job->rate, 0);
        libretro_host_setAudioTap(video_export_audioTap, job);
    }
    return 1;
}

static void
video_export_finish(void *user)
{
    (void)user;
    libretro_host_setAudioTap(NULL, NULL);
}

static void
video_export_closeWav(video_export_job_t *job)
{
    if (!job->wav) {
        return;
    }
    fflush(job->wav);
    fseek(job->wav, 0, SEEK_SET);
    video_export_wavHeader(job->wav, job->rate, job->wavBytes);
    fclose(job->wav);
    job->wav = NULL;
}

/* Put the piped video and the WAV into the file asked for. */
static void
video_export_mux(video_export_job_t *job)
{
    char audio[PATH_MAX + 128] = "";
    char map[64] = "";
    if (job->samples > 0) {
        snprintf(audio, sizeof(audio), "-i \"%s\"", job->wavPath);
        snprintf(map, sizeof(map), "-map 0:v -map 1:a");
    }
    const char *aCodec = "";
    if (job->samples > 0) {
        aCodec = strcmp(job->ext, "webm") == 0 ? "-c:a libopus -b:a 160k" : "-c:a aac -b:a 192k";
    }
    const char *fast = (strcmp(job->ext, "mp4") == 0 || strcmp(job->ext, "mov") == 0) ? "-movflags +faststart" : "";
    char args[PATH_MAX * 4];
    snprintf(args, sizeof(args), "-hide_banner -loglevel error -y -i \"%s\" %s %s -c:v copy %s %s \"%s\" 2>\"%s\"",
             job->videoTmp, audio, map, aCodec, fast, job->path, job->logPath);
    char cmd[sizeof(args) + PATH_MAX + 16];
    video_export_command(cmd, sizeof(cmd), job->ffmpeg, args);
    FILE *fp = popen(cmd, "r");
    if (!fp) {
        video_export_fail(job, "could not start %s", job->ffmpeg);
        return;
    }
    char sink[256];
    while (fgets(sink, sizeof(sink), fp)) {
    }
    if (pclose(fp) != 0) {
        video_export_logReason(job, "joining picture and sound");
    }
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
    if (!path || !*path) {
        snprintf(err, errCap, "give a file: .mp4 .mkv .mov .webm .gif .wav, or a folder for PNGs");
        return 0;
    }
    if (to < from) {
        uint64_t t = from;
        from = to;
        to = t;
    }
    video_export_job_t *job = (video_export_job_t *)calloc(1, sizeof(*job));
    if (!job) {
        snprintf(err, errCap, "out of memory");
        return 0;
    }
    job->kind = video_export_kindOf(path, job->ext, sizeof(job->ext));
    if (job->kind < 0) {
        snprintf(err, errCap, "unknown file type .%s: use .mp4 .mkv .mov .webm .gif .wav, or a folder for PNGs",
                 job->ext);
        free(job);
        return 0;
    }
    snprintf(job->path, sizeof(job->path), "%s", path);
    job->gif = strcmp(job->ext, "gif") == 0;
    job->scale = scale <= 0 ? 0 : (scale > 8 ? 8 : scale);
    job->fps = libretro_host_getTimingFps();
    job->aspect = libretro_host_getDisplayAspect();
    job->rate = libretro_host_getTimingSampleRate();
    if (job->kind == VIDEO_EXPORT_KIND_FFMPEG) {
        job->ffmpeg = video_export_ffmpegPath();
        if (!job->ffmpeg) {
            snprintf(err, errCap, "%s needs ffmpeg: put ffmpeg on the PATH or beside e9k-debugger, set $E9K_FFMPEG or "
                     "`video ffmpeg <path>`; or give a folder to get PNGs and a WAV", job->ext);
            free(job);
            return 0;
        }
        snprintf(job->videoTmp, sizeof(job->videoTmp), "%s.video-part.mkv", path);
        snprintf(job->wavPath, sizeof(job->wavPath), "%s.audio-part.wav", path);
        snprintf(job->logPath, sizeof(job->logPath), "%s.ffmpeg.log", path);
    } else if (job->kind == VIDEO_EXPORT_KIND_PNG) {
        size_t len = strlen(job->path);
        while (len > 1 && (job->path[len - 1] == '/' || job->path[len - 1] == '\\')) {
            job->path[--len] = '\0';
        }
        if (!video_export_isDir(job->path) && !debugger_platform_makeDir(job->path)) {
            snprintf(err, errCap, "could not make the folder %s", job->path);
            free(job);
            return 0;
        }
        (void)debugger_platform_pathJoin(job->wavPath, sizeof(job->wavPath), job->path, "audio.wav");
    } else {
        snprintf(job->wavPath, sizeof(job->wavPath), "%s", path);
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
    hooks.user = job;
    char replayErr[256] = "";
    uint64_t reached = 0;
    int ok = frame_stats_replayFrames(from, to, &hooks, &reached, replayErr, sizeof(replayErr));
    libretro_host_setAudioTap(NULL, NULL);

    video_export_closeWav(job);
    if (job->pipe) {
        int rc = pclose(job->pipe);
        job->pipe = NULL;
        if (rc != 0 && !job->failed) {
            video_export_logReason(job, "encoding the pictures");
        }
    }
    if (ok && !job->failed && job->kind == VIDEO_EXPORT_KIND_FFMPEG && !job->gif) {
        if (job->frames == 0) {
            video_export_fail(job, "no pictures came from the replay", NULL);
        } else {
            video_export_mux(job);
        }
    }
    if (job->kind == VIDEO_EXPORT_KIND_FFMPEG) {
        if (!job->gif) {
            remove(job->videoTmp);
            remove(job->wavPath);
        }
        if (!job->failed) {
            remove(job->logPath);
        }
    }

    libretro_host_setAudioSuppressed(mutedWas);
#ifndef _WIN32
    signal(SIGPIPE, oldPipe);
#endif

    if (!ok) {
        snprintf(err, errCap, "%s", replayErr[0] ? replayErr : "replay failed");
    } else if (job->failed) {
        snprintf(err, errCap, "%s", job->err);
        ok = 0;
    } else if (replayErr[0]) {
        snprintf(err, errCap, "%s", replayErr);   /* written, but cut short by a breakpoint */
    }
    if (out) {
        out->frames = job->frames;
        out->samples = job->samples;
        out->width = job->width;
        out->height = job->height;
        out->outWidth = job->kind == VIDEO_EXPORT_KIND_FFMPEG ? job->outWidth : 0;
        out->outHeight = job->kind == VIDEO_EXPORT_KIND_FFMPEG ? job->outHeight : 0;
        out->fps = job->fps;
        out->seconds = (double)(SDL_GetTicks() - t0) / 1000.0;
        snprintf(out->kind, sizeof(out->kind), "%s",
                 job->kind == VIDEO_EXPORT_KIND_PNG ? "png" : (job->kind == VIDEO_EXPORT_KIND_WAV ? "wav" : job->ext));
    }
    free(job->buf);
    free(job);
    return ok;
}

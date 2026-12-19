/*
 * Video writer (see video_writer.h): pictures and sound into a video file through ffmpeg, a WAV file, or a
 * folder of PNGs. Video files go through an ffmpeg process: the pictures are piped to it raw while the sound
 * goes to a WAV file, then a second ffmpeg run puts the two together (one pipe cannot carry both).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "video_writer.h"

#include <SDL.h>
#include <SDL_image.h>
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "debugger.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifdef _WIN32
#define VIDEO_WRITER_POPEN_WRITE "wb"
#define VIDEO_WRITER_FFMPEG_NAME "ffmpeg.exe"
#else
#define VIDEO_WRITER_POPEN_WRITE "w"
#define VIDEO_WRITER_FFMPEG_NAME "ffmpeg"
#endif

enum {
    VIDEO_WRITER_KIND_FFMPEG = 0,
    VIDEO_WRITER_KIND_PNG,
    VIDEO_WRITER_KIND_WAV
};

struct video_writer {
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
};

static char video_writer_ffmpegSet[PATH_MAX];
static char video_writer_ffmpegFound[PATH_MAX];
static int video_writer_ffmpegLooked;

static void
video_writer_fail(video_writer_t *w, const char *fmt, const char *arg)
{
    if (w->failed) {
        return;
    }
    w->failed = 1;
    snprintf(w->err, sizeof(w->err), fmt, arg ? arg : "");
}

static const char *
video_writer_ext(const char *path)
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
video_writer_isDir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && (st.st_mode & S_IFDIR) != 0;
}

static int
video_writer_kindOf(const char *path, char *ext, size_t extCap)
{
    size_t len = strlen(path);
    const char *e = video_writer_ext(path);
    snprintf(ext, extCap, "%s", e);
    for (char *p = ext; *p; ++p) {
        *p = (char)tolower((unsigned char)*p);
    }
    if (len == 0 || path[len - 1] == '/' || path[len - 1] == '\\' || video_writer_isDir(path) || !ext[0]) {
        return VIDEO_WRITER_KIND_PNG;
    }
    if (strcmp(ext, "wav") == 0) {
        return VIDEO_WRITER_KIND_WAV;
    }
    if (strcmp(ext, "mp4") == 0 || strcmp(ext, "mkv") == 0 || strcmp(ext, "mov") == 0 || strcmp(ext, "webm") == 0 ||
        strcmp(ext, "gif") == 0) {
        return VIDEO_WRITER_KIND_FFMPEG;
    }
    return -1;
}

int
video_writer_needsFfmpeg(const char *path)
{
    char ext[8];
    return path && video_writer_kindOf(path, ext, sizeof(ext)) == VIDEO_WRITER_KIND_FFMPEG;
}

/* A command line for popen: the program quoted, and on Windows the whole line quoted once more, as cmd /c
 * takes the outer quotes off. */
static void
video_writer_command(char *out, size_t cap, const char *program, const char *args)
{
#ifdef _WIN32
    snprintf(out, cap, "\"\"%s\" %s\"", program, args);
#else
    snprintf(out, cap, "\"%s\" %s", program, args);
#endif
}

static int
video_writer_ffmpegAnswers(const char *program)
{
    char cmd[PATH_MAX + 64];
#ifdef _WIN32
    video_writer_command(cmd, sizeof(cmd), program, "-hide_banner -version 2>nul");
#else
    video_writer_command(cmd, sizeof(cmd), program, "-hide_banner -version 2>/dev/null");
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
video_writer_setFfmpegPath(const char *path)
{
    snprintf(video_writer_ffmpegSet, sizeof(video_writer_ffmpegSet), "%s", path ? path : "");
    video_writer_ffmpegLooked = 0;
    video_writer_ffmpegFound[0] = '\0';
}

const char *
video_writer_ffmpegSetting(void)
{
    return video_writer_ffmpegSet;
}

const char *
video_writer_ffmpegPath(void)
{
    if (video_writer_ffmpegLooked) {
        return video_writer_ffmpegFound[0] ? video_writer_ffmpegFound : NULL;
    }
    video_writer_ffmpegLooked = 1;
    const char *tries[4] = { NULL, NULL, NULL, NULL };
    int n = 0;
    if (video_writer_ffmpegSet[0]) {
        tries[n++] = video_writer_ffmpegSet;
    } else {
        const char *env = getenv("E9K_FFMPEG");
        if (env && *env) {
            tries[n++] = env;
        }
        static char beside[PATH_MAX];
        char exeDir[PATH_MAX];
        if (debugger_platform_getExeDir(exeDir, sizeof(exeDir)) &&
            debugger_platform_pathJoin(beside, sizeof(beside), exeDir, VIDEO_WRITER_FFMPEG_NAME) &&
            debugger_platform_isExecutableFile(beside)) {
            tries[n++] = beside;
        }
        tries[n++] = "ffmpeg";
    }
    for (int i = 0; i < n; ++i) {
        if (video_writer_ffmpegAnswers(tries[i])) {
            snprintf(video_writer_ffmpegFound, sizeof(video_writer_ffmpegFound), "%s", tries[i]);
            return video_writer_ffmpegFound;
        }
    }
    return NULL;
}

static void
video_writer_wavHeader(FILE *fp, int rate, uint64_t dataBytes)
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

/* The ffmpeg arguments that scale the picture. Pixels are first repeated a whole number of times so none is
 * lost (an Amiga frame of 720x287 is hires pixels on single lines: its lines are doubled), times `scale`
 * (0: the smallest giving 540 lines or more), then the width is set from the core's aspect (sizes even, as
 * yuv420p needs). */
static void
video_writer_scaleFilter(video_writer_t *w, char *out, size_t cap)
{
    double par = 1.0;   /* pixel width / height */
    if (w->aspect > 0.1f && w->width > 0 && w->height > 0) {
        par = (double)w->aspect * (double)w->height / (double)w->width;
    }
    int fx = par > 1.0 ? (int)(par + 0.5) : 1;
    int fy = par < 1.0 ? (int)(1.0 / par + 0.5) : 1;
    int s = w->scale;
    if (s <= 0) {
        s = 1;
        while (w->height * fy * s < 540 && s < 8) {
            s++;
        }
    }
    w->scale = s;
    int w0 = w->width * fx * s;
    int h0 = w->height * fy * s;
    int oh = h0 & ~1;
    int ow = w0 & ~1;
    if (w->aspect > 0.1f) {
        ow = ((int)((double)oh * w->aspect + 1.0)) & ~1;
    }
    w->outWidth = ow;
    w->outHeight = oh;
    if (ow == w0 && oh == h0) {
        snprintf(out, cap, "scale=%d:%d:flags=neighbor", w0, h0);
    } else {
        snprintf(out, cap, "scale=%d:%d:flags=neighbor,scale=%d:%d:flags=bicubic", w0, h0, ow, oh);
    }
}

static int
video_writer_openPipe(video_writer_t *w)
{
    char filter[256];
    video_writer_scaleFilter(w, filter, sizeof(filter));
    char args[PATH_MAX * 3];
    const char *target = w->gif ? w->path : w->videoTmp;
    char codec[256];
    if (w->gif) {
        snprintf(codec, sizeof(codec), "-vf \"%s,split[a][b];[a]palettegen[p];[b][p]paletteuse\" -loop 0", filter);
    } else if (strcmp(w->ext, "webm") == 0) {
        snprintf(codec, sizeof(codec), "-vf \"%s\" -c:v libvpx-vp9 -crf 28 -b:v 0 -pix_fmt yuv420p", filter);
    } else {
        snprintf(codec, sizeof(codec), "-vf \"%s\" -c:v libx264 -preset medium -crf 16 -pix_fmt yuv420p", filter);
    }
    snprintf(args, sizeof(args),
             "-hide_banner -loglevel error -y -f rawvideo -pix_fmt bgr0 -s %dx%d -framerate %.6f -i - %s \"%s\" 2>\"%s\"",
             w->width, w->height, w->fps, codec, target, w->logPath);
    char cmd[sizeof(args) + PATH_MAX + 16];
    video_writer_command(cmd, sizeof(cmd), w->ffmpeg, args);
    w->pipe = popen(cmd, VIDEO_WRITER_POPEN_WRITE);
    if (!w->pipe) {
        video_writer_fail(w, "could not start %s", w->ffmpeg);
        return 0;
    }
    return 1;
}

/* The first line ffmpeg wrote to its log, for an error. */
static void
video_writer_logReason(video_writer_t *w, const char *what)
{
    char line[256] = "";
    FILE *fp = fopen(w->logPath, "r");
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
    w->failed = 1;
    if (line[0]) {
        snprintf(w->err, sizeof(w->err), "ffmpeg (%s): %s", what, line);
    } else {
        snprintf(w->err, sizeof(w->err), "ffmpeg (%s) failed", what);
    }
}

static void
video_writer_framePng(video_writer_t *w, const uint8_t *data, int width, int height, size_t pitch)
{
    char name[64];
    char file[PATH_MAX];
    snprintf(name, sizeof(name), "frame_%06llu.png", (unsigned long long)w->frames);
    if (!debugger_platform_pathJoin(file, sizeof(file), w->path, name)) {
        video_writer_fail(w, "path too long: %s", w->path);
        return;
    }
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormatFrom((void *)data, width, height, 32, (int)pitch,
                                                              SDL_PIXELFORMAT_XRGB8888);
    if (!surface) {
        video_writer_fail(w, "%s", SDL_GetError());
        return;
    }
    if (IMG_SavePNG(surface, file) != 0) {
        video_writer_fail(w, "could not write %s", file);
    }
    SDL_FreeSurface(surface);
}

static void
video_writer_closeWav(video_writer_t *w)
{
    if (!w->wav) {
        return;
    }
    fflush(w->wav);
    fseek(w->wav, 0, SEEK_SET);
    video_writer_wavHeader(w->wav, w->rate, w->wavBytes);
    fclose(w->wav);
    w->wav = NULL;
}

/* Put the piped video and the WAV into the file asked for. */
static void
video_writer_mux(video_writer_t *w)
{
    char audio[PATH_MAX + 128] = "";
    char map[64] = "";
    if (w->samples > 0) {
        snprintf(audio, sizeof(audio), "-i \"%s\"", w->wavPath);
        snprintf(map, sizeof(map), "-map 0:v -map 1:a");
    }
    const char *aCodec = "";
    if (w->samples > 0) {
        aCodec = strcmp(w->ext, "webm") == 0 ? "-c:a libopus -b:a 160k" : "-c:a aac -b:a 192k";
    }
    const char *fast = (strcmp(w->ext, "mp4") == 0 || strcmp(w->ext, "mov") == 0) ? "-movflags +faststart" : "";
    char args[PATH_MAX * 4];
    snprintf(args, sizeof(args), "-hide_banner -loglevel error -y -i \"%s\" %s %s -c:v copy %s %s \"%s\" 2>\"%s\"",
             w->videoTmp, audio, map, aCodec, fast, w->path, w->logPath);
    char cmd[sizeof(args) + PATH_MAX + 16];
    video_writer_command(cmd, sizeof(cmd), w->ffmpeg, args);
    FILE *fp = popen(cmd, "r");
    if (!fp) {
        video_writer_fail(w, "could not start %s", w->ffmpeg);
        return;
    }
    char sink[256];
    while (fgets(sink, sizeof(sink), fp)) {
    }
    if (pclose(fp) != 0) {
        video_writer_logReason(w, "joining picture and sound");
    }
}

static void
video_writer_removeParts(video_writer_t *w)
{
    if (w->kind == VIDEO_WRITER_KIND_FFMPEG && !w->gif) {
        remove(w->videoTmp);
        remove(w->wavPath);
    }
}

video_writer_t *
video_writer_open(const char *path, int scale, double fps, float aspect, int sampleRate, char *err, size_t errCap)
{
    if (err && errCap) {
        err[0] = '\0';
    }
    if (!path || !*path) {
        snprintf(err, errCap, "give a file: .mp4 .mkv .mov .webm .gif .wav, or a folder for PNGs");
        return NULL;
    }
    video_writer_t *w = (video_writer_t *)calloc(1, sizeof(*w));
    if (!w) {
        snprintf(err, errCap, "out of memory");
        return NULL;
    }
    w->kind = video_writer_kindOf(path, w->ext, sizeof(w->ext));
    if (w->kind < 0) {
        snprintf(err, errCap, "unknown file type .%s: use .mp4 .mkv .mov .webm .gif .wav, or a folder for PNGs",
                 w->ext);
        free(w);
        return NULL;
    }
    snprintf(w->path, sizeof(w->path), "%s", path);
    w->gif = strcmp(w->ext, "gif") == 0;
    w->scale = scale <= 0 ? 0 : (scale > 8 ? 8 : scale);
    w->fps = fps > 1.0 ? fps : 60.0;
    w->aspect = aspect;
    w->rate = sampleRate;
    if (w->kind == VIDEO_WRITER_KIND_FFMPEG) {
        w->ffmpeg = video_writer_ffmpegPath();
        if (!w->ffmpeg) {
            snprintf(err, errCap, "%s needs ffmpeg: put ffmpeg on the PATH or beside e9k-debugger, set $E9K_FFMPEG or "
                     "`video ffmpeg <path>`; or give a folder to get PNGs and a WAV", w->ext);
            free(w);
            return NULL;
        }
        snprintf(w->videoTmp, sizeof(w->videoTmp), "%s.video-part.mkv", path);
        snprintf(w->wavPath, sizeof(w->wavPath), "%s.audio-part.wav", path);
        snprintf(w->logPath, sizeof(w->logPath), "%s.ffmpeg.log", path);
    } else if (w->kind == VIDEO_WRITER_KIND_PNG) {
        size_t len = strlen(w->path);
        while (len > 1 && (w->path[len - 1] == '/' || w->path[len - 1] == '\\')) {
            w->path[--len] = '\0';
        }
        if (!video_writer_isDir(w->path) && !debugger_platform_makeDir(w->path)) {
            snprintf(err, errCap, "could not make the folder %s", w->path);
            free(w);
            return NULL;
        }
        (void)debugger_platform_pathJoin(w->wavPath, sizeof(w->wavPath), w->path, "audio.wav");
    } else {
        snprintf(w->wavPath, sizeof(w->wavPath), "%s", path);
    }
    if (!w->gif && w->rate > 0) {
        w->wav = fopen(w->wavPath, "wb");
        if (!w->wav) {
            snprintf(err, errCap, "could not write %s", w->wavPath);
            free(w);
            return NULL;
        }
        video_writer_wavHeader(w->wav, w->rate, 0);
    }
    return w;
}

int
video_writer_addFrame(video_writer_t *w, const uint8_t *data, int width, int height, size_t pitch)
{
    if (!w || w->failed) {
        return 0;
    }
    if (w->kind == VIDEO_WRITER_KIND_WAV) {
        w->frames++;
        return 1;
    }
    if (!data || width <= 0 || height <= 0) {
        return 0;
    }
    if (w->kind == VIDEO_WRITER_KIND_PNG) {
        if (w->frames == 0) {
            w->width = width;
            w->height = height;
        }
        video_writer_framePng(w, data, width, height, pitch);
        if (w->failed) {
            return 0;
        }
        w->frames++;
        return 1;
    }
    if (!w->pipe) {
        w->width = width;
        w->height = height;
        w->buf = (uint8_t *)malloc((size_t)width * (size_t)height * 4u);
        if (!w->buf) {
            video_writer_fail(w, "out of memory", NULL);
            return 0;
        }
        if (!video_writer_openPipe(w)) {
            return 0;
        }
    }
    /* the file keeps the first frame's size: a frame of another size (a mode change) is scaled to it */
    for (int y = 0; y < w->height; ++y) {
        int sy = (height == w->height) ? y : (int)((int64_t)y * height / w->height);
        const uint32_t *src = (const uint32_t *)(data + (size_t)sy * pitch);
        uint32_t *row = (uint32_t *)(w->buf + (size_t)y * (size_t)w->width * 4u);
        if (width == w->width) {
            memcpy(row, src, (size_t)width * 4u);
        } else {
            for (int x = 0; x < w->width; ++x) {
                row[x] = src[(int64_t)x * width / w->width];
            }
        }
    }
    size_t bytes = (size_t)w->width * (size_t)w->height * 4u;
    if (fwrite(w->buf, 1, bytes, w->pipe) != bytes) {
        video_writer_fail(w, "ffmpeg stopped taking pictures", NULL);
        return 0;
    }
    w->frames++;
    return 1;
}

void
video_writer_addAudio(video_writer_t *w, const int16_t *data, size_t frames)
{
    if (!w || !w->wav || w->failed || !data || frames == 0) {
        return;
    }
    /* WAV is little-endian, as is every machine e9k runs on */
    if (fwrite(data, sizeof(int16_t) * 2, frames, w->wav) != frames) {
        video_writer_fail(w, "could not write the sound to %s", w->wavPath);
        return;
    }
    w->wavBytes += (uint64_t)frames * 4u;
    w->samples += frames;
}

int
video_writer_failed(const video_writer_t *w)
{
    return !w || w->failed;
}

int
video_writer_close(video_writer_t *w, video_writer_info_t *out, char *err, size_t errCap)
{
    if (err && errCap) {
        err[0] = '\0';
    }
    if (out) {
        memset(out, 0, sizeof(*out));
    }
    if (!w) {
        return 0;
    }
    video_writer_closeWav(w);
    if (w->pipe) {
        int rc = pclose(w->pipe);
        w->pipe = NULL;
        if (rc != 0 && !w->failed) {
            video_writer_logReason(w, "encoding the pictures");
        }
    }
    if (!w->failed && w->kind == VIDEO_WRITER_KIND_FFMPEG && !w->gif) {
        if (w->frames == 0) {
            video_writer_fail(w, "no pictures were written", NULL);
        } else {
            video_writer_mux(w);
        }
    }
    video_writer_removeParts(w);
    if (w->kind == VIDEO_WRITER_KIND_FFMPEG && !w->failed) {
        remove(w->logPath);
    }
    int ok = !w->failed;
    if (!ok) {
        snprintf(err, errCap, "%s", w->err);
    }
    if (out) {
        out->frames = w->frames;
        out->samples = w->samples;
        out->width = w->width;
        out->height = w->height;
        out->outWidth = w->kind == VIDEO_WRITER_KIND_FFMPEG ? w->outWidth : 0;
        out->outHeight = w->kind == VIDEO_WRITER_KIND_FFMPEG ? w->outHeight : 0;
        out->fps = w->fps;
        snprintf(out->kind, sizeof(out->kind), "%s",
                 w->kind == VIDEO_WRITER_KIND_PNG ? "png" : (w->kind == VIDEO_WRITER_KIND_WAV ? "wav" : w->ext));
    }
    free(w->buf);
    free(w);
    return ok;
}

void
video_writer_abort(video_writer_t *w)
{
    if (!w) {
        return;
    }
    if (w->wav) {
        fclose(w->wav);
        w->wav = NULL;
    }
    if (w->pipe) {
        (void)pclose(w->pipe);
        w->pipe = NULL;
    }
    video_writer_removeParts(w);
    if (w->kind == VIDEO_WRITER_KIND_FFMPEG) {
        remove(w->logPath);
        if (w->gif) {
            remove(w->path);
        }
    } else if (w->kind == VIDEO_WRITER_KIND_WAV) {
        remove(w->path);
    }
    free(w->buf);
    free(w);
}

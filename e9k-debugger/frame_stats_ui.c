/*
 * Frame statistics chart window (see frame_stats_ui.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "context_menu.h"
#include "e9ui_menu.h"
#include "frame_stats_ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "alloc.h"
#include "debugger.h"
#include "e9ui.h"
#include "e9ui_scrollbar.h"
#include "e9ui_text_cache.h"
#include "e9ui_window.h"
#include "emu.h"
#include "console_cmd.h"
#include "frame_stats.h"
#include "frame_stats_episodes.h"
#include "frame_stats_report.h"
#include "frame_stats_profile_ui.h"
#include "debug.h"
#include "libretro_host.h"
#include "state_buffer.h"
#include "time_travel.h"
#include "video_export.h"
#include "video_record.h"

#define FRAME_STATS_UI_MAX_COLUMNS 4096
#define FRAME_STATS_UI_FPS_SERIES (-1)
#define FRAME_STATS_UI_BUSY_SERIES (-2)
#define FRAME_STATS_UI_MIN_SPAN_FRAMES 50
#define FRAME_STATS_UI_DEFAULT_SPAN 10.0   /* seconds */
#define FRAME_STATS_UI_SAMPLES_PER_COLUMN 32  /* wider views read every n-th frame */
#define FRAME_STATS_UI_MAX_EPISODES 200     /* the newest ones listed */

typedef struct {
    int owner;              /* FRAME_STATS_* slot owner, FRAME_STATS_UI_FPS_SERIES or _BUSY_SERIES */
    const char *name;
    SDL_Color color;
    int visible;
} frame_stats_ui_series_t;

static frame_stats_ui_series_t frame_stats_ui_series[] = {
    { FRAME_STATS_UI_FPS_SERIES, "game fps", { 245, 245, 245, 255 }, 1 },
    { FRAME_STATS_UI_BUSY_SERIES, "bus busy", { 255, 120, 180, 255 }, 1 },
    { FRAME_STATS_CPU, "cpu", { 240, 200, 60, 255 }, 1 },
    { FRAME_STATS_COPPER, "copper", { 80, 205, 95, 255 }, 1 },
    { FRAME_STATS_BLITTER, "blitter", { 235, 75, 75, 255 }, 1 },
    { FRAME_STATS_BITPLANE, "bitplanes", { 95, 145, 245, 255 }, 1 },
    { FRAME_STATS_SPRITE, "sprites", { 195, 115, 235, 255 }, 1 },
    { FRAME_STATS_AUDIO, "audio", { 245, 145, 55, 255 }, 1 },
    { FRAME_STATS_DISK, "disk", { 60, 205, 225, 255 }, 1 },
    { FRAME_STATS_OTHER, "other", { 150, 150, 150, 255 }, 0 },
    { FRAME_STATS_IDLE, "idle", { 110, 110, 125, 255 }, 0 },
};
#define FRAME_STATS_UI_SERIES ((int)(sizeof(frame_stats_ui_series) / sizeof(frame_stats_ui_series[0])))

enum {
    FRAME_STATS_UI_BTN_OUT,
    FRAME_STATS_UI_BTN_IN,
    FRAME_STATS_UI_BTN_ALL,
    FRAME_STATS_UI_BTN_PAUSE,
    FRAME_STATS_UI_BTN_LIVE,
    FRAME_STATS_UI_BTN_MODE,
    FRAME_STATS_UI_BTN_GLASS,
    FRAME_STATS_UI_BTN_EPISODES,
    FRAME_STATS_UI_BTN_EXPORT,
    FRAME_STATS_UI_BTN_LOOP,
    FRAME_STATS_UI_BTN_VIDEO,
    FRAME_STATS_UI_BUTTONS
};
static const char *frame_stats_ui_buttonText[FRAME_STATS_UI_BUTTONS] = { "-", "+", "All", "Pause", "Live", "Stacked",
                                                                         "Glass", "More detail", "Export",
                                                                         "Loop", "Export video" };

enum {
    FRAME_STATS_UI_DRAG_NONE,
    FRAME_STATS_UI_DRAG_SEEK,       /* left button in the chart */
    FRAME_STATS_UI_DRAG_PAN,        /* right button in the chart */
    FRAME_STATS_UI_DRAG_OVERVIEW,   /* the viewport box in the overview */
    FRAME_STATS_UI_DRAG_SELECT      /* Shift + left button in the chart: the loop range */
};

static struct {
    e9ui_window_t *host;
    int open;
    /* the view: kept while the window is closed */
    double spanSeconds;
    int spanAll;            /* show everything recorded */
    int follow;             /* keep the newest frame in view */
    int lines;              /* bus owners as separate lines (else stacked to show the whole bus) */
    /* the usual video frames per game frame over the recording (slower ones are marked) */
    int usualUpdate;
    uint64_t usualLo, usualHi;
    double viewLo;          /* first frame shown when not following */
    /* layout and range of the last render */
    SDL_Rect plot;
    SDL_Rect overview;
    SDL_Rect legend[FRAME_STATS_UI_SERIES];
    SDL_Rect button[FRAME_STATS_UI_BUTTONS];
    uint64_t dataLo, dataHi;    /* recorded statistics */
    uint64_t lo;                /* first frame of the chart */
    uint64_t span;              /* frames across the chart */
    uint64_t ovLo, ovSpan;      /* frames across the overview */
    int haveData;
    int hover;
    int hoverButton;
    int drag;
    int dragX;
    int dragMoved;              /* a right-button press that moved (a pan, not a click) */
    double dragViewLo;
    int mouseX;
    int mouseY;
    /* the slowdown episodes (for the selected one's highlight; listed in the MORE DETAIL window) */
    frame_stats_episode_t episodes[FRAME_STATS_UI_MAX_EPISODES];
    int episodeCount;           /* in episodes[] (the newest) */
    int episodeTotal;           /* in the whole recording */
    uint64_t episodesLo, episodesHi;
    uint32_t episodesTicks;
    int episodesValid;
    int selected;               /* episode number (1 = oldest), 0: none */
    /* glass: see-through backgrounds while the window sits over the game picture (opaque under the mouse) */
    int glass;                  /* on/off (saved; off by default) */
    int glassPercent;           /* how much of the picture shows through, 10-90 (saved) */
    int alpha;                  /* background alpha of this render: 255 unless see-through */
    SDL_Rect glassArea;         /* where: the part of the window over the game picture */
    /* the loop range: Shift+drag in the chart or I/O keys; Loop (or Space) plays it over and over */
    int haveLoop;
    uint64_t loopStart, loopEnd;    /* inclusive */
    uint64_t selectAnchor;          /* the frame where a Shift+drag started */
    int looping;                    /* playing the range */
} frame_stats_ui = { .spanSeconds = FRAME_STATS_UI_DEFAULT_SPAN, .follow = 1, .hoverButton = -1, .glassPercent = 60,
                     .alpha = 255 };

/* ------------------------------------------------------------------------ */

static void
frame_stats_ui_drawSelected(SDL_Renderer *r, SDL_Rect plot, uint64_t lo, uint64_t span);

static void
frame_stats_ui_drawLoop(e9ui_context_t *ctx, SDL_Rect plot, uint64_t lo, uint64_t span, int label);

static TTF_Font *
frame_stats_ui_font(e9ui_context_t *ctx)
{
    return e9ui->theme.text.source ? e9ui->theme.text.source : ctx->font;
}

static int
frame_stats_ui_textWidth(e9ui_context_t *ctx, const char *text)
{
    int tw = 0, th = 0;
    (void)e9ui_text_cache_getText(ctx->renderer, frame_stats_ui_font(ctx), text, (SDL_Color){ 255, 255, 255, 255 },
                                  &tw, &th);
    return tw;
}

static int
frame_stats_ui_text(e9ui_context_t *ctx, const char *text, int x, int y, SDL_Color color, int alignRight)
{
    int tw = 0, th = 0;
    SDL_Texture *tex = e9ui_text_cache_getText(ctx->renderer, frame_stats_ui_font(ctx), text, color, &tw, &th);
    if (!tex) {
        return 0;
    }
    SDL_Rect dst = { alignRight ? x - tw : x, y, tw, th };
    SDL_RenderCopy(ctx->renderer, tex, NULL, &dst);
    return tw;
}

static int
frame_stats_ui_textHeight(e9ui_context_t *ctx)
{
    TTF_Font *font = frame_stats_ui_font(ctx);
    return font ? TTF_FontHeight(font) : 14;
}

static double
frame_stats_ui_videoFps(void)
{
    double fps = libretro_host_getTimingFps();
    return fps >= 1.0 ? fps : 50.0;
}

/* 1, 2, 5, 10, 20, 50, ... : the smallest that gives at most maxTicks ticks */
static uint64_t
frame_stats_ui_niceStep(uint64_t span, int maxTicks)
{
    static const uint64_t mult[3] = { 1, 2, 5 };
    uint64_t decade = 1;
    for (int k = 0; k < 60; ++k) {
        uint64_t step = mult[k % 3] * decade;
        if (span / step <= (uint64_t)(maxTicks > 0 ? maxTicks : 1)) {
            return step;
        }
        if (k % 3 == 2) {
            decade *= 10;
        }
    }
    return span;
}

/* ------------------------------------------------------------------------ */
/* the view */

static double
frame_stats_ui_minSpanSeconds(void)
{
    return (double)FRAME_STATS_UI_MIN_SPAN_FRAMES / frame_stats_ui_videoFps();
}

static double
frame_stats_ui_maxSpanSeconds(void)
{
    return (double)frame_stats_getCapacity() / frame_stats_ui_videoFps();
}

static void
frame_stats_ui_clampSpan(void)
{
    double lo = frame_stats_ui_minSpanSeconds();
    double hi = frame_stats_ui_maxSpanSeconds();
    if (frame_stats_ui.spanSeconds < lo) {
        frame_stats_ui.spanSeconds = lo;
    }
    if (frame_stats_ui.spanSeconds > hi) {
        frame_stats_ui.spanSeconds = hi;
    }
}

/* Frames across the chart for the current settings. */
static uint64_t
frame_stats_ui_spanFrames(void)
{
    if (frame_stats_ui.spanAll && frame_stats_ui.haveData) {
        uint64_t n = frame_stats_ui.dataHi - frame_stats_ui.dataLo + 1;
        return n < FRAME_STATS_UI_MIN_SPAN_FRAMES ? FRAME_STATS_UI_MIN_SPAN_FRAMES : n;
    }
    frame_stats_ui_clampSpan();
    double f = frame_stats_ui.spanSeconds * frame_stats_ui_videoFps() + 0.5;
    return f < FRAME_STATS_UI_MIN_SPAN_FRAMES ? FRAME_STATS_UI_MIN_SPAN_FRAMES : (uint64_t)f;
}

/* The first frame shown, given the recorded range and the span. Until the recording fills the
 * chart it starts at the left edge; after that, following keeps the newest frame at the right. */
static uint64_t
frame_stats_ui_viewLo(uint64_t span)
{
    uint64_t lo = frame_stats_ui.dataLo, hi = frame_stats_ui.dataHi;
    uint64_t newestLo = hi - lo + 1 > span ? hi - span + 1 : lo;
    if (frame_stats_ui.spanAll || frame_stats_ui.follow) {
        return newestLo;
    }
    double v = frame_stats_ui.viewLo;
    if (v < (double)lo) {
        v = (double)lo;
    }
    if (v > (double)newestLo) {
        v = (double)newestLo;
    }
    return (uint64_t)(v + 0.5);
}

/* Put the first shown frame at `lo` (not following), or follow again when that reaches the end. */
static void
frame_stats_ui_setViewLo(double lo, uint64_t span)
{
    frame_stats_ui.spanAll = 0;
    if (!frame_stats_ui.haveData) {
        return;
    }
    double newestLo = frame_stats_ui.dataHi - frame_stats_ui.dataLo + 1 > span
                          ? (double)(frame_stats_ui.dataHi - span + 1)
                          : (double)frame_stats_ui.dataLo;
    if (lo >= newestLo) {
        frame_stats_ui.follow = 1;
        return;
    }
    if (lo < (double)frame_stats_ui.dataLo) {
        lo = (double)frame_stats_ui.dataLo;
    }
    frame_stats_ui.follow = 0;
    frame_stats_ui.viewLo = lo;
}

/* Change the span, keeping the frame at fraction `anchor` (0 left .. 1 right) of the chart where
 * it is. When following and anchored at the right, it keeps following. */
static void
frame_stats_ui_zoom(double newSeconds, double anchor)
{
    uint64_t oldSpan = frame_stats_ui.span ? frame_stats_ui.span : frame_stats_ui_spanFrames();
    uint64_t oldLo = frame_stats_ui.haveData ? frame_stats_ui_viewLo(oldSpan) : 0;
    int wasFollowing = frame_stats_ui.follow || frame_stats_ui.spanAll;
    frame_stats_ui.spanAll = 0;
    frame_stats_ui.spanSeconds = newSeconds;
    frame_stats_ui_clampSpan();
    uint64_t newSpan = frame_stats_ui_spanFrames();
    if (wasFollowing && anchor >= 0.999) {
        frame_stats_ui.follow = 1;
        return;
    }
    double at = (double)oldLo + anchor * (double)oldSpan;
    frame_stats_ui_setViewLo(at - anchor * (double)newSpan, newSpan);
}

/* 1, 2, 5, 10, 20, 30 s, 1, 2, 5, 10, 20, 30 min, 1 h ... */
static double
frame_stats_ui_nextSpan(double seconds, int longer)
{
    static const double ladder[] = { 1, 2, 5, 10, 20, 30, 60, 120, 300, 600, 1200, 1800, 3600, 7200, 14400, 28800 };
    int n = (int)(sizeof(ladder) / sizeof(ladder[0]));
    if (longer) {
        for (int i = 0; i < n; ++i) {
            if (ladder[i] > seconds * 1.01) {
                return ladder[i];
            }
        }
        return ladder[n - 1];
    }
    for (int i = n - 1; i >= 0; --i) {
        if (ladder[i] < seconds * 0.99) {
            return ladder[i];
        }
    }
    return ladder[0];
}

static void
frame_stats_ui_formatSpan(char *out, size_t cap, double seconds)
{
    if (seconds >= 120.0) {
        snprintf(out, cap, "%.0f min", seconds / 60.0);
    } else if (seconds >= 10.0) {
        snprintf(out, cap, "%.0f s", seconds);
    } else {
        snprintf(out, cap, "%.1f s", seconds);
    }
}

void
frame_stats_ui_setSpan(double seconds)
{
    if (seconds <= 0.0) {
        frame_stats_ui.spanAll = 1;
        frame_stats_ui.follow = 1;
        return;
    }
    frame_stats_ui.spanAll = 0;
    frame_stats_ui.follow = 1;
    frame_stats_ui.spanSeconds = seconds;
    frame_stats_ui_clampSpan();
}

double
frame_stats_ui_getSpan(void)
{
    if (frame_stats_ui.spanAll) {
        return 0.0;
    }
    frame_stats_ui_clampSpan();
    return frame_stats_ui.spanSeconds;
}

void
frame_stats_ui_live(void)
{
    frame_stats_ui.follow = 1;
}

void
frame_stats_ui_setPaused(int paused)
{
    frame_stats_setRecording(!paused);
    if (!paused) {
        frame_stats_ui.spanAll = 0;
        frame_stats_ui.follow = 1;   /* a fresh recording: watch it come in */
    }
}

int
frame_stats_ui_isPaused(void)
{
    return !frame_stats_isRecording();   /* also before the first recording: the button says Record */
}

/* ------------------------------------------------------------------------ */
/* sampling */

typedef struct {
    double share[FRAME_STATS_UI_SERIES][FRAME_STATS_UI_MAX_COLUMNS];
    double total[FRAME_STATS_UI_MAX_COLUMNS];
    double fps[FRAME_STATS_UI_MAX_COLUMNS];     /* -1: none */
    double busy[FRAME_STATS_UI_MAX_COLUMNS];    /* non-idle share, -1: none */
    unsigned char slow[FRAME_STATS_UI_MAX_COLUMNS]; /* part of a game frame slower than usual */
    /* what these were sampled for: the same again (paused, nothing moved) reuses them */
    int valid;
    int w, usual;
    uint64_t lo, span, dataLo, dataHi;
    double videoFps;
} frame_stats_ui_samples_t;

/* The most common number of video frames a game frame takes over the whole recording, worked out
 * again when the recording has grown or moved by a few seconds. */
static int
frame_stats_ui_usualUpdate(void)
{
    uint64_t lo = frame_stats_ui.dataLo, hi = frame_stats_ui.dataHi;
    if (frame_stats_ui.usualUpdate && lo == frame_stats_ui.usualLo && hi >= frame_stats_ui.usualHi &&
        hi < frame_stats_ui.usualHi + 250) {
        return frame_stats_ui.usualUpdate;
    }
    unsigned counts[16] = { 0 };
    for (uint64_t f = lo; f <= hi; ++f) {
        const frame_stats_record_t *rec = frame_stats_get(f);
        if (rec && rec->flip && rec->updateFrames >= 1 && rec->updateFrames < 16) {
            counts[rec->updateFrames]++;
        }
    }
    int best = 1;
    for (int i = 1; i < 16; ++i) {
        if (counts[i] > counts[best]) {
            best = i;
        }
    }
    frame_stats_ui.usualUpdate = best;
    frame_stats_ui.usualLo = lo;
    frame_stats_ui.usualHi = hi;
    return best;
}

/* One value per series per column for frames lo .. lo + span - 1. The game frame rate of a video
 * frame is the rate of the game frame it belongs to (2 video frames: half the video rate); when a
 * column holds more than a game frame, it is the column's own rate (game frames / video frames).
 * Columns between frames (zoomed in) carry the value before them. */
static void
frame_stats_ui_sample(frame_stats_ui_samples_t *s, int w, uint64_t lo, uint64_t span, double videoFps)
{
    if (s->valid && s->w == w && s->lo == lo && s->span == span && s->dataLo == frame_stats_ui.dataLo &&
        s->dataHi == frame_stats_ui.dataHi && s->videoFps == videoFps && s->usual == frame_stats_ui.usualUpdate) {
        return;   /* nothing changed since last time */
    }
    s->valid = 1;
    s->w = w;
    s->lo = lo;
    s->span = span;
    s->dataLo = frame_stats_ui.dataLo;
    s->dataHi = frame_stats_ui.dataHi;
    s->videoFps = videoFps;
    s->usual = frame_stats_ui.usualUpdate;
    static int fpsCount[FRAME_STATS_UI_MAX_COLUMNS];
    static double frames[FRAME_STATS_UI_MAX_COLUMNS];
    static double flips[FRAME_STATS_UI_MAX_COLUMNS];
    for (int i = 0; i < FRAME_STATS_UI_SERIES; ++i) {
        memset(s->share[i], 0, (size_t)w * sizeof(double));
    }
    memset(s->total, 0, (size_t)w * sizeof(double));
    memset(s->fps, 0, (size_t)w * sizeof(double));
    memset(fpsCount, 0, (size_t)w * sizeof(int));
    memset(frames, 0, (size_t)w * sizeof(double));
    memset(flips, 0, (size_t)w * sizeof(double));
    memset(s->slow, 0, (size_t)w);

    uint64_t stride = span / ((uint64_t)w * FRAME_STATS_UI_SAMPLES_PER_COLUMN) + 1;
    int perColumn = (double)span / (double)w >= 8.0;
    static int pending[256];     /* columns of the game frame in progress */
    int pendingLen = 0;
    uint64_t end = lo + span;
    uint64_t scanEnd = perColumn ? end : end + 255;   /* look past the end for the game frame in progress */
    for (uint64_t f = lo; f < scanEnd; f += stride) {
        const frame_stats_record_t *rec = frame_stats_get(f);
        if (!rec) {
            pendingLen = 0;   /* a gap: that game frame's length is unknown */
            if (f >= end) {
                break;
            }
            continue;
        }
        if (f < end) {
            int c = (int)((double)(f - lo) * (double)w / (double)span);
            if (c >= w) {
                c = w - 1;
            }
            if (rec->slotTotal) {
                for (int i = 0; i < FRAME_STATS_UI_SERIES; ++i) {
                    if (frame_stats_ui_series[i].owner >= 0) {
                        s->share[i][c] += rec->slots[frame_stats_ui_series[i].owner];
                    }
                }
                s->total[c] += rec->slotTotal;
            }
            frames[c] += 1.0;
            flips[c] += rec->flip ? 1.0 : 0.0;
            if (!perColumn && pendingLen < (int)(sizeof(pending) / sizeof(pending[0]))) {
                pending[pendingLen++] = c;
            }
        }
        if (!perColumn && rec->flip) {
            if (rec->updateFrames && rec->updateFrames != 255) {
                double rate = videoFps / (double)rec->updateFrames;
                for (int k = 0; k < pendingLen; ++k) {
                    s->fps[pending[k]] += rate;
                    fpsCount[pending[k]]++;
                }
            }
            pendingLen = 0;
            if (f >= end) {
                break;
            }
        }
    }
    int idle = -1;
    for (int i = 0; i < FRAME_STATS_UI_SERIES; ++i) {
        if (frame_stats_ui_series[i].owner == FRAME_STATS_IDLE) {
            idle = i;
        }
    }
    for (int c = 0; c < w; ++c) {
        if (perColumn) {
            s->fps[c] = frames[c] > 0.0 ? flips[c] * videoFps / frames[c] : -1.0;
        } else {
            s->fps[c] = fpsCount[c] ? s->fps[c] / (double)fpsCount[c] : -1.0;
        }
        if (frames[c] == 0.0 && c > 0 && frames[c - 1] > 0.0 && lo + (uint64_t)((double)c * (double)span / (double)w) <= frame_stats_ui.dataHi) {
            /* zoomed in past one frame per column: carry the frame across its columns */
            for (int i = 0; i < FRAME_STATS_UI_SERIES; ++i) {
                s->share[i][c] = s->share[i][c - 1];
            }
            s->total[c] = s->total[c - 1];
            s->fps[c] = s->fps[c - 1];
            frames[c] = frames[c - 1];
        }
        s->busy[c] = s->total[c] > 0.0 && idle >= 0 ? 1.0 - s->share[idle][c] / s->total[c] : -1.0;
    }
    /* game frames slower than usual: mark the video frames they took */
    if (span <= 200000) {
        int usual = frame_stats_ui_usualUpdate();
        for (uint64_t f = lo; f < end + 255; ++f) {
            const frame_stats_record_t *rec = frame_stats_get(f);
            if (!rec || !rec->flip || rec->updateFrames <= usual || rec->updateFrames > frame_stats_pauseFrames()) {
                continue;
            }
            uint64_t from = f >= rec->updateFrames ? f - rec->updateFrames + 1 : 0;
            for (uint64_t g = from < lo ? lo : from; g <= f && g < end; ++g) {
                int c = (int)((double)(g - lo) * (double)w / (double)span);
                s->slow[c < w ? c : w - 1] = 1;
            }
        }
    }
}

/* ------------------------------------------------------------------------ */
/* drawing */

static void
frame_stats_ui_layout(e9ui_component_t *self, e9ui_context_t *ctx, e9ui_rect_t bounds)
{
    (void)ctx;
    self->bounds = bounds;
}

static void
frame_stats_ui_drawLegend(e9ui_context_t *ctx, SDL_Rect area, int *outBottom)
{
    int th = frame_stats_ui_textHeight(ctx);
    int pad = e9ui_scale_px(ctx, 6);
    int swatch = e9ui_scale_px(ctx, 18);
    int x = area.x;
    int y = area.y;
    for (int i = 0; i < FRAME_STATS_UI_SERIES; ++i) {
        frame_stats_ui_series_t *s = &frame_stats_ui_series[i];
        int tw = frame_stats_ui_textWidth(ctx, s->name);
        int itemW = swatch + pad + tw + pad * 2;
        if (x + itemW > area.x + area.w && x > area.x) {
            x = area.x;
            y += th + pad;
        }
        SDL_Rect hit = { x, y, itemW - pad, th };
        frame_stats_ui.legend[i] = hit;
        SDL_Color c = s->color;
        Uint8 a = s->visible ? 255 : 70;
        SDL_SetRenderDrawColor(ctx->renderer, c.r, c.g, c.b, a);
        SDL_Rect sw = { x, y + th / 2 - 2, swatch, 4 };
        SDL_RenderFillRect(ctx->renderer, &sw);
        SDL_Color tc = s->visible ? (SDL_Color){ 230, 230, 230, 255 } : (SDL_Color){ 110, 110, 110, 255 };
        frame_stats_ui_text(ctx, s->name, x + swatch + pad, y, tc, 0);
        x += itemW;
    }
    *outBottom = y + th;
}

static const char *
frame_stats_ui_buttonLabel(int i)
{
    if (i == FRAME_STATS_UI_BTN_PAUSE && frame_stats_ui_isPaused()) {
        return "Record";
    }
    if (i == FRAME_STATS_UI_BTN_LOOP && frame_stats_ui.looping) {
        return "Stop loop";
    }
    return frame_stats_ui_buttonText[i];
}

/* The span and the zoom buttons, centred on row y. */
static void
frame_stats_ui_drawToolbar(e9ui_context_t *ctx, SDL_Rect area, int y)
{
    SDL_Renderer *r = ctx->renderer;
    int th = frame_stats_ui_textHeight(ctx);
    int pad = e9ui_scale_px(ctx, 6);
    char spanText[48];
    if (frame_stats_ui.spanAll) {
        snprintf(spanText, sizeof(spanText), "all");
    } else {
        frame_stats_ui_formatSpan(spanText, sizeof(spanText), frame_stats_ui_getSpan());
    }
    char label[80];
    snprintf(label, sizeof(label), frame_stats_ui_isPaused() ? "recording paused, showing %s" : "showing %s", spanText);
    int widths[FRAME_STATS_UI_BUTTONS];
    int buttonsW = 0;
    for (int i = 0; i < FRAME_STATS_UI_BUTTONS; ++i) {
        widths[i] = frame_stats_ui_textWidth(ctx, frame_stats_ui_buttonLabel(i)) + pad * 2;
        if (widths[i] < th + pad) {
            widths[i] = th + pad;
        }
        if (i != FRAME_STATS_UI_BTN_EPISODES) {
            buttonsW += widths[i] + pad / 2;
        }
    }
    /* a narrow window: the span alone, then no label, so the buttons stay clear of More detail */
    int room = area.w - widths[FRAME_STATS_UI_BTN_EPISODES] - pad;
    int labelW = frame_stats_ui_textWidth(ctx, label);
    if (labelW + pad + buttonsW > room) {
        snprintf(label, sizeof(label), "%s", spanText);
        labelW = frame_stats_ui_textWidth(ctx, label);
        if (labelW + pad + buttonsW > room) {
            label[0] = '\0';
            labelW = 0;
        }
    }
    int total = (labelW ? labelW + pad : 0) + buttonsW;
    /* centred, but clear of More detail at the right */
    int epX = area.x + area.w - widths[FRAME_STATS_UI_BTN_EPISODES];
    int x = area.x + (area.w - total - widths[FRAME_STATS_UI_BTN_EPISODES]) / 2;
    if (x + total > epX - pad) {
        x = epX - pad - total;
    }
    if (x < area.x) {
        x = area.x;
    }
    if (labelW) {
        frame_stats_ui_text(ctx, label, x, y, (SDL_Color){ 200, 200, 200, 255 }, 0);
        x += labelW + pad;
    }
    for (int i = 0; i < FRAME_STATS_UI_BUTTONS; ++i) {
        int bx = x;
        if (i == FRAME_STATS_UI_BTN_EPISODES) {
            bx = area.x + area.w - widths[i];   /* on its own at the right */
        }
        SDL_Rect b = { bx, y - 1, widths[i], th + 2 };
        frame_stats_ui.button[i] = b;
        int active = (i == FRAME_STATS_UI_BTN_LIVE && frame_stats_ui.follow && !frame_stats_ui.spanAll) ||
                     (i == FRAME_STATS_UI_BTN_ALL && frame_stats_ui.spanAll) ||
                     (i == FRAME_STATS_UI_BTN_MODE && !frame_stats_ui.lines) ||
                     (i == FRAME_STATS_UI_BTN_GLASS && frame_stats_ui.glass) ||
                     (i == FRAME_STATS_UI_BTN_EPISODES && frame_stats_profile_ui_isOpen()) ||
                     (i == FRAME_STATS_UI_BTN_LOOP && frame_stats_ui.looping);
        int record = i == FRAME_STATS_UI_BTN_PAUSE && frame_stats_ui_isPaused();
        int hot = frame_stats_ui.hoverButton == i;
        if (record) {
            SDL_SetRenderDrawColor(r, hot ? 190 : 160, 40, 40, 255);   /* red: press to record */
        } else if (active) {
            SDL_SetRenderDrawColor(r, 40, 120, 150, 255);
        } else {
            SDL_SetRenderDrawColor(r, hot ? 70 : 45, hot ? 70 : 45, hot ? 80 : 52, 255);
        }
        SDL_RenderFillRect(r, &b);
        SDL_SetRenderDrawColor(r, 255, 255, 255, hot ? 160 : 80);
        SDL_RenderDrawRect(r, &b);
        if (i != FRAME_STATS_UI_BTN_EPISODES) {
            x += widths[i] + pad / 2;
        }
        int tw = frame_stats_ui_textWidth(ctx, frame_stats_ui_buttonLabel(i));
        int dimmed = (i == FRAME_STATS_UI_BTN_LOOP && !frame_stats_ui.haveLoop) ||   /* no range yet */
                     (i == FRAME_STATS_UI_BTN_VIDEO && (!frame_stats_ui.haveLoop || video_export_isBusy() ||
                                                        video_record_isActive()));
        frame_stats_ui_text(ctx, frame_stats_ui_buttonLabel(i), b.x + (b.w - tw) / 2, y,
                            dimmed ? (SDL_Color){ 130, 130, 130, 255 } : (SDL_Color){ 235, 235, 235, 255 }, 0);
    }
}

static int
frame_stats_ui_historyRange(uint64_t *lo, uint64_t *hi)
{
    state_buffer_info_t info;
    state_buffer_getInfo(&info);
    if (info.rollingPaused || info.count < 2 || info.newestFrameNo <= info.oldestFrameNo) {
        return 0;
    }
    *lo = info.oldestFrameNo;
    *hi = info.newestFrameNo;
    return 1;
}

static int
frame_stats_ui_frameX(SDL_Rect rect, uint64_t lo, uint64_t span, uint64_t f)
{
    return rect.x + (int)(((double)f - (double)lo) * (double)rect.w / (double)span);
}

/* The whole recording, small, with a box for the part the chart shows. */
static void
frame_stats_ui_drawOverview(e9ui_context_t *ctx, SDL_Rect ov, double videoFps)
{
    SDL_Renderer *r = ctx->renderer;
    static frame_stats_ui_samples_t samples;
    e9ui_windowFillSeeThrough(r, ov, (SDL_Color){ 14, 14, 18, 255 }, (Uint8)frame_stats_ui.alpha,
                              &frame_stats_ui.glassArea);
    uint64_t lo = frame_stats_ui.dataLo;
    uint64_t span = frame_stats_ui.dataHi - frame_stats_ui.dataLo + 1;
    if (span < frame_stats_ui.span) {
        span = frame_stats_ui.span;   /* a recording shorter than the chart fills the same share */
    }
    frame_stats_ui.ovLo = lo;
    frame_stats_ui.ovSpan = span;
    int w = ov.w > FRAME_STATS_UI_MAX_COLUMNS ? FRAME_STATS_UI_MAX_COLUMNS : ov.w;
    frame_stats_ui_sample(&samples, w, lo, span, videoFps);

    /* where seeking works (the rolling history) */
    uint64_t hlo = 0, hhi = 0;
    if (frame_stats_ui_historyRange(&hlo, &hhi)) {
        int x0 = frame_stats_ui_frameX(ov, lo, span, hlo < lo ? lo : hlo);
        int x1 = frame_stats_ui_frameX(ov, lo, span, hhi);
        if (x1 > x0) {
            SDL_SetRenderDrawColor(r, 80, 230, 255, 70);
            SDL_Rect band = { x0, ov.y + ov.h - 3, x1 - x0, 3 };
            SDL_RenderFillRect(r, &band);
        }
    }
    /* bus busy as a filled area, game fps as a line */
    SDL_RenderSetClipRect(r, &ov);
    SDL_SetRenderDrawColor(r, 62, 62, 76, 255);   /* opaque: overlapping columns would stripe under scaling */
    {
        static SDL_Rect cols[FRAME_STATS_UI_MAX_COLUMNS];
        int n = 0;
        for (int c = 0; c < w; ++c) {
            if (samples.busy[c] < 0.0) {
                continue;
            }
            int hgt = (int)(samples.busy[c] * (double)(ov.h - 4));
            cols[n++] = (SDL_Rect){ ov.x + c, ov.y + ov.h - 4 - hgt, 1, hgt + 1 };
        }
        SDL_RenderFillRects(r, cols, n);   /* one draw call, not one per column */
    }
    SDL_SetRenderDrawColor(r, 245, 245, 245, 200);
    int prevX = -1, prevY = -1;
    for (int c = 0; c < w; ++c) {
        if (samples.fps[c] < 0.0) {
            prevX = -1;
            continue;
        }
        double v = samples.fps[c] / videoFps;
        if (v > 1.0) {
            v = 1.0;
        }
        int x = ov.x + c;
        int y = ov.y + ov.h - 4 - (int)(v * (double)(ov.h - 6));
        if (prevX >= 0) {
            SDL_RenderDrawLine(r, prevX, prevY, x, y);
        }
        prevX = x;
        prevY = y;
    }
    frame_stats_ui_drawSelected(r, ov, lo, span);
    frame_stats_ui_drawLoop(ctx, ov, lo, span, 0);
    uint64_t now = debugger.frameCounter;
    if (now >= lo && now < lo + span) {
        int x = frame_stats_ui_frameX(ov, lo, span, now);
        SDL_SetRenderDrawColor(r, 80, 230, 255, 255);
        SDL_RenderDrawLine(r, x, ov.y, x, ov.y + ov.h - 1);
    }
    SDL_RenderSetClipRect(r, NULL);
    /* the viewport */
    int vx0 = frame_stats_ui_frameX(ov, lo, span, frame_stats_ui.lo);
    int vx1 = frame_stats_ui_frameX(ov, lo, span, frame_stats_ui.lo + frame_stats_ui.span);
    if (vx1 - vx0 < 4) {
        vx1 = vx0 + 4;
    }
    SDL_Rect box = { vx0, ov.y, vx1 - vx0, ov.h };
    SDL_SetRenderDrawColor(r, 255, 255, 255, 35);
    SDL_RenderFillRect(r, &box);
    SDL_SetRenderDrawColor(r, 255, 255, 255, 200);
    SDL_RenderDrawRect(r, &box);
    SDL_SetRenderDrawColor(r, 255, 255, 255, 70);
    SDL_RenderDrawRect(r, &ov);
}

/* ------------------------------------------------------------------------ */
/* slowdown episodes and markers                                            */

/* Worked out again when the recording moved on by half a second, at most twice a second. */
static void
frame_stats_ui_refreshEpisodes(void)
{
    uint64_t lo = frame_stats_ui.dataLo, hi = frame_stats_ui.dataHi;
    uint32_t now = SDL_GetTicks();
    if (frame_stats_ui.episodesValid && lo == frame_stats_ui.episodesLo &&
        (hi == frame_stats_ui.episodesHi ||
         (hi < frame_stats_ui.episodesHi + 25 && hi > frame_stats_ui.episodesHi) ||
         now - frame_stats_ui.episodesTicks < 500)) {
        return;
    }
    int total = frame_stats_findEpisodes(lo, hi, frame_stats_ui.usualUpdate, frame_stats_ui.episodes,
                                         FRAME_STATS_UI_MAX_EPISODES);
    frame_stats_ui.episodeTotal = total;
    frame_stats_ui.episodeCount = total < FRAME_STATS_UI_MAX_EPISODES ? total : FRAME_STATS_UI_MAX_EPISODES;
    frame_stats_ui.episodesLo = lo;
    frame_stats_ui.episodesHi = hi;
    frame_stats_ui.episodesTicks = now;
    frame_stats_ui.episodesValid = 1;
}

/* Episode number (1 = oldest) of episodes[i]. */
static int
frame_stats_ui_episodeNumber(int i)
{
    return frame_stats_ui.episodeTotal - frame_stats_ui.episodeCount + i + 1;
}

static void
frame_stats_ui_drawMarkers(e9ui_context_t *ctx, SDL_Rect plot, uint64_t lo, uint64_t span)
{
    SDL_Renderer *r = ctx->renderer;
    int count = frame_stats_markerCount();
    int nextFree = plot.x;
    int th = frame_stats_ui_textHeight(ctx);
    for (int i = 0; i < count; ++i) {
        const frame_stats_marker_t *m = frame_stats_markerAt(i);
        if (!m || m->frame < lo || m->frame >= lo + span) {
            continue;
        }
        int x = frame_stats_ui_frameX(plot, lo, span, m->frame);
        SDL_SetRenderDrawColor(r, 255, 220, 90, 150);
        for (int y = plot.y; y < plot.y + plot.h; y += 4) {
            SDL_RenderDrawLine(r, x, y, x, y + 1);
        }
        if (x >= nextFree) {
            int tw = frame_stats_ui_textWidth(ctx, m->text);
            if (x + 3 + tw <= plot.x + plot.w) {
                frame_stats_ui_text(ctx, m->text, x + 3, plot.y + 2, (SDL_Color){ 255, 220, 90, 255 }, 0);
                nextFree = x + 3 + tw + e9ui_scale_px(ctx, 8);
            }
        }
    }
    (void)th;
}

/* The selected episode: its frames shaded yellow with an outline, in the chart and the overview. */
static void
frame_stats_ui_drawSelected(SDL_Renderer *r, SDL_Rect plot, uint64_t lo, uint64_t span)
{
    if (!frame_stats_ui.selected) {
        return;
    }
    int i = frame_stats_ui.selected - (frame_stats_ui.episodeTotal - frame_stats_ui.episodeCount) - 1;
    if (i < 0 || i >= frame_stats_ui.episodeCount) {
        return;
    }
    const frame_stats_episode_t *ep = &frame_stats_ui.episodes[i];
    if (ep->end < lo || ep->start >= lo + span) {
        return;
    }
    int x0 = frame_stats_ui_frameX(plot, lo, span, ep->start < lo ? lo : ep->start);
    int x1 = frame_stats_ui_frameX(plot, lo, span, ep->end + 1 > lo + span ? lo + span : ep->end + 1);
    SDL_Rect box = { x0, plot.y, x1 - x0 > 3 ? x1 - x0 : 3, plot.h };
    SDL_SetRenderDrawColor(r, 255, 225, 60, 60);
    SDL_RenderFillRect(r, &box);
    SDL_SetRenderDrawColor(r, 255, 225, 60, 230);
    SDL_RenderDrawRect(r, &box);
    SDL_Rect inner = { box.x + 1, box.y + 1, box.w - 2, box.h - 2 };
    if (inner.w > 0) {
        SDL_RenderDrawRect(r, &inner);
    }
}

/* The marker nearest frame f, within a few columns, or NULL. */
static const frame_stats_marker_t *
frame_stats_ui_markerNear(uint64_t f, uint64_t slack)
{
    const frame_stats_marker_t *best = NULL;
    uint64_t bestD = slack + 1;
    int count = frame_stats_markerCount();
    for (int i = 0; i < count; ++i) {
        const frame_stats_marker_t *m = frame_stats_markerAt(i);
        if (!m) {
            break;
        }
        uint64_t d = m->frame > f ? m->frame - f : f - m->frame;
        if (d < bestD) {
            best = m;
            bestD = d;
        }
    }
    return best;
}

/* Go to an episode: select it, put it in the middle of the chart and seek to its start. */
static void
frame_stats_ui_openEpisode(int i, int seek)
{
    if (i < 0 || i >= frame_stats_ui.episodeCount) {
        return;
    }
    const frame_stats_episode_t *ep = &frame_stats_ui.episodes[i];
    frame_stats_ui.selected = frame_stats_ui_episodeNumber(i);
    uint64_t len = ep->end - ep->start + 1;
    uint64_t span = frame_stats_ui.span ? frame_stats_ui.span : frame_stats_ui_spanFrames();
    if (len * 2 > span) {
        /* make room for it with some normal frames either side */
        frame_stats_ui.spanAll = 0;
        frame_stats_ui.spanSeconds = (double)(len * 2) / frame_stats_ui_videoFps();
        frame_stats_ui_clampSpan();
        span = frame_stats_ui_spanFrames();
    }
    double mid = (double)ep->start + (double)len / 2.0;
    frame_stats_ui_setViewLo(mid - (double)span / 2.0, span);
    uint64_t hlo = 0, hhi = 0;
    if (seek && frame_stats_ui_historyRange(&hlo, &hhi)) {
        uint64_t f = ep->start < hlo ? hlo : (ep->start > hhi ? hhi : ep->start);
        uint64_t restored = 0;
        (void)time_travel_seek(f, &restored);
    }
}

void
frame_stats_ui_selectEpisode(int number, int seek)
{
    uint64_t lo = 0, hi = 0;
    if (!frame_stats_range(&lo, &hi)) {
        return;
    }
    frame_stats_ui.dataLo = lo;
    frame_stats_ui.dataHi = hi;
    frame_stats_ui.episodesValid = 0;
    frame_stats_ui_refreshEpisodes();
    for (int i = 0; i < frame_stats_ui.episodeCount; ++i) {
        if (frame_stats_ui_episodeNumber(i) == number) {
            frame_stats_ui_openEpisode(i, seek);
            return;
        }
    }
}

/* ------------------------------------------------------------------------ */
/* keyboard stepping and the loop range                                     */

/* Pan the chart so frame f is on it (the chart of the last render). */
static void
frame_stats_ui_keepInView(uint64_t f)
{
    uint64_t span = frame_stats_ui.span;
    if (!span || !frame_stats_ui.haveData) {
        return;
    }
    uint64_t lo = frame_stats_ui_viewLo(span);
    if (f < lo || f >= lo + span) {
        frame_stats_ui_setViewLo((double)f - (double)span / 2.0, span);
    }
}

/* Seek to frame f (held to the history) and keep it on the chart. */
static int
frame_stats_ui_seekFrame(uint64_t f)
{
    uint64_t hlo = 0, hhi = 0;
    if (!frame_stats_ui_historyRange(&hlo, &hhi)) {
        return 0;
    }
    if (f < hlo) {
        f = hlo;
    }
    if (f > hhi) {
        f = hhi;
    }
    uint64_t restored = 0;
    if (time_travel_seek(f, &restored)) {
        return 0;
    }
    frame_stats_ui_keepInView(restored);
    return 1;
}

/* Left/Right: n video frames back or on. */
static void
frame_stats_ui_stepFrames(int64_t n)
{
    frame_stats_ui.looping = 0;
    uint64_t now = debugger.frameCounter;
    uint64_t f = n < 0 ? (now > (uint64_t)-n ? now - (uint64_t)-n : 0) : now + (uint64_t)n;
    (void)frame_stats_ui_seekFrame(f);
}

/* Up/Down: to the next (dir > 0) or previous video frame where the game showed a new picture. */
static void
frame_stats_ui_stepGameFrame(int dir)
{
    frame_stats_ui.looping = 0;
    uint64_t lo = 0, hi = 0;
    if (!frame_stats_range(&lo, &hi)) {
        frame_stats_ui_stepFrames(dir);
        return;
    }
    uint64_t now = debugger.frameCounter;
    if (dir > 0) {
        for (uint64_t g = now + 1; g <= hi; ++g) {
            const frame_stats_record_t *rec = frame_stats_get(g);
            if (rec && rec->flip) {
                (void)frame_stats_ui_seekFrame(g);
                return;
            }
        }
    } else {
        for (uint64_t g = now; g > lo; --g) {
            const frame_stats_record_t *rec = frame_stats_get(g - 1);
            if (rec && rec->flip) {
                (void)frame_stats_ui_seekFrame(g - 1);
                return;
            }
        }
    }
}

/* Shift+Up/Down: to the start of the next or previous slowdown episode. */
static void
frame_stats_ui_stepEpisode(int dir)
{
    frame_stats_ui.looping = 0;
    frame_stats_ui.episodesValid = 0;
    frame_stats_ui_refreshEpisodes();
    uint64_t now = debugger.frameCounter;
    if (dir > 0) {
        for (int i = 0; i < frame_stats_ui.episodeCount; ++i) {
            if (frame_stats_ui.episodes[i].start > now) {
                frame_stats_ui_openEpisode(i, 1);
                return;
            }
        }
    } else {
        for (int i = frame_stats_ui.episodeCount - 1; i >= 0; --i) {
            if (frame_stats_ui.episodes[i].start < now) {
                frame_stats_ui_openEpisode(i, 1);
                return;
            }
        }
    }
}

void
frame_stats_ui_setLoop(uint64_t start, uint64_t end)
{
    if (start > end) {
        uint64_t t = start;
        start = end;
        end = t;
    }
    frame_stats_ui.loopStart = start;
    frame_stats_ui.loopEnd = end;
    frame_stats_ui.haveLoop = 1;
}

void
frame_stats_ui_clearLoop(void)
{
    frame_stats_ui.haveLoop = 0;
    frame_stats_ui.looping = 0;
}

int
frame_stats_ui_getLoop(uint64_t *start, uint64_t *end, int *playing)
{
    if (start) {
        *start = frame_stats_ui.loopStart;
    }
    if (end) {
        *end = frame_stats_ui.loopEnd;
    }
    if (playing) {
        *playing = frame_stats_ui.looping;
    }
    return frame_stats_ui.haveLoop;
}

/* Seek to the start of the range and run. */
static int
frame_stats_ui_loopRestart(void)
{
    uint64_t hlo = 0, hhi = 0;
    if (!frame_stats_ui_historyRange(&hlo, &hhi)) {
        debug_error("stats: loop: no history to play the range from (\"history on\")");
        return 0;
    }
    if (frame_stats_ui.loopStart < hlo) {
        debug_error("stats: loop: frame %llu is no longer in the history (oldest %llu)",
                    (unsigned long long)frame_stats_ui.loopStart, (unsigned long long)hlo);
        return 0;
    }
    uint64_t restored = 0;
    const char *err = time_travel_seek(frame_stats_ui.loopStart, &restored);
    if (err) {
        debug_error("stats: loop: %s", err);
        return 0;
    }
    if (libretro_host_debugResume()) {
        machine_setRunning(&debugger.machine, 1);
    }
    return 1;
}

int
frame_stats_ui_playLoop(int on)
{
    if (!on) {
        if (frame_stats_ui.looping && libretro_host_debugPause()) {
            machine_setRunning(&debugger.machine, 0);
            debugger_clearFrameStep();
        }
        frame_stats_ui.looping = 0;
        return 1;
    }
    if (!frame_stats_ui.haveLoop) {
        debug_error("stats: loop: no range (Shift+drag in the chart, or I and O at the start and end)");
        return 0;
    }
    if (frame_stats_ui.loopEnd == frame_stats_ui.loopStart) {
        debug_error("stats: loop: the range is one frame (set an end with O)");
        return 0;
    }
    frame_stats_ui_keepInView(frame_stats_ui.loopStart);
    if (!frame_stats_ui_loopRestart()) {
        frame_stats_ui.looping = 0;
        return 0;
    }
    frame_stats_ui.looping = 1;
    return 1;
}

void
frame_stats_ui_loopPoll(void)
{
    if (!frame_stats_ui.looping) {
        return;
    }
    if (!frame_stats_ui.haveLoop || !machine_getRunning(debugger.machine)) {
        frame_stats_ui.looping = 0;   /* paused, a breakpoint or a seek elsewhere stops it */
        return;
    }
    if (debugger.frameCounter >= frame_stats_ui.loopEnd) {
        if (!frame_stats_ui_loopRestart()) {
            frame_stats_ui.looping = 0;
        }
    }
}

/* The loop range: shaded blue with its ends marked, in the chart and the overview. */
static void
frame_stats_ui_drawLoop(e9ui_context_t *ctx, SDL_Rect plot, uint64_t lo, uint64_t span, int label)
{
    if (!frame_stats_ui.haveLoop) {
        return;
    }
    uint64_t a = frame_stats_ui.loopStart, b = frame_stats_ui.loopEnd + 1;
    if (b <= lo || a >= lo + span) {
        return;
    }
    SDL_Renderer *r = ctx->renderer;
    int x0 = frame_stats_ui_frameX(plot, lo, span, a < lo ? lo : a);
    int x1 = frame_stats_ui_frameX(plot, lo, span, b > lo + span ? lo + span : b);
    SDL_Rect box = { x0, plot.y, x1 - x0 > 1 ? x1 - x0 : 1, plot.h };
    SDL_SetRenderDrawColor(r, 90, 170, 255, frame_stats_ui.looping ? 60 : 40);
    SDL_RenderFillRect(r, &box);
    SDL_SetRenderDrawColor(r, 90, 170, 255, 230);
    if (a >= lo) {
        SDL_RenderDrawLine(r, x0, plot.y, x0, plot.y + plot.h - 1);
    }
    if (b <= lo + span) {
        SDL_RenderDrawLine(r, x1, plot.y, x1, plot.y + plot.h - 1);
    }
    if (label) {
        char text[96];
        snprintf(text, sizeof(text), "%s %llu-%llu (%llu)", frame_stats_ui.looping ? "looping" : "loop",
                 (unsigned long long)frame_stats_ui.loopStart, (unsigned long long)frame_stats_ui.loopEnd,
                 (unsigned long long)(frame_stats_ui.loopEnd - frame_stats_ui.loopStart + 1));
        int tx = (a >= lo ? x0 : plot.x) + 3;
        int th = frame_stats_ui_textHeight(ctx);
        if (tx + frame_stats_ui_textWidth(ctx, text) > plot.x + plot.w) {
            tx = plot.x + plot.w - frame_stats_ui_textWidth(ctx, text) - 3;
        }
        frame_stats_ui_text(ctx, text, tx, plot.y + plot.h - th - 8, (SDL_Color){ 140, 200, 255, 255 }, 0);
    }
}

/* Keys while the mouse is over the chart window. */
static int
frame_stats_ui_handleKey(const e9ui_event_t *ev)
{
    SDL_Keycode key = ev->key.keysym.sym;
    SDL_Keymod mods = ev->key.keysym.mod;
    if (mods & (KMOD_CTRL | KMOD_ALT | KMOD_GUI)) {
        return 0;
    }
    int shift = (mods & KMOD_SHIFT) ? 1 : 0;
    switch (key) {
    case SDLK_LEFT:
        frame_stats_ui_stepFrames(shift ? -8 : -1);
        return 1;
    case SDLK_RIGHT:
        frame_stats_ui_stepFrames(shift ? 8 : 1);
        return 1;
    case SDLK_UP:
    case SDLK_DOWN: {
        int dir = key == SDLK_UP ? 1 : -1;
        if (shift) {
            frame_stats_ui_stepEpisode(dir);
        } else {
            frame_stats_ui_stepGameFrame(dir);
        }
        return 1;
    }
    case SDLK_i:
    case SDLK_o: {
        uint64_t now = debugger.frameCounter;
        uint64_t start = frame_stats_ui.haveLoop ? frame_stats_ui.loopStart : now;
        uint64_t end = frame_stats_ui.haveLoop ? frame_stats_ui.loopEnd : now;
        if (key == SDLK_i) {
            start = now;
            if (end < start) {
                end = start;
            }
        } else {
            end = now;
            if (start > end) {
                start = end;
            }
        }
        frame_stats_ui_setLoop(start, end);
        return 1;
    }
    case SDLK_SPACE:
        if (!frame_stats_ui.haveLoop) {
            return 0;
        }
        (void)frame_stats_ui_playLoop(!frame_stats_ui.looping);
        return 1;
    case SDLK_BACKSPACE:
    case SDLK_DELETE:
        if (!frame_stats_ui.haveLoop) {
            return 0;
        }
        frame_stats_ui_clearLoop();
        return 1;
    default:
        return 0;
    }
}

/* Glass: the background alpha for this render. See-through only while glass is on, the window (floating,
 * not docked) overlaps the game picture and the mouse is not over it (title bar included). */
static int
frame_stats_ui_glassAlpha(e9ui_component_t *self, e9ui_context_t *ctx)
{
    if (!frame_stats_ui.glass || !frame_stats_ui.host) {
        return 255;
    }
    SDL_Rect body = { self->bounds.x, self->bounds.y, self->bounds.w, self->bounds.h };
    SDL_Rect pic;
    e9ui_rect_t wr = e9ui_windowGetRect(frame_stats_ui.host);
    SDL_Rect win = { wr.x, wr.y, wr.w, wr.h };
    if (!emu_getVisibleVideoRect(&pic) || !SDL_IntersectRect(&win, &pic, &frame_stats_ui.glassArea)) {
        return 255;
    }
    if (!SDL_HasIntersection(&win, &body)) {
        return 255;   /* docked: the body is somewhere else */
    }
    SDL_Point m = { ctx->mouseX, ctx->mouseY };
    if (frame_stats_ui.drag != FRAME_STATS_UI_DRAG_NONE ||
        (SDL_GetMouseFocus() && SDL_PointInRect(&m, &win))) {
        return 255;
    }
    int pct = frame_stats_ui.glassPercent;
    return 255 * (100 - pct) / 100;
}

static void
frame_stats_ui_render(e9ui_component_t *self, e9ui_context_t *ctx)
{
    SDL_Renderer *r = ctx->renderer;
    SDL_Rect area = { self->bounds.x, self->bounds.y, self->bounds.w, self->bounds.h };
    SDL_BlendMode prevBlend;
    SDL_GetRenderDrawBlendMode(r, &prevBlend);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    frame_stats_ui.alpha = frame_stats_ui_glassAlpha(self, ctx);
    if (frame_stats_ui.host) {
        /* the frame: from the next render */
        e9ui_windowSetBackgroundAlpha(frame_stats_ui.host, frame_stats_ui.alpha, &frame_stats_ui.glassArea);
    }
    e9ui_windowFillSeeThrough(r, area, (SDL_Color){ 22, 22, 26, 255 }, (Uint8)frame_stats_ui.alpha,
                              &frame_stats_ui.glassArea);

    int th = frame_stats_ui_textHeight(ctx);
    int pad = e9ui_scale_px(ctx, 8);
    SDL_Color axis = { 200, 200, 200, 255 };
    SDL_Color dim = { 140, 140, 140, 255 };

    /* legend across the top, then the toolbar row */
    SDL_Rect legendArea = { area.x + pad, area.y + pad, area.w - 2 * pad, th };
    int legendBottom = area.y + pad + th;
    frame_stats_ui_drawLegend(ctx, legendArea, &legendBottom);
    int toolbarY = legendBottom + pad;

    int left = e9ui_scale_px(ctx, 48);
    int right = e9ui_scale_px(ctx, 48);
    int ovH = th * 2 + pad;
    SDL_Rect plot = { area.x + left, toolbarY + th + pad, area.w - left - right, 0 };
    plot.h = area.y + area.h - plot.y - th - pad * 2 - ovH - pad;
    SDL_Rect ov = { plot.x, plot.y + plot.h + th + pad, plot.w, ovH };
    frame_stats_ui.plot.w = 0;
    frame_stats_ui.overview.w = 0;
    for (int i = 0; i < FRAME_STATS_UI_BUTTONS; ++i) {
        frame_stats_ui.button[i] = (SDL_Rect){ 0, 0, 0, 0 };
    }
    if (plot.w < 40 || plot.h < 40) {
        SDL_SetRenderDrawBlendMode(r, prevBlend);
        return;
    }
    if (plot.w > FRAME_STATS_UI_MAX_COLUMNS) {
        plot.w = FRAME_STATS_UI_MAX_COLUMNS;
    }
    /* the axis titles at the ends of the toolbar row, the buttons between them */
    int busW = frame_stats_ui_text(ctx, "bus use %", area.x + pad, toolbarY, dim, 0);
    int fpsW = frame_stats_ui_text(ctx, "game fps", area.x + area.w - pad, toolbarY, dim, 1);
    int barX0 = area.x + pad + busW + pad;
    int barX1 = area.x + area.w - pad - fpsW - pad;
    frame_stats_ui_drawToolbar(ctx, (SDL_Rect){ barX0, toolbarY, barX1 > barX0 ? barX1 - barX0 : 0, th }, toolbarY);

    uint64_t dlo = 0, dhi = 0;
    frame_stats_ui.haveData = frame_stats_range(&dlo, &dhi);
    if (!frame_stats_ui.haveData) {
        frame_stats_ui_text(ctx,
                            frame_stats_isEnabled() ? "recording: run some frames"
                                                    : "not recording: press Record (or type \"stats on\" in the console), then run",
                            plot.x, plot.y, dim, 0);
        SDL_SetRenderDrawBlendMode(r, prevBlend);
        return;
    }
    frame_stats_ui.dataLo = dlo;
    frame_stats_ui.dataHi = dhi;
    uint64_t span = frame_stats_ui_spanFrames();
    uint64_t lo = frame_stats_ui_viewLo(span);
    uint64_t hi = lo + span - 1;
    frame_stats_ui.plot = plot;
    frame_stats_ui.overview = ov;
    frame_stats_ui.lo = lo;
    frame_stats_ui.span = span;
    double videoFps = frame_stats_ui_videoFps();
    int w = plot.w;

    /* grid and axes: bus share 0-100% on the left, game fps on the right */
    for (int i = 0; i <= 5; ++i) {
        int y = plot.y + plot.h - (plot.h * i) / 5;
        SDL_SetRenderDrawColor(r, 255, 255, 255, i == 0 ? 120 : 30);
        SDL_RenderDrawLine(r, plot.x, y, plot.x + plot.w - 1, y);
        char label[32];
        snprintf(label, sizeof(label), "%d%%", i * 20);
        frame_stats_ui_text(ctx, label, plot.x - pad / 2, y - th / 2, axis, 1);
        snprintf(label, sizeof(label), "%.0f", videoFps * (double)i / 5.0);
        frame_stats_ui_text(ctx, label, plot.x + plot.w + pad / 2, y - th / 2, axis, 0);
    }
    int maxTicks = plot.w / e9ui_scale_px(ctx, 70);
    uint64_t step = frame_stats_ui_niceStep(span, maxTicks > 1 ? maxTicks : 2);
    for (uint64_t f = (lo + step - 1) / step * step; f <= hi; f += step) {
        int x = frame_stats_ui_frameX(plot, lo, span, f);
        SDL_SetRenderDrawColor(r, 255, 255, 255, 30);
        SDL_RenderDrawLine(r, x, plot.y, x, plot.y + plot.h);
        char label[32];
        snprintf(label, sizeof(label), "%llu", (unsigned long long)f);
        int tw = frame_stats_ui_textWidth(ctx, label);
        if (x - tw / 2 >= plot.x - left / 2 && x + tw / 2 <= plot.x + plot.w + right / 2) {
            frame_stats_ui_text(ctx, label, x - tw / 2, plot.y + plot.h + pad / 2, axis, 0);
        }
    }

    static frame_stats_ui_samples_t samples;
    frame_stats_ui_sample(&samples, w, lo, span, videoFps);
    frame_stats_ui_refreshEpisodes();

    SDL_RenderSetClipRect(r, &plot);
    /* slower game frames than usual: a red tint over the chart and a strip along its foot (drawn in
     * batches: one draw call per colour, not one per column) */
    static SDL_Rect batch[FRAME_STATS_UI_MAX_COLUMNS];
    static SDL_Point line[FRAME_STATS_UI_MAX_COLUMNS];
    {
        int n = 0;
        for (int c = 0; c < w; ++c) {
            if (samples.slow[c]) {
                batch[n++] = (SDL_Rect){ plot.x + c, plot.y, 1, plot.h };
            }
        }
        SDL_SetRenderDrawColor(r, 255, 60, 60, 40);
        SDL_RenderFillRects(r, batch, n);
        for (int k = 0; k < n; ++k) {
            batch[k].y = plot.y + plot.h - 5;
            batch[k].h = 5;
        }
        SDL_SetRenderDrawColor(r, 255, 60, 60, 255);
        SDL_RenderFillRects(r, batch, n);
    }
    /* stacked: the bus owners as bands that add up to the whole bus */
    if (!frame_stats_ui.lines) {
        static double cum[FRAME_STATS_UI_MAX_COLUMNS];
        memset(cum, 0, (size_t)w * sizeof(double));
        for (int i = 0; i < FRAME_STATS_UI_SERIES; ++i) {
            frame_stats_ui_series_t *s = &frame_stats_ui_series[i];
            if (s->owner < 0 || !s->visible) {
                continue;
            }
            int n = 0;
            for (int c = 0; c < w; ++c) {
                if (samples.total[c] <= 0.0) {
                    continue;
                }
                double v = samples.share[i][c] / samples.total[c];
                if (v <= 0.0) {
                    continue;
                }
                int y0 = plot.y + plot.h - 1 - (int)(cum[c] * (double)(plot.h - 2));
                cum[c] += v;
                if (cum[c] > 1.0) {
                    cum[c] = 1.0;
                }
                int y1 = plot.y + plot.h - 1 - (int)(cum[c] * (double)(plot.h - 2));
                batch[n++] = (SDL_Rect){ plot.x + c, y1, 1, y0 - y1 + 1 };
            }
            SDL_SetRenderDrawColor(r, s->color.r, s->color.g, s->color.b, frame_stats_ui.alpha < 255 ? 140 : 200);
            SDL_RenderFillRects(r, batch, n);
        }
    }
    /* the lines (markers too when there is room for them) */
    int markers = span * 6 <= (uint64_t)w;
    for (int i = FRAME_STATS_UI_SERIES - 1; i >= 0; --i) {
        frame_stats_ui_series_t *s = &frame_stats_ui_series[i];
        if (!s->visible || (!frame_stats_ui.lines && s->owner >= 0)) {
            continue;
        }
        SDL_SetRenderDrawColor(r, s->color.r, s->color.g, s->color.b, 255);
        int np = 0, nm = 0;
        for (int c = 0; c < w; ++c) {
            double v;
            if (s->owner == FRAME_STATS_UI_FPS_SERIES) {
                if (samples.fps[c] < 0.0) {
                    continue;
                }
                v = samples.fps[c] / videoFps;
            } else if (s->owner == FRAME_STATS_UI_BUSY_SERIES) {
                if (samples.busy[c] < 0.0) {
                    continue;
                }
                v = samples.busy[c];
            } else {
                if (samples.total[c] <= 0.0) {
                    continue;
                }
                v = samples.share[i][c] / samples.total[c];
            }
            if (v > 1.0) {
                v = 1.0;
            }
            int x = plot.x + c;
            int y = plot.y + plot.h - 1 - (int)(v * (double)(plot.h - 2));
            line[np++] = (SDL_Point){ x, y };
            if (markers) {
                batch[nm++] = (SDL_Rect){ x - 2, y - 2, 5, 5 };
            }
        }
        /* two pixels thick: the line, then again one pixel lower */
        SDL_RenderDrawLines(r, line, np);
        for (int k = 0; k < np; ++k) {
            line[k].y++;
        }
        SDL_RenderDrawLines(r, line, np);
        SDL_RenderFillRects(r, batch, nm);
    }
    frame_stats_ui_drawMarkers(ctx, plot, lo, span);
    frame_stats_ui_drawSelected(r, plot, lo, span);
    frame_stats_ui_drawLoop(ctx, plot, lo, span, 1);
    /* now */
    uint64_t now = debugger.frameCounter;
    if (now >= lo && now <= hi) {
        int x = frame_stats_ui_frameX(plot, lo, span, now);
        SDL_SetRenderDrawColor(r, 80, 230, 255, 255);
        SDL_RenderDrawLine(r, x, plot.y, x, plot.y + plot.h - 1);
    }
    SDL_RenderSetClipRect(r, NULL);
    SDL_Rect frame = { plot.x, plot.y, plot.w, plot.h };
    if (e9ui_getFocus(ctx) == self) {
        SDL_SetRenderDrawColor(r, 80, 230, 255, 200);   /* has the keys */
    } else {
        SDL_SetRenderDrawColor(r, 255, 255, 255, 90);
    }
    SDL_RenderDrawRect(r, &frame);

    frame_stats_ui_drawOverview(ctx, ov, videoFps);

    if (frame_stats_ui.hover || frame_stats_ui.drag == FRAME_STATS_UI_DRAG_SEEK) {
        int mx = frame_stats_ui.mouseX;
        SDL_SetRenderDrawColor(r, 255, 255, 255, 150);
        SDL_RenderDrawLine(r, mx, plot.y, mx, plot.y + plot.h - 1);
        uint64_t f = lo + (uint64_t)((double)(mx - plot.x) * (double)span / (double)w);
        const frame_stats_record_t *rec = frame_stats_get(f);
        char text[320];
        int n = snprintf(text, sizeof(text), "frame %llu", (unsigned long long)f);
        int c = mx - plot.x;
        if (c >= 0 && c < w && samples.fps[c] > 0.0) {
            n += snprintf(text + n, sizeof(text) - (size_t)n, "   game %.1f fps", samples.fps[c]);
        }
        /* the game frame this video frame belongs to: the next flip at or after it */
        for (uint64_t g = f; g < f + 255; ++g) {
            const frame_stats_record_t *fr = frame_stats_get(g);
            if (!fr) {
                break;
            }
            if (fr->flip) {
                if (fr->updateFrames && g - f < fr->updateFrames) {
                    n += snprintf(text + n, sizeof(text) - (size_t)n, "   game frame took %u video frames%s",
                                  (unsigned)fr->updateFrames,
                                  fr->updateFrames > frame_stats_ui.usualUpdate ? " (slow)" : "");
                }
                break;
            }
        }
        if (rec && rec->slotTotal) {
            n += snprintf(text + n, sizeof(text) - (size_t)n, "   bus busy %.0f%%",
                          100.0 * (1.0 - (double)rec->slots[FRAME_STATS_IDLE] / (double)rec->slotTotal));
        }
        if (rec && rec->slotTotal) {
            for (int i = 0; i < FRAME_STATS_UI_SERIES && n < (int)sizeof(text) - 24; ++i) {
                frame_stats_ui_series_t *s = &frame_stats_ui_series[i];
                if (s->owner < 0 || !s->visible) {
                    continue;
                }
                n += snprintf(text + n, sizeof(text) - (size_t)n, "   %s %.0f%%", s->name,
                              100.0 * (double)rec->slots[s->owner] / (double)rec->slotTotal);
            }
        } else if (!rec) {
            n += snprintf(text + n, sizeof(text) - (size_t)n, "   (not recorded)");
        }
        const frame_stats_marker_t *mk = frame_stats_ui_markerNear(f, span / (uint64_t)w * 3 + 1);
        if (mk && n < (int)sizeof(text) - 8) {
            snprintf(text + n, sizeof(text) - (size_t)n, "   \"%s\" (frame %llu)", mk->text, (unsigned long long)mk->frame);
        }
        e9ui_drawTooltip(ctx, text, mx, plot.y);
    }
    SDL_SetRenderDrawBlendMode(r, prevBlend);
}

/* ------------------------------------------------------------------------ */
/* input */

static uint64_t
frame_stats_ui_plotFrame(int x)
{
    SDL_Rect p = frame_stats_ui.plot;
    if (x < p.x) {
        x = p.x;
    }
    if (x >= p.x + p.w) {
        x = p.x + p.w - 1;
    }
    return frame_stats_ui.lo + (uint64_t)((double)(x - p.x) * (double)frame_stats_ui.span / (double)p.w);
}

static void
frame_stats_ui_seekTo(int x)
{
    uint64_t hlo = 0, hhi = 0;
    if (frame_stats_ui.plot.w <= 0 || !frame_stats_ui_historyRange(&hlo, &hhi)) {
        return;
    }
    uint64_t f = frame_stats_ui_plotFrame(x);
    if (f < hlo) {
        f = hlo;
    }
    if (f > hhi) {
        f = hhi;
    }
    uint64_t restored = 0;
    (void)time_travel_seek(f, &restored);
}

/* Centre the viewport box on overview x, less the grab offset. */
static void
frame_stats_ui_overviewMove(int x)
{
    SDL_Rect ov = frame_stats_ui.overview;
    if (ov.w <= 0 || !frame_stats_ui.ovSpan) {
        return;
    }
    double f = (double)frame_stats_ui.ovLo + (double)(x - ov.x) * (double)frame_stats_ui.ovSpan / (double)ov.w;
    frame_stats_ui_setViewLo(f - frame_stats_ui.dragViewLo, frame_stats_ui.span);
}

/* Export: the slowdown report (HTML + JSON, pictures of the 10 worst episodes, profiles of the 5 worst). */
static void
frame_stats_ui_export(void)
{
    uint64_t lo = 0, hi = 0;
    if (!frame_stats_range(&lo, &hi)) {
        debug_error("stats: nothing recorded to export");
        return;
    }
    static const char *filters[] = { "*.html" };
    const char *path = debugger_platform_saveFileDialog("Save slowdown report", "slowdown-report.html", 1, filters,
                                                        "HTML report (a .json is written beside it)");
    if (!path || !*path) {
        return;
    }
    frame_stats_report_options_t opt = { 10, 5, 10, 5 };
    char base[PATH_MAX], err[PATH_MAX + 64];
    if (!frame_stats_writeReport(path, &opt, base, sizeof(base), err, sizeof(err))) {
        debug_error("stats: report: %s", err);
        return;
    }
    debug_printf("stats: wrote %s.html and %s.json%s%s", base, base, err[0] ? " - " : "", err);
}

static void
frame_stats_ui_pressButton(int i)
{
    double seconds = frame_stats_ui.spanAll && frame_stats_ui.haveData
                         ? (double)frame_stats_ui.span / frame_stats_ui_videoFps()
                         : frame_stats_ui_getSpan();
    double anchor = frame_stats_ui.follow || frame_stats_ui.spanAll ? 1.0 : 0.5;
    switch (i) {
    case FRAME_STATS_UI_BTN_OUT:
        frame_stats_ui_zoom(frame_stats_ui_nextSpan(seconds, 1), anchor);
        break;
    case FRAME_STATS_UI_BTN_IN:
        frame_stats_ui_zoom(frame_stats_ui_nextSpan(seconds, 0), anchor);
        break;
    case FRAME_STATS_UI_BTN_ALL:
        frame_stats_ui.spanAll = !frame_stats_ui.spanAll;
        frame_stats_ui.follow = 1;
        break;
    case FRAME_STATS_UI_BTN_PAUSE:
        frame_stats_ui_setPaused(!frame_stats_ui_isPaused());
        break;
    case FRAME_STATS_UI_BTN_MODE:
        frame_stats_ui.lines = !frame_stats_ui.lines;
        break;
    case FRAME_STATS_UI_BTN_GLASS:
        frame_stats_ui_setGlass(!frame_stats_ui.glass, 0);
        break;
    case FRAME_STATS_UI_BTN_LIVE:
        frame_stats_ui.spanAll = 0;
        frame_stats_ui.follow = 1;
        break;
    case FRAME_STATS_UI_BTN_EPISODES:
        if (frame_stats_profile_ui_isOpen()) {
            frame_stats_profile_ui_close();
        } else {
            (void)frame_stats_profile_ui_open();
        }
        break;
    case FRAME_STATS_UI_BTN_EXPORT:
        frame_stats_ui_export();
        break;
    case FRAME_STATS_UI_BTN_LOOP:
        (void)frame_stats_ui_playLoop(!frame_stats_ui.looping);
        break;
    case FRAME_STATS_UI_BTN_VIDEO:
        if (!frame_stats_ui.haveLoop) {
            e9ui_showTransientMessage("EXPORT VIDEO: MARK A LOOP RANGE FIRST (I/O OR SHIFT+DRAG)");
            break;
        }
        if (frame_stats_ui.looping) {
            (void)frame_stats_ui_playLoop(0);
        }
        console_cmd_sendLine("video export loop");   /* a save dialog, then the export with its progress window */
        break;
    default:
        break;
    }
}

static int
frame_stats_ui_handleWheel(e9ui_context_t *ctx, const e9ui_event_t *ev)
{
    SDL_Point pt = { ctx->mouseX, ctx->mouseY };
    SDL_Rect p = frame_stats_ui.plot;
    SDL_Rect ov = frame_stats_ui.overview;
    int inPlot = p.w > 0 && SDL_PointInRect(&pt, &p);
    int inOverview = ov.w > 0 && SDL_PointInRect(&pt, &ov);
    if (!inPlot && !inOverview) {
        return 0;
    }
    int dy = ev->wheel.y;   /* e9ui flips it: positive is towards the user */
    int dx = ev->wheel.x;
    if (SDL_GetModState() & KMOD_SHIFT) {
        dx += dy;
        dy = 0;
    }
    uint64_t span = frame_stats_ui.span;
    if (dx != 0 && frame_stats_ui.haveData) {
        double lo = (double)frame_stats_ui_viewLo(span);
        frame_stats_ui_setViewLo(lo + (double)dx * (double)span / 8.0, span);
    }
    if (dy != 0) {
        double seconds = frame_stats_ui.spanAll ? (double)span / frame_stats_ui_videoFps() : frame_stats_ui_getSpan();
        double factor = pow(1.25, (double)dy);
        double anchor = inPlot ? (double)(pt.x - p.x) / (double)p.w : 0.5;
        if (anchor > 0.97 && (frame_stats_ui.follow || frame_stats_ui.spanAll)) {
            anchor = 1.0;   /* zooming at the live edge keeps following */
        }
        frame_stats_ui_zoom(seconds * factor, anchor);
    }
    return 1;
}

static int
frame_stats_ui_handleEvent(e9ui_component_t *self, e9ui_context_t *ctx, const e9ui_event_t *ev)
{
    if (ev->type == SDL_MOUSEWHEEL) {
        return frame_stats_ui_handleWheel(ctx, ev);
    }
    if (ev->type == SDL_KEYDOWN) {
        /* only with the keyboard focus (a click in the chart window, floating or docked), so a focused
         * console or memory view keeps its keys; the global hotkeys run first and use none of these */
        if (e9ui_getFocus(ctx) != self || !frame_stats_ui.haveData) {
            return 0;
        }
        return frame_stats_ui_handleKey(ev);
    }
    int x, y;
    if (ev->type == SDL_MOUSEMOTION) {
        x = ev->motion.x;
        y = ev->motion.y;
    } else if (ev->type == SDL_MOUSEBUTTONDOWN || ev->type == SDL_MOUSEBUTTONUP) {
        x = ev->button.x;
        y = ev->button.y;
    } else {
        return 0;
    }
    SDL_Point pt = { x, y };
    SDL_Rect p = frame_stats_ui.plot;
    SDL_Rect ov = frame_stats_ui.overview;
    int inPlot = p.w > 0 && SDL_PointInRect(&pt, &p);
    int inOverview = ov.w > 0 && SDL_PointInRect(&pt, &ov);
    frame_stats_ui.hover = inPlot && frame_stats_ui.drag != FRAME_STATS_UI_DRAG_PAN;
    frame_stats_ui.mouseX = p.w > 0 ? (x < p.x ? p.x : (x >= p.x + p.w ? p.x + p.w - 1 : x)) : x;
    frame_stats_ui.mouseY = y;
    frame_stats_ui.hoverButton = -1;
    for (int i = 0; i < FRAME_STATS_UI_BUTTONS; ++i) {
        if (frame_stats_ui.button[i].w > 0 && SDL_PointInRect(&pt, &frame_stats_ui.button[i])) {
            frame_stats_ui.hoverButton = i;
        }
    }

    if (ev->type == SDL_MOUSEBUTTONDOWN) {
        SDL_Rect body = { self->bounds.x, self->bounds.y, self->bounds.w, self->bounds.h };
        if (ev->button.button == SDL_BUTTON_LEFT && SDL_PointInRect(&pt, &body)) {
            e9ui_setFocus(ctx, self);   /* the keys come here until something else is clicked */
            ctx->focusClickHandled = 1;
        }
        if (ev->button.button == SDL_BUTTON_LEFT) {
            if (frame_stats_ui.hoverButton >= 0) {
                frame_stats_ui_pressButton(frame_stats_ui.hoverButton);
                return 1;
            }
            for (int i = 0; i < FRAME_STATS_UI_SERIES; ++i) {
                if (SDL_PointInRect(&pt, &frame_stats_ui.legend[i])) {
                    frame_stats_ui_series[i].visible = !frame_stats_ui_series[i].visible;
                    return 1;
                }
            }
            if (inPlot && (SDL_GetModState() & KMOD_SHIFT) && frame_stats_ui.haveData) {
                /* Shift+drag: mark the loop range */
                frame_stats_ui.drag = FRAME_STATS_UI_DRAG_SELECT;
                frame_stats_ui.dragX = x;
                frame_stats_ui.dragMoved = 0;
                frame_stats_ui.selectAnchor = frame_stats_ui_plotFrame(x);
                return 1;
            }
            if (inPlot) {
                frame_stats_ui.drag = FRAME_STATS_UI_DRAG_SEEK;
                frame_stats_ui_seekTo(x);
                return 1;
            }
            if (inOverview && frame_stats_ui.haveData) {
                /* grab the box where it was clicked, or centre it on the click */
                double f = (double)frame_stats_ui.ovLo + (double)(x - ov.x) * (double)frame_stats_ui.ovSpan / (double)ov.w;
                double boxLo = (double)frame_stats_ui.lo;
                if (f >= boxLo && f <= boxLo + (double)frame_stats_ui.span) {
                    frame_stats_ui.dragViewLo = f - boxLo;
                } else {
                    frame_stats_ui.dragViewLo = (double)frame_stats_ui.span / 2.0;
                }
                frame_stats_ui.drag = FRAME_STATS_UI_DRAG_OVERVIEW;
                frame_stats_ui_overviewMove(x);
                return 1;
            }
            return 0;
        }
        if (ev->button.button == SDL_BUTTON_RIGHT && inPlot && frame_stats_ui.haveData) {
            e9ui_menu_claimRightClick();   /* the chart: right-drag pans, a right click opens MORE DETAIL */
            frame_stats_ui.drag = FRAME_STATS_UI_DRAG_PAN;
            frame_stats_ui.dragX = x;
            frame_stats_ui.dragViewLo = (double)frame_stats_ui.lo;
            frame_stats_ui.dragMoved = 0;
            frame_stats_ui.hover = 0;
            return 1;
        }
        return inPlot || inOverview;
    }
    if (ev->type == SDL_MOUSEMOTION) {
        switch (frame_stats_ui.drag) {
        case FRAME_STATS_UI_DRAG_SEEK:
            frame_stats_ui_seekTo(x);
            return 1;
        case FRAME_STATS_UI_DRAG_OVERVIEW:
            frame_stats_ui_overviewMove(x);
            return 1;
        case FRAME_STATS_UI_DRAG_SELECT:
            if (abs(x - frame_stats_ui.dragX) > 2) {
                frame_stats_ui.dragMoved = 1;
            }
            if (frame_stats_ui.dragMoved) {
                frame_stats_ui.looping = 0;
                frame_stats_ui_setLoop(frame_stats_ui.selectAnchor, frame_stats_ui_plotFrame(x));
            }
            return 1;
        case FRAME_STATS_UI_DRAG_PAN:
            if (abs(x - frame_stats_ui.dragX) > 3) {
                frame_stats_ui.dragMoved = 1;
            }
            if (p.w > 0 && frame_stats_ui.dragMoved) {
                double moved = (double)(frame_stats_ui.dragX - x) * (double)frame_stats_ui.span / (double)p.w;
                frame_stats_ui_setViewLo(frame_stats_ui.dragViewLo + moved, frame_stats_ui.span);
            }
            return 1;
        default:
            break;
        }
    }
    if (ev->type == SDL_MOUSEBUTTONUP && frame_stats_ui.drag != FRAME_STATS_UI_DRAG_NONE) {
        if (frame_stats_ui.drag == FRAME_STATS_UI_DRAG_SELECT && !frame_stats_ui.dragMoved) {
            frame_stats_ui_clearLoop();   /* Shift+click without a drag: no range */
        }
        if (frame_stats_ui.drag == FRAME_STATS_UI_DRAG_PAN && !frame_stats_ui.dragMoved) {
            /* a right-click, not a pan: More detail on the slowdown episode under the pointer */
            uint64_t f = frame_stats_ui_plotFrame(frame_stats_ui.dragX);
            int number = 0;
            uint64_t slack = frame_stats_ui.span / (uint64_t)(p.w > 0 ? p.w : 1) * 3 + 1;
            for (int i = 0; i < frame_stats_ui.episodeCount; ++i) {
                const frame_stats_episode_t *ep = &frame_stats_ui.episodes[i];
                if (f + slack >= ep->start && f <= ep->end + slack) {
                    number = frame_stats_ui_episodeNumber(i);
                    break;
                }
            }
            if (number) {
                frame_stats_ui.selected = number;
                (void)frame_stats_profile_ui_openEpisode(number);
            } else {
                (void)frame_stats_profile_ui_open();
            }
        }
        frame_stats_ui.drag = FRAME_STATS_UI_DRAG_NONE;
        frame_stats_ui.hover = inPlot;
        return 1;
    }
    return inPlot || inOverview;
}

static void
frame_stats_ui_dtor(e9ui_component_t *self, e9ui_context_t *ctx)
{
    (void)self;
    (void)ctx;
}

static void
frame_stats_ui_closeRequested(e9ui_window_t *window, void *user)
{
    (void)window;
    (void)user;
    frame_stats_ui_close();
}

/* The window's own options on the right-click menu (context_menu.c). */
static void
frame_stats_ui_menuLines(void *user, int arg)
{
    (void)user;
    (void)arg;
    frame_stats_ui.lines = !frame_stats_ui.lines;
}

static void
frame_stats_ui_menuLive(void *user, int arg)
{
    (void)user;
    (void)arg;
    frame_stats_ui_live();
}

static void
frame_stats_ui_fillMenu(struct e9ui_menu *menu, void *user)
{
    (void)user;
    int paused = frame_stats_ui_isPaused();
    context_menu_addCommand(menu, paused ? "Record (clears stats and history)" : "Pause recording", NULL, 0,
                            paused ? "stats record" : "stats pause");
    e9ui_menu_addItem(menu, "Follow the newest frame", NULL, frame_stats_ui.follow ? E9UI_MENU_CHECKED : 0,
                      frame_stats_ui_menuLive, NULL, 0);
    e9ui_menu_t *span = e9ui_menu_addSubmenu(menu, "Span", NULL, 0);
    static const int spans[] = { 5, 10, 30, 60, 120 };
    double now = frame_stats_ui_getSpan();
    for (int i = 0; span && i < 5; i++) {
        char label[16];
        char line[32];
        snprintf(label, sizeof(label), "%d s", spans[i]);
        snprintf(line, sizeof(line), "stats span %d", spans[i]);
        int on = now > spans[i] - 0.01 && now < spans[i] + 0.01;
        context_menu_addCommand(span, label, NULL, on ? E9UI_MENU_CHECKED : 0, line);
    }
    if (span) {
        context_menu_addCommand(span, "Everything", NULL, now <= 0.0 ? E9UI_MENU_CHECKED : 0, "stats span all");
    }
    e9ui_menu_addItem(menu, "Bus owners as lines", NULL, frame_stats_ui.lines ? E9UI_MENU_CHECKED : 0,
                      frame_stats_ui_menuLines, NULL, 0);
    int percent = 60;
    int glass = frame_stats_ui_getGlass(&percent);
    e9ui_menu_t *g = e9ui_menu_addSubmenu(menu, "Glass over the picture", glass ? "on" : "off", 0);
    if (g) {
        context_menu_addCommand(g, "On", NULL, glass ? E9UI_MENU_CHECKED : 0, glass ? "stats glass off" : "stats glass on");
        e9ui_menu_addSeparator(g);
        static const int amounts[] = { 30, 45, 60, 75, 90 };
        for (int i = 0; i < 5; i++) {
            char label[24];
            char line[32];
            snprintf(label, sizeof(label), "%d%% see-through", amounts[i]);
            snprintf(line, sizeof(line), "stats glass %d", amounts[i]);
            context_menu_addCommand(g, label, NULL, glass && percent == amounts[i] ? E9UI_MENU_CHECKED : 0, line);
        }
    }
    e9ui_menu_t *lp = e9ui_menu_addSubmenu(menu, "Loop range", NULL, 0);
    if (lp) {
        context_menu_addCommand(lp, frame_stats_ui.looping ? "Stop loop" : "Play loop", "Space",
                                frame_stats_ui.haveLoop ? 0 : E9UI_MENU_DISABLED,
                                frame_stats_ui.looping ? "stats loop stop" : "stats loop play");
        context_menu_addCommand(lp, "Start at this frame", "I", 0, "stats loop start");
        context_menu_addCommand(lp, "End at this frame", "O", 0, "stats loop end");
        context_menu_addCommand(lp, "Clear", "Del", frame_stats_ui.haveLoop ? 0 : E9UI_MENU_DISABLED, "stats loop off");
        context_menu_addCommand(lp, "Export video...", NULL, frame_stats_ui.haveLoop ? 0 : E9UI_MENU_DISABLED,
                                "video export loop");
    }
    e9ui_menu_addSeparator(menu);
    context_menu_addCommand(menu, "More detail (slowdowns)", NULL, 0, "stats slowdowns");
    context_menu_addCommand(menu, "List slowdowns in the console", NULL, 0, "stats episodes");
}

int
frame_stats_ui_open(void)
{
    if (frame_stats_ui.open) {
        return 1;
    }
    if (!e9ui || !e9ui->ctx.renderer) {
        return 0;   /* headless */
    }
    frame_stats_ui.host = e9ui_windowCreate(e9ui_window_backend_overlay);
    if (!frame_stats_ui.host) {
        return 0;
    }
    e9ui_component_t *body = (e9ui_component_t *)alloc_calloc(1, sizeof(*body));
    if (!body) {
        e9ui_windowDestroy(frame_stats_ui.host);
        frame_stats_ui.host = NULL;
        return 0;
    }
    body->name = "frame_stats_ui_body";
    body->layout = frame_stats_ui_layout;
    body->render = frame_stats_ui_render;
    body->handleEvent = frame_stats_ui_handleEvent;
    body->dtor = frame_stats_ui_dtor;
    body->focusable = 1;   /* a click gives it the keys: arrows step, I/O mark the loop, Space plays it */
    int winW = e9ui->ctx.winW > 0 ? e9ui->ctx.winW : 1280;
    int winH = e9ui->ctx.winH > 0 ? e9ui->ctx.winH : 800;
    int w = (int)((float)(winW * 2 / 3) * e9ui_theme_layoutScale());   /* wider with large text: the buttons fit */
    if (w > winW) {
        w = winW;
    }
    e9ui_rect_t rect = { (winW - w) / 2, winH / 5, w, winH / 2 };
    e9ui_windowSetMinSize(frame_stats_ui.host, e9ui_scale_px(&e9ui->ctx, 420), e9ui_scale_px(&e9ui->ctx, 280));
    if (!e9ui_windowOpen(frame_stats_ui.host, "FRAME STATISTICS", rect, body, frame_stats_ui_closeRequested, NULL,
                         &e9ui->ctx)) {
        e9ui_windowDestroy(frame_stats_ui.host);
        frame_stats_ui.host = NULL;
        return 0;
    }
    frame_stats_ui.open = 1;
    e9ui_windowSetMenuFiller(frame_stats_ui.host, frame_stats_ui_fillMenu, NULL);
    return 1;
}

void
frame_stats_ui_close(void)
{
    if (!frame_stats_ui.open) {
        return;
    }
    frame_stats_ui.open = 0;
    frame_stats_ui.looping = 0;
    frame_stats_ui.hover = 0;
    frame_stats_ui.drag = FRAME_STATS_UI_DRAG_NONE;
    frame_stats_ui.hoverButton = -1;
    if (frame_stats_ui.host) {
        e9ui_windowDestroy(frame_stats_ui.host);
        frame_stats_ui.host = NULL;
    }
}

int
frame_stats_ui_isOpen(void)
{
    return frame_stats_ui.open;
}

void
frame_stats_ui_setGlass(int on, int percent)
{
    frame_stats_ui.glass = on ? 1 : 0;
    if (percent > 0) {
        frame_stats_ui.glassPercent = percent < 10 ? 10 : (percent > 90 ? 90 : percent);
    }
    if (!frame_stats_ui.glass && frame_stats_ui.host) {
        e9ui_windowSetBackgroundAlpha(frame_stats_ui.host, 255, NULL);
    }
}

int
frame_stats_ui_getGlass(int *percent)
{
    if (percent) {
        *percent = frame_stats_ui.glassPercent;
    }
    return frame_stats_ui.glass;
}

void
frame_stats_ui_persistConfig(FILE *file)
{
    if (file) {
        fprintf(file, "comp.frame_stats_ui.glass=%d\n", frame_stats_ui.glass);
        fprintf(file, "comp.frame_stats_ui.glass_percent=%d\n", frame_stats_ui.glassPercent);
    }
}

int
frame_stats_ui_loadConfigProperty(const char *prop, const char *value)
{
    if (!prop || !value) {
        return 0;
    }
    if (strcmp(prop, "glass") == 0) {
        frame_stats_ui.glass = atoi(value) ? 1 : 0;
        return 1;
    }
    if (strcmp(prop, "glass_percent") == 0) {
        int v = atoi(value);
        frame_stats_ui.glassPercent = v < 10 ? 10 : (v > 90 ? 90 : v);
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* The "Stats" button beside the Amiga picture                              */
/* ------------------------------------------------------------------------ */

static e9ui_component_t *frame_stats_ui_button;
static int frame_stats_ui_buttonState = -1;   /* what the button shows: 1 recording, 0 not */

static void
frame_stats_ui_buttonClicked(e9ui_context_t *ctx, void *user)
{
    (void)ctx;
    (void)user;
    if (frame_stats_ui_isOpen()) {
        frame_stats_ui_close();   /* a recording carries on in the background */
    } else {
        (void)frame_stats_ui_open();   /* recording starts with the window's Record button */
    }
}

e9ui_component_t *
frame_stats_ui_makeButton(e9ui_component_t *focusTarget)
{
    frame_stats_ui_button = e9ui_button_make("Stats", frame_stats_ui_buttonClicked, NULL);
    frame_stats_ui_buttonState = -1;
    if (frame_stats_ui_button) {
        e9ui_button_setLargestLabel(frame_stats_ui_button, "Stats REC");
        e9ui_setFocusTarget(frame_stats_ui_button, focusTarget);
        frame_stats_ui_refreshButton();
    }
    return frame_stats_ui_button;
}

void
frame_stats_ui_refreshButton(void)
{
    if (!frame_stats_ui_button) {
        return;
    }
    int recording = frame_stats_isRecording() ? 1 : 0;
    if (recording == frame_stats_ui_buttonState) {
        return;
    }
    frame_stats_ui_buttonState = recording;
    if (recording) {
        /* blinks while recording, also with the window closed: recording slows emulation */
        e9ui_button_setLabel(frame_stats_ui_button, "Stats REC");
        e9ui_button_setTheme(frame_stats_ui_button, e9ui_theme_button_preset_red());
        e9ui_button_setGlowPulse(frame_stats_ui_button, 1);
        e9ui_setTooltip(frame_stats_ui_button, "Frame statistics are recording (emulation runs slower). "
                                               "Click to show or hide the chart; Pause in the chart stops recording.");
    } else {
        e9ui_button_setLabel(frame_stats_ui_button, "Stats");
        e9ui_button_clearTheme(frame_stats_ui_button);
        e9ui_button_setGlowPulse(frame_stats_ui_button, 0);
        e9ui_setTooltip(frame_stats_ui_button, "Show or hide the frame statistics chart (Record in the chart starts recording).");
    }
}

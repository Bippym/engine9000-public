/*
 * Frame statistics chart window (see frame_stats_ui.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "frame_stats_ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "alloc.h"
#include "debugger.h"
#include "e9ui.h"
#include "e9ui_text_cache.h"
#include "e9ui_window.h"
#include "frame_stats.h"
#include "libretro_host.h"
#include "state_buffer.h"
#include "time_travel.h"

#define FRAME_STATS_UI_MAX_COLUMNS 4096
#define FRAME_STATS_UI_FPS_SERIES (-1)

typedef struct {
    int owner;              /* FRAME_STATS_* slot owner, or FRAME_STATS_UI_FPS_SERIES */
    const char *name;
    SDL_Color color;
    int visible;
} frame_stats_ui_series_t;

static frame_stats_ui_series_t frame_stats_ui_series[] = {
    { FRAME_STATS_UI_FPS_SERIES, "game fps", { 245, 245, 245, 255 }, 1 },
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

static struct {
    e9ui_window_t *host;
    int open;
    SDL_Rect plot;                                  /* chart area of the last render */
    SDL_Rect legend[FRAME_STATS_UI_SERIES];         /* legend entries of the last render */
    uint64_t lo, hi;                                /* frames spanned by the last render */
    int canSeek;
    int hover;
    int dragging;
    int mouseX;
    int mouseY;
} frame_stats_ui;

/* ------------------------------------------------------------------------ */

static TTF_Font *
frame_stats_ui_font(e9ui_context_t *ctx)
{
    return e9ui->theme.text.source ? e9ui->theme.text.source : ctx->font;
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

/* The frames the chart spans: the history when there is one (so clicking can seek), else the
 * statistics themselves. */
static int
frame_stats_ui_range(uint64_t *lo, uint64_t *hi, int *canSeek)
{
    state_buffer_info_t info;
    state_buffer_getInfo(&info);
    uint64_t slo = 0, shi = 0;
    int haveStats = frame_stats_range(&slo, &shi);
    if (!info.rollingPaused && info.count >= 2 && info.newestFrameNo > info.oldestFrameNo) {
        *lo = info.oldestFrameNo;
        *hi = info.newestFrameNo;
        if (haveStats && slo > *lo && slo < *hi) {
            *lo = slo;   /* start where the statistics start */
        }
        *canSeek = 1;
        return 1;
    }
    *canSeek = 0;
    if (!haveStats || shi <= slo) {
        return 0;
    }
    *lo = slo;
    *hi = shi;
    return 1;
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
        int tw = 0, tth = 0;
        SDL_Texture *tex = e9ui_text_cache_getText(ctx->renderer, frame_stats_ui_font(ctx), s->name,
                                                   (SDL_Color){ 220, 220, 220, 255 }, &tw, &tth);
        (void)tex;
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

static void
frame_stats_ui_thickLine(SDL_Renderer *r, int x0, int y0, int x1, int y1)
{
    SDL_RenderDrawLine(r, x0, y0, x1, y1);
    SDL_RenderDrawLine(r, x0, y0 + 1, x1, y1 + 1);
}

static void
frame_stats_ui_render(e9ui_component_t *self, e9ui_context_t *ctx)
{
    SDL_Renderer *r = ctx->renderer;
    SDL_Rect area = { self->bounds.x, self->bounds.y, self->bounds.w, self->bounds.h };
    SDL_BlendMode prevBlend;
    SDL_GetRenderDrawBlendMode(r, &prevBlend);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, 22, 22, 26, 255);
    SDL_RenderFillRect(r, &area);

    int th = frame_stats_ui_textHeight(ctx);
    int pad = e9ui_scale_px(ctx, 8);
    SDL_Color axis = { 200, 200, 200, 255 };
    SDL_Color dim = { 140, 140, 140, 255 };

    /* legend across the top */
    SDL_Rect legendArea = { area.x + pad, area.y + pad, area.w - 2 * pad, th };
    int legendBottom = area.y + pad + th;
    frame_stats_ui_drawLegend(ctx, legendArea, &legendBottom);

    int left = e9ui_scale_px(ctx, 48);
    int right = e9ui_scale_px(ctx, 48);
    SDL_Rect plot = { area.x + left, legendBottom + pad + th + pad / 2, area.w - left - right, 0 };
    plot.h = area.y + area.h - plot.y - th - pad * 2;
    frame_stats_ui.plot = plot;
    frame_stats_ui.plot.w = 0;
    if (plot.w < 40 || plot.h < 40) {
        SDL_SetRenderDrawBlendMode(r, prevBlend);
        return;
    }
    if (plot.w > FRAME_STATS_UI_MAX_COLUMNS) {
        plot.w = FRAME_STATS_UI_MAX_COLUMNS;
    }

    uint64_t lo = 0, hi = 0;
    int canSeek = 0;
    if (!frame_stats_isEnabled() && !frame_stats_range(&lo, &hi)) {
        frame_stats_ui_text(ctx, "statistics are off: type \"stats on\" in the console, then run",
                            plot.x, plot.y, dim, 0);
        SDL_SetRenderDrawBlendMode(r, prevBlend);
        return;
    }
    if (!frame_stats_ui_range(&lo, &hi, &canSeek)) {
        frame_stats_ui_text(ctx, "recording: run some frames", plot.x, plot.y, dim, 0);
        SDL_SetRenderDrawBlendMode(r, prevBlend);
        return;
    }
    frame_stats_ui.plot = plot;
    frame_stats_ui.lo = lo;
    frame_stats_ui.hi = hi;
    frame_stats_ui.canSeek = canSeek;
    uint64_t span = hi - lo + 1;
    double videoFps = frame_stats_ui_videoFps();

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
    uint64_t step = frame_stats_ui_niceStep(span, plot.w / e9ui_scale_px(ctx, 70) > 1 ? plot.w / e9ui_scale_px(ctx, 70) : 2);
    for (uint64_t f = (lo + step - 1) / step * step; f <= hi; f += step) {
        int x = plot.x + (int)((double)(f - lo) * (double)plot.w / (double)span);
        SDL_SetRenderDrawColor(r, 255, 255, 255, 30);
        SDL_RenderDrawLine(r, x, plot.y, x, plot.y + plot.h);
        char label[32];
        snprintf(label, sizeof(label), "%llu", (unsigned long long)f);
        int tw = 0, tth = 0;
        e9ui_text_cache_getText(r, frame_stats_ui_font(ctx), label, axis, &tw, &tth);
        frame_stats_ui_text(ctx, label, x - tw / 2, plot.y + plot.h + pad / 2, axis, 0);
    }
    frame_stats_ui_text(ctx, "bus use %", area.x + pad, plot.y - th - pad / 2, dim, 0);
    frame_stats_ui_text(ctx, "game fps", area.x + area.w - pad, plot.y - th - pad / 2, dim, 1);

    /* sample the statistics: one value per series per pixel column */
    static double share[FRAME_STATS_UI_SERIES][FRAME_STATS_UI_MAX_COLUMNS];
    static double total[FRAME_STATS_UI_MAX_COLUMNS];
    static double fps[FRAME_STATS_UI_MAX_COLUMNS];
    static int fpsCount[FRAME_STATS_UI_MAX_COLUMNS];
    int w = plot.w;
    for (int i = 0; i < FRAME_STATS_UI_SERIES; ++i) {
        memset(share[i], 0, (size_t)w * sizeof(double));
    }
    memset(total, 0, (size_t)w * sizeof(double));
    for (int c = 0; c < w; ++c) {
        fps[c] = 0.0;
        fpsCount[c] = 0;
    }
    int window = (int)(videoFps / 2.0 + 0.5);
    if (window < 1) {
        window = 1;
    }
    if (window > 64) {
        window = 64;
    }
    unsigned char ring[64];
    int ringLen = 0, ringPos = 0, ringFlips = 0;
    for (uint64_t f = lo; f <= hi; ++f) {
        const frame_stats_record_t *rec = frame_stats_get(f);
        if (!rec) {
            ringLen = ringPos = ringFlips = 0;   /* a gap: start the average again */
            continue;
        }
        int c = (int)((double)(f - lo) * (double)w / (double)span);
        if (c >= w) {
            c = w - 1;
        }
        if (rec->slotTotal) {
            for (int i = 0; i < FRAME_STATS_UI_SERIES; ++i) {
                if (frame_stats_ui_series[i].owner >= 0) {
                    share[i][c] += rec->slots[frame_stats_ui_series[i].owner];
                }
            }
            total[c] += rec->slotTotal;
        }
        if (ringLen == window) {
            ringFlips -= ring[ringPos];
        } else {
            ringLen++;
        }
        ring[ringPos] = rec->flip ? 1 : 0;
        ringFlips += ring[ringPos];
        ringPos = (ringPos + 1) % window;
        if (ringLen == window) {
            fps[c] += (double)ringFlips * videoFps / (double)window;
            fpsCount[c]++;
        }
    }
    for (int c = 0; c < w; ++c) {
        fps[c] = fpsCount[c] ? fps[c] / (double)fpsCount[c] : -1.0;
    }

    /* the lines (markers too when there is room for them) */
    SDL_RenderSetClipRect(r, &plot);
    int markers = span * 6 <= (uint64_t)w;
    for (int i = FRAME_STATS_UI_SERIES - 1; i >= 0; --i) {
        frame_stats_ui_series_t *s = &frame_stats_ui_series[i];
        if (!s->visible) {
            continue;
        }
        SDL_SetRenderDrawColor(r, s->color.r, s->color.g, s->color.b, 255);
        int prevX = -1, prevY = -1;
        for (int c = 0; c < w; ++c) {
            double v;
            if (s->owner == FRAME_STATS_UI_FPS_SERIES) {
                if (fps[c] < 0.0) {
                    continue;
                }
                v = fps[c] / videoFps;
            } else {
                if (total[c] <= 0.0) {
                    continue;
                }
                v = share[i][c] / total[c];
            }
            if (v > 1.0) {
                v = 1.0;
            }
            int x = plot.x + c;
            int y = plot.y + plot.h - 1 - (int)(v * (double)(plot.h - 2));
            if (prevX >= 0) {
                frame_stats_ui_thickLine(r, prevX, prevY, x, y);
            }
            if (markers) {
                SDL_Rect m = { x - 2, y - 2, 5, 5 };
                SDL_RenderFillRect(r, &m);
            }
            prevX = x;
            prevY = y;
        }
    }
    /* now, and the cursor */
    uint64_t now = debugger.frameCounter;
    if (now >= lo && now <= hi) {
        int x = plot.x + (int)((double)(now - lo) * (double)w / (double)span);
        SDL_SetRenderDrawColor(r, 80, 230, 255, 255);
        SDL_RenderDrawLine(r, x, plot.y, x, plot.y + plot.h - 1);
    }
    SDL_RenderSetClipRect(r, NULL);
    SDL_SetRenderDrawColor(r, 255, 255, 255, 90);
    SDL_Rect frame = { plot.x, plot.y, plot.w, plot.h };
    SDL_RenderDrawRect(r, &frame);

    if (frame_stats_ui.hover || frame_stats_ui.dragging) {
        int mx = frame_stats_ui.mouseX;
        SDL_SetRenderDrawColor(r, 255, 255, 255, 150);
        SDL_RenderDrawLine(r, mx, plot.y, mx, plot.y + plot.h - 1);
        uint64_t f = lo + (uint64_t)((double)(mx - plot.x) * (double)span / (double)w);
        const frame_stats_record_t *rec = frame_stats_get(f);
        char text[320];
        int n = snprintf(text, sizeof(text), "frame %llu", (unsigned long long)f);
        int c = mx - plot.x;
        if (c >= 0 && c < w && fps[c] > 0.0) {
            n += snprintf(text + n, sizeof(text) - (size_t)n, "   game %.1f fps", fps[c]);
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
            snprintf(text + n, sizeof(text) - (size_t)n, "   (not recorded)");
        }
        e9ui_drawTooltip(ctx, text, mx, plot.y);
    }
    SDL_SetRenderDrawBlendMode(r, prevBlend);
}

static void
frame_stats_ui_seekTo(int x)
{
    SDL_Rect p = frame_stats_ui.plot;
    if (!frame_stats_ui.canSeek || p.w <= 0) {
        return;
    }
    if (x < p.x) {
        x = p.x;
    }
    if (x >= p.x + p.w) {
        x = p.x + p.w - 1;
    }
    uint64_t span = frame_stats_ui.hi - frame_stats_ui.lo + 1;
    uint64_t f = frame_stats_ui.lo + (uint64_t)((double)(x - p.x) * (double)span / (double)p.w);
    uint64_t restored = 0;
    (void)time_travel_seek(f, &restored);
}

static int
frame_stats_ui_handleEvent(e9ui_component_t *self, e9ui_context_t *ctx, const e9ui_event_t *ev)
{
    (void)self;
    (void)ctx;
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
    int inPlot = p.w > 0 && SDL_PointInRect(&pt, &p);
    frame_stats_ui.hover = inPlot;
    frame_stats_ui.mouseX = p.w > 0 ? (x < p.x ? p.x : (x >= p.x + p.w ? p.x + p.w - 1 : x)) : x;
    frame_stats_ui.mouseY = y;
    if (ev->type == SDL_MOUSEBUTTONDOWN && ev->button.button == SDL_BUTTON_LEFT) {
        for (int i = 0; i < FRAME_STATS_UI_SERIES; ++i) {
            if (SDL_PointInRect(&pt, &frame_stats_ui.legend[i])) {
                frame_stats_ui_series[i].visible = !frame_stats_ui_series[i].visible;
                return 1;
            }
        }
        if (inPlot) {
            frame_stats_ui.dragging = 1;
            frame_stats_ui_seekTo(x);
            return 1;
        }
        return 0;
    }
    if (ev->type == SDL_MOUSEMOTION && frame_stats_ui.dragging) {
        frame_stats_ui_seekTo(x);
        return 1;
    }
    if (ev->type == SDL_MOUSEBUTTONUP && ev->button.button == SDL_BUTTON_LEFT && frame_stats_ui.dragging) {
        frame_stats_ui.dragging = 0;
        return 1;
    }
    return inPlot;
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
    int winW = e9ui->ctx.winW > 0 ? e9ui->ctx.winW : 1280;
    int winH = e9ui->ctx.winH > 0 ? e9ui->ctx.winH : 800;
    e9ui_rect_t rect = { winW / 6, winH / 5, winW * 2 / 3, winH / 2 };
    e9ui_windowSetMinSize(frame_stats_ui.host, e9ui_scale_px(&e9ui->ctx, 360), e9ui_scale_px(&e9ui->ctx, 220));
    if (!e9ui_windowOpen(frame_stats_ui.host, "FRAME STATISTICS", rect, body, frame_stats_ui_closeRequested, NULL,
                         &e9ui->ctx)) {
        e9ui_windowDestroy(frame_stats_ui.host);
        frame_stats_ui.host = NULL;
        return 0;
    }
    frame_stats_ui.open = 1;
    return 1;
}

void
frame_stats_ui_close(void)
{
    if (!frame_stats_ui.open) {
        return;
    }
    frame_stats_ui.open = 0;
    frame_stats_ui.hover = 0;
    frame_stats_ui.dragging = 0;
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

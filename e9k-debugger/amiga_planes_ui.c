/*
 * The Amiga PLANES window (see amiga_planes_ui.h). Plane pictures go into one streaming texture each per new frame;
 * the cards and the blit list are drawn from the kept frame, so a paused machine (or Pause) shows its last frame.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "context_menu.h"
#include "e9ui_menu.h"
#include "alloc.h"
#include "amiga_blit_info.h"
#include "amiga_blittervis.h"
#include "amiga_custom_ui.h"
#include "amiga_planes_ui.h"
#include "config.h"
#include "console_cmd.h"
#include "debug.h"
#include "debugger.h"
#include "e9ui.h"
#include "e9ui_text_cache.h"
#include "libretro_host.h"
#include "libretro_host_amiga_planes.h"
#include "memory.h"
#include "module.h"
#include "source_pane.h"
#include "target.h"
#include "ui.h"

#define AMIGA_PLANES_UI_MIN_WIDTH 480
#define AMIGA_PLANES_UI_MIN_HEIGHT 320
#define AMIGA_PLANES_UI_PANEL_ID "w_planes"
#define AMIGA_PLANES_UI_MAX_BUTTONS 40
#define AMIGA_PLANES_UI_PIX_W 2048

enum {
    AMIGA_PLANES_UI_TAB_PLANES = 0,
    AMIGA_PLANES_UI_TAB_BLITS = 1,
};

enum {
    AMIGA_PLANES_UI_BTN_TAB = 1,         /* value: the tab */
    AMIGA_PLANES_UI_BTN_ZOOM,            /* value: 0 fit, else the factor */
    AMIGA_PLANES_UI_BTN_PAUSE,
    AMIGA_PLANES_UI_BTN_OUTLINE,
    AMIGA_PLANES_UI_BTN_DOCK,
    AMIGA_PLANES_UI_BTN_PLANE,           /* value: the plane (0-7) */
    AMIGA_PLANES_UI_BTN_BLITVIS,
    AMIGA_PLANES_UI_BTN_BYCALLER,
};

typedef struct amiga_planes_ui_button {
    SDL_Rect rect;
    int action;
    int value;
} amiga_planes_ui_button_t;

typedef struct amiga_planes_ui_pic {
    SDL_Rect rect;          /* on screen */
    int plane;
    float scale;
} amiga_planes_ui_pic_t;

typedef struct amiga_planes_ui_row {
    SDL_Rect rect;
    int caller;
} amiga_planes_ui_row_t;

typedef struct amiga_planes_ui_state {
    e9ui_window_state_t windowState;
    e9ui_component_t *body;
    int tab;
    int zoom;               /* 0 fit, 1 or 2 */
    int paused;
    int outline;
    libretro_host_amiga_planes_t *pl;
    int hasPlanes;
    libretro_host_amiga_blits_t *bl;
    int hasBlits;
    uint64_t texFrameNo;
    int texValid;
    SDL_Renderer *texRenderer;
    SDL_Texture *tex[LIBRETRO_HOST_AMIGA_PLANES_MAX];
    int texW[LIBRETRO_HOST_AMIGA_PLANES_MAX];
    int texH[LIBRETRO_HOST_AMIGA_PLANES_MAX];
    int texEnabled[LIBRETRO_HOST_AMIGA_PLANES_MAX];
    int scrollY;
    int contentH;
    int viewH;
    SDL_Rect vTrack;
    int dragging;
    int hoverCaller;        /* the Blits row under the mouse, -1 none */
    int highlightOn;        /* the blitter visualiser is showing hoverCaller alone */
    int turnedBlitVisOn;    /* this window turned the visualiser on (and turns it off on close) */
    amiga_planes_ui_button_t buttons[AMIGA_PLANES_UI_MAX_BUTTONS];
    int buttonCount;
    amiga_planes_ui_pic_t pics[LIBRETRO_HOST_AMIGA_PLANES_MAX];
    int picCount;
    amiga_planes_ui_row_t rows[LIBRETRO_HOST_AMIGA_BLITS_CALLERS_MAX];
    int rowCount;
    char message[300];
    uint64_t messageFrame;
    char tip[600];
} amiga_planes_ui_state_t;

static amiga_planes_ui_state_t amiga_planes_ui = {
    .windowState.winX = E9UI_WINDOW_COORD_UNSET,
    .windowState.winY = E9UI_WINDOW_COORD_UNSET,
    .windowState.openMinWidthPx = AMIGA_PLANES_UI_MIN_WIDTH,
    .windowState.openMinHeightPx = AMIGA_PLANES_UI_MIN_HEIGHT,
    .windowState.openCenterWhenNoSaved = 1,
    .outline = 1,
    .hoverCaller = -1,
};

static void
amiga_planes_ui_fill(SDL_Renderer *r, int x, int y, int w, int h, Uint8 cr, Uint8 cg, Uint8 cb)
{
    SDL_SetRenderDrawColor(r, cr, cg, cb, 255);
    SDL_Rect rc = { x, y, w, h };
    SDL_RenderFillRect(r, &rc);
}

static int
amiga_planes_ui_textWidth(e9ui_context_t *ctx, TTF_Font *font, const char *text)
{
    int tw = 0;
    int th = 0;
    if (!text || !text[0] || !e9ui_text_cache_getText(ctx->renderer, font, text, (SDL_Color){ 255, 255, 255, 255 },
                                                       &tw, &th)) {
        return 0;
    }
    return tw;
}

static int
amiga_planes_ui_text(e9ui_context_t *ctx, TTF_Font *font, int x, int y, int maxW, const char *text, SDL_Color col)
{
    if (!text || !text[0] || maxW <= 0) {
        return 0;
    }
    int tw = 0;
    int th = 0;
    SDL_Texture *tex = e9ui_text_cache_getText(ctx->renderer, font, text, col, &tw, &th);
    if (!tex) {
        return 0;
    }
    SDL_Rect src = { 0, 0, tw < maxW ? tw : maxW, th };
    SDL_Rect dst = { x, y, src.w, th };
    SDL_RenderCopy(ctx->renderer, tex, &src, &dst);
    return src.w;
}

static int
amiga_planes_ui_button(e9ui_context_t *ctx, TTF_Font *font, int x, int y, const char *label, int active, int action,
                       int value)
{
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    int padX = e9ui_scale_px(ctx, 6);
    int w = amiga_planes_ui_textWidth(ctx, font, label) + padX * 2;
    int h = TTF_FontHeight(font) + e9ui_scale_px(ctx, 2);
    SDL_Point mp = { ctx->mouseX, ctx->mouseY };
    SDL_Rect rc = { x, y, w, h };
    int hover = SDL_PointInRect(&mp, &rc);
    amiga_planes_ui_fill(ctx->renderer, x, y, w, h, active ? 70 : (hover ? 52 : 36), active ? 86 : (hover ? 56 : 38),
                         active ? 130 : (hover ? 66 : 46));
    SDL_Color col = active ? (SDL_Color){ 255, 255, 255, 255 } : (SDL_Color){ 200, 204, 212, 255 };
    amiga_planes_ui_text(ctx, font, x + padX, y + e9ui_scale_px(ctx, 1), w, label, col);
    if (st->buttonCount < AMIGA_PLANES_UI_MAX_BUTTONS) {
        st->buttons[st->buttonCount++] = (amiga_planes_ui_button_t){ rc, action, value };
    }
    return w;
}

static void
amiga_planes_ui_drawScrollbar(SDL_Renderer *r, SDL_Rect track, int content, int view, int scroll)
{
    if (content <= view || track.h <= 0) {
        return;
    }
    amiga_planes_ui_fill(r, track.x, track.y, track.w, track.h, 22, 22, 28);
    int thumb = (int)((long long)track.h * view / content);
    thumb = thumb < 20 ? 20 : thumb;
    int pos = (int)((long long)(track.h - thumb) * scroll / (content - view));
    amiga_planes_ui_fill(r, track.x + 1, track.y + pos, track.w - 2, thumb, 90, 94, 108);
}

static int
amiga_planes_ui_isDocked(void)
{
    for (int i = 0; i < ui_layoutPanelCount(); i++) {
        ui_layout_panel_t p;
        if (ui_layoutPanel(i, &p) && p.id && strcmp(p.id, AMIGA_PLANES_UI_PANEL_ID) == 0) {
            return p.docked && !p.floating;
        }
    }
    return 0;
}

static void
amiga_planes_ui_dockToggle(void)
{
    char a0[] = "layout";
    char a1[8];
    char a2[] = AMIGA_PLANES_UI_PANEL_ID;
    snprintf(a1, sizeof(a1), "%s", amiga_planes_ui_isDocked() ? "float" : "dock");
    char *argv[3] = { a0, a1, a2 };
    char err[256];
    if (!ui_layoutRun(3, argv, err, sizeof(err))) {
        debug_error("planes: %s", err);
    }
}

static void
amiga_planes_ui_describe(uint32_t addr, int copper, char *out, size_t cap)
{
    char sym[128];
    if (copper) {
        snprintf(out, cap, "copper $%06X", (unsigned)addr);
    } else if (module_describeAddr(addr, sym, (int)sizeof(sym))) {
        snprintf(out, cap, "%s ($%06X)", sym, (unsigned)addr);
    } else {
        snprintf(out, cap, "$%06X", (unsigned)addr);
    }
}

/* Only plane p drawn; when it already is the only one, all of them. */
static void
amiga_planes_ui_solo(int p)
{
    int onlyThis = amiga_custom_ui_getBitplaneEnabled(p);
    for (int k = 0; k < LIBRETRO_HOST_AMIGA_PLANES_MAX; k++) {
        if (k != p && amiga_custom_ui_getBitplaneEnabled(k)) {
            onlyThis = 0;
        }
    }
    for (int k = 0; k < LIBRETRO_HOST_AMIGA_PLANES_MAX; k++) {
        amiga_custom_ui_setBitplaneEnabled(k, onlyThis ? 1 : k == p);
    }
    amiga_planes_ui.texValid = 0;
}

static void
amiga_planes_ui_setHighlight(int caller)
{
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    if (caller >= 0 && st->hasBlits && caller < st->bl->callerCount) {
        const libretro_host_amiga_blit_caller_t *c = &st->bl->callers[caller];
        amiga_blittervis_setHighlightCaller(c->addr, c->copper, 1);
        st->highlightOn = 1;
    } else if (st->highlightOn) {
        amiga_blittervis_setHighlightCaller(0, 0, 0);
        st->highlightOn = 0;
    }
}

/* The plane pictures for the kept frame, one texture a plane. */
static void
amiga_planes_ui_buildTextures(e9ui_context_t *ctx)
{
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    if (st->texRenderer != ctx->renderer) {
        for (int p = 0; p < LIBRETRO_HOST_AMIGA_PLANES_MAX; p++) {
            st->tex[p] = NULL;       /* owned by the old renderer, gone with it */
            st->texW[p] = st->texH[p] = 0;
        }
        st->texRenderer = ctx->renderer;
        st->texValid = 0;
    }
    for (int p = 0; p < LIBRETRO_HOST_AMIGA_PLANES_MAX; p++) {
        if (st->texEnabled[p] != amiga_custom_ui_getBitplaneEnabled(p)) {
            st->texValid = 0;
        }
    }
    if (st->texValid && st->texFrameNo == st->pl->frameNo) {
        return;
    }
    static uint8_t pix[AMIGA_PLANES_UI_PIX_W * LIBRETRO_HOST_AMIGA_PLANES_MAX_LINES];
    static uint32_t argb[AMIGA_PLANES_UI_PIX_W * LIBRETRO_HOST_AMIGA_PLANES_MAX_LINES];
    for (int p = 0; p < LIBRETRO_HOST_AMIGA_PLANES_MAX; p++) {
        int h = 0;
        int w = libretro_host_amiga_planesPixels(st->pl, p, pix, AMIGA_PLANES_UI_PIX_W,
                                                 LIBRETRO_HOST_AMIGA_PLANES_MAX_LINES, &h);
        st->texEnabled[p] = amiga_custom_ui_getBitplaneEnabled(p);
        if (w <= 0 || h <= 0) {
            st->texW[p] = st->texH[p] = 0;
            continue;
        }
        if (!st->tex[p] || st->texW[p] != w || st->texH[p] != h) {
            if (st->tex[p]) {
                SDL_DestroyTexture(st->tex[p]);
            }
            st->tex[p] = SDL_CreateTexture(ctx->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, w, h);
            if (!st->tex[p]) {
                st->texW[p] = st->texH[p] = 0;
                continue;
            }
            st->texW[p] = w;
            st->texH[p] = h;
        }
        uint32_t on = st->texEnabled[p] ? 0xFFE6E8F0u : 0xFF9A5050u;
        uint32_t off = st->texEnabled[p] ? 0xFF16161Cu : 0xFF201418u;
        for (int i = 0; i < w * h; i++) {
            argb[i] = pix[i] ? on : off;
        }
        SDL_UpdateTexture(st->tex[p], NULL, argb, w * (int)sizeof(uint32_t));
    }
    st->texFrameNo = st->pl->frameNo;
    st->texValid = 1;
}

static void
amiga_planes_ui_header(const libretro_host_amiga_planes_t *pl, char *l1, size_t c1, char *l2, size_t c2)
{
    char mode[96];
    libretro_host_amiga_planesModeText(pl, mode, sizeof(mode));
    if (pl->aga) {
        snprintf(l1, c1, "frame %llu   %s   BPLCON0 $%04X  BPLCON1 $%04X (scroll PF1 %d, PF2 %d)  BPLCON2 $%04X  "
                 "BPLCON3 $%04X  BPLCON4 $%04X  FMODE $%04X",
                 (unsigned long long)pl->frameNo, mode, (unsigned)pl->bplcon0, (unsigned)pl->bplcon1, pl->pf1Scroll,
                 pl->pf2Scroll, (unsigned)pl->bplcon2, (unsigned)pl->bplcon3, (unsigned)pl->bplcon4,
                 (unsigned)pl->fmode);
    } else {
        snprintf(l1, c1, "frame %llu   %s   BPLCON0 $%04X  BPLCON1 $%04X (scroll PF1 %d, PF2 %d)  BPLCON2 $%04X",
                 (unsigned long long)pl->frameNo, mode, (unsigned)pl->bplcon0, (unsigned)pl->bplcon1, pl->pf1Scroll,
                 pl->pf2Scroll, (unsigned)pl->bplcon2);
    }
    char fetched[48];
    if (pl->fetchFirst >= 0) {
        snprintf(fetched, sizeof(fetched), "fetched on lines %d-%d", pl->fetchFirst, pl->fetchLast);
    } else {
        snprintf(fetched, sizeof(fetched), "nothing fetched");
    }
    snprintf(l2, c2, "BPL1MOD %d  BPL2MOD %d   DDF $%02X-$%02X   DIW $%04X-$%04X (x $%X-$%X, y $%X-$%X)   %s",
             (int)(int16_t)pl->bpl1mod, (int)(int16_t)pl->bpl2mod, (unsigned)pl->ddfstrt, (unsigned)pl->ddfstop,
             (unsigned)pl->diwstrt, (unsigned)pl->diwstop, (unsigned)pl->diwHStart, (unsigned)pl->diwHStop,
             (unsigned)pl->diwVStart, (unsigned)pl->diwVStop, fetched);
}

static void
amiga_planes_ui_planeLine(const libretro_host_amiga_planes_t *pl, int p, char *out, size_t cap)
{
    const libretro_host_amiga_plane_t *pi = &pl->plane[p];
    size_t n = (size_t)snprintf(out, cap, "%d bytes a line, modulo %d, lines %d-%d", pi->bytesPerLine, pi->modulo,
                                pi->firstLine, pi->lastLine);
    if (pi->jumpCount && n < cap) {
        n += (size_t)snprintf(out + n, cap - n, ", pointer jumps at line%s", pi->jumpCount > 1 ? "s" : "");
        int shown = pi->jumpCount < LIBRETRO_HOST_AMIGA_PLANES_MAX_JUMPS ? pi->jumpCount
                                                                          : LIBRETRO_HOST_AMIGA_PLANES_MAX_JUMPS;
        for (int k = 0; k < shown && k < 6 && n < cap; k++) {
            n += (size_t)snprintf(out + n, cap - n, " %d", pi->jumpLine[k]);
        }
        if (pi->jumpCount > 6 && n < cap) {
            snprintf(out + n, cap - n, " ... (%d)", pi->jumpCount);
        }
    }
}

static void
amiga_planes_ui_restoreClip(SDL_Renderer *r, int hadClip, const SDL_Rect *prevClip)
{
    if (hadClip) {
        SDL_RenderSetClipRect(r, prevClip);
    } else {
        SDL_RenderSetClipRect(r, NULL);
    }
}

static void
amiga_planes_ui_renderPlanes(e9ui_context_t *ctx, TTF_Font *font, e9ui_rect_t b, int top)
{
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    SDL_Renderer *r = ctx->renderer;
    SDL_Color fg = { 220, 220, 228, 255 };
    SDL_Color dim = { 140, 146, 156, 255 };
    int lineH = TTF_FontHeight(font);
    int pad = e9ui_scale_px(ctx, 8);
    int sbW = e9ui_scale_px(ctx, 10);
    const libretro_host_amiga_planes_t *pl = st->pl;
    int shown[LIBRETRO_HOST_AMIGA_PLANES_MAX];
    int n = 0;
    for (int p = 0; p < LIBRETRO_HOST_AMIGA_PLANES_MAX; p++) {
        if (pl->plane[p].lines || p < pl->planeCount) {
            shown[n++] = p;
        }
    }
    if (!n) {
        amiga_planes_ui_text(ctx, font, b.x + pad, top, b.w - 2 * pad, "No bitplanes were fetched this frame.", fg);
        st->contentH = 0;
        return;
    }
    amiga_planes_ui_buildTextures(ctx);
    int viewW = b.w - 2 * pad - sbW;
    int maxTexW = 0;
    int maxTexH = 0;
    for (int k = 0; k < n; k++) {
        maxTexW = st->texW[shown[k]] > maxTexW ? st->texW[shown[k]] : maxTexW;
        maxTexH = st->texH[shown[k]] > maxTexH ? st->texH[shown[k]] : maxTexH;
    }
    maxTexW = maxTexW ? maxTexW : 320;
    maxTexH = maxTexH ? maxTexH : 200;
    int cols;
    float scale;
    if (st->zoom == 0) {
        cols = viewW > 1100 ? 3 : (viewW > 640 ? 2 : 1);
        if (cols > n) {
            cols = n;
        }
        int colW = (viewW - (cols - 1) * pad) / cols;
        scale = (float)colW / (float)maxTexW;
    } else {
        scale = (float)st->zoom;
        int colW = (int)(maxTexW * scale);
        cols = (viewW + pad) / (colW + pad);
        cols = cols < 1 ? 1 : cols;
    }
    int colW = (viewW - (cols - 1) * pad) / cols;
    int picH = (int)(maxTexH * scale);
    int cardH = lineH * 2 + e9ui_scale_px(ctx, 4) + picH + pad;
    int rowsN = (n + cols - 1) / cols;
    st->contentH = rowsN * cardH;
    st->viewH = b.y + b.h - top - pad;
    int maxScroll = st->contentH - st->viewH;
    st->scrollY = st->scrollY > maxScroll ? maxScroll : st->scrollY;
    st->scrollY = st->scrollY < 0 ? 0 : st->scrollY;
    SDL_Rect listClip = { b.x, top, b.w - sbW, st->viewH };
    SDL_RenderSetClipRect(r, &listClip);
    st->picCount = 0;
    SDL_Point mp = { ctx->mouseX, ctx->mouseY };
    for (int k = 0; k < n; k++) {
        int p = shown[k];
        const libretro_host_amiga_plane_t *pi = &pl->plane[p];
        int cx = b.x + pad + (k % cols) * (colW + pad);
        int cy = top + (k / cols) * cardH - st->scrollY;
        if (cy + cardH < top || cy > top + st->viewH) {
            continue;
        }
        int enabled = amiga_custom_ui_getBitplaneEnabled(p);
        int bx = cx;
        bx += amiga_planes_ui_button(ctx, font, bx, cy, enabled ? "on" : "off", enabled, AMIGA_PLANES_UI_BTN_PLANE, p) +
              e9ui_scale_px(ctx, 6);
        char title[200];
        char where[160];
        if (pi->lines) {
            amiga_planes_ui_describe(pi->firstPtr, 0, where, sizeof(where));
            snprintf(title, sizeof(title), "BPL%d  %s", p + 1, where);
        } else {
            snprintf(title, sizeof(title), "BPL%d  not fetched", p + 1);
        }
        amiga_planes_ui_text(ctx, font, bx, cy + e9ui_scale_px(ctx, 1), cx + colW - bx, title, enabled ? fg : dim);
        if (pi->lines) {
            char line[200];
            amiga_planes_ui_planeLine(pl, p, line, sizeof(line));
            amiga_planes_ui_text(ctx, font, cx, cy + lineH + e9ui_scale_px(ctx, 2), colW, line, dim);
        }
        int py = cy + lineH * 2 + e9ui_scale_px(ctx, 4);
        if (st->tex[p] && st->texW[p] > 0) {
            int dw = (int)(st->texW[p] * scale);
            int dh = (int)(st->texH[p] * scale);
            SDL_Rect dst = { cx, py, dw, dh };
            SDL_RenderCopy(r, st->tex[p], NULL, &dst);
            SDL_SetRenderDrawColor(r, SDL_PointInRect(&mp, &dst) ? 255 : 60, SDL_PointInRect(&mp, &dst) ? 210 : 64,
                                   SDL_PointInRect(&mp, &dst) ? 90 : 76, 255);
            SDL_Rect frame = { dst.x - 1, dst.y - 1, dst.w + 2, dst.h + 2 };
            SDL_RenderDrawRect(r, &frame);
            if (st->picCount < LIBRETRO_HOST_AMIGA_PLANES_MAX) {
                st->pics[st->picCount++] = (amiga_planes_ui_pic_t){ dst, p, scale };
            }
        }
    }
    SDL_Rect fullClip = { b.x, b.y, b.w, b.h };
    SDL_RenderSetClipRect(r, &fullClip);
    st->vTrack = (SDL_Rect){ b.x + b.w - sbW, top, sbW, st->viewH };
    amiga_planes_ui_drawScrollbar(r, st->vTrack, st->contentH, st->viewH, st->scrollY);
}

/* The size of a caller's blits: "16x32w", or "16x32w +2 sizes" when they differ. */
static void
amiga_planes_ui_callerSize(const libretro_host_amiga_blits_t *bl, int caller, char *out, size_t cap)
{
    const libretro_host_amiga_blit_caller_t *c = &bl->callers[caller];
    const e9k_debug_ami_blitter_vis_span_t *f = &bl->blits[c->first].info;
    int other = 0;
    for (int i = 0; i < bl->blitCount; i++) {
        if (bl->blits[i].caller == caller &&
            (bl->blits[i].info.widthWords != f->widthWords || bl->blits[i].info.heightLines != f->heightLines)) {
            other = 1;
            break;
        }
    }
    if (f->lineMode) {
        snprintf(out, cap, "line %u%s", (unsigned)f->heightLines, other ? " +more" : "");
    } else {
        snprintf(out, cap, "%ux%u%s", (unsigned)f->widthWords * 16, (unsigned)f->heightLines, other ? " +more" : "");
    }
}

static void
amiga_planes_ui_channels(uint8_t mask, char *out)
{
    out[0] = (mask & 8) ? 'A' : '-';
    out[1] = (mask & 4) ? 'B' : '-';
    out[2] = (mask & 2) ? 'C' : '-';
    out[3] = (mask & 1) ? 'D' : '-';
    out[4] = '\0';
}

static void
amiga_planes_ui_renderBlits(e9ui_context_t *ctx, TTF_Font *font, e9ui_rect_t b, int top)
{
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    SDL_Renderer *r = ctx->renderer;
    SDL_Color fg = { 220, 220, 228, 255 };
    SDL_Color dim = { 140, 146, 156, 255 };
    int lineH = TTF_FontHeight(font);
    int pad = e9ui_scale_px(ctx, 8);
    int sbW = e9ui_scale_px(ctx, 10);
    st->rowCount = 0;
    if (!amiga_custom_ui_getBlitterVisEnabled()) {
        amiga_planes_ui_text(ctx, font, b.x + pad, top, b.w - 2 * pad,
                             "The blit list comes from the Blitter Visualiser, which draws each blit's area over the "
                             "picture.", fg);
        amiga_planes_ui_button(ctx, font, b.x + pad, top + lineH + pad, "Turn on the Blitter Visualiser", 0,
                               AMIGA_PLANES_UI_BTN_BLITVIS, 0);
        st->contentH = 0;
        return;
    }
    if (!st->hasBlits) {
        amiga_planes_ui_text(ctx, font, b.x + pad, top, b.w - 2 * pad, "No blit record yet: run a frame.", fg);
        st->contentH = 0;
        return;
    }
    const libretro_host_amiga_blits_t *bl = st->bl;
    char head[200];
    snprintf(head, sizeof(head), "frame %llu   %d blit%s showed in the picture, from %d caller%s%s",
             (unsigned long long)bl->frameNo, bl->blitCount, bl->blitCount == 1 ? "" : "s", bl->callerCount,
             bl->callerCount == 1 ? "" : "s", bl->dropped ? " (some did not fit)" : "");
    amiga_planes_ui_text(ctx, font, b.x + pad, top, b.w - 2 * pad, head, dim);
    top += lineH + e9ui_scale_px(ctx, 4);
    int colBlits = e9ui_scale_px(ctx, 300);
    int colWords = colBlits + e9ui_scale_px(ctx, 56);
    int colSize = colWords + e9ui_scale_px(ctx, 70);
    int colCh = colSize + e9ui_scale_px(ctx, 100);
    int colArea = colCh + e9ui_scale_px(ctx, 90);
    int x0 = b.x + pad;
    amiga_planes_ui_text(ctx, font, x0 + lineH + 4, top, colBlits - lineH, "caller", dim);
    amiga_planes_ui_text(ctx, font, x0 + colBlits, top, 60, "blits", dim);
    amiga_planes_ui_text(ctx, font, x0 + colWords, top, 70, "words", dim);
    amiga_planes_ui_text(ctx, font, x0 + colSize, top, 100, "size (px)", dim);
    amiga_planes_ui_text(ctx, font, x0 + colCh, top, 90, "ch  mint", dim);
    amiga_planes_ui_text(ctx, font, x0 + colArea, top, 200, "area (x,y w x h)", dim);
    top += lineH + e9ui_scale_px(ctx, 2);
    int rowH = lineH + e9ui_scale_px(ctx, 4);
    st->contentH = bl->callerCount * rowH;
    st->viewH = b.y + b.h - top - pad;
    int maxScroll = st->contentH - st->viewH;
    st->scrollY = st->scrollY > maxScroll ? maxScroll : st->scrollY;
    st->scrollY = st->scrollY < 0 ? 0 : st->scrollY;
    SDL_Rect listClip = { b.x, top, b.w - sbW, st->viewH };
    SDL_RenderSetClipRect(r, &listClip);
    SDL_Point mp = { ctx->mouseX, ctx->mouseY };
    int hover = -1;
    for (int i = 0; i < bl->callerCount; i++) {
        int y = top + i * rowH - st->scrollY;
        if (y + rowH < top || y > top + st->viewH) {
            continue;
        }
        const libretro_host_amiga_blit_caller_t *c = &bl->callers[i];
        SDL_Rect row = { b.x + pad / 2, y, b.w - pad - sbW, rowH };
        int isHover = SDL_PointInRect(&mp, &row) && mp.y >= top && mp.y < top + st->viewH;
        if (isHover) {
            hover = i;
            amiga_planes_ui_fill(r, row.x, row.y, row.w, row.h, 40, 44, 58);
        }
        uint32_t col = amiga_blittervis_callerColor(c->addr, c->copper);
        amiga_planes_ui_fill(r, x0, y + e9ui_scale_px(ctx, 2), lineH - 4, lineH - 4, (Uint8)(col >> 16),
                             (Uint8)(col >> 8), (Uint8)col);
        char who[160];
        amiga_planes_ui_describe(c->addr, c->copper, who, sizeof(who));
        amiga_planes_ui_text(ctx, font, x0 + lineH + 4, y + 2, colBlits - lineH - 8, who, fg);
        char t[64];
        snprintf(t, sizeof(t), "%d", c->blits);
        amiga_planes_ui_text(ctx, font, x0 + colBlits, y + 2, 60, t, fg);
        snprintf(t, sizeof(t), "%u", (unsigned)c->words);
        amiga_planes_ui_text(ctx, font, x0 + colWords, y + 2, 70, t, fg);
        amiga_planes_ui_callerSize(bl, i, t, sizeof(t));
        amiga_planes_ui_text(ctx, font, x0 + colSize, y + 2, 100, t, fg);
        char ch[8];
        amiga_planes_ui_channels(c->channels, ch);
        snprintf(t, sizeof(t), "%s $%02X%s", ch, (unsigned)c->minterm, c->mixed ? "+" : "");
        amiga_planes_ui_text(ctx, font, x0 + colCh, y + 2, 90, t, fg);
        snprintf(t, sizeof(t), "%d,%d %dx%d", c->x0, c->y0, c->x1 - c->x0 + 1, c->y1 - c->y0 + 1);
        amiga_planes_ui_text(ctx, font, x0 + colArea, y + 2, b.x + b.w - x0 - colArea - pad, t, fg);
        if (st->rowCount < LIBRETRO_HOST_AMIGA_BLITS_CALLERS_MAX) {
            st->rows[st->rowCount++] = (amiga_planes_ui_row_t){ row, i };
        }
    }
    if (hover != st->hoverCaller) {
        st->hoverCaller = hover;
        amiga_planes_ui_setHighlight(hover);
    }
    SDL_Rect fullClip = { b.x, b.y, b.w, b.h };
    SDL_RenderSetClipRect(r, &fullClip);
    st->vTrack = (SDL_Rect){ b.x + b.w - sbW, top, sbW, st->viewH };
    amiga_planes_ui_drawScrollbar(r, st->vTrack, st->contentH, st->viewH, st->scrollY);
}

/* The tooltip for the plane pixel under the mouse. */
static void
amiga_planes_ui_pixelTip(int mx, int my)
{
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    st->tip[0] = '\0';
    for (int i = 0; i < st->picCount; i++) {
        SDL_Point p = { mx, my };
        if (!SDL_PointInRect(&p, &st->pics[i].rect)) {
            continue;
        }
        int plane = st->pics[i].plane;
        int px = (int)((mx - st->pics[i].rect.x) / st->pics[i].scale);
        int py = (int)((my - st->pics[i].rect.y) / st->pics[i].scale);
        const libretro_host_amiga_plane_t *pi = &st->pl->plane[plane];
        int line = pi->firstLine + py;
        if (line < 0 || line >= st->pl->videoLines) {
            return;
        }
        uint32_t ptr = st->pl->ptr[plane][line];
        if (ptr == LIBRETRO_HOST_AMIGA_PLANES_NO_PTR) {
            snprintf(st->tip, sizeof(st->tip), "BPL%d line %d: not fetched", plane + 1, line);
            return;
        }
        uint32_t addr = ptr + (uint32_t)(px >> 3);
        uint8_t byte = 0;
        int ok = libretro_host_debugReadMemory(addr, &byte, 1);
        int bit = 7 - (px & 7);
        char sym[128];
        char where[160] = "";
        if (module_describeAddr(addr, sym, (int)sizeof(sym))) {
            snprintf(where, sizeof(where), " (%s)", sym);
        }
        snprintf(st->tip, sizeof(st->tip), "BPL%d line %d x %d\n$%06X%s bit %d = %s\nline starts at $%06X", plane + 1,
                 line, px, (unsigned)addr, where, bit, ok ? ((byte >> bit) & 1 ? "1" : "0") : "?", (unsigned)ptr);
        return;
    }
}

static void
amiga_planes_ui_bodyRender(e9ui_component_t *self, e9ui_context_t *ctx)
{
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    if (!self || !ctx || !ctx->renderer) {
        return;
    }
    SDL_Renderer *r = ctx->renderer;
    e9ui_rect_t b = self->bounds;
    TTF_Font *font = e9ui->theme.text.source ? e9ui->theme.text.source : ctx->font;
    if (!font) {
        return;
    }
    SDL_Rect clip = { b.x, b.y, b.w, b.h };
    SDL_Rect prevClip;
    int hadClip = SDL_RenderIsClipEnabled(r) ? 1 : 0;
    if (hadClip) {
        SDL_RenderGetClipRect(r, &prevClip);
    }
    SDL_RenderSetClipRect(r, &clip);
    amiga_planes_ui_fill(r, b.x, b.y, b.w, b.h, 8, 8, 10);
    SDL_Color fg = { 220, 220, 228, 255 };
    SDL_Color dim = { 140, 146, 156, 255 };
    SDL_Color hot = { 255, 210, 90, 255 };
    int lineH = TTF_FontHeight(font);
    int pad = e9ui_scale_px(ctx, 8);
    int gap = e9ui_scale_px(ctx, 4);
    st->buttonCount = 0;
    st->picCount = 0;
    st->vTrack = (SDL_Rect){ 0, 0, 0, 0 };

    /* the controls */
    int by = b.y + pad;
    int bx = b.x + pad;
    bx += amiga_planes_ui_button(ctx, font, bx, by, "Bitplanes", st->tab == AMIGA_PLANES_UI_TAB_PLANES,
                                 AMIGA_PLANES_UI_BTN_TAB, AMIGA_PLANES_UI_TAB_PLANES) + gap;
    bx += amiga_planes_ui_button(ctx, font, bx, by, "Blits", st->tab == AMIGA_PLANES_UI_TAB_BLITS,
                                 AMIGA_PLANES_UI_BTN_TAB, AMIGA_PLANES_UI_TAB_BLITS) + gap * 4;
    if (st->tab == AMIGA_PLANES_UI_TAB_PLANES) {
        static const int zooms[3] = { 0, 1, 2 };
        static const char *const zoomNames[3] = { "Fit", "1x", "2x" };
        for (int k = 0; k < 3; k++) {
            bx += amiga_planes_ui_button(ctx, font, bx, by, zoomNames[k], st->zoom == zooms[k], AMIGA_PLANES_UI_BTN_ZOOM,
                                         zooms[k]) + gap;
        }
        bx += gap * 3;
        bx += amiga_planes_ui_button(ctx, font, bx, by, "Outline", st->outline, AMIGA_PLANES_UI_BTN_OUTLINE, 0) + gap;
    } else {
        bx += amiga_planes_ui_button(ctx, font, bx, by, "Colour by caller", amiga_blittervis_getColorByCaller(),
                                     AMIGA_PLANES_UI_BTN_BYCALLER, 0) + gap;
    }
    amiga_planes_ui_button(ctx, font, bx, by, st->paused ? "Paused (click: live)" : "Pause", st->paused,
                           AMIGA_PLANES_UI_BTN_PAUSE, 0);
    {
        const char *dockLabel = amiga_planes_ui_isDocked() ? "Float" : "Dock";
        int dw = amiga_planes_ui_textWidth(ctx, font, dockLabel) + e9ui_scale_px(ctx, 12);
        amiga_planes_ui_button(ctx, font, b.x + b.w - pad - dw, by, dockLabel, 0, AMIGA_PLANES_UI_BTN_DOCK, 0);
    }
    int top = by + lineH + e9ui_scale_px(ctx, 2) + pad / 2;

    if (st->tab == AMIGA_PLANES_UI_TAB_PLANES) {
        if (!st->hasPlanes) {
            amiga_planes_ui_text(ctx, font, b.x + pad, top, b.w - 2 * pad,
                                 "THE CORE DOES NOT REPORT THE BITPLANES (rebuild ami9000)", fg);
        } else {
            char l1[320];
            char l2[320];
            amiga_planes_ui_header(st->pl, l1, sizeof(l1), l2, sizeof(l2));
            amiga_planes_ui_text(ctx, font, b.x + pad, top, b.w - 2 * pad, l1, dim);
            amiga_planes_ui_text(ctx, font, b.x + pad, top + lineH, b.w - 2 * pad, l2, dim);
            amiga_planes_ui_renderPlanes(ctx, font, b, top + lineH * 2 + pad / 2);
        }
        if (st->hoverCaller >= 0) {
            st->hoverCaller = -1;
            amiga_planes_ui_setHighlight(-1);
        }
    } else {
        amiga_planes_ui_renderBlits(ctx, font, b, top);
    }
    if (st->message[0] && st->hasPlanes && st->pl->frameNo - st->messageFrame < 250) {
        amiga_planes_ui_fill(r, b.x, b.y + b.h - lineH - pad / 2, b.w, lineH + pad / 2, 30, 32, 44);
        amiga_planes_ui_text(ctx, font, b.x + pad, b.y + b.h - lineH - pad / 4, b.w - 2 * pad, st->message, hot);
    }
    amiga_planes_ui_pixelTip(ctx->mouseX, ctx->mouseY);
    e9ui_setTooltip(self, st->tip[0] ? st->tip : NULL);
    amiga_planes_ui_restoreClip(r, hadClip, &prevClip);
}

static int
amiga_planes_ui_trackScroll(SDL_Rect track, int content, int view, int mouse)
{
    if (content <= view || track.h <= 0) {
        return 0;
    }
    int thumb = (int)((long long)track.h * view / content);
    thumb = thumb < 20 ? 20 : thumb;
    if (track.h - thumb <= 0) {
        return 0;
    }
    return (int)((long long)(mouse - track.y - thumb / 2) * (content - view) / (track.h - thumb));
}

static void
amiga_planes_ui_clampScroll(void)
{
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    int maxY = st->contentH - st->viewH;
    st->scrollY = st->scrollY > maxY ? maxY : st->scrollY;
    st->scrollY = st->scrollY < 0 ? 0 : st->scrollY;
}

static void
amiga_planes_ui_setBlitVis(int on)
{
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    if (on && !amiga_custom_ui_getBlitterVisEnabled()) {
        amiga_custom_ui_setBlitterVisEnabled(1);
        st->turnedBlitVisOn = 1;
    } else if (!on && amiga_custom_ui_getBlitterVisEnabled()) {
        amiga_custom_ui_setBlitterVisEnabled(0);
        st->turnedBlitVisOn = 0;
    }
}

static int
amiga_planes_ui_bodyHandleEvent(e9ui_component_t *self, e9ui_context_t *ctx, const e9ui_event_t *ev)
{
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    SDL_Point mp = { ctx->mouseX, ctx->mouseY };
    SDL_Rect body = { self->bounds.x, self->bounds.y, self->bounds.w, self->bounds.h };
    int lineH = TTF_FontHeight(e9ui->theme.text.source ? e9ui->theme.text.source : ctx->font);
    if (ev->type == SDL_MOUSEWHEEL) {
        if (!SDL_PointInRect(&mp, &body)) {
            return 0;
        }
        if ((SDL_GetModState() & KMOD_CTRL) && st->tab == AMIGA_PLANES_UI_TAB_PLANES) {
            int z = st->zoom + (ev->wheel.y > 0 ? 1 : (ev->wheel.y < 0 ? -1 : 0));
            st->zoom = z < 0 ? 0 : (z > 2 ? 2 : z);
            config_saveConfig();
        } else {
            st->scrollY -= ev->wheel.y * lineH * 3;
            amiga_planes_ui_clampScroll();
        }
        return 1;
    }
    if (ev->type == SDL_MOUSEMOTION && st->dragging) {
        st->scrollY = amiga_planes_ui_trackScroll(st->vTrack, st->contentH, st->viewH, ev->motion.y);
        amiga_planes_ui_clampScroll();
        return 1;
    }
    if (ev->type == SDL_MOUSEBUTTONUP && ev->button.button == SDL_BUTTON_LEFT && st->dragging) {
        st->dragging = 0;
        return 1;
    }
    if (ev->type != SDL_MOUSEBUTTONDOWN) {
        return 0;
    }
    SDL_Point p = { ev->button.x, ev->button.y };
    if (!SDL_PointInRect(&p, &body)) {
        return 0;
    }
    if (ev->button.button == SDL_BUTTON_RIGHT) {
        for (int i = 0; i < st->rowCount && st->tab == AMIGA_PLANES_UI_TAB_BLITS && st->hasBlits; i++) {
            if (!SDL_PointInRect(&p, &st->rows[i].rect)) {
                continue;
            }
            const libretro_host_amiga_blit_caller_t *c = &st->bl->callers[st->rows[i].caller];
            e9ui_menu_claimRightClick();   /* a caller's row: its own right-click (breakpoint) */
            if (c->copper) {
                snprintf(st->message, sizeof(st->message), "the copper started these blits: no breakpoint");
            } else {
                char line[64];
                snprintf(line, sizeof(line), "break 0x%06X", (unsigned)c->addr);
                console_cmd_sendLine(line);
                snprintf(st->message, sizeof(st->message), "breakpoint at $%06X", (unsigned)c->addr);
            }
            st->messageFrame = st->hasPlanes ? st->pl->frameNo : 0;
            return 1;
        }
        return 0;
    }
    if (ev->button.button != SDL_BUTTON_LEFT) {
        return 0;
    }
    for (int i = 0; i < st->buttonCount; i++) {
        if (!SDL_PointInRect(&p, &st->buttons[i].rect)) {
            continue;
        }
        int v = st->buttons[i].value;
        switch (st->buttons[i].action) {
        case AMIGA_PLANES_UI_BTN_TAB:
            st->tab = v;
            st->scrollY = 0;
            config_saveConfig();
            break;
        case AMIGA_PLANES_UI_BTN_ZOOM:
            st->zoom = v;
            config_saveConfig();
            break;
        case AMIGA_PLANES_UI_BTN_PAUSE:
            st->paused = !st->paused;
            break;
        case AMIGA_PLANES_UI_BTN_OUTLINE:
            st->outline = !st->outline;
            config_saveConfig();
            break;
        case AMIGA_PLANES_UI_BTN_DOCK:
            amiga_planes_ui_dockToggle();
            break;
        case AMIGA_PLANES_UI_BTN_PLANE:
            if (SDL_GetModState() & KMOD_SHIFT) {
                amiga_planes_ui_solo(v);
            } else {
                amiga_custom_ui_setBitplaneEnabled(v, !amiga_custom_ui_getBitplaneEnabled(v));
            }
            break;
        case AMIGA_PLANES_UI_BTN_BLITVIS:
            amiga_planes_ui_setBlitVis(1);
            break;
        case AMIGA_PLANES_UI_BTN_BYCALLER:
            amiga_blittervis_setColorByCaller(!amiga_blittervis_getColorByCaller());
            config_saveConfig();
            break;
        default:
            break;
        }
        return 1;
    }
    if (st->contentH > st->viewH && SDL_PointInRect(&p, &st->vTrack)) {
        st->dragging = 1;
        st->scrollY = amiga_planes_ui_trackScroll(st->vTrack, st->contentH, st->viewH, p.y);
        amiga_planes_ui_clampScroll();
        return 1;
    }
    if (st->tab == AMIGA_PLANES_UI_TAB_PLANES) {
        for (int i = 0; i < st->picCount; i++) {
            if (!SDL_PointInRect(&p, &st->pics[i].rect)) {
                continue;
            }
            int plane = st->pics[i].plane;
            int px = (int)((p.x - st->pics[i].rect.x) / st->pics[i].scale);
            int py = (int)((p.y - st->pics[i].rect.y) / st->pics[i].scale);
            int line = st->pl->plane[plane].firstLine + py;
            if (line >= 0 && line < st->pl->videoLines && st->pl->ptr[plane][line] != LIBRETRO_HOST_AMIGA_PLANES_NO_PTR) {
                memory_showAddress(st->pl->ptr[plane][line] + (uint32_t)(px >> 3));
            }
            return 1;
        }
        return 0;
    }
    for (int i = 0; i < st->rowCount && st->hasBlits; i++) {
        if (!SDL_PointInRect(&p, &st->rows[i].rect)) {
            continue;
        }
        const libretro_host_amiga_blit_caller_t *c = &st->bl->callers[st->rows[i].caller];
        amiga_blit_info_show(&st->bl->blits[c->first].info);
        if (!c->copper && c->addr) {
            source_pane_markAddress(c->addr);
            ui_centerSourceOnAddress(c->addr);
        }
        return 1;
    }
    return 0;
}

static void
amiga_planes_ui_bodyLayout(e9ui_component_t *self, e9ui_context_t *ctx, e9ui_rect_t bounds)
{
    (void)ctx;
    self->bounds = bounds;
    amiga_planes_ui_clampScroll();
}

static e9ui_component_t *
amiga_planes_ui_makeBody(void)
{
    e9ui_component_t *body = (e9ui_component_t *)alloc_calloc(1, sizeof(*body));
    if (!body) {
        return NULL;
    }
    body->name = "amiga_planes_ui_body";
    body->layout = amiga_planes_ui_bodyLayout;
    body->render = amiga_planes_ui_bodyRender;
    body->handleEvent = amiga_planes_ui_bodyHandleEvent;
    return body;
}

static void
amiga_planes_ui_windowCloseRequested(e9ui_window_t *window, void *user)
{
    (void)window;
    (void)user;
    amiga_planes_ui_toggle();
}

static void
amiga_planes_ui_saveRect(void)
{
    if (amiga_planes_ui.windowState.open &&
        e9ui_windowCaptureStateRectChanged(&amiga_planes_ui.windowState, &e9ui->ctx)) {
        config_saveConfig();
    }
}

/* The window's own options on the right-click menu (context_menu.c). */
static void
amiga_planes_ui_fillMenu(struct e9ui_menu *menu, void *user)
{
    (void)user;
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    context_menu_addCommand(menu, "Bitplanes", NULL, st->tab == AMIGA_PLANES_UI_TAB_PLANES ? E9UI_MENU_CHECKED : 0,
                            "planes tab bitplanes");
    context_menu_addCommand(menu, "Blits", NULL, st->tab == AMIGA_PLANES_UI_TAB_BLITS ? E9UI_MENU_CHECKED : 0,
                            "planes tab blits");
    e9ui_menu_addSeparator(menu);
    e9ui_menu_t *zoom = e9ui_menu_addSubmenu(menu, "Zoom", NULL, 0);
    context_menu_addCommand(zoom, "Fit", NULL, st->zoom == 0 ? E9UI_MENU_CHECKED : 0, "planes zoom fit");
    context_menu_addCommand(zoom, "1x", NULL, st->zoom == 1 ? E9UI_MENU_CHECKED : 0, "planes zoom 1");
    context_menu_addCommand(zoom, "2x", NULL, st->zoom == 2 ? E9UI_MENU_CHECKED : 0, "planes zoom 2");
    context_menu_addCommand(menu, "Pause", NULL, st->paused ? E9UI_MENU_CHECKED : 0,
                            st->paused ? "planes live" : "planes pause");
    context_menu_addCommand(menu, "Outline on the picture", NULL, st->outline ? E9UI_MENU_CHECKED : 0,
                            st->outline ? "planes outline off" : "planes outline on");
    int byCaller = amiga_blittervis_getColorByCaller();
    context_menu_addCommand(menu, "Colour blits by caller", NULL, byCaller ? E9UI_MENU_CHECKED : 0,
                            byCaller ? "planes bycaller off" : "planes bycaller on");
    e9ui_menu_t *show = e9ui_menu_addSubmenu(menu, "Planes in the picture", NULL, 0);
    e9ui_menu_t *solo = e9ui_menu_addSubmenu(menu, "Solo plane", NULL, 0);
    for (int p = 1; p <= 8; p++) {
        char label[16];
        char line[32];
        int on = amiga_custom_ui_getBitplaneEnabled(p - 1);
        snprintf(label, sizeof(label), "Plane %d", p);
        snprintf(line, sizeof(line), "planes %s %d", on ? "hide" : "show", p);
        context_menu_addCommand(show, label, NULL, on ? E9UI_MENU_CHECKED : 0, line);
        snprintf(line, sizeof(line), "planes solo %d", p);
        context_menu_addCommand(solo, label, NULL, 0, line);
    }
    if (show) {
        e9ui_menu_addSeparator(show);
        context_menu_addCommand(show, "Show all", NULL, 0, "planes all");
    }
}

void
amiga_planes_ui_toggle(void)
{
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    if (!st->windowState.open) {
        if (!st->pl) {
            st->pl = (libretro_host_amiga_planes_t *)calloc(1, sizeof(*st->pl));
        }
        if (!st->bl) {
            st->bl = (libretro_host_amiga_blits_t *)calloc(1, sizeof(*st->bl));
        }
        if (!st->pl || !st->bl) {
            return;
        }
        st->windowState.windowHost = e9ui_windowCreate(e9ui_window_backend_overlay);
        if (!st->windowState.windowHost) {
            return;
        }
        e9ui_windowSetMinSize(st->windowState.windowHost, AMIGA_PLANES_UI_MIN_WIDTH, AMIGA_PLANES_UI_MIN_HEIGHT);
        st->body = amiga_planes_ui_makeBody();
        if (!st->body) {
            e9ui_windowDestroy(st->windowState.windowHost);
            st->windowState.windowHost = NULL;
            return;
        }
        e9ui_rect_t def = { e9ui_scale_px(&e9ui->ctx, 180), e9ui_scale_px(&e9ui->ctx, 100),
                            e9ui_scale_px(&e9ui->ctx, 900), e9ui_scale_px(&e9ui->ctx, 640) };
        e9ui_rect_t rect = e9ui_windowResolveStateOpenRect(&e9ui->ctx, def, &st->windowState);
        e9ui_windowOpen(st->windowState.windowHost, "PLANES", rect, st->body, amiga_planes_ui_windowCloseRequested,
                        NULL, &e9ui->ctx);
        e9ui_windowSetMenuFiller(st->windowState.windowHost, amiga_planes_ui_fillMenu, NULL);
        st->windowState.open = 1;
        st->hasPlanes = 0;
        st->hasBlits = 0;
        st->texValid = 0;
        st->dragging = 0;
        amiga_planes_ui_update();
    } else {
        amiga_planes_ui_saveRect();
        amiga_planes_ui_setHighlight(-1);
        st->hoverCaller = -1;
        if (st->turnedBlitVisOn) {
            amiga_planes_ui_setBlitVis(0);
        }
        if (st->windowState.windowHost) {
            e9ui_windowDestroy(st->windowState.windowHost);
            st->windowState.windowHost = NULL;
        }
        for (int p = 0; p < LIBRETRO_HOST_AMIGA_PLANES_MAX; p++) {
            if (st->tex[p]) {
                SDL_DestroyTexture(st->tex[p]);
                st->tex[p] = NULL;
            }
            st->texW[p] = st->texH[p] = 0;
        }
        st->body = NULL;
        st->windowState.open = 0;
        st->hasPlanes = 0;
        st->hasBlits = 0;
    }
}

int
amiga_planes_ui_isOpen(void)
{
    return amiga_planes_ui.windowState.open ? 1 : 0;
}

void
amiga_planes_ui_update(void)
{
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    if (!st->windowState.open || !st->pl || !st->bl) {
        return;
    }
    amiga_planes_ui_saveRect();
    if (st->paused && st->hasPlanes) {
        return;
    }
    uint64_t frameNo = libretro_host_getFrameCount();
    if (st->hasPlanes && st->pl->frameNo == frameNo) {
        return;
    }
    st->hasPlanes = libretro_host_amiga_planesCapture(st->pl) ? 1 : 0;
    st->hasBlits = libretro_host_amiga_blitsCapture(st->bl) ? 1 : 0;
    if (st->hoverCaller >= 0 && (!st->hasBlits || st->hoverCaller >= st->bl->callerCount)) {
        st->hoverCaller = -1;
        amiga_planes_ui_setHighlight(-1);
    } else if (st->hoverCaller >= 0) {
        amiga_planes_ui_setHighlight(st->hoverCaller);   /* the caller at that row may have changed */
    }
}

static void
amiga_planes_ui_dashedRect(SDL_Renderer *r, int x0, int y0, int x1, int y1)
{
    for (int x = x0; x < x1; x += 6) {
        int e = x + 3 < x1 ? x + 3 : x1;
        SDL_RenderDrawLine(r, x, y0, e, y0);
        SDL_RenderDrawLine(r, x, y1, e, y1);
    }
    for (int y = y0; y < y1; y += 6) {
        int e = y + 3 < y1 ? y + 3 : y1;
        SDL_RenderDrawLine(r, x0, y, x0, e);
        SDL_RenderDrawLine(r, x1, y, x1, e);
    }
}

void
amiga_planes_ui_renderOverlay(e9ui_context_t *ctx, const SDL_Rect *dst)
{
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    if (!st->windowState.open || !ctx || !ctx->renderer || !dst || dst->w <= 0 || dst->h <= 0) {
        return;
    }
    SDL_Renderer *r = ctx->renderer;
    if (st->tab == AMIGA_PLANES_UI_TAB_BLITS) {
        /* the hovered caller's area */
        if (st->hoverCaller >= 0 && st->hasBlits && st->hoverCaller < st->bl->callerCount && st->bl->frameW > 0 &&
            st->bl->frameH > 0) {
            const libretro_host_amiga_blit_caller_t *c = &st->bl->callers[st->hoverCaller];
            float sx = (float)dst->w / (float)st->bl->frameW;
            float sy = (float)dst->h / (float)st->bl->frameH;
            uint32_t col = amiga_blittervis_callerColor(c->addr, c->copper);
            SDL_SetRenderDrawColor(r, (Uint8)(col >> 16), (Uint8)(col >> 8), (Uint8)col, 255);
            SDL_Rect rc = { dst->x + (int)(c->x0 * sx) - 1, dst->y + (int)(c->y0 * sy) - 1,
                            (int)((c->x1 - c->x0 + 1) * sx) + 2, (int)((c->y1 - c->y0 + 1) * sy) + 2 };
            SDL_RenderDrawRect(r, &rc);
        }
        return;
    }
    if (!st->outline || !st->hasPlanes) {
        return;
    }
    const libretro_host_amiga_planes_t *pl = st->pl;
    const uint8_t *fdata = NULL;
    size_t fpitch = 0;
    int fw = 0;
    int fh = 0;
    if (!libretro_host_getFrame(&fdata, &fw, &fh, &fpitch) || fw <= 0 || fh <= 0) {
        return;
    }
    float sx = (float)dst->w / (float)fw;
    float sy = (float)dst->h / (float)(pl->videoLines > 0 ? pl->videoLines : fh);
    SDL_Rect prevClip;
    int hadClip = SDL_RenderIsClipEnabled(r) ? 1 : 0;
    if (hadClip) {
        SDL_RenderGetClipRect(r, &prevClip);
    }
    SDL_RenderSetClipRect(r, dst);
    /* the display window (yellow, dashed) */
    int dx0 = 0;
    int dx1 = 0;
    int vy0 = -1;
    int vy1 = -1;
    if (libretro_host_amiga_planesHposToVideoX(0, pl->diwHStart, &dx0) &&
        libretro_host_amiga_planesHposToVideoX(0, pl->diwHStop, &dx1) &&
        libretro_host_amiga_coreLineToVideoLine(pl->diwVStart, &vy0)) {
        if (!libretro_host_amiga_coreLineToVideoLine(pl->diwVStop, &vy1) || vy1 < 0) {
            vy1 = pl->videoLines;
        }
        SDL_SetRenderDrawColor(r, 255, 220, 60, 255);
        amiga_planes_ui_dashedRect(r, dst->x + (int)(dx0 * sx), dst->y + (int)(vy0 * sy), dst->x + (int)(dx1 * sx) - 1,
                                   dst->y + (int)(vy1 * sy) - 1);
    }
    /* the fetched area (cyan): from the first pixel DDFSTRT's fetch shows (lores DDF $38 shows at DIW $81,
       hires DDF $3C too: the fetch-to-display delay), as wide as plane 1's fetch */
    int fx0 = 0;
    int l0 = 0;
    int l256 = 0;
    int fetchShow = (int)pl->ddfstrt * 2 + ((pl->hires || pl->shres) ? 9 : 0x11);
    if (pl->fetchFirst >= 0 && libretro_host_amiga_planesHposToVideoX(0, fetchShow, &fx0) &&
        libretro_host_amiga_planesHposToVideoX(0, 0, &l0) && libretro_host_amiga_planesHposToVideoX(0, 256, &l256)) {
        float loresPx = (float)(l256 - l0) / 256.0f;
        float planePx = pl->shres ? loresPx / 4.0f : (pl->hires ? loresPx / 2.0f : loresPx);
        int bytes = pl->plane[0].bytesPerLine;
        int fx1 = fx0 + (int)(bytes * 8 * planePx);
        SDL_SetRenderDrawColor(r, 80, 220, 255, 255);
        SDL_Rect rc = { dst->x + (int)(fx0 * sx), dst->y + (int)(pl->fetchFirst * sy), (int)((fx1 - fx0) * sx),
                        (int)((pl->fetchLast - pl->fetchFirst + 1) * sy) };
        SDL_RenderDrawRect(r, &rc);
    }
    /* pointer jumps (orange ticks at the left edge), any plane */
    SDL_SetRenderDrawColor(r, 255, 140, 40, 255);
    for (int p = 0; p < LIBRETRO_HOST_AMIGA_PLANES_MAX; p++) {
        const libretro_host_amiga_plane_t *pi = &pl->plane[p];
        int shown = pi->jumpCount < LIBRETRO_HOST_AMIGA_PLANES_MAX_JUMPS ? pi->jumpCount
                                                                          : LIBRETRO_HOST_AMIGA_PLANES_MAX_JUMPS;
        for (int k = 0; k < shown; k++) {
            int y = dst->y + (int)(pi->jumpLine[k] * sy);
            SDL_RenderDrawLine(r, dst->x, y, dst->x + e9ui_scale_px(ctx, 14), y);
            SDL_RenderDrawLine(r, dst->x + dst->w - e9ui_scale_px(ctx, 14), y, dst->x + dst->w - 1, y);
        }
    }
    amiga_planes_ui_restoreClip(r, hadClip, &prevClip);
}

static void
amiga_planes_ui_printEnabled(void)
{
    char line[80];
    size_t len = 0;
    for (int p = 0; p < LIBRETRO_HOST_AMIGA_PLANES_MAX; p++) {
        len += (size_t)snprintf(line + len, sizeof(line) - len, " %d:%s", p + 1,
                                amiga_custom_ui_getBitplaneEnabled(p) ? "on" : "off");
    }
    debug_printf("planes: bitplanes%s", line);
}

int
amiga_planes_ui_command(int argc, char **argv)
{
    amiga_planes_ui_state_t *st = &amiga_planes_ui;
    if (target != target_amiga()) {
        debug_error("planes: Amiga only");
        return 0;
    }
    const char *sub = argc >= 2 ? argv[1] : "";
    if (strcmp(sub, "zoom") == 0 && argc >= 3) {
        int z = strcmp(argv[2], "fit") == 0 ? 0 : atoi(argv[2]);
        if (z != 0 && z != 1 && z != 2) {
            debug_error("planes: zoom fit|1|2");
            return 0;
        }
        st->zoom = z;
        config_saveConfig();
        debug_printf("planes: zoom %s", z ? argv[2] : "fit");
        return 1;
    }
    if (strcmp(sub, "pause") == 0 || strcmp(sub, "live") == 0) {
        st->paused = strcmp(sub, "pause") == 0;
        debug_printf("planes: window %s", st->paused ? "paused" : "live");
        return 1;
    }
    if (strcmp(sub, "outline") == 0 && argc >= 3) {
        st->outline = strcmp(argv[2], "on") == 0;
        config_saveConfig();
        debug_printf("planes: outline %s", st->outline ? "on" : "off");
        return 1;
    }
    if (strcmp(sub, "tab") == 0 && argc >= 3) {
        st->tab = strcmp(argv[2], "blits") == 0 ? AMIGA_PLANES_UI_TAB_BLITS : AMIGA_PLANES_UI_TAB_PLANES;
        config_saveConfig();
        debug_printf("planes: %s tab", st->tab == AMIGA_PLANES_UI_TAB_BLITS ? "blits" : "bitplanes");
        return 1;
    }
    if (strcmp(sub, "bycaller") == 0 && argc >= 3) {
        amiga_blittervis_setColorByCaller(strcmp(argv[2], "on") == 0);
        config_saveConfig();
        debug_printf("planes: blitter visualiser colours by %s", amiga_blittervis_getColorByCaller() ? "caller" : "blit");
        return 1;
    }
    if ((strcmp(sub, "hide") == 0 || strcmp(sub, "show") == 0 || strcmp(sub, "solo") == 0) && argc >= 3) {
        int p = atoi(argv[2]) - 1;
        if (p < 0 || p >= LIBRETRO_HOST_AMIGA_PLANES_MAX) {
            debug_error("planes: bitplane 1-8");
            return 0;
        }
        if (strcmp(sub, "solo") == 0) {
            amiga_planes_ui_solo(p);
        } else {
            amiga_custom_ui_setBitplaneEnabled(p, strcmp(sub, "show") == 0);
        }
        amiga_planes_ui_printEnabled();
        return 1;
    }
    if (strcmp(sub, "all") == 0) {
        for (int p = 0; p < LIBRETRO_HOST_AMIGA_PLANES_MAX; p++) {
            amiga_custom_ui_setBitplaneEnabled(p, 1);
        }
        amiga_planes_ui_printEnabled();
        return 1;
    }
    int want = !amiga_planes_ui_isOpen();
    if (strcmp(sub, "on") == 0) {
        want = 1;
    } else if (strcmp(sub, "off") == 0) {
        want = 0;
    } else if (sub[0]) {
        debug_error("planes: [on|off] | zoom fit|1|2 | pause|live | outline on|off | tab bitplanes|blits | "
                    "bycaller on|off | hide|show|solo <1-8> | all");
        return 0;
    }
    if (want != amiga_planes_ui_isOpen()) {
        amiga_planes_ui_toggle();
    }
    debug_printf("planes: window %s", amiga_planes_ui_isOpen() ? "open" : "closed");
    return 1;
}

void
amiga_planes_ui_persistConfig(FILE *file)
{
    if (file) {
        e9ui_windowPersistStateRect(file, "comp.amiga_planes_ui", &amiga_planes_ui.windowState, &e9ui->ctx);
        fprintf(file, "comp.amiga_planes_ui.zoom=%d\n", amiga_planes_ui.zoom);
        fprintf(file, "comp.amiga_planes_ui.tab=%d\n", amiga_planes_ui.tab);
        fprintf(file, "comp.amiga_planes_ui.outline=%d\n", amiga_planes_ui.outline);
        fprintf(file, "comp.amiga_planes_ui.by_caller=%d\n", amiga_blittervis_getColorByCaller());
    }
}

int
amiga_planes_ui_loadConfigProperty(const char *prop, const char *value)
{
    if (!prop || !value) {
        return 0;
    }
    int v = atoi(value);
    e9ui_window_state_t *ws = &amiga_planes_ui.windowState;
    if (strcmp(prop, "zoom") == 0) {
        amiga_planes_ui.zoom = (v == 1 || v == 2) ? v : 0;
        return 1;
    } else if (strcmp(prop, "tab") == 0) {
        amiga_planes_ui.tab = v == AMIGA_PLANES_UI_TAB_BLITS ? AMIGA_PLANES_UI_TAB_BLITS : AMIGA_PLANES_UI_TAB_PLANES;
        return 1;
    } else if (strcmp(prop, "outline") == 0) {
        amiga_planes_ui.outline = v ? 1 : 0;
        return 1;
    } else if (strcmp(prop, "by_caller") == 0) {
        amiga_blittervis_setColorByCaller(v);
        return 1;
    } else if (strcmp(prop, "win_x") == 0) {
        ws->winX = v;
    } else if (strcmp(prop, "win_y") == 0) {
        ws->winY = v;
    } else if (strcmp(prop, "win_w") == 0) {
        ws->winW = v;
        return 1;
    } else if (strcmp(prop, "win_h") == 0) {
        ws->winH = v;
        return 1;
    } else {
        return 0;
    }
    ws->winHasSaved = e9ui_windowHasSavedPosition(ws->winX, ws->winY);
    return 1;
}

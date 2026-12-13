/*
 * The Amiga SPRITES window (see amiga_sprites_ui.h). Sprite pictures are drawn into one streaming texture each new
 * frame; the rows are drawn from the kept frame, so a paused machine shows its last frame.
 *
 * A card per sprite use: the picture (an attached pair shows the even and odd sprites alone, each in its own three
 * colours, then the pair together in 15), x/y/height, POS/CTL, where the control words came from and the colours.
 * Zoom: Fit or 1x-8x (header buttons, Ctrl+wheel). Scrollbars both ways (wheel, Shift+wheel, drag). Double-click a
 * card for the detail view: the pictures as large as fit (pixel grid from 6x), the pixel under the mouse with its
 * bits, and every line's DATA/DATB words (with who wrote each line). Dock/Float in the header.
 * Each row's on box turns the channel off in the picture (the custom chip window's Sprite boxes; Shift+click: only this
 * one, again: all). Pause holds the shown frame while the machine runs on. Hovering a card outlines its channel in the
 * picture's sprite overlay; right-click saves its picture as a PNG.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include <SDL_image.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "context_menu.h"
#include "e9ui_menu.h"
#include "alloc.h"
#include "amiga_custom_ui.h"
#include "amiga_sprites_ui.h"
#include "config.h"
#include "debug.h"
#include "debugger.h"
#include "e9ui.h"
#include "e9ui_text_cache.h"
#include "libretro_host.h"
#include "libretro_host_amiga_sprites.h"
#include "memory.h"
#include "module.h"
#include "settings.h"
#include "target.h"
#include "ui.h"

#define AMIGA_SPRITES_UI_MIN_WIDTH 480
#define AMIGA_SPRITES_UI_MIN_HEIGHT 320
#define AMIGA_SPRITES_UI_ATLAS_W 1024
#define AMIGA_SPRITES_UI_ATLAS_H 2048
#define AMIGA_SPRITES_UI_CHANNELS 8
#define AMIGA_SPRITES_UI_PANEL_ID "w_sprites"
#define AMIGA_SPRITES_UI_MAX_PICS (E9K_DEBUG_AMI_SPRITE_MAX * 3)
#define AMIGA_SPRITES_UI_MAX_BUTTONS 24

enum {
    AMIGA_SPRITES_UI_PIC_ALONE = 0,      /* the sprite on its own, its own 3 colours */
    AMIGA_SPRITES_UI_PIC_PARTNER = 1,    /* an attached sprite's even partner on its own */
    AMIGA_SPRITES_UI_PIC_PAIR = 2,       /* the attached pair together, 15 colours */
};

enum {
    AMIGA_SPRITES_UI_BTN_ZOOM = 1,       /* value: 0 fit, else the factor */
    AMIGA_SPRITES_UI_BTN_DOCK,
    AMIGA_SPRITES_UI_BTN_BACK,
    AMIGA_SPRITES_UI_BTN_PAUSE,
    AMIGA_SPRITES_UI_BTN_CHANNEL,        /* value: the channel */
};

#define AMIGA_SPRITES_UI_HOLD_FRAMES 50   /* a row keeps its height this long after it last needed it */

enum {
    AMIGA_SPRITES_UI_DRAG_NONE = 0,
    AMIGA_SPRITES_UI_DRAG_V,
    AMIGA_SPRITES_UI_DRAG_H,
};

typedef struct amiga_sprites_ui_hit {
    SDL_Rect rect;
    int index;              /* into frame->sprites */
} amiga_sprites_ui_hit_t;

typedef struct amiga_sprites_ui_pic_hit {
    SDL_Rect rect;          /* on screen */
    int index;              /* the card's sprite (for a pair: the odd one) */
    int kind;               /* AMIGA_SPRITES_UI_PIC_* */
} amiga_sprites_ui_pic_hit_t;

typedef struct amiga_sprites_ui_button {
    SDL_Rect rect;
    int action;
    int value;
} amiga_sprites_ui_button_t;

typedef struct amiga_sprites_ui_pic {
    SDL_Rect atlas;
    int kind;
    int spriteIndex;        /* whose picture (the partner's for PIC_PARTNER) */
} amiga_sprites_ui_pic_t;

typedef struct amiga_sprites_ui_state {
    e9ui_window_state_t windowState;
    e9ui_component_t *body;
    e9k_debug_ami_sprite_frame_t *frame;
    int hasFrame;
    uint64_t atlasFrameNo;
    int atlasValid;
    SDL_Texture *atlas;
    SDL_Renderer *atlasRenderer;
    uint32_t *atlasPixels;
    SDL_Rect aloneRect[E9K_DEBUG_AMI_SPRITE_MAX];  /* each sprite alone; w 0: none */
    SDL_Rect pairRect[E9K_DEBUG_AMI_SPRITE_MAX];   /* an attached odd sprite with its partner; w 0: none */
    int zoom;               /* 0 fit, else 1, 2, 4 or 8 */
    int scrollY;
    int scrollX;
    int contentH;
    int contentW;
    int viewW;
    int viewH;
    SDL_Rect vTrack;
    SDL_Rect hTrack;
    int drag;
    int dragStartMouse;
    int dragStartScroll;
    int selectedChannel;
    int selectedIndex;
    int hoverIndex;
    int detailChannel;      /* the detail view: this channel's detailUse-th use; -1 for the list */
    int detailUse;
    int detailScroll;
    int detailVstart;       /* the detail sprite's VSTART, to find it again when the uses change order */
    int paused;             /* hold the shown frame */
    int hoverChannel;
    int heldRowH[AMIGA_SPRITES_UI_CHANNELS];
    int heldRowAge[AMIGA_SPRITES_UI_CHANNELS];
    int heldW;
    int heldWAge;
    uint64_t layoutFrameNo;
    char message[300];
    uint64_t messageFrame;
    amiga_sprites_ui_hit_t hits[E9K_DEBUG_AMI_SPRITE_MAX];
    int hitCount;
    amiga_sprites_ui_pic_hit_t picHits[AMIGA_SPRITES_UI_MAX_PICS];
    int picHitCount;
    amiga_sprites_ui_button_t buttons[AMIGA_SPRITES_UI_MAX_BUTTONS];
    int buttonCount;
    char tip[1400];
} amiga_sprites_ui_state_t;

static amiga_sprites_ui_state_t amiga_sprites_ui = {
    .windowState.winX = E9UI_WINDOW_COORD_UNSET,
    .windowState.winY = E9UI_WINDOW_COORD_UNSET,
    .windowState.openMinWidthPx = AMIGA_SPRITES_UI_MIN_WIDTH,
    .windowState.openMinHeightPx = AMIGA_SPRITES_UI_MIN_HEIGHT,
    .windowState.openCenterWhenNoSaved = 1,
    .selectedChannel = -1,
    .selectedIndex = -1,
    .hoverIndex = -1,
    .detailChannel = -1,
    .hoverChannel = -1,
};

static void
amiga_sprites_ui_fill(SDL_Renderer *r, int x, int y, int w, int h, Uint8 cr, Uint8 cg, Uint8 cb)
{
    SDL_SetRenderDrawColor(r, cr, cg, cb, 255);
    SDL_Rect rc = { x, y, w, h };
    SDL_RenderFillRect(r, &rc);
}

static void
amiga_sprites_ui_frameRect(SDL_Renderer *r, int x, int y, int w, int h, Uint8 cr, Uint8 cg, Uint8 cb)
{
    SDL_SetRenderDrawColor(r, cr, cg, cb, 255);
    SDL_Rect rc = { x, y, w, h };
    SDL_RenderDrawRect(r, &rc);
}

static int
amiga_sprites_ui_textWidth(e9ui_context_t *ctx, TTF_Font *font, const char *text)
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
amiga_sprites_ui_text(e9ui_context_t *ctx, TTF_Font *font, int x, int y, int maxW, const char *text, SDL_Color col)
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

/* A small text button in the header; returns its width. */
static int
amiga_sprites_ui_button(e9ui_context_t *ctx, TTF_Font *font, int x, int y, const char *label, int active, int action,
                        int value)
{
    amiga_sprites_ui_state_t *st = &amiga_sprites_ui;
    int padX = e9ui_scale_px(ctx, 6);
    int w = amiga_sprites_ui_textWidth(ctx, font, label) + padX * 2;
    int h = TTF_FontHeight(font) + e9ui_scale_px(ctx, 2);
    SDL_Point mp = { ctx->mouseX, ctx->mouseY };
    SDL_Rect rc = { x, y, w, h };
    int hover = SDL_PointInRect(&mp, &rc);
    amiga_sprites_ui_fill(ctx->renderer, x, y, w, h, active ? 70 : (hover ? 52 : 36), active ? 86 : (hover ? 56 : 38),
                          active ? 130 : (hover ? 66 : 46));
    SDL_Color col = active ? (SDL_Color){ 255, 255, 255, 255 } : (SDL_Color){ 200, 204, 212, 255 };
    amiga_sprites_ui_text(ctx, font, x + padX, y + e9ui_scale_px(ctx, 1), w, label, col);
    if (st->buttonCount < AMIGA_SPRITES_UI_MAX_BUTTONS) {
        st->buttons[st->buttonCount++] = (amiga_sprites_ui_button_t){ rc, action, value };
    }
    return w;
}

static void
amiga_sprites_ui_describeAddr(int source, uint32_t addr, char *out, size_t cap)
{
    char sym[128];
    if (module_describeAddr(addr, sym, (int)sizeof(sym))) {
        snprintf(out, cap, "%s $%06X %s", libretro_host_amiga_spritesSourceName(source), (unsigned)addr, sym);
    } else {
        snprintf(out, cap, "%s $%06X", libretro_host_amiga_spritesSourceName(source), (unsigned)addr);
    }
}

static uint32_t
amiga_sprites_ui_rgb12(uint32_t rgb)
{
    return ((rgb >> 20) & 0xF) << 8 | ((rgb >> 12) & 0xF) << 4 | ((rgb >> 4) & 0xF);
}

/* The partner of an attached odd sprite, as an index, or -1. */
static int
amiga_sprites_ui_partnerIndex(const e9k_debug_ami_sprite_frame_t *f, int i)
{
    const e9k_debug_ami_sprite_t *p = libretro_host_amiga_spritesPartner(f, &f->sprites[i]);
    return p ? (int)(p - f->sprites) : -1;
}

/* The attached odd sprite an even one pairs with, as an index, or -1. */
static int
amiga_sprites_ui_pairedWith(const e9k_debug_ami_sprite_frame_t *f, int i)
{
    for (uint32_t k = 0; k < f->count && k < E9K_DEBUG_AMI_SPRITE_MAX; k++) {
        if (f->sprites[k].attached && amiga_sprites_ui_partnerIndex(f, (int)k) == i) {
            return (int)k;
        }
    }
    return -1;
}

/* The pictures a sprite's card shows: one, or for an attached pair even alone, odd alone and the pair. */
static int
amiga_sprites_ui_cardPics(const e9k_debug_ami_sprite_frame_t *f, int i, amiga_sprites_ui_pic_t *out)
{
    amiga_sprites_ui_state_t *st = &amiga_sprites_ui;
    int n = 0;
    int partner = f->sprites[i].attached ? amiga_sprites_ui_partnerIndex(f, i) : -1;
    if (partner >= 0 && st->pairRect[i].w > 0) {
        out[n++] = (amiga_sprites_ui_pic_t){ st->aloneRect[partner], AMIGA_SPRITES_UI_PIC_PARTNER, partner };
        out[n++] = (amiga_sprites_ui_pic_t){ st->aloneRect[i], AMIGA_SPRITES_UI_PIC_ALONE, i };
        out[n++] = (amiga_sprites_ui_pic_t){ st->pairRect[i], AMIGA_SPRITES_UI_PIC_PAIR, i };
    } else {
        out[n++] = (amiga_sprites_ui_pic_t){ st->aloneRect[i], AMIGA_SPRITES_UI_PIC_ALONE, i };
    }
    return n;
}

static int
amiga_sprites_ui_atlasPut(int w, int h, const uint8_t *pix, const e9k_debug_ami_sprite_t *s, int pair, int *x, int *y,
                          int *shelfH, int *usedH, SDL_Rect *out)
{
    amiga_sprites_ui_state_t *st = &amiga_sprites_ui;
    if (*x + w > AMIGA_SPRITES_UI_ATLAS_W) {
        *x = 0;
        *y += *shelfH;
        *shelfH = 0;
    }
    if (*y + h > AMIGA_SPRITES_UI_ATLAS_H) {
        return 0;
    }
    for (int yy = 0; yy < h; yy++) {
        uint32_t *row = st->atlasPixels + (size_t)(*y + yy) * AMIGA_SPRITES_UI_ATLAS_W + *x;
        for (int xx = 0; xx < w; xx++) {
            int p = pix[yy * w + xx];
            row[xx] = p ? (0xFF000000u | libretro_host_amiga_spritesColor(s, p, pair)) : 0;
        }
    }
    *out = (SDL_Rect){ *x, *y, w, h };
    *x += w;
    if (h > *shelfH) {
        *shelfH = h;
    }
    if (*y + *shelfH > *usedH) {
        *usedH = *y + *shelfH;
    }
    return 1;
}

/* Every sprite's picture into the atlas, packed in shelves: each alone, and attached pairs together. */
static void
amiga_sprites_ui_buildAtlas(e9ui_context_t *ctx)
{
    amiga_sprites_ui_state_t *st = &amiga_sprites_ui;
    const e9k_debug_ami_sprite_frame_t *f = st->frame;
    if (!st->hasFrame || !f || !ctx->renderer) {
        return;
    }
    if (st->atlasValid && st->atlasFrameNo == f->frameNo && st->atlasRenderer == ctx->renderer) {
        return;
    }
    if (st->atlasRenderer != ctx->renderer && st->atlas) {
        SDL_DestroyTexture(st->atlas);
        st->atlas = NULL;
    }
    st->atlasRenderer = ctx->renderer;
    if (!st->atlas) {
        st->atlas = SDL_CreateTexture(ctx->renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                      AMIGA_SPRITES_UI_ATLAS_W, AMIGA_SPRITES_UI_ATLAS_H);
        if (!st->atlas) {
            return;
        }
        SDL_SetTextureBlendMode(st->atlas, SDL_BLENDMODE_BLEND);
    }
    if (!st->atlasPixels) {
        st->atlasPixels = (uint32_t *)calloc((size_t)AMIGA_SPRITES_UI_ATLAS_W * AMIGA_SPRITES_UI_ATLAS_H, 4);
        if (!st->atlasPixels) {
            return;
        }
    }
    static uint8_t pix[64 * 1024];
    int x = 0;
    int y = 0;
    int shelfH = 0;
    int usedH = 0;
    memset(st->aloneRect, 0, sizeof(st->aloneRect));
    memset(st->pairRect, 0, sizeof(st->pairRect));
    for (uint32_t i = 0; i < f->count && i < E9K_DEBUG_AMI_SPRITE_MAX; i++) {
        const e9k_debug_ami_sprite_t *s = &f->sprites[i];
        if (s->lineCount == 0) {
            continue;
        }
        int w = libretro_host_amiga_spritesPixels(f, s, NULL, pix, sizeof(pix));
        if (w > 0) {
            amiga_sprites_ui_atlasPut(w, s->lineCount, pix, s, 0, &x, &y, &shelfH, &usedH, &st->aloneRect[i]);
        }
        const e9k_debug_ami_sprite_t *partner = libretro_host_amiga_spritesPartner(f, s);
        if (partner) {
            w = libretro_host_amiga_spritesPixels(f, s, partner, pix, sizeof(pix));
            if (w > 0) {
                amiga_sprites_ui_atlasPut(w, s->lineCount, pix, s, 1, &x, &y, &shelfH, &usedH, &st->pairRect[i]);
            }
        }
    }
    if (usedH > 0) {
        SDL_Rect upd = { 0, 0, AMIGA_SPRITES_UI_ATLAS_W, usedH };
        SDL_UpdateTexture(st->atlas, &upd, st->atlasPixels, AMIGA_SPRITES_UI_ATLAS_W * 4);
    }
    st->atlasFrameNo = f->frameNo;
    st->atlasValid = 1;
}

/* What a picture's pixel is: "pixel (x, y): colour 9 $F80" and for a pair the bits of each sprite. */
static int
amiga_sprites_ui_pixelInfo(const e9k_debug_ami_sprite_frame_t *f, const amiga_sprites_ui_pic_hit_t *ph, int mx, int my,
                           char *out, size_t cap)
{
    amiga_sprites_ui_state_t *st = &amiga_sprites_ui;
    int idx = ph->kind == AMIGA_SPRITES_UI_PIC_PARTNER ? amiga_sprites_ui_partnerIndex(f, ph->index) : ph->index;
    if (idx < 0 || ph->rect.w <= 0 || ph->rect.h <= 0) {
        return 0;
    }
    const e9k_debug_ami_sprite_t *s = &f->sprites[idx];
    SDL_Rect ar = ph->kind == AMIGA_SPRITES_UI_PIC_PAIR ? st->pairRect[idx] : st->aloneRect[idx];
    if (ar.w <= 0 || ar.h <= 0) {
        return 0;
    }
    int px = (mx - ph->rect.x) * ar.w / ph->rect.w;
    int py = (my - ph->rect.y) * ar.h / ph->rect.h;
    if (px < 0 || py < 0 || px >= ar.w || py >= ar.h) {
        return 0;
    }
    static uint8_t pix[64 * 1024];
    const e9k_debug_ami_sprite_t *partner = ph->kind == AMIGA_SPRITES_UI_PIC_PAIR ? libretro_host_amiga_spritesPartner(f, s)
                                                                                  : NULL;
    int w = libretro_host_amiga_spritesPixels(f, s, partner, pix, sizeof(pix));
    if (w <= 0 || px >= w) {
        return 0;
    }
    int p = pix[py * w + px];
    int vpos = s->lineCount ? f->lines[s->lineFirst + py].vpos : 0;
    uint32_t rgb = libretro_host_amiga_spritesColor(s, p, partner ? 1 : 0);
    if (!p) {
        snprintf(out, cap, "pixel (%d, %d), line %d: transparent", px, py, vpos);
    } else if (partner) {
        int odd = p >> 2;
        int even = p & 3;
        snprintf(out, cap, "pixel (%d, %d), line %d: SPR%u bits %d%d + SPR%u bits %d%d = colour %d $%03X", px, py, vpos,
                 (unsigned)s->channel, (odd >> 1) & 1, odd & 1, (unsigned)partner->channel, (even >> 1) & 1, even & 1,
                 p, (unsigned)amiga_sprites_ui_rgb12(rgb));
    } else {
        int bank = (s->channel >> 1) * 4;
        snprintf(out, cap, "pixel (%d, %d), line %d: bits %d%d = colour %d (COLOR%d) $%03X", px, py, vpos, (p >> 1) & 1,
                 p & 1, p, 16 + bank + p, (unsigned)amiga_sprites_ui_rgb12(rgb));
    }
    return 1;
}

static void
amiga_sprites_ui_tooltipFor(const e9k_debug_ami_sprite_frame_t *f, int index, const char *pixelLine, char *out,
                            size_t cap)
{
    const e9k_debug_ami_sprite_t *s = &f->sprites[index];
    char ctlFrom[192];
    char dataFrom[192];
    amiga_sprites_ui_describeAddr(s->source, s->ctlAddr, ctlFrom, sizeof(ctlFrom));
    if (s->lineCount) {
        amiga_sprites_ui_describeAddr(s->dataSource, s->dataAddr, dataFrom, sizeof(dataFrom));
        int mask = libretro_host_amiga_spritesLineSources(f, s);
        if (mask & ~(1 << s->dataSource)) {
            char all[64];
            size_t dl = strlen(dataFrom);
            libretro_host_amiga_spritesSourcesText(mask, all, sizeof(all));
            snprintf(dataFrom + dl, sizeof(dataFrom) - dl, " (lines written by %s)", all);
        }
    } else {
        snprintf(dataFrom, sizeof(dataFrom), "no data words this frame");
    }
    int first = s->lineCount ? f->lines[s->lineFirst].vpos : s->vstart;
    char att[64] = "";
    int pairedWith = amiga_sprites_ui_pairedWith(f, index);
    if (s->attached) {
        snprintf(att, sizeof(att), " attached to SPR%u (15 colours)", (unsigned)(s->channel - 1));
    } else if (pairedWith >= 0) {
        snprintf(att, sizeof(att), " (the even half of SPR%u's attached pair)", (unsigned)f->sprites[pairedWith].channel);
    }
    const char *fine = s->hfine == 1 ? ".25" : s->hfine == 2 ? ".5" : s->hfine == 3 ? ".75" : "";
    size_t len = 0;
    if (pixelLine && pixelLine[0]) {
        len = (size_t)snprintf(out, cap, "%s\n\n", pixelLine);
    }
    if (len < cap) {
        len += (size_t)snprintf(out + len, cap - len,
                                "SPR%u%s\nSPR%uPOS $%04X  SPR%uCTL $%04X\nVSTART %u  VSTOP %u  HSTART %u%s (lores px)\n"
                                "%u lines shown from line %d, %u px wide%s\ncontrol words: %s\ndata: %s\n"
                                "double-click: detail view\ncolours:",
                                (unsigned)s->channel, att, (unsigned)s->channel, (unsigned)s->pos,
                                (unsigned)s->channel, (unsigned)s->ctl, (unsigned)s->vstart, (unsigned)s->vstop,
                                (unsigned)s->hstart, fine, (unsigned)s->lineCount, first, (unsigned)s->width,
                                s->res == 2 ? ", hires" : s->res == 3 ? ", superhires" : "", ctlFrom, dataFrom);
    }
    if (len >= cap) {
        len = cap - 1;
    }
    int n = s->attached ? 16 : 4;
    for (int c = 1; c < n && len + 10 < cap; c++) {
        uint32_t rgb = libretro_host_amiga_spritesColor(s, c, s->attached);
        len += (size_t)snprintf(out + len, cap - len, " %s$%03X", (c % 8) == 0 ? "\n  " : "",
                                (unsigned)amiga_sprites_ui_rgb12(rgb));
    }
}

/* The scale a picture h lines high is drawn at, for the list. */
static int
amiga_sprites_ui_listScale(int h, int fitH)
{
    int zoom = amiga_sprites_ui.zoom;
    if (zoom > 0) {
        return zoom;
    }
    int scale = h > 0 ? fitH / h : 1;
    return scale < 1 ? 1 : (scale > 4 ? 4 : scale);
}

/* Draw a card's pictures from x (vertically centred in a band at y of height bandH). Returns the width used. With
 * draw 0 it only measures. */
static int
amiga_sprites_ui_drawPics(e9ui_context_t *ctx, TTF_Font *font, const e9k_debug_ami_sprite_frame_t *f, int index, int x,
                          int y, int bandH, int scale, int squeezeH, int gridFrom, int draw, int *outPicH)
{
    amiga_sprites_ui_state_t *st = &amiga_sprites_ui;
    SDL_Renderer *r = ctx->renderer;
    amiga_sprites_ui_pic_t pics[3];
    int n = amiga_sprites_ui_cardPics(f, index, pics);
    int pad = e9ui_scale_px(ctx, 6);
    int cx = x;
    int maxH = 0;
    static const char *const joins[3] = { "", "+", "=" };
    SDL_Color dim = { 140, 146, 156, 255 };
    for (int k = 0; k < n; k++) {
        if (k > 0) {
            int jw = amiga_sprites_ui_textWidth(ctx, font, joins[k]);
            if (draw) {
                amiga_sprites_ui_text(ctx, font, cx + pad, y + (bandH - TTF_FontHeight(font)) / 2, jw, joins[k], dim);
            }
            cx += jw + pad * 2;
        }
        SDL_Rect ar = pics[k].atlas;
        int lines = f->sprites[pics[k].spriteIndex].lineCount;
        int pw = ar.w > 0 ? ar.w * scale : e9ui_scale_px(ctx, 32);
        int ph = ar.h > 0 ? ar.h * scale : (lines ? lines * scale : e9ui_scale_px(ctx, 16));
        if (squeezeH > 0 && ph > squeezeH) {
            pw = pw * squeezeH / ph;
            ph = squeezeH;
            if (pw < 1) {
                pw = 1;
            }
        }
        if (ph > maxH) {
            maxH = ph;
        }
        if (draw) {
            int py = y + (bandH - ph) / 2;
            amiga_sprites_ui_fill(r, cx, py, pw, ph, 34, 34, 40);
            if (ar.w > 0 && st->atlas) {
                SDL_Rect dst = { cx, py, pw, ph };
                SDL_RenderCopy(r, st->atlas, &ar, &dst);
            }
            if (gridFrom > 0 && ar.w > 0 && pw / ar.w >= gridFrom) {
                SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
                SDL_SetRenderDrawColor(r, 0, 0, 0, 90);
                for (int gx = 1; gx < ar.w; gx++) {
                    int lx = cx + gx * pw / ar.w;
                    SDL_RenderDrawLine(r, lx, py, lx, py + ph - 1);
                }
                for (int gy = 1; gy < ar.h; gy++) {
                    int ly = py + gy * ph / ar.h;
                    SDL_RenderDrawLine(r, cx, ly, cx + pw - 1, ly);
                }
                SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
            }
            int isSel = st->selectedIndex == index;
            amiga_sprites_ui_frameRect(r, cx - 1, py - 1, pw + 2, ph + 2, isSel ? 255 : 70, isSel ? 210 : 70,
                                       isSel ? 90 : 80);
            if (st->picHitCount < AMIGA_SPRITES_UI_MAX_PICS) {
                st->picHits[st->picHitCount++] = (amiga_sprites_ui_pic_hit_t){ { cx, py, pw, ph }, index, pics[k].kind };
            }
        }
        cx += pw;
    }
    if (outPicH) {
        *outPicH = maxH;
    }
    return cx - x;
}

static void
amiga_sprites_ui_drawScrollbar(SDL_Renderer *r, SDL_Rect track, int content, int view, int scroll, int vertical)
{
    if (content <= view || track.w <= 0 || track.h <= 0) {
        return;
    }
    amiga_sprites_ui_fill(r, track.x, track.y, track.w, track.h, 22, 22, 28);
    int len = vertical ? track.h : track.w;
    int thumb = (int)((long long)len * view / content);
    if (thumb < 20) {
        thumb = 20;
    }
    int pos = (int)((long long)(len - thumb) * scroll / (content - view));
    if (vertical) {
        amiga_sprites_ui_fill(r, track.x + 1, track.y + pos, track.w - 2, thumb, 90, 94, 108);
    } else {
        amiga_sprites_ui_fill(r, track.x + pos, track.y + 1, thumb, track.h - 2, 90, 94, 108);
    }
}

static int
amiga_sprites_ui_isDocked(void)
{
    for (int i = 0; i < ui_layoutPanelCount(); i++) {
        ui_layout_panel_t p;
        if (ui_layoutPanel(i, &p) && p.id && strcmp(p.id, AMIGA_SPRITES_UI_PANEL_ID) == 0) {
            return p.docked && !p.floating;
        }
    }
    return 0;
}

static void
amiga_sprites_ui_dockToggle(void)
{
    char a0[] = "layout";
    char a1[8];
    char a2[] = AMIGA_SPRITES_UI_PANEL_ID;
    snprintf(a1, sizeof(a1), "%s", amiga_sprites_ui_isDocked() ? "float" : "dock");
    char *argv[3] = { a0, a1, a2 };
    char err[256];
    if (!ui_layoutRun(3, argv, err, sizeof(err))) {
        debug_error("sprites: %s", err);
    }
}

/* The channel's use-th use (0 based), or -1. */
static int
amiga_sprites_ui_findUse(const e9k_debug_ami_sprite_frame_t *f, int channel, int use)
{
    int n = 0;
    for (uint32_t i = 0; i < f->count && i < E9K_DEBUG_AMI_SPRITE_MAX; i++) {
        if (f->sprites[i].channel == channel) {
            if (n == use) {
                return (int)i;
            }
            n++;
        }
    }
    return -1;
}

static int
amiga_sprites_ui_useOf(const e9k_debug_ami_sprite_frame_t *f, int index)
{
    int n = 0;
    for (int i = 0; i < index; i++) {
        if (f->sprites[i].channel == f->sprites[index].channel) {
            n++;
        }
    }
    return n;
}

/* The words of a line as hex: 4, 8 or 16 digits by width. */
static void
amiga_sprites_ui_words(const uint16_t *w, int width, char *out, size_t cap)
{
    int n = width == 64 ? 4 : width == 32 ? 2 : 1;
    size_t len = 0;
    out[0] = '\0';
    for (int k = 0; k < n && len + 5 < cap; k++) {
        len += (size_t)snprintf(out + len, cap - len, "%04X", (unsigned)w[k]);
    }
}

static void
amiga_sprites_ui_renderDetail(e9ui_context_t *ctx, TTF_Font *font, const e9k_debug_ami_sprite_frame_t *f, e9ui_rect_t b,
                              int top)
{
    amiga_sprites_ui_state_t *st = &amiga_sprites_ui;
    SDL_Renderer *r = ctx->renderer;
    SDL_Color fg = { 220, 220, 228, 255 };
    SDL_Color dim = { 140, 146, 156, 255 };
    SDL_Color hot = { 255, 210, 90, 255 };
    int lineH = TTF_FontHeight(font);
    int pad = e9ui_scale_px(ctx, 8);
    int idx = -1;
    for (uint32_t i = 0; i < f->count && i < E9K_DEBUG_AMI_SPRITE_MAX; i++) {
        if (f->sprites[i].channel == st->detailChannel && f->sprites[i].vstart == st->detailVstart) {
            idx = (int)i;
            break;
        }
    }
    if (idx < 0) {
        idx = amiga_sprites_ui_findUse(f, st->detailChannel, st->detailUse);
    }
    char title[160];
    if (idx < 0) {
        snprintf(title, sizeof(title), "SPR%d use %d is not in this frame", st->detailChannel, st->detailUse + 1);
        amiga_sprites_ui_text(ctx, font, b.x + pad, top, b.w - 2 * pad, title, dim);
        return;
    }
    const e9k_debug_ami_sprite_t *s = &f->sprites[idx];
    int partnerIdx = s->attached ? amiga_sprites_ui_partnerIndex(f, idx) : -1;
    int pairedWith = amiga_sprites_ui_pairedWith(f, idx);
    int first = s->lineCount ? f->lines[s->lineFirst].vpos : s->vstart;
    snprintf(title, sizeof(title), "SPR%u use %d   x %u  y %d  h %u  %u px wide   POS %04X CTL %04X%s", (unsigned)s->channel,
             st->detailUse + 1, (unsigned)s->hstart, first, (unsigned)s->lineCount, (unsigned)s->width, (unsigned)s->pos,
             (unsigned)s->ctl, partnerIdx >= 0 ? "   attached pair: even alone + odd alone = together"
                                               : pairedWith >= 0 ? "   (even half of an attached pair)" : "");
    amiga_sprites_ui_text(ctx, font, b.x + pad, top, b.w - 2 * pad, title, fg);
    int y = top + lineH + pad / 2;
    int infoY = b.y + b.h - lineH - pad / 2;

    /* the table of words on the right */
    int tableW = amiga_sprites_ui_textWidth(ctx, font, partnerIdx >= 0 ? "line  even DATA/DATB      odd DATA/DATB     copper (DATB latched)"
                                                                         : "line  DATA/DATB   copper (DATB latched)");
    if (s->width == 64) {
        tableW += amiga_sprites_ui_textWidth(ctx, font, "000000000000000000000000") * (partnerIdx >= 0 ? 2 : 1);
    } else if (s->width == 32) {
        tableW += amiga_sprites_ui_textWidth(ctx, font, "00000000") * (partnerIdx >= 0 ? 2 : 1);
    }
    if (tableW > b.w / 2) {
        tableW = b.w / 2;
    }
    int tableX = b.x + b.w - pad - tableW;
    int picAreaW = tableX - pad * 2 - (b.x + pad);
    int picAreaH = infoY - pad - y;

    /* the largest whole scale that fits */
    int scale = 16;
    for (; scale > 1; scale--) {
        int ph = 0;
        int pw = amiga_sprites_ui_drawPics(ctx, font, f, idx, 0, 0, 0, scale, 0, 0, 0, &ph);
        if (pw <= picAreaW && ph <= picAreaH) {
            break;
        }
    }
    int squeeze = 0;
    {
        int ph = 0;
        amiga_sprites_ui_drawPics(ctx, font, f, idx, 0, 0, 0, scale, 0, 0, 0, &ph);
        if (ph > picAreaH) {
            squeeze = picAreaH;
        }
    }
    SDL_Rect picClip = { b.x, y, tableX - pad - b.x, picAreaH };
    SDL_RenderSetClipRect(r, &picClip);
    int ph = 0;
    amiga_sprites_ui_drawPics(ctx, font, f, idx, 0, 0, 0, scale, squeeze, 6, 0, &ph);
    amiga_sprites_ui_drawPics(ctx, font, f, idx, b.x + pad, y, ph, scale, squeeze, 6, 1, NULL);

    /* the pixel under the mouse */
    char info[200] = "";
    for (int k = 0; k < st->picHitCount; k++) {
        SDL_Point mp = { ctx->mouseX, ctx->mouseY };
        if (SDL_PointInRect(&mp, &st->picHits[k].rect)) {
            amiga_sprites_ui_pixelInfo(f, &st->picHits[k], mp.x, mp.y, info, sizeof(info));
            break;
        }
    }
    SDL_Rect infoClip = { b.x, infoY, b.w, lineH + pad };
    SDL_RenderSetClipRect(r, &infoClip);
    amiga_sprites_ui_text(ctx, font, b.x + pad, infoY, b.w - 2 * pad,
                          info[0] ? info : "point at a pixel for its colour and bits; double-click, Back or Esc: the list",
                          info[0] ? hot : dim);

    /* the words, scrolled with the wheel */
    SDL_Rect tableClip = { tableX, y, b.x + b.w - tableX, infoY - pad - y };
    SDL_RenderSetClipRect(r, &tableClip);
    amiga_sprites_ui_text(ctx, font, tableX, y, tableW, partnerIdx >= 0 ? "line  even DATA/DATB  odd DATA/DATB  by"
                                                                        : "line  DATA/DATB  by", dim);
    int rows = s->lineCount;
    int visible = (tableClip.h - lineH) / (lineH > 0 ? lineH : 1);
    if (st->detailScroll > rows - visible) {
        st->detailScroll = rows - visible;
    }
    if (st->detailScroll < 0) {
        st->detailScroll = 0;
    }
    const e9k_debug_ami_sprite_t *partner = partnerIdx >= 0 ? &f->sprites[partnerIdx] : NULL;
    for (int k = st->detailScroll; k < rows && k - st->detailScroll < visible; k++) {
        const e9k_debug_ami_sprite_line_t *ln = &f->lines[s->lineFirst + k];
        char a[20];
        char bw[20];
        char row[128];
        amiga_sprites_ui_words(ln->a, s->width, a, sizeof(a));
        amiga_sprites_ui_words(ln->b, s->width, bw, sizeof(bw));
        if (partner) {
            const e9k_debug_ami_sprite_line_t *pl = NULL;
            for (int q = 0; q < partner->lineCount; q++) {
                if (f->lines[partner->lineFirst + q].vpos == ln->vpos) {
                    pl = &f->lines[partner->lineFirst + q];
                    break;
                }
            }
            char pa[20] = "----";
            char pb[20] = "----";
            if (pl) {
                amiga_sprites_ui_words(pl->a, partner->width, pa, sizeof(pa));
                amiga_sprites_ui_words(pl->b, partner->width, pb, sizeof(pb));
            }
            snprintf(row, sizeof(row), "%3u   %s %s  %s %s  %s%s", (unsigned)ln->vpos, pa, pb, a, bw,
                     libretro_host_amiga_spritesSourceName(ln->source), (ln->written & 2) ? "" : " (DATB latched)");
        } else {
            snprintf(row, sizeof(row), "%3u   %s %s  %s%s", (unsigned)ln->vpos, a, bw,
                     libretro_host_amiga_spritesSourceName(ln->source), (ln->written & 2) ? "" : " (DATB latched)");
        }
        amiga_sprites_ui_text(ctx, font, tableX, y + lineH * (1 + k - st->detailScroll), tableW, row, fg);
    }
    if (rows > visible) {
        char more[48];
        snprintf(more, sizeof(more), "lines %d-%d of %d (wheel)", st->detailScroll + 1,
                 st->detailScroll + visible < rows ? st->detailScroll + visible : rows, rows);
        SDL_RenderSetClipRect(r, &infoClip);
        int mw = amiga_sprites_ui_textWidth(ctx, font, more);
        amiga_sprites_ui_text(ctx, font, b.x + b.w - pad - mw, infoY, mw, more, dim);
    }
}

static void
amiga_sprites_ui_bodyRender(e9ui_component_t *self, e9ui_context_t *ctx)
{
    amiga_sprites_ui_state_t *st = &amiga_sprites_ui;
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
    amiga_sprites_ui_fill(r, b.x, b.y, b.w, b.h, 8, 8, 10);
    SDL_Color fg = { 220, 220, 228, 255 };
    SDL_Color dim = { 140, 146, 156, 255 };
    SDL_Color hot = { 255, 210, 90, 255 };
    int lineH = TTF_FontHeight(font);
    int pad = e9ui_scale_px(ctx, 8);
    st->hitCount = 0;
    st->picHitCount = 0;
    st->buttonCount = 0;
    st->hoverIndex = -1;
    st->vTrack = (SDL_Rect){ 0, 0, 0, 0 };
    st->hTrack = (SDL_Rect){ 0, 0, 0, 0 };

    const e9k_debug_ami_sprite_frame_t *f = st->hasFrame ? st->frame : NULL;
    if (!f) {
        amiga_sprites_ui_text(ctx, font, b.x + pad, b.y + pad, b.w - 2 * pad,
                              libretro_host_amiga_spritesInUse(0) ? "NO SPRITE FRAME YET (run a frame)"
                                                                  : "THE CORE DOES NOT REPORT SPRITES (rebuild ami9000)",
                              fg);
        e9ui_setTooltip(self, NULL);
        if (hadClip) {
            SDL_RenderSetClipRect(r, &prevClip);
        } else {
            SDL_RenderSetClipRect(r, NULL);
        }
        return;
    }
    amiga_sprites_ui_buildAtlas(ctx);

    /* header: what the frame is, then the controls */
    char head[256];
    int spriteDma = (f->dmacon & 0x0200) && (f->dmacon & 0x0020);
    if (f->aga) {
        snprintf(head, sizeof(head), "frame %llu   sprite DMA %s   AGA  FMODE $%04X  BPLCON4 $%04X (banks even %u, odd %u)   "
                 "%u sprites%s",
                 (unsigned long long)f->frameNo, spriteDma ? "on" : "off", (unsigned)f->fmode, (unsigned)f->bplcon4,
                 (unsigned)((f->bplcon4 >> 4) & 15), (unsigned)(f->bplcon4 & 15), (unsigned)f->count,
                 f->dropped ? " (some did not fit)" : "");
    } else {
        snprintf(head, sizeof(head), "frame %llu   sprite DMA %s   %u sprites%s", (unsigned long long)f->frameNo,
                 spriteDma ? "on" : "off", (unsigned)f->count, f->dropped ? " (some did not fit)" : "");
    }
    amiga_sprites_ui_text(ctx, font, b.x + pad, b.y + pad, b.w - 2 * pad, head, dim);
    int by = b.y + pad + lineH + pad / 2;
    int bx = b.x + pad;
    int gap = e9ui_scale_px(ctx, 4);
    if (st->detailChannel >= 0) {
        bx += amiga_sprites_ui_button(ctx, font, bx, by, "< Back", 0, AMIGA_SPRITES_UI_BTN_BACK, 0) + gap * 3;
    } else {
        bx += amiga_sprites_ui_text(ctx, font, bx, by + e9ui_scale_px(ctx, 1), 200, "zoom", dim) + gap * 2;
        static const int zooms[5] = { 0, 1, 2, 4, 8 };
        static const char *const zoomNames[5] = { "Fit", "1x", "2x", "4x", "8x" };
        for (int k = 0; k < 5; k++) {
            bx += amiga_sprites_ui_button(ctx, font, bx, by, zoomNames[k], st->zoom == zooms[k], AMIGA_SPRITES_UI_BTN_ZOOM,
                                          zooms[k]) + gap;
        }
    }
    bx += gap * 3;
    amiga_sprites_ui_button(ctx, font, bx, by, st->paused ? "Paused (click: live)" : "Pause", st->paused,
                            AMIGA_SPRITES_UI_BTN_PAUSE, 0);
    {
        const char *dockLabel = amiga_sprites_ui_isDocked() ? "Float" : "Dock";
        int dw = amiga_sprites_ui_textWidth(ctx, font, dockLabel) + e9ui_scale_px(ctx, 12);
        amiga_sprites_ui_button(ctx, font, b.x + b.w - pad - dw, by, dockLabel, 0, AMIGA_SPRITES_UI_BTN_DOCK, 0);
    }
    int top = by + lineH + e9ui_scale_px(ctx, 2) + pad / 2;

    if (st->detailChannel >= 0) {
        amiga_sprites_ui_renderDetail(ctx, font, f, b, top);
        e9ui_setTooltip(self, NULL);
        if (hadClip) {
            SDL_RenderSetClipRect(r, &prevClip);
        } else {
            SDL_RenderSetClipRect(r, NULL);
        }
        return;
    }

    /* rows: one a channel, its cards scrolled sideways; the label column stays */
    int sbW = e9ui_scale_px(ctx, 10);
    int labelW = e9ui_scale_px(ctx, 54);
    int textH = lineH * 4;
    int cardTextW = e9ui_scale_px(ctx, 190);
    int rowH[AMIGA_SPRITES_UI_CHANNELS];
    int contentH = 0;
    int contentW = 0;
    for (int ch = 0; ch < AMIGA_SPRITES_UI_CHANNELS; ch++) {
        int h = textH;
        int w = 0;
        for (uint32_t i = 0; i < f->count && i < E9K_DEBUG_AMI_SPRITE_MAX; i++) {
            if (f->sprites[i].channel != ch) {
                continue;
            }
            int scale = amiga_sprites_ui_listScale(f->sprites[i].lineCount, textH);
            int ph = 0;
            int pw = amiga_sprites_ui_drawPics(ctx, font, f, (int)i, 0, 0, 0, scale, st->zoom ? 0 : textH, 0, 0, &ph);
            if (ph > h) {
                h = ph;
            }
            w += pw + pad + cardTextW + pad;
        }
        rowH[ch] = h + pad;
        if (w > contentW) {
            contentW = w;
        }
    }
    /* a row that needed more room lately keeps it a while, so rows below do not jump from frame to frame */
    int newFrame = f->frameNo != st->layoutFrameNo;
    st->layoutFrameNo = f->frameNo;
    for (int ch = 0; ch < AMIGA_SPRITES_UI_CHANNELS; ch++) {
        if (rowH[ch] >= st->heldRowH[ch]) {
            st->heldRowH[ch] = rowH[ch];
            st->heldRowAge[ch] = 0;
        } else if (st->heldRowAge[ch] < AMIGA_SPRITES_UI_HOLD_FRAMES) {
            st->heldRowAge[ch] += newFrame;
            rowH[ch] = st->heldRowH[ch];
        } else {
            st->heldRowH[ch] = rowH[ch];
            st->heldRowAge[ch] = 0;
        }
        contentH += rowH[ch] + pad / 2;
    }
    if (contentW >= st->heldW) {
        st->heldW = contentW;
        st->heldWAge = 0;
    } else if (st->heldWAge < AMIGA_SPRITES_UI_HOLD_FRAMES) {
        st->heldWAge += newFrame;
        contentW = st->heldW;
    } else {
        st->heldW = contentW;
        st->heldWAge = 0;
    }
    int viewX = b.x + pad + labelW;
    int viewW = b.x + b.w - sbW - viewX;
    int viewH = b.y + b.h - top;
    if (contentW > viewW) {
        viewH -= sbW;
    }
    st->contentH = contentH;
    st->contentW = contentW;
    st->viewW = viewW;
    st->viewH = viewH;
    if (st->scrollY > contentH - viewH) {
        st->scrollY = contentH - viewH;
    }
    if (st->scrollY < 0) {
        st->scrollY = 0;
    }
    if (st->scrollX > contentW - viewW) {
        st->scrollX = contentW - viewW;
    }
    if (st->scrollX < 0) {
        st->scrollX = 0;
    }
    SDL_Point mp = { ctx->mouseX, ctx->mouseY };
    SDL_Rect cardsClip = { viewX, top, viewW, viewH };
    SDL_Rect rowsClip = { b.x, top, b.w - sbW, viewH };
    int ry = top - st->scrollY;
    char pixelLine[200] = "";
    for (int ch = 0; ch < AMIGA_SPRITES_UI_CHANNELS; ch++) {
        int h = rowH[ch];
        if (ry + h < top || ry > top + viewH) {
            ry += h + pad / 2;
            continue;
        }
        SDL_RenderSetClipRect(r, &rowsClip);
        int selRow = st->selectedChannel == ch;
        int chOn = amiga_custom_ui_getSpriteChannelEnabled(ch);
        if (chOn) {
            amiga_sprites_ui_fill(r, b.x + pad / 2, ry, b.w - pad - sbW, h, selRow ? 30 : 18, selRow ? 34 : 18,
                                  selRow ? 48 : 22);
        } else {
            amiga_sprites_ui_fill(r, b.x + pad / 2, ry, b.w - pad - sbW, h, 26, 12, 12);
        }
        char label[32];
        snprintf(label, sizeof(label), "SPR%d", ch);
        amiga_sprites_ui_text(ctx, font, b.x + pad, ry + pad / 2, labelW, label, selRow ? hot : fg);
        int count = 0;
        for (uint32_t i = 0; i < f->count; i++) {
            if (f->sprites[i].channel == ch) {
                count++;
            }
        }
        snprintf(label, sizeof(label), count == 1 ? "1 use" : "%d uses", count);
        amiga_sprites_ui_text(ctx, font, b.x + pad, ry + pad / 2 + lineH, labelW, label, dim);
        {
            /* the on box: draws the channel or not (Shift+click: only this one) */
            int box = lineH - e9ui_scale_px(ctx, 4);
            int bxx = b.x + pad;
            int byy = ry + pad / 2 + lineH * 2 + e9ui_scale_px(ctx, 3);
            amiga_sprites_ui_frameRect(r, bxx, byy, box, box, 150, 156, 168);
            if (chOn) {
                amiga_sprites_ui_fill(r, bxx + 3, byy + 3, box - 6, box - 6, 120, 200, 120);
            }
            int lw = amiga_sprites_ui_text(ctx, font, bxx + box + e9ui_scale_px(ctx, 4), byy - e9ui_scale_px(ctx, 3),
                                           labelW - box, chOn ? "on" : "off", chOn ? fg : (SDL_Color){ 240, 110, 110, 255 });
            if (st->buttonCount < AMIGA_SPRITES_UI_MAX_BUTTONS) {
                st->buttons[st->buttonCount++] = (amiga_sprites_ui_button_t){
                    { bxx - 2, byy - 2, box + lw + e9ui_scale_px(ctx, 8), box + 4 }, AMIGA_SPRITES_UI_BTN_CHANNEL, ch };
            }
        }

        SDL_RenderSetClipRect(r, &cardsClip);
        int cx = viewX - st->scrollX;
        for (uint32_t i = 0; i < f->count && i < E9K_DEBUG_AMI_SPRITE_MAX; i++) {
            const e9k_debug_ami_sprite_t *s = &f->sprites[i];
            if (s->channel != ch) {
                continue;
            }
            int scale = amiga_sprites_ui_listScale(s->lineCount, textH);
            int squeeze = st->zoom ? 0 : textH;
            int picW = amiga_sprites_ui_drawPics(ctx, font, f, (int)i, 0, 0, 0, scale, squeeze, 0, 0, NULL);
            int cardW = picW + pad + cardTextW;
            if (cx + cardW >= viewX && cx <= viewX + viewW) {
                amiga_sprites_ui_drawPics(ctx, font, f, (int)i, cx, ry + pad / 2, h - pad, scale, squeeze, 6, 1, NULL);
                int tx = cx + picW + pad;
                int tw = cardTextW - pad;
                char t1[96];
                char t2[96];
                char t3[160];
                int first = s->lineCount ? f->lines[s->lineFirst].vpos : s->vstart;
                int pairedWith = amiga_sprites_ui_pairedWith(f, (int)i);
                snprintf(t1, sizeof(t1), "x %u  y %d  h %u%s", (unsigned)s->hstart, first, (unsigned)s->lineCount,
                         s->attached ? "  att" : pairedWith >= 0 ? "  pair" : "");
                snprintf(t2, sizeof(t2), "POS %04X CTL %04X", (unsigned)s->pos, (unsigned)s->ctl);
                amiga_sprites_ui_describeAddr(s->source, s->ctlAddr, t3, sizeof(t3));
                amiga_sprites_ui_text(ctx, font, tx, ry + pad / 2, tw, t1, fg);
                amiga_sprites_ui_text(ctx, font, tx, ry + pad / 2 + lineH, tw, t2, fg);
                amiga_sprites_ui_text(ctx, font, tx, ry + pad / 2 + lineH * 2, tw, t3,
                                      s->source == E9K_DEBUG_AMI_SPRITE_SRC_DMA ? dim : hot);
                int n = s->attached ? 15 : 3;
                int sw = lineH * 2 / 3;
                int sy = ry + pad / 2 + lineH * 3 + (lineH - sw) / 2;
                int maxSw = (tw - 2) / n;
                if (sw > maxSw) {
                    sw = maxSw;
                }
                for (int c = 1; c <= n && sw > 1; c++) {
                    uint32_t rgb = libretro_host_amiga_spritesColor(s, c, s->attached);
                    amiga_sprites_ui_fill(r, tx + (c - 1) * sw, sy, sw - 1, sw, (Uint8)(rgb >> 16), (Uint8)(rgb >> 8),
                                          (Uint8)rgb);
                }
                SDL_Rect cr = { cx, ry, cardW, h };
                if (st->hitCount < E9K_DEBUG_AMI_SPRITE_MAX) {
                    st->hits[st->hitCount].rect = cr;
                    st->hits[st->hitCount].index = (int)i;
                    st->hitCount++;
                }
                if (SDL_PointInRect(&mp, &cr) && SDL_PointInRect(&mp, &cardsClip)) {
                    st->hoverIndex = (int)i;
                }
            }
            cx += cardW + pad;
        }
        ry += h + pad / 2;
    }
    st->hoverChannel = st->hoverIndex >= 0 ? f->sprites[st->hoverIndex].channel : -1;
    if (st->message[0] && f->frameNo < st->messageFrame + 150 && f->frameNo + 1 >= st->messageFrame) {
        SDL_RenderSetClipRect(r, &clip);
        int mw = amiga_sprites_ui_textWidth(ctx, font, st->message);
        int mx = b.x + b.w - sbW - pad - mw;
        amiga_sprites_ui_fill(r, mx - pad / 2, b.y + b.h - lineH - pad, mw + pad, lineH + pad / 2, 30, 50, 30);
        amiga_sprites_ui_text(ctx, font, mx, b.y + b.h - lineH - pad * 3 / 4, mw, st->message, fg);
    }
    if (st->hoverIndex >= 0) {
        for (int k = 0; k < st->picHitCount; k++) {
            if (st->picHits[k].index == st->hoverIndex && SDL_PointInRect(&mp, &st->picHits[k].rect)) {
                amiga_sprites_ui_pixelInfo(f, &st->picHits[k], mp.x, mp.y, pixelLine, sizeof(pixelLine));
                break;
            }
        }
        amiga_sprites_ui_tooltipFor(f, st->hoverIndex, pixelLine, st->tip, sizeof(st->tip));
        e9ui_setTooltip(self, st->tip);
    } else {
        e9ui_setTooltip(self, NULL);
    }

    SDL_RenderSetClipRect(r, &clip);
    st->vTrack = (SDL_Rect){ b.x + b.w - sbW, top, sbW, viewH };
    st->hTrack = (SDL_Rect){ viewX, top + viewH, viewW, sbW };
    amiga_sprites_ui_drawScrollbar(r, st->vTrack, contentH, viewH, st->scrollY, 1);
    amiga_sprites_ui_drawScrollbar(r, st->hTrack, contentW, viewW, st->scrollX, 0);
    if (hadClip) {
        SDL_RenderSetClipRect(r, &prevClip);
    } else {
        SDL_RenderSetClipRect(r, NULL);
    }
}

static void
amiga_sprites_ui_clampScroll(void)
{
    amiga_sprites_ui_state_t *st = &amiga_sprites_ui;
    int maxY = st->contentH - st->viewH;
    int maxX = st->contentW - st->viewW;
    st->scrollY = st->scrollY > maxY ? maxY : st->scrollY;
    st->scrollX = st->scrollX > maxX ? maxX : st->scrollX;
    st->scrollY = st->scrollY < 0 ? 0 : st->scrollY;
    st->scrollX = st->scrollX < 0 ? 0 : st->scrollX;
}

static void
amiga_sprites_ui_setZoom(int zoom)
{
    amiga_sprites_ui_state_t *st = &amiga_sprites_ui;
    if (zoom != st->zoom) {
        st->zoom = zoom;
        config_saveConfig();
    }
}

/* Thumb position for a click or drag on a track: scroll so the thumb's middle sits at the mouse. */
static int
amiga_sprites_ui_trackScroll(SDL_Rect track, int content, int view, int mouse, int vertical)
{
    int len = vertical ? track.h : track.w;
    int start = vertical ? track.y : track.x;
    if (content <= view || len <= 0) {
        return 0;
    }
    int thumb = (int)((long long)len * view / content);
    if (thumb < 20) {
        thumb = 20;
    }
    int pos = mouse - start - thumb / 2;
    if (len - thumb <= 0) {
        return 0;
    }
    return (int)((long long)pos * (content - view) / (len - thumb));
}

/* Only channel ch drawn; when it already is the only one, all of them. */
static void
amiga_sprites_ui_solo(int ch)
{
    int onlyThis = amiga_custom_ui_getSpriteChannelEnabled(ch);
    for (int c = 0; c < AMIGA_SPRITES_UI_CHANNELS; c++) {
        if (c != ch && amiga_custom_ui_getSpriteChannelEnabled(c)) {
            onlyThis = 0;
        }
    }
    for (int c = 0; c < AMIGA_SPRITES_UI_CHANNELS; c++) {
        amiga_custom_ui_setSpriteChannelEnabled(c, onlyThis ? 1 : c == ch);
    }
}

static void
amiga_sprites_ui_defaultPngPath(const e9k_debug_ami_sprite_frame_t *f, int index, char *out, size_t cap)
{
    const char *dir = debugger.libretro.saveDir[0] && settings_pathExistsDir(debugger.libretro.saveDir)
                          ? debugger.libretro.saveDir : ".";
    const e9k_debug_ami_sprite_t *s = &f->sprites[index];
    snprintf(out, cap, "%s/sprite%u_y%u_frame%llu.png", dir, (unsigned)s->channel, (unsigned)s->vstart,
             (unsigned long long)f->frameNo);
}

static int
amiga_sprites_ui_bodyHandleEvent(e9ui_component_t *self, e9ui_context_t *ctx, const e9ui_event_t *ev)
{
    amiga_sprites_ui_state_t *st = &amiga_sprites_ui;
    SDL_Point mp = { ctx->mouseX, ctx->mouseY };
    SDL_Rect body = { self->bounds.x, self->bounds.y, self->bounds.w, self->bounds.h };
    int lineH = TTF_FontHeight(e9ui->theme.text.source ? e9ui->theme.text.source : ctx->font);
    if (ev->type == SDL_MOUSEWHEEL) {
        if (!SDL_PointInRect(&mp, &body)) {
            return 0;
        }
        SDL_Keymod mods = SDL_GetModState();
        if (st->detailChannel >= 0) {
            st->detailScroll -= ev->wheel.y * 3;
        } else if (mods & KMOD_CTRL) {
            static const int zooms[5] = { 0, 1, 2, 4, 8 };
            int k = 0;
            while (k < 4 && zooms[k] != st->zoom) {
                k++;
            }
            k += ev->wheel.y > 0 ? 1 : (ev->wheel.y < 0 ? -1 : 0);
            k = k < 0 ? 0 : (k > 4 ? 4 : k);
            amiga_sprites_ui_setZoom(zooms[k]);
        } else if ((mods & KMOD_SHIFT) || ev->wheel.x) {
            int d = ev->wheel.x ? ev->wheel.x : ev->wheel.y;
            st->scrollX -= d * lineH * 4;
            amiga_sprites_ui_clampScroll();
        } else {
            st->scrollY -= ev->wheel.y * lineH * 3;
            amiga_sprites_ui_clampScroll();
        }
        return 1;
    }
    if (ev->type == SDL_MOUSEMOTION && st->drag != AMIGA_SPRITES_UI_DRAG_NONE) {
        if (st->drag == AMIGA_SPRITES_UI_DRAG_V) {
            st->scrollY = amiga_sprites_ui_trackScroll(st->vTrack, st->contentH, st->viewH, ev->motion.y, 1);
        } else {
            st->scrollX = amiga_sprites_ui_trackScroll(st->hTrack, st->contentW, st->viewW, ev->motion.x, 0);
        }
        amiga_sprites_ui_clampScroll();
        return 1;
    }
    if (ev->type == SDL_MOUSEBUTTONUP && ev->button.button == SDL_BUTTON_LEFT && st->drag != AMIGA_SPRITES_UI_DRAG_NONE) {
        st->drag = AMIGA_SPRITES_UI_DRAG_NONE;
        return 1;
    }
    if (ev->type == SDL_KEYDOWN && ev->key.keysym.sym == SDLK_ESCAPE && st->detailChannel >= 0 &&
        SDL_PointInRect(&mp, &body)) {
        st->detailChannel = -1;
        return 1;
    }
    if (ev->type == SDL_MOUSEBUTTONDOWN && ev->button.button == SDL_BUTTON_RIGHT && st->hasFrame &&
        st->detailChannel < 0) {
        SDL_Point p = { ev->button.x, ev->button.y };
        for (int i = 0; i < st->hitCount; i++) {
            if (SDL_PointInRect(&p, &st->hits[i].rect)) {
                e9ui_menu_claimRightClick();   /* a card: its own right-click (PNG) */
                char path[PATH_MAX];
                char err[256];
                amiga_sprites_ui_defaultPngPath(st->frame, st->hits[i].index, path, sizeof(path));
                if (amiga_sprites_ui_writePng(st->frame, st->hits[i].index, 1, path, err, sizeof(err))) {
                    snprintf(st->message, sizeof(st->message), "saved %s", path);
                    debug_printf("sprites: saved %s", path);
                } else {
                    snprintf(st->message, sizeof(st->message), "%s", err);
                    debug_error("sprites: %s", err);
                }
                st->messageFrame = st->frame->frameNo;
                return 1;
            }
        }
        return 0;
    }
    if (ev->type == SDL_MOUSEBUTTONDOWN && ev->button.button == SDL_BUTTON_LEFT) {
        SDL_Point p = { ev->button.x, ev->button.y };
        if (!SDL_PointInRect(&p, &body)) {
            return 0;
        }
        for (int i = 0; i < st->buttonCount; i++) {
            if (SDL_PointInRect(&p, &st->buttons[i].rect)) {
                switch (st->buttons[i].action) {
                case AMIGA_SPRITES_UI_BTN_ZOOM:
                    amiga_sprites_ui_setZoom(st->buttons[i].value);
                    break;
                case AMIGA_SPRITES_UI_BTN_DOCK:
                    amiga_sprites_ui_dockToggle();
                    break;
                case AMIGA_SPRITES_UI_BTN_BACK:
                    st->detailChannel = -1;
                    break;
                case AMIGA_SPRITES_UI_BTN_PAUSE:
                    st->paused = !st->paused;
                    break;
                case AMIGA_SPRITES_UI_BTN_CHANNEL:
                    if (SDL_GetModState() & KMOD_SHIFT) {
                        amiga_sprites_ui_solo(st->buttons[i].value);
                    } else {
                        int c = st->buttons[i].value;
                        amiga_custom_ui_setSpriteChannelEnabled(c, !amiga_custom_ui_getSpriteChannelEnabled(c));
                    }
                    break;
                default:
                    break;
                }
                return 1;
            }
        }
        if (st->detailChannel >= 0) {
            if (ev->button.clicks >= 2) {
                st->detailChannel = -1;
            }
            return 1;
        }
        if (st->contentH > st->viewH && SDL_PointInRect(&p, &st->vTrack)) {
            st->drag = AMIGA_SPRITES_UI_DRAG_V;
            st->scrollY = amiga_sprites_ui_trackScroll(st->vTrack, st->contentH, st->viewH, p.y, 1);
            amiga_sprites_ui_clampScroll();
            return 1;
        }
        if (st->contentW > st->viewW && SDL_PointInRect(&p, &st->hTrack)) {
            st->drag = AMIGA_SPRITES_UI_DRAG_H;
            st->scrollX = amiga_sprites_ui_trackScroll(st->hTrack, st->contentW, st->viewW, p.x, 0);
            amiga_sprites_ui_clampScroll();
            return 1;
        }
        for (int i = 0; i < st->hitCount; i++) {
            if (SDL_PointInRect(&p, &st->hits[i].rect)) {
                int idx = st->hits[i].index;
                if (!st->hasFrame || idx >= (int)st->frame->count) {
                    return 1;
                }
                const e9k_debug_ami_sprite_t *s = &st->frame->sprites[idx];
                if (ev->button.clicks >= 2) {
                    st->detailChannel = s->channel;
                    st->detailUse = amiga_sprites_ui_useOf(st->frame, idx);
                    st->detailVstart = s->vstart;
                    st->detailScroll = 0;
                    st->selectedIndex = idx;
                    st->selectedChannel = s->channel;
                } else if (st->selectedIndex == idx) {
                    st->selectedIndex = -1;
                    st->selectedChannel = -1;
                } else {
                    st->selectedIndex = idx;
                    st->selectedChannel = s->channel;
                    uint32_t addr = s->lineCount && s->dataSource == E9K_DEBUG_AMI_SPRITE_SRC_DMA ? s->dataAddr
                                                                                                  : s->ctlAddr;
                    if (s->source == E9K_DEBUG_AMI_SPRITE_SRC_DMA) {
                        addr = s->ctlAddr;
                    }
                    memory_showAddress(addr);
                }
                return 1;
            }
        }
        return 0;
    }
    return 0;
}

static void
amiga_sprites_ui_bodyLayout(e9ui_component_t *self, e9ui_context_t *ctx, e9ui_rect_t bounds)
{
    (void)ctx;
    self->bounds = bounds;
    amiga_sprites_ui_clampScroll();
}

static e9ui_component_t *
amiga_sprites_ui_makeBody(void)
{
    e9ui_component_t *body = (e9ui_component_t *)alloc_calloc(1, sizeof(*body));
    if (!body) {
        return NULL;
    }
    body->name = "amiga_sprites_ui_body";
    body->layout = amiga_sprites_ui_bodyLayout;
    body->render = amiga_sprites_ui_bodyRender;
    body->handleEvent = amiga_sprites_ui_bodyHandleEvent;
    return body;
}

static void
amiga_sprites_ui_windowCloseRequested(e9ui_window_t *window, void *user)
{
    (void)window;
    (void)user;
    amiga_sprites_ui_toggle();
}

static void
amiga_sprites_ui_saveRect(void)
{
    if (amiga_sprites_ui.windowState.open &&
        e9ui_windowCaptureStateRectChanged(&amiga_sprites_ui.windowState, &e9ui->ctx)) {
        config_saveConfig();
    }
}

/* The window's own options on the right-click menu (context_menu.c). */
static void
amiga_sprites_ui_fillMenu(struct e9ui_menu *menu, void *user)
{
    (void)user;
    amiga_sprites_ui_state_t *st = &amiga_sprites_ui;
    e9ui_menu_t *zoom = e9ui_menu_addSubmenu(menu, "Zoom", NULL, 0);
    static const int zooms[] = { 0, 1, 2, 4, 8 };
    for (int i = 0; zoom && i < 5; i++) {
        char label[16];
        char line[32];
        snprintf(label, sizeof(label), zooms[i] ? "%dx" : "Fit", zooms[i]);
        snprintf(line, sizeof(line), zooms[i] ? "sprites zoom %d" : "sprites zoom fit", zooms[i]);
        context_menu_addCommand(zoom, label, NULL, st->zoom == zooms[i] ? E9UI_MENU_CHECKED : 0, line);
    }
    context_menu_addCommand(menu, "Pause", NULL, st->paused ? E9UI_MENU_CHECKED : 0,
                            st->paused ? "sprites live" : "sprites pause");
    e9ui_menu_t *show = e9ui_menu_addSubmenu(menu, "Channels in the picture", NULL, 0);
    e9ui_menu_t *solo = e9ui_menu_addSubmenu(menu, "Solo channel", NULL, 0);
    for (int ch = 0; ch < AMIGA_SPRITES_UI_CHANNELS; ch++) {
        char label[16];
        char line[32];
        int on = amiga_custom_ui_getSpriteChannelEnabled(ch);
        snprintf(label, sizeof(label), "Sprite %d", ch);
        snprintf(line, sizeof(line), "sprites %s %d", on ? "hide" : "show", ch);
        context_menu_addCommand(show, label, NULL, on ? E9UI_MENU_CHECKED : 0, line);
        snprintf(line, sizeof(line), "sprites solo %d", ch);
        context_menu_addCommand(solo, label, NULL, 0, line);
    }
    if (show) {
        e9ui_menu_addSeparator(show);
        context_menu_addCommand(show, "Show all", NULL, 0, "sprites all");
    }
}

void
amiga_sprites_ui_toggle(void)
{
    amiga_sprites_ui_state_t *st = &amiga_sprites_ui;
    if (!st->windowState.open) {
        if (!st->frame) {
            st->frame = (e9k_debug_ami_sprite_frame_t *)calloc(1, sizeof(*st->frame));
            if (!st->frame) {
                return;
            }
        }
        st->windowState.windowHost = e9ui_windowCreate(e9ui_window_backend_overlay);
        if (!st->windowState.windowHost) {
            return;
        }
        e9ui_windowSetMinSize(st->windowState.windowHost, AMIGA_SPRITES_UI_MIN_WIDTH, AMIGA_SPRITES_UI_MIN_HEIGHT);
        st->body = amiga_sprites_ui_makeBody();
        if (!st->body) {
            e9ui_windowDestroy(st->windowState.windowHost);
            st->windowState.windowHost = NULL;
            return;
        }
        e9ui_rect_t def = { e9ui_scale_px(&e9ui->ctx, 160), e9ui_scale_px(&e9ui->ctx, 120),
                            e9ui_scale_px(&e9ui->ctx, 900), e9ui_scale_px(&e9ui->ctx, 620) };
        e9ui_rect_t rect = e9ui_windowResolveStateOpenRect(&e9ui->ctx, def, &st->windowState);
        e9ui_windowOpen(st->windowState.windowHost, "SPRITES", rect, st->body, amiga_sprites_ui_windowCloseRequested,
                        NULL, &e9ui->ctx);
        e9ui_windowSetMenuFiller(st->windowState.windowHost, amiga_sprites_ui_fillMenu, NULL);
        st->windowState.open = 1;
        st->hasFrame = 0;
        st->atlasValid = 0;
        st->detailChannel = -1;
        st->drag = AMIGA_SPRITES_UI_DRAG_NONE;
        libretro_host_amiga_spritesUse(LIBRETRO_HOST_AMIGA_SPRITES_USER_WINDOW, 1);
    } else {
        amiga_sprites_ui_saveRect();
        libretro_host_amiga_spritesUse(LIBRETRO_HOST_AMIGA_SPRITES_USER_WINDOW, 0);
        if (st->windowState.windowHost) {
            e9ui_windowDestroy(st->windowState.windowHost);
            st->windowState.windowHost = NULL;
        }
        if (st->atlas) {
            SDL_DestroyTexture(st->atlas);
            st->atlas = NULL;
        }
        st->body = NULL;
        st->windowState.open = 0;
        st->hasFrame = 0;
        st->selectedChannel = -1;
        st->selectedIndex = -1;
        st->detailChannel = -1;
    }
}

int
amiga_sprites_ui_isOpen(void)
{
    return amiga_sprites_ui.windowState.open ? 1 : 0;
}

void
amiga_sprites_ui_update(void)
{
    amiga_sprites_ui_state_t *st = &amiga_sprites_ui;
    if (!st->windowState.open || !st->frame) {
        return;
    }
    amiga_sprites_ui_saveRect();
    const e9k_debug_ami_sprite_frame_t *f = libretro_host_amiga_spritesLast();
    if (st->paused && st->hasFrame) {
        return;
    }
    if (f && (!st->hasFrame || f->frameNo != st->frame->frameNo)) {
        size_t head = offsetof(e9k_debug_ami_sprite_frame_t, sprites);
        memcpy(st->frame, f, head);
        memcpy(st->frame->sprites, f->sprites, f->count * sizeof(f->sprites[0]));
        memcpy(st->frame->lines, f->lines, f->lineCount * sizeof(f->lines[0]));
        st->hasFrame = 1;
        if (st->selectedIndex >= (int)st->frame->count) {
            st->selectedIndex = -1;
        }
    }
}

int
amiga_sprites_ui_selectedChannel(void)
{
    if (!amiga_sprites_ui.windowState.open) {
        return -1;
    }
    return amiga_sprites_ui.hoverChannel >= 0 ? amiga_sprites_ui.hoverChannel : amiga_sprites_ui.selectedChannel;
}

int
amiga_sprites_ui_writePng(const e9k_debug_ami_sprite_frame_t *f, int index, int pair, const char *path, char *err,
                          size_t errCap)
{
    if (!f || index < 0 || index >= (int)f->count || !path) {
        snprintf(err, errCap, "no such sprite");
        return 0;
    }
    const e9k_debug_ami_sprite_t *s = &f->sprites[index];
    const e9k_debug_ami_sprite_t *partner = pair ? libretro_host_amiga_spritesPartner(f, s) : NULL;
    static uint8_t pix[64 * 1024];
    int w = libretro_host_amiga_spritesPixels(f, s, partner, pix, sizeof(pix));
    int h = s->lineCount;
    if (w <= 0 || h <= 0) {
        snprintf(err, errCap, "SPR%u has no lines this frame", (unsigned)s->channel);
        return 0;
    }
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!surface) {
        snprintf(err, errCap, "no surface: %s", SDL_GetError());
        return 0;
    }
    for (int y = 0; y < h; y++) {
        uint32_t *row = (uint32_t *)((uint8_t *)surface->pixels + (size_t)y * (size_t)surface->pitch);
        for (int x = 0; x < w; x++) {
            int p = pix[y * w + x];
            row[x] = p ? (0xFF000000u | libretro_host_amiga_spritesColor(s, p, partner ? 1 : 0)) : 0;
        }
    }
    int rc = IMG_SavePNG(surface, path);
    SDL_FreeSurface(surface);
    if (rc != 0) {
        snprintf(err, errCap, "cannot write %s: %s", path, IMG_GetError());
        return 0;
    }
    return 1;
}

int
amiga_sprites_ui_command(int argc, char **argv)
{
    if (target != target_amiga()) {
        debug_error("sprites: Amiga only");
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "zoom") == 0) {
        int z = strcmp(argv[2], "fit") == 0 ? 0 : atoi(argv[2]);
        if (z != 0 && z != 1 && z != 2 && z != 4 && z != 8) {
            debug_error("sprites: zoom fit|1|2|4|8");
            return 0;
        }
        amiga_sprites_ui_setZoom(z);
        debug_printf("sprites: zoom %s", z ? argv[2] : "fit");
        return 1;
    }
    if (argc >= 2 && (strcmp(argv[1], "pause") == 0 || strcmp(argv[1], "live") == 0)) {
        amiga_sprites_ui.paused = strcmp(argv[1], "pause") == 0;
        debug_printf("sprites: window %s", amiga_sprites_ui.paused ? "paused" : "live");
        return 1;
    }
    if (argc >= 3 && (strcmp(argv[1], "hide") == 0 || strcmp(argv[1], "show") == 0 || strcmp(argv[1], "solo") == 0)) {
        int ch = atoi(argv[2]);
        if (ch < 0 || ch > 7) {
            debug_error("sprites: channel 0-7");
            return 0;
        }
        if (strcmp(argv[1], "solo") == 0) {
            amiga_sprites_ui_solo(ch);
        } else {
            amiga_custom_ui_setSpriteChannelEnabled(ch, strcmp(argv[1], "show") == 0);
        }
    }
    if (argc >= 2 && strcmp(argv[1], "all") == 0) {
        for (int c = 0; c < AMIGA_SPRITES_UI_CHANNELS; c++) {
            amiga_custom_ui_setSpriteChannelEnabled(c, 1);
        }
    }
    if (argc >= 2 && (strcmp(argv[1], "hide") == 0 || strcmp(argv[1], "show") == 0 || strcmp(argv[1], "solo") == 0 ||
                      strcmp(argv[1], "all") == 0)) {
        char line[64];
        size_t len = 0;
        for (int c = 0; c < AMIGA_SPRITES_UI_CHANNELS; c++) {
            len += (size_t)snprintf(line + len, sizeof(line) - len, " %d:%s", c,
                                    amiga_custom_ui_getSpriteChannelEnabled(c) ? "on" : "off");
        }
        debug_printf("sprites: channels%s", line);
        return 1;
    }
    int want = !amiga_sprites_ui_isOpen();
    if (argc >= 2 && strcmp(argv[1], "on") == 0) {
        want = 1;
    } else if (argc >= 2 && strcmp(argv[1], "off") == 0) {
        want = 0;
    }
    if (want != amiga_sprites_ui_isOpen()) {
        amiga_sprites_ui_toggle();
    }
    debug_printf("sprites: window %s", amiga_sprites_ui_isOpen() ? "open" : "closed");
    return 1;
}

void
amiga_sprites_ui_persistConfig(FILE *file)
{
    if (file) {
        e9ui_windowPersistStateRect(file, "comp.amiga_sprites_ui", &amiga_sprites_ui.windowState, &e9ui->ctx);
        fprintf(file, "comp.amiga_sprites_ui.zoom=%d\n", amiga_sprites_ui.zoom);
    }
}

int
amiga_sprites_ui_loadConfigProperty(const char *prop, const char *value)
{
    if (!prop || !value) {
        return 0;
    }
    int v = atoi(value);
    e9ui_window_state_t *ws = &amiga_sprites_ui.windowState;
    if (strcmp(prop, "zoom") == 0) {
        amiga_sprites_ui.zoom = (v == 1 || v == 2 || v == 4 || v == 8) ? v : 0;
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

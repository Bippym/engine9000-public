/*
 * FRAME CALLS window (see frame_stats_calls_ui.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "e9ui_menu.h"
#include "frame_stats_calls_ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "alloc.h"
#include "debug.h"
#include "e9ui.h"
#include "e9ui_text_cache.h"
#include "e9ui_window.h"
#include "frame_stats_calls.h"
#include "source_pane.h"
#include "ui.h"

#define FSCU_MAX_ROWS 600

enum { FSCU_VIEW_FLAME, FSCU_VIEW_TREE, FSCU_VIEW_ROUTINES, FSCU_VIEWS };
enum { FSCU_BTN_FLAME, FSCU_BTN_TREE, FSCU_BTN_ROUTINES, FSCU_BTN_DIFF, FSCU_BUTTONS };
static const char *fscu_buttonText[FSCU_BUTTONS] = { "Flame", "Tree", "By routine", "Diff" };

typedef struct {
    int node;          /* tree view: node; routine view: fn */
    SDL_Rect rect;
} fscu_row_t;

static struct {
    e9ui_window_t *host;
    int open;
    frame_stats_calls_t calls, base;
    int haveCalls, haveBase, baseTried;
    int episode;
    char title[160];
    char note[200];
    int view;
    int diff;
    /* flame view */
    double viewStart, viewLines;   /* raster lines shown */
    int depthScroll;
    int selectedNode;              /* -1: none */
    const frame_stats_call_span_t *selectedSpan;
    SDL_Rect flame;
    int rowH;
    /* tree view */
    unsigned char *expanded;       /* per node */
    int scroll;
    fscu_row_t rows[FSCU_MAX_ROWS];
    int rowCount, visibleRows, totalRows;
    SDL_Rect button[FSCU_BUTTONS];
    SDL_Rect list;
} fscu = { .selectedNode = -1 };

/* ------------------------------------------------------------------------ */
/* drawing helpers                                                          */

static TTF_Font *
fscu_font(e9ui_context_t *ctx)
{
    return e9ui->theme.text.source ? e9ui->theme.text.source : ctx->font;
}

static int
fscu_textWidth(e9ui_context_t *ctx, const char *text)
{
    int tw = 0, th = 0;
    TTF_Font *font = fscu_font(ctx);
    if (!font || !text || !*text || TTF_SizeUTF8(font, text, &tw, &th) != 0) {
        return 0;
    }
    return tw;
}

static int
fscu_textHeight(e9ui_context_t *ctx)
{
    TTF_Font *font = fscu_font(ctx);
    return font ? TTF_FontHeight(font) : 14;
}

static void
fscu_text(e9ui_context_t *ctx, const char *text, int x, int y, SDL_Color color, int alignRight)
{
    if (!text || !*text) {
        return;
    }
    int tw = 0, th = 0;
    SDL_Texture *tex = e9ui_text_cache_getText(ctx->renderer, fscu_font(ctx), text, color, &tw, &th);
    if (tex) {
        SDL_Rect dst = { alignRight ? x - tw : x, y, tw, th };
        SDL_RenderCopy(ctx->renderer, tex, NULL, &dst);
    }
}

/* Text cut to fit `w` pixels ("" when not even a few letters fit). */
static void
fscu_fit(e9ui_context_t *ctx, const char *text, int w, char *out, size_t cap)
{
    snprintf(out, cap, "%s", text);
    size_t len = strlen(out);
    while (len > 0 && fscu_textWidth(ctx, out) > w) {
        out[--len] = '\0';
    }
    if (len < 3 && len < strlen(text)) {
        out[0] = '\0';
    }
}

static double
fscu_ms(const frame_stats_calls_t *c, uint64_t clocks)
{
    return (double)clocks / c->clocksPerLine * c->lineMs;
}

static SDL_Color
fscu_colour(const frame_stats_call_fn_t *fn)
{
    if (fn->kind == FRAME_STATS_CALL_FN_EXCEPTION) {
        return (SDL_Color){ 200, 90, 80, 255 };
    }
    if (fn->kind == FRAME_STATS_CALL_FN_IMPLICIT) {
        return (SDL_Color){ 95, 95, 105, 255 };
    }
    static const SDL_Color palette[8] = { { 70, 130, 190, 255 }, { 80, 160, 120, 255 }, { 170, 130, 60, 255 },
                                          { 140, 100, 180, 255 }, { 60, 150, 160, 255 }, { 170, 90, 130, 255 },
                                          { 120, 150, 70, 255 }, { 100, 110, 190, 255 } };
    uint32_t h = 2166136261u;
    for (const char *p = fn->name; *p; ++p) {
        h = (h ^ (uint8_t)*p) * 16777619u;
    }
    return palette[h % 8];
}

static int
fscu_button(e9ui_context_t *ctx, int i, int x, int y, int th, int on)
{
    int w = fscu_textWidth(ctx, fscu_buttonText[i]) + e9ui_scale_px(ctx, 16);
    SDL_Rect r = { x, y, w, th + e9ui_scale_px(ctx, 6) };
    fscu.button[i] = r;
    SDL_SetRenderDrawColor(ctx->renderer, on ? 70 : 45, on ? 90 : 45, on ? 130 : 52, 255);
    SDL_RenderFillRect(ctx->renderer, &r);
    fscu_text(ctx, fscu_buttonText[i], x + e9ui_scale_px(ctx, 8), y + e9ui_scale_px(ctx, 3), (SDL_Color){ 230, 230, 230, 255 }, 0);
    return w + e9ui_scale_px(ctx, 6);
}

static void
fscu_selectNode(int node)
{
    fscu.selectedNode = node;
}

static void
fscu_goToCode(int fnIndex)
{
    if (fnIndex < 0 || fnIndex >= fscu.calls.fnCount) {
        return;
    }
    uint32_t addr = fscu.calls.fns[fnIndex].entry;
    source_pane_markAddress(addr);
    ui_openSourceLocation(NULL, 0, addr);
}

static void
fscu_ensureBase(void)
{
    if (fscu.baseTried || !fscu.episode) {
        return;
    }
    fscu.baseTried = 1;
    char spec[32], err[200] = "";
    uint64_t from = 0, to = 0;
    int ep = 0;
    snprintf(spec, sizeof(spec), "#%d", fscu.episode);
    if (frame_stats_callsResolve(spec, 1, &from, &to, &ep, err, sizeof(err))) {
        fscu.haveBase = frame_stats_captureCalls(from, to, &fscu.base, err, sizeof(err));
    }
    if (!fscu.haveBase) {
        debug_error("calls: no normal frame to compare with: %s", err);
    }
}

/* ------------------------------------------------------------------------ */
/* views                                                                    */

static void
fscu_drawFlame(e9ui_context_t *ctx, SDL_Rect area)
{
    SDL_Renderer *r = ctx->renderer;
    const frame_stats_calls_t *c = &fscu.calls;
    int th = fscu_textHeight(ctx);
    fscu.rowH = th + e9ui_scale_px(ctx, 4);
    fscu.flame = area;
    double total = (double)(c->to - c->from + 1) * (double)c->linesPerFrame;
    if (fscu.viewLines <= 0.0) {
        fscu.viewStart = 0.0;
        fscu.viewLines = total;
    }
    double scale = (double)area.w / fscu.viewLines;
    SDL_RenderSetClipRect(r, &area);
    SDL_SetRenderDrawColor(r, 28, 28, 34, 255);
    SDL_RenderFillRect(r, &area);
    /* frame boundaries */
    for (uint64_t f = 0; f <= c->to - c->from + 1; ++f) {
        double line = (double)f * (double)c->linesPerFrame;
        int x = area.x + (int)((line - fscu.viewStart) * scale);
        if (x < area.x || x > area.x + area.w) {
            continue;
        }
        SDL_SetRenderDrawColor(r, 255, 60, 60, 180);
        SDL_RenderDrawLine(r, x, area.y, x, area.y + area.h);
        if (f <= c->to - c->from) {
            char lbl[32];
            snprintf(lbl, sizeof(lbl), "frame %llu", (unsigned long long)(c->from + f));
            fscu_text(ctx, lbl, x + 3, area.y + area.h - th - 2, (SDL_Color){ 200, 110, 110, 255 }, 0);
        }
    }
    /* calls: deepest last so parents are not drawn over */
    for (size_t i = 0; i < c->spanCount; ++i) {
        const frame_stats_call_span_t *s = &c->spans[i];
        const frame_stats_call_node_t *nd = &c->nodes[s->node];
        int row = nd->depth - fscu.depthScroll;
        if (row < 0) {
            continue;
        }
        int y = area.y + row * fscu.rowH;
        if (y + fscu.rowH > area.y + area.h - th - 4) {
            continue;
        }
        double a = ((double)s->start - fscu.viewStart) * scale, b = ((double)s->end - fscu.viewStart) * scale;
        if (b < 0.0 || a > (double)area.w) {
            continue;
        }
        if (a < 0.0) {
            a = 0.0;
        }
        if (b > (double)area.w) {
            b = (double)area.w;
        }
        int w = (int)(b - a);
        SDL_Rect box = { area.x + (int)a, y, w < 1 ? 1 : w, fscu.rowH - 1 };
        SDL_Color col = fscu_colour(&c->fns[nd->fn]);
        if (s->node == fscu.selectedNode) {
            col = (SDL_Color){ 255, 215, 90, 255 };
        }
        SDL_SetRenderDrawColor(r, col.r, col.g, col.b, 255);
        SDL_RenderFillRect(r, &box);
        if (w > 24) {
            char lbl[96];
            fscu_fit(ctx, c->fns[nd->fn].name, w - 6, lbl, sizeof(lbl));
            fscu_text(ctx, lbl, box.x + 3, y + e9ui_scale_px(ctx, 2),
                      s->node == fscu.selectedNode ? (SDL_Color){ 20, 20, 20, 255 } : (SDL_Color){ 235, 235, 235, 255 }, 0);
        }
    }
    SDL_RenderSetClipRect(r, NULL);
}

static void
fscu_addTreeRows(int node, SDL_Rect list, int th, int *row, int *y)
{
    const frame_stats_calls_t *c = &fscu.calls;
    for (int n = node; n >= 0; n = c->nodes[n].nextSibling) {
        const frame_stats_call_node_t *nd = &c->nodes[n];
        if (nd->inclusive == 0 && nd->calls == 0) {
            continue;
        }
        if (*row >= fscu.scroll && fscu.rowCount < FSCU_MAX_ROWS && *y + th <= list.y + list.h) {
            fscu.rows[fscu.rowCount].node = n;
            fscu.rows[fscu.rowCount].rect = (SDL_Rect){ list.x, *y, list.w, th };
            fscu.rowCount++;
            *y += th;
        }
        (*row)++;
        if (fscu.expanded && fscu.expanded[n]) {
            fscu_addTreeRows(nd->firstChild, list, th, row, y);
        }
    }
}

static void
fscu_drawList(e9ui_context_t *ctx, SDL_Rect list)
{
    const frame_stats_calls_t *c = &fscu.calls;
    int th = fscu_textHeight(ctx) + e9ui_scale_px(ctx, 3);
    SDL_Color text = { 225, 225, 225, 255 }, dim = { 140, 140, 140, 255 }, up = { 255, 120, 105, 255 },
              down = { 120, 210, 135, 255 };
    int colCalls = list.x + list.w - e9ui_scale_px(ctx, 6);
    int colSelf = colCalls - fscu_textWidth(ctx, "000000 ");
    int colIncl = colSelf - fscu_textWidth(ctx, "000.00 ms ");
    int colPct = colIncl - fscu_textWidth(ctx, "000.00 ms ");
    int colNormal = 0, colChange = 0;
    int diff = fscu.view == FSCU_VIEW_ROUTINES && fscu.diff && fscu.haveBase;
    if (diff) {
        colChange = colPct;
        colNormal = colChange - fscu_textWidth(ctx, "+000.00 ");
        colPct = colNormal - fscu_textWidth(ctx, "000.00 ms ");
    }
    fscu_text(ctx, "routine", list.x + 4, list.y, dim, 0);
    fscu_text(ctx, diff ? "incl" : "%", colPct, list.y, dim, 1);
    if (diff) {
        fscu_text(ctx, "normal", colNormal, list.y, dim, 1);
        fscu_text(ctx, "change", colChange, list.y, dim, 1);
    }
    fscu_text(ctx, "incl", colIncl, list.y, dim, 1);
    fscu_text(ctx, "self", colSelf, list.y, dim, 1);
    fscu_text(ctx, "calls", colCalls, list.y, dim, 1);
    SDL_Rect body = { list.x, list.y + th, list.w, list.h - th };
    fscu.list = body;
    fscu.rowCount = 0;
    fscu.visibleRows = body.h / th;
    int row = 0, y = body.y;
    if (fscu.view == FSCU_VIEW_TREE) {
        int first = -1;
        for (int i = 0; i < c->nodeCount && first < 0; ++i) {
            if (c->nodes[i].parent < 0) {
                first = i;
            }
        }
        fscu_addTreeRows(first, body, th, &row, &y);
    } else {
        int *order = (int *)malloc((size_t)(c->fnCount ? c->fnCount : 1) * sizeof(int));
        int n = order ? frame_stats_callsByInclusive(c, order, c->fnCount) : 0;
        for (int i = 0; i < n; ++i) {
            const frame_stats_call_fn_t *fn = &c->fns[order[i]];
            if (fn->inclusive == 0 && fn->calls == 0) {
                continue;
            }
            if (row >= fscu.scroll && fscu.rowCount < FSCU_MAX_ROWS && y + th <= body.y + body.h) {
                fscu.rows[fscu.rowCount].node = order[i];
                fscu.rows[fscu.rowCount].rect = (SDL_Rect){ body.x, y, body.w, th };
                fscu.rowCount++;
                y += th;
            }
            row++;
        }
        free(order);
    }
    fscu.totalRows = row;
    SDL_RenderSetClipRect(ctx->renderer, &body);
    for (int i = 0; i < fscu.rowCount; ++i) {
        SDL_Rect rr = fscu.rows[i].rect;
        const frame_stats_call_fn_t *fn;
        uint64_t incl, self;
        uint32_t calls;
        int indent = 0, hasChildren = 0, selected;
        if (fscu.view == FSCU_VIEW_TREE) {
            const frame_stats_call_node_t *nd = &c->nodes[fscu.rows[i].node];
            fn = &c->fns[nd->fn];
            incl = nd->inclusive;
            self = nd->self;
            calls = nd->calls;
            indent = nd->depth;
            hasChildren = nd->firstChild >= 0;
            selected = fscu.rows[i].node == fscu.selectedNode;
        } else {
            fn = &c->fns[fscu.rows[i].node];
            incl = fn->inclusive;
            self = fn->self;
            calls = fn->calls;
            selected = fscu.selectedNode >= 0 && c->nodes[fscu.selectedNode].fn == fscu.rows[i].node;
        }
        if (selected) {
            SDL_SetRenderDrawColor(ctx->renderer, 60, 60, 80, 255);
            SDL_RenderFillRect(ctx->renderer, &rr);
        }
        /* inclusive share as a bar under the name */
        double pct = c->total ? 100.0 * (double)incl / (double)c->total : 0.0;
        int x0 = rr.x + 4 + indent * e9ui_scale_px(ctx, 12);
        int barW = (int)((double)(colPct - fscu_textWidth(ctx, "000.0 ") - x0) * pct / 100.0);
        if (barW > 0) {
            SDL_Color col = fscu_colour(fn);
            SDL_SetRenderDrawColor(ctx->renderer, col.r, col.g, col.b, 110);
            SDL_Rect bar = { x0, rr.y + 1, barW, rr.h - 2 };
            SDL_RenderFillRect(ctx->renderer, &bar);
        }
        char name[128];
        snprintf(name, sizeof(name), "%s%s", fscu.view == FSCU_VIEW_TREE ? (hasChildren ? (fscu.expanded && fscu.expanded[fscu.rows[i].node] ? "- " : "+ ") : "  ") : "",
                 fn->name);
        char fitted[128];
        fscu_fit(ctx, name, colPct - fscu_textWidth(ctx, "000.0 ") - x0, fitted, sizeof(fitted));
        fscu_text(ctx, fitted, x0, rr.y, text, 0);
        char v[48];
        double inc = fscu_ms(c, incl);
        if (diff) {
            uint32_t bCalls = 0;
            double b = fscu_ms(&fscu.base, frame_stats_callsInclusiveOf(&fscu.base, fn->name, &bCalls));
            snprintf(v, sizeof(v), "%.2f", b);
            fscu_text(ctx, v, colNormal, rr.y, dim, 1);
            snprintf(v, sizeof(v), "%+.2f", inc - b);
            fscu_text(ctx, v, colChange, rr.y, inc - b >= 0.5 ? up : (inc - b <= -0.5 ? down : text), 1);
            snprintf(v, sizeof(v), "%.1f%%", pct);
        } else {
            snprintf(v, sizeof(v), "%.1f", pct);
        }
        fscu_text(ctx, v, colPct, rr.y, dim, 1);
        snprintf(v, sizeof(v), "%.2f ms", inc);
        fscu_text(ctx, v, colIncl, rr.y, text, 1);
        snprintf(v, sizeof(v), "%.2f ms", fscu_ms(c, self));
        fscu_text(ctx, v, colSelf, rr.y, text, 1);
        snprintf(v, sizeof(v), "%u", calls);
        fscu_text(ctx, v, colCalls, rr.y, text, 1);
    }
    SDL_RenderSetClipRect(ctx->renderer, NULL);
}

static void
fscu_layout(e9ui_component_t *self, e9ui_context_t *ctx, e9ui_rect_t bounds)
{
    (void)ctx;
    self->bounds = bounds;
}

static void
fscu_render(e9ui_component_t *self, e9ui_context_t *ctx)
{
    SDL_Renderer *r = ctx->renderer;
    SDL_Rect area = { self->bounds.x, self->bounds.y, self->bounds.w, self->bounds.h };
    SDL_BlendMode prev;
    SDL_GetRenderDrawBlendMode(r, &prev);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, 22, 22, 26, 255);
    SDL_RenderFillRect(r, &area);
    int th = fscu_textHeight(ctx), pad = e9ui_scale_px(ctx, 8);
    int x = area.x + pad, y = area.y + pad;
    SDL_Color text = { 225, 225, 225, 255 }, dim = { 140, 140, 140, 255 };
    fscu_text(ctx, fscu.title, x, y, (SDL_Color){ 255, 225, 90, 255 }, 0);
    y += th + pad / 2;
    for (int i = 0; i < FSCU_BUTTONS; ++i) {
        int on = (i == FSCU_BTN_FLAME && fscu.view == FSCU_VIEW_FLAME) || (i == FSCU_BTN_TREE && fscu.view == FSCU_VIEW_TREE) ||
                 (i == FSCU_BTN_ROUTINES && fscu.view == FSCU_VIEW_ROUTINES) || (i == FSCU_BTN_DIFF && fscu.diff);
        if (i == FSCU_BTN_DIFF && !fscu.episode) {
            fscu.button[i] = (SDL_Rect){ 0, 0, 0, 0 };
            continue;
        }
        x += fscu_button(ctx, i, x, y, th, on);
    }
    if (fscu.view == FSCU_VIEW_FLAME) {
        fscu_text(ctx, "wheel: zoom   shift+wheel: pan   ctrl+wheel: depth   click: details   right-click: code   double-click: all",
                  x + pad, y + e9ui_scale_px(ctx, 3), dim, 0);
    }
    y += th + e9ui_scale_px(ctx, 6) + pad;
    /* details of the selected routine */
    int detailH = (th + 2) * 2 + pad;
    SDL_Rect body = { area.x + pad, y, area.w - 2 * pad, area.y + area.h - y - detailH };
    if (fscu.view == FSCU_VIEW_FLAME) {
        fscu_drawFlame(ctx, body);
    } else {
        fscu_drawList(ctx, body);
    }
    int dy = area.y + area.h - detailH + pad / 2;
    const frame_stats_calls_t *c = &fscu.calls;
    if (fscu.selectedNode >= 0 && fscu.selectedNode < c->nodeCount) {
        const frame_stats_call_node_t *nd = &c->nodes[fscu.selectedNode];
        const frame_stats_call_fn_t *fn = &c->fns[nd->fn];
        char v[300];
        snprintf(v, sizeof(v), "%s  at $%06X: here %.2f ms (self %.2f) in %u call%s; in all %.2f ms (self %.2f) in %u call%s",
                 fn->name, (unsigned)fn->entry, fscu_ms(c, nd->inclusive), fscu_ms(c, nd->self), nd->calls,
                 nd->calls == 1 ? "" : "s", fscu_ms(c, fn->inclusive), fscu_ms(c, fn->self), fn->calls, fn->calls == 1 ? "" : "s");
        fscu_text(ctx, v, area.x + pad, dy, text, 0);
        if (fscu.selectedSpan && fscu.view == FSCU_VIEW_FLAME) {
            snprintf(v, sizeof(v), "this call: lines %.0f-%.0f, %.2f ms", fscu.selectedSpan->start, fscu.selectedSpan->end,
                     (fscu.selectedSpan->end - fscu.selectedSpan->start) * c->lineMs);
            fscu_text(ctx, v, area.x + pad, dy + th + 2, dim, 0);
        }
    } else if (fscu.note[0]) {
        fscu_text(ctx, fscu.note, area.x + pad, dy, dim, 0);
    } else {
        fscu_text(ctx, "click a routine for its figures; right-click goes to its code", area.x + pad, dy, dim, 0);
    }
    SDL_SetRenderDrawBlendMode(r, prev);
}

static const frame_stats_call_span_t *
fscu_spanAt(int x, int y)
{
    SDL_Point pt = { x, y };
    if (!SDL_PointInRect(&pt, &fscu.flame) || fscu.rowH <= 0) {
        return NULL;
    }
    int depth = (y - fscu.flame.y) / fscu.rowH + fscu.depthScroll;
    double line = fscu.viewStart + (double)(x - fscu.flame.x) * fscu.viewLines / (double)fscu.flame.w;
    double slack = fscu.viewLines / (double)fscu.flame.w;   /* a pixel, for thin calls */
    const frame_stats_call_span_t *best = NULL;
    for (size_t i = 0; i < fscu.calls.spanCount; ++i) {
        const frame_stats_call_span_t *s = &fscu.calls.spans[i];
        if (fscu.calls.nodes[s->node].depth == depth && line >= s->start - slack && line <= s->end + slack) {
            if (!best || (s->end - s->start) > (best->end - best->start)) {
                best = s;
            }
        }
    }
    return best;
}

static int
fscu_handleEvent(e9ui_component_t *self, e9ui_context_t *ctx, const e9ui_event_t *ev)
{
    (void)self;
    if (ev->type == SDL_MOUSEWHEEL) {
        SDL_Keymod mod = SDL_GetModState();
        int mx = ctx->mouseX;
        int dy = ev->wheel.y;   /* e9ui flips it: positive is towards the user (down) */
        if (fscu.view != FSCU_VIEW_FLAME) {
            fscu.scroll += dy * 3;
            if (fscu.scroll > fscu.totalRows - fscu.visibleRows) {
                fscu.scroll = fscu.totalRows - fscu.visibleRows;
            }
            if (fscu.scroll < 0) {
                fscu.scroll = 0;
            }
            return 1;
        }
        double total = (double)(fscu.calls.to - fscu.calls.from + 1) * (double)fscu.calls.linesPerFrame;
        if (mod & KMOD_CTRL) {
            fscu.depthScroll += dy;
            if (fscu.depthScroll < 0) {
                fscu.depthScroll = 0;
            }
            if (fscu.depthScroll > fscu.calls.maxDepth) {
                fscu.depthScroll = fscu.calls.maxDepth;
            }
        } else if (mod & KMOD_SHIFT) {
            fscu.viewStart += (double)dy * fscu.viewLines / 10.0;
        } else if (fscu.flame.w > 0 && dy != 0) {
            double at = fscu.viewStart + (double)(mx - fscu.flame.x) * fscu.viewLines / (double)fscu.flame.w;
            double z = pow(0.8, -(double)dy);   /* wheel up zooms in at the pointer, by how far it turned */
            fscu.viewLines *= z;
            if (fscu.viewLines < 2.0) {
                fscu.viewLines = 2.0;
            }
            if (fscu.viewLines > total) {
                fscu.viewLines = total;
            }
            fscu.viewStart = at - (at - fscu.viewStart) * z;
        }
        if (fscu.viewStart < 0.0) {
            fscu.viewStart = 0.0;
        }
        if (fscu.viewStart + fscu.viewLines > total) {
            fscu.viewStart = total - fscu.viewLines;
        }
        return 1;
    }
    if (ev->type != SDL_MOUSEBUTTONDOWN) {
        return 0;
    }
    SDL_Point pt = { ev->button.x, ev->button.y };
    for (int i = 0; i < FSCU_BUTTONS; ++i) {
        if (fscu.button[i].w > 0 && SDL_PointInRect(&pt, &fscu.button[i])) {
            if (i == FSCU_BTN_DIFF) {
                fscu.diff = !fscu.diff;
                if (fscu.diff) {
                    fscu_ensureBase();
                    fscu.view = FSCU_VIEW_ROUTINES;
                }
            } else {
                fscu.view = i == FSCU_BTN_FLAME ? FSCU_VIEW_FLAME : (i == FSCU_BTN_TREE ? FSCU_VIEW_TREE : FSCU_VIEW_ROUTINES);
                fscu.scroll = 0;
            }
            return 1;
        }
    }
    if (fscu.view == FSCU_VIEW_FLAME) {
        if (ev->button.clicks >= 2) {
            fscu.viewStart = 0.0;
            fscu.viewLines = 0.0;   /* everything again */
            fscu.depthScroll = 0;
            return 1;
        }
        const frame_stats_call_span_t *s = fscu_spanAt(pt.x, pt.y);
        if (s) {
            fscu_selectNode(s->node);
            fscu.selectedSpan = s;
            if (ev->button.button == SDL_BUTTON_RIGHT) {
                e9ui_menu_claimRightClick();
                fscu_goToCode(fscu.calls.nodes[s->node].fn);
            }
            return 1;
        }
        return SDL_PointInRect(&pt, &fscu.flame);
    }
    for (int i = 0; i < fscu.rowCount; ++i) {
        if (!SDL_PointInRect(&pt, &fscu.rows[i].rect)) {
            continue;
        }
        int idx = fscu.rows[i].node;
        fscu.selectedSpan = NULL;
        if (fscu.view == FSCU_VIEW_TREE) {
            fscu_selectNode(idx);
            if (ev->button.button == SDL_BUTTON_RIGHT) {
                e9ui_menu_claimRightClick();
                fscu_goToCode(fscu.calls.nodes[idx].fn);
            } else if (fscu.expanded && fscu.calls.nodes[idx].firstChild >= 0) {
                fscu.expanded[idx] = !fscu.expanded[idx];
            }
        } else {
            /* a routine: select its busiest node */
            int best = -1;
            for (int n = 0; n < fscu.calls.nodeCount; ++n) {
                if (fscu.calls.nodes[n].fn == idx && (best < 0 || fscu.calls.nodes[n].inclusive > fscu.calls.nodes[best].inclusive)) {
                    best = n;
                }
            }
            fscu_selectNode(best);
            if (ev->button.button == SDL_BUTTON_RIGHT) {
                e9ui_menu_claimRightClick();
                fscu_goToCode(idx);
            }
        }
        return 1;
    }
    return 0;
}

static void
fscu_dtor(e9ui_component_t *self, e9ui_context_t *ctx)
{
    (void)self;
    (void)ctx;
}

static void
fscu_closeRequested(e9ui_window_t *window, void *user)
{
    (void)window;
    (void)user;
    frame_stats_calls_ui_close();
}

static void
fscu_freeData(void)
{
    if (fscu.haveCalls) {
        frame_stats_callsFree(&fscu.calls);
    }
    if (fscu.haveBase) {
        frame_stats_callsFree(&fscu.base);
    }
    free(fscu.expanded);
    fscu.expanded = NULL;
    fscu.haveCalls = fscu.haveBase = fscu.baseTried = 0;
    fscu.selectedNode = -1;
    fscu.selectedSpan = NULL;
}

int
frame_stats_calls_ui_open(uint64_t from, uint64_t to, int episode)
{
    if (!e9ui || !e9ui->ctx.renderer) {
        return 0;
    }
    frame_stats_calls_t c;
    char err[200] = "";
    if (!frame_stats_captureCalls(from, to, &c, err, sizeof(err))) {
        debug_error("calls: %s", err);
        return 0;
    }
    fscu_freeData();
    fscu.calls = c;
    fscu.haveCalls = 1;
    fscu.episode = episode;
    fscu.diff = 0;
    fscu.view = FSCU_VIEW_FLAME;
    fscu.viewLines = 0.0;
    fscu.depthScroll = 0;
    fscu.scroll = 0;
    snprintf(fscu.note, sizeof(fscu.note), "%s", err);
    fscu.expanded = (unsigned char *)calloc((size_t)(c.nodeCount ? c.nodeCount : 1), 1);
    for (int i = 0; fscu.expanded && i < c.nodeCount; ++i) {
        /* open the tree down to what takes a tenth of the time or more */
        fscu.expanded[i] = c.nodes[i].depth < 6 && c.total && (double)c.nodes[i].inclusive * 10.0 >= (double)c.total;
    }
    char where[48] = "";
    if (episode) {
        snprintf(where, sizeof(where), ", episode #%d's slowest game frame", episode);
    }
    snprintf(fscu.title, sizeof(fscu.title), "Frames %llu-%llu%s: %.2f ms, %d routines, %u events", (unsigned long long)from,
             (unsigned long long)to, where, fscu_ms(&c, c.total), c.fnCount, c.events);
    if (fscu.open) {
        return 1;
    }
    fscu.host = e9ui_windowCreate(e9ui_window_backend_overlay);
    if (!fscu.host) {
        return 0;
    }
    e9ui_component_t *body = (e9ui_component_t *)alloc_calloc(1, sizeof(*body));
    if (!body) {
        e9ui_windowDestroy(fscu.host);
        fscu.host = NULL;
        return 0;
    }
    body->name = "frame_stats_calls_ui_body";
    body->layout = fscu_layout;
    body->render = fscu_render;
    body->handleEvent = fscu_handleEvent;
    body->dtor = fscu_dtor;
    int winW = e9ui->ctx.winW > 0 ? e9ui->ctx.winW : 1280;
    int winH = e9ui->ctx.winH > 0 ? e9ui->ctx.winH : 800;
    e9ui_rect_t rect = { winW / 8, winH / 5, winW * 3 / 4, winH * 3 / 5 };
    e9ui_windowSetMinSize(fscu.host, e9ui_scale_px(&e9ui->ctx, 480), e9ui_scale_px(&e9ui->ctx, 240));
    if (!e9ui_windowOpen(fscu.host, "FRAME CALLS", rect, body, fscu_closeRequested, NULL, &e9ui->ctx)) {
        e9ui_windowDestroy(fscu.host);
        fscu.host = NULL;
        return 0;
    }
    fscu.open = 1;
    return 1;
}

void
frame_stats_calls_ui_close(void)
{
    if (!fscu.open) {
        return;
    }
    fscu.open = 0;
    if (fscu.host) {
        e9ui_windowDestroy(fscu.host);
        fscu.host = NULL;
    }
    fscu_freeData();
}

int
frame_stats_calls_ui_isOpen(void)
{
    return fscu.open;
}

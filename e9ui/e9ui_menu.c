/*
 * Pop-up menus (see e9ui_menu.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "alloc.h"
#include "e9ui.h"
#include "e9ui_menu.h"
#include "e9ui_text_cache.h"

#define E9UI_MENU_MAX_ITEMS 48
#define E9UI_MENU_MAX_DEPTH 6

typedef struct e9ui_menu_item {
    char label[80];
    char hint[40];
    int flags;
    int separator;
    int header;
    e9ui_menu_fn fn;
    void *user;
    int arg;
    e9ui_menu_t *sub;
    char text[128];          /* e9ui_menu_addItemText: passed to fn as user */
    SDL_Rect rect;
} e9ui_menu_item_t;

struct e9ui_menu {
    e9ui_menu_item_t item[E9UI_MENU_MAX_ITEMS];
    int count;
    SDL_Rect rect;
    int hover;
};

static struct {
    e9ui_menu_t *stack[E9UI_MENU_MAX_DEPTH];   /* stack[0]: the open menu; then the submenus open from it */
    int depth;                                 /* 0: closed */
    e9ui_menu_context_fn provider;
    int rightClickActive;
    int rightClickClaimed;
} e9ui_menu_g;

/* ------------------------------------------------------------------------------------------------------------ */

e9ui_menu_t *
e9ui_menu_create(void)
{
    e9ui_menu_t *m = (e9ui_menu_t *)alloc_calloc(1, sizeof(*m));
    if (m) {
        m->hover = -1;
    }
    return m;
}

void
e9ui_menu_destroy(e9ui_menu_t *menu)
{
    if (!menu) {
        return;
    }
    for (int i = 0; i < menu->count; i++) {
        e9ui_menu_destroy(menu->item[i].sub);
    }
    alloc_free(menu);
}

static e9ui_menu_item_t *
e9ui_menu_newItem(e9ui_menu_t *menu)
{
    if (!menu || menu->count >= E9UI_MENU_MAX_ITEMS) {
        return NULL;
    }
    e9ui_menu_item_t *it = &menu->item[menu->count++];
    memset(it, 0, sizeof(*it));
    return it;
}

void
e9ui_menu_addItem(e9ui_menu_t *menu, const char *label, const char *hint, int flags, e9ui_menu_fn fn, void *user,
                  int arg)
{
    e9ui_menu_item_t *it = e9ui_menu_newItem(menu);
    if (!it) {
        return;
    }
    snprintf(it->label, sizeof(it->label), "%s", label ? label : "");
    snprintf(it->hint, sizeof(it->hint), "%s", hint ? hint : "");
    it->flags = flags;
    it->fn = fn;
    it->user = user;
    it->arg = arg;
    if (!fn) {
        it->flags |= E9UI_MENU_DISABLED;
    }
}

void
e9ui_menu_addItemText(e9ui_menu_t *menu, const char *label, const char *hint, int flags, e9ui_menu_fn fn,
                      const char *text)
{
    e9ui_menu_addItem(menu, label, hint, flags, fn, NULL, 0);
    if (menu && menu->count > 0 && fn) {
        e9ui_menu_item_t *it = &menu->item[menu->count - 1];
        snprintf(it->text, sizeof(it->text), "%s", text ? text : "");
        it->user = it->text;
    }
}

e9ui_menu_t *
e9ui_menu_addSubmenu(e9ui_menu_t *menu, const char *label, const char *hint, int flags)
{
    e9ui_menu_item_t *it = e9ui_menu_newItem(menu);
    if (!it) {
        return NULL;
    }
    snprintf(it->label, sizeof(it->label), "%s", label ? label : "");
    snprintf(it->hint, sizeof(it->hint), "%s", hint ? hint : "");
    it->flags = flags;
    it->sub = e9ui_menu_create();
    return it->sub;
}

void
e9ui_menu_addSeparator(e9ui_menu_t *menu)
{
    if (!menu || menu->count == 0 || menu->item[menu->count - 1].separator) {
        return;   /* none at the top, none twice */
    }
    e9ui_menu_item_t *it = e9ui_menu_newItem(menu);
    if (it) {
        it->separator = 1;
        it->flags = E9UI_MENU_DISABLED;
    }
}

void
e9ui_menu_addHeader(e9ui_menu_t *menu, const char *label)
{
    e9ui_menu_item_t *it = e9ui_menu_newItem(menu);
    if (it) {
        snprintf(it->label, sizeof(it->label), "%s", label ? label : "");
        it->header = 1;
        it->flags = E9UI_MENU_DISABLED;
    }
}

int
e9ui_menu_itemCount(const e9ui_menu_t *menu)
{
    return menu ? menu->count : 0;
}

int
e9ui_menu_itemInfo(const e9ui_menu_t *menu, int i, const char **label, const char **hint, int *flags,
                   e9ui_menu_t **sub, int *separator)
{
    if (!menu || i < 0 || i >= menu->count) {
        return 0;
    }
    const e9ui_menu_item_t *it = &menu->item[i];
    if (label) {
        *label = it->label;
    }
    if (hint) {
        *hint = it->hint;
    }
    if (flags) {
        *flags = it->flags;
    }
    if (sub) {
        *sub = it->sub;
    }
    if (separator) {
        *separator = it->separator;
    }
    return 1;
}

int
e9ui_menu_runItem(e9ui_menu_t *menu, int i)
{
    if (!menu || i < 0 || i >= menu->count) {
        return 0;
    }
    e9ui_menu_item_t *it = &menu->item[i];
    if (!it->fn || it->sub || (it->flags & E9UI_MENU_DISABLED)) {
        return 0;
    }
    it->fn(it->user, it->arg);
    return 1;
}

/* ------------------------------------------------------------------------------------------------------------ */
/* layout and drawing                                                                                           */

static TTF_Font *
e9ui_menu_font(e9ui_context_t *ctx)
{
    return e9ui->theme.text.source ? e9ui->theme.text.source : (ctx ? ctx->font : NULL);
}

static int
e9ui_menu_textWidth(e9ui_context_t *ctx, const char *text)
{
    TTF_Font *font = e9ui_menu_font(ctx);
    int w = 0;
    int h = 0;
    if (font && text && *text) {
        TTF_SizeUTF8(font, text, &w, &h);
    }
    return w;
}

static int
e9ui_menu_itemHeight(e9ui_context_t *ctx, const e9ui_menu_item_t *it)
{
    TTF_Font *font = e9ui_menu_font(ctx);
    int textH = font ? TTF_FontHeight(font) : 16;
    int pad = e9ui_scale_px(ctx, 4);
    return it->separator ? pad * 2 + 1 : textH + pad * 2;
}

/* Size the menu and place it at (x, y), or to the left of `avoidX` (a submenu that does not fit on the right). */
static void
e9ui_menu_place(e9ui_menu_t *m, e9ui_context_t *ctx, int x, int y, int avoidX)
{
    int pad = e9ui_scale_px(ctx, 4);
    int tickW = e9ui_scale_px(ctx, 20);
    int arrowW = e9ui_scale_px(ctx, 18);
    int gap = e9ui_scale_px(ctx, 24);
    int labelW = 0;
    int hintW = 0;
    int h = pad * 2;
    for (int i = 0; i < m->count; i++) {
        e9ui_menu_item_t *it = &m->item[i];
        int lw = e9ui_menu_textWidth(ctx, it->label);
        int hw = e9ui_menu_textWidth(ctx, it->hint);
        if (lw > labelW) {
            labelW = lw;
        }
        if (hw > hintW) {
            hintW = hw;
        }
        h += e9ui_menu_itemHeight(ctx, it);
    }
    int w = tickW + labelW + (hintW ? gap + hintW : 0) + arrowW + pad;
    if (w < e9ui_scale_px(ctx, 150)) {
        w = e9ui_scale_px(ctx, 150);
    }
    int winW = ctx->winW > 0 ? ctx->winW : 1280;
    int winH = ctx->winH > 0 ? ctx->winH : 800;
    if (x + w > winW) {
        x = avoidX >= 0 ? avoidX - w : winW - w;
    }
    if (x < 0) {
        x = 0;
    }
    if (y + h > winH) {
        y = winH - h;
    }
    if (y < 0) {
        y = 0;
    }
    m->rect = (SDL_Rect){ x, y, w, h };
    int iy = y + pad;
    for (int i = 0; i < m->count; i++) {
        int ih = e9ui_menu_itemHeight(ctx, &m->item[i]);
        m->item[i].rect = (SDL_Rect){ x, iy, w, ih };
        iy += ih;
    }
}

static void
e9ui_menu_drawText(e9ui_context_t *ctx, const char *text, SDL_Color col, int x, SDL_Rect row, int alignRight)
{
    TTF_Font *font = e9ui_menu_font(ctx);
    if (!font || !text || !*text) {
        return;
    }
    int tw = 0;
    int th = 0;
    SDL_Texture *tex = e9ui_text_cache_getText(ctx->renderer, font, text, col, &tw, &th);
    if (!tex) {
        return;
    }
    SDL_Rect dst = { alignRight ? x - tw : x, row.y + (row.h - th) / 2, tw, th };
    SDL_RenderCopy(ctx->renderer, tex, NULL, &dst);
}

static void
e9ui_menu_renderOne(e9ui_context_t *ctx, e9ui_menu_t *m)
{
    SDL_Renderer *r = ctx->renderer;
    int pad = e9ui_scale_px(ctx, 4);
    int tickW = e9ui_scale_px(ctx, 20);
    int arrowW = e9ui_scale_px(ctx, 18);
    SDL_Color bg = e9ui->theme.titlebar.background;
    /* a soft shadow, the body, a border */
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 90);
    SDL_Rect shadow = { m->rect.x + 3, m->rect.y + 3, m->rect.w, m->rect.h };
    SDL_RenderFillRect(r, &shadow);
    SDL_SetRenderDrawColor(r, (Uint8)(bg.r * 3 / 4), (Uint8)(bg.g * 3 / 4), (Uint8)(bg.b * 3 / 4), 255);
    SDL_RenderFillRect(r, &m->rect);
    SDL_SetRenderDrawColor(r, 110, 110, 110, 255);
    SDL_RenderDrawRect(r, &m->rect);
    SDL_Color text = e9ui->theme.titlebar.text;
    SDL_Color dim = { (Uint8)(text.r / 2), (Uint8)(text.g / 2), (Uint8)(text.b / 2), 255 };
    SDL_Color hintCol = { (Uint8)(text.r * 2 / 3), (Uint8)(text.g * 2 / 3), (Uint8)(text.b * 2 / 3), 255 };
    for (int i = 0; i < m->count; i++) {
        e9ui_menu_item_t *it = &m->item[i];
        SDL_Rect row = it->rect;
        if (it->separator) {
            int y = row.y + row.h / 2;
            SDL_SetRenderDrawColor(r, 85, 85, 85, 255);
            SDL_RenderDrawLine(r, row.x + pad * 2, y, row.x + row.w - pad * 2, y);
            continue;
        }
        int enabled = !(it->flags & E9UI_MENU_DISABLED);
        int hot = i == m->hover && (enabled || it->sub);
        if (hot) {
            SDL_SetRenderDrawColor(r, 60, 100, 170, 255);
            SDL_Rect hr = { row.x + 2, row.y, row.w - 4, row.h };
            SDL_RenderFillRect(r, &hr);
        }
        SDL_Color col = it->header ? hintCol : ((enabled || it->sub) ? text : dim);
        if (it->flags & E9UI_MENU_CHECKED) {
            /* a tick: two strokes, two pixels thick */
            int cx = row.x + tickW / 2;
            int cy = row.y + row.h / 2;
            int s = e9ui_scale_px(ctx, 4);
            SDL_SetRenderDrawColor(r, col.r, col.g, col.b, 255);
            for (int t = 0; t < 2; t++) {
                SDL_RenderDrawLine(r, cx - s, cy + t, cx - s / 3, cy + s * 2 / 3 + t);
                SDL_RenderDrawLine(r, cx - s / 3, cy + s * 2 / 3 + t, cx + s, cy - s + t);
            }
        }
        e9ui_menu_drawText(ctx, it->label, col, row.x + (it->header ? pad * 2 : tickW), row, 0);
        int right = row.x + row.w - arrowW;
        if (it->hint[0]) {
            e9ui_menu_drawText(ctx, it->hint, hot ? text : hintCol, right, row, 1);
        }
        if (it->sub) {
            /* a small right-pointing triangle */
            int ax = row.x + row.w - arrowW / 2 - 2;
            int ay = row.y + row.h / 2;
            int s = e9ui_scale_px(ctx, 4);
            SDL_SetRenderDrawColor(r, col.r, col.g, col.b, 255);
            for (int k = 0; k <= s; k++) {
                SDL_RenderDrawLine(r, ax - s / 2 + k, ay - (s - k), ax - s / 2 + k, ay + (s - k));
            }
        }
    }
}

void
e9ui_menu_render(e9ui_context_t *ctx)
{
    if (!ctx || !ctx->renderer || e9ui_menu_g.depth <= 0) {
        return;
    }
    SDL_BlendMode prev;
    SDL_GetRenderDrawBlendMode(ctx->renderer, &prev);
    SDL_Rect prevClip;
    SDL_bool hadClip = SDL_RenderIsClipEnabled(ctx->renderer);
    SDL_RenderGetClipRect(ctx->renderer, &prevClip);
    SDL_RenderSetClipRect(ctx->renderer, NULL);
    for (int d = 0; d < e9ui_menu_g.depth; d++) {
        e9ui_menu_renderOne(ctx, e9ui_menu_g.stack[d]);
    }
    SDL_RenderSetClipRect(ctx->renderer, hadClip ? &prevClip : NULL);
    SDL_SetRenderDrawBlendMode(ctx->renderer, prev);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* opening, closing, input                                                                                      */

void
e9ui_menu_close(void)
{
    if (e9ui_menu_g.depth > 0) {
        e9ui_menu_destroy(e9ui_menu_g.stack[0]);
    }
    memset(e9ui_menu_g.stack, 0, sizeof(e9ui_menu_g.stack));
    e9ui_menu_g.depth = 0;
}

int
e9ui_menu_isOpen(void)
{
    return e9ui_menu_g.depth > 0;
}

void
e9ui_menu_popup(e9ui_menu_t *menu, e9ui_context_t *ctx, int x, int y)
{
    e9ui_menu_close();
    if (!menu || !ctx) {
        return;
    }
    if (menu->count == 0) {
        e9ui_menu_destroy(menu);
        return;
    }
    menu->hover = -1;
    e9ui_menu_place(menu, ctx, x, y, -1);
    e9ui_menu_g.stack[0] = menu;
    e9ui_menu_g.depth = 1;
}

/* Open item i's submenu of the menu at depth d (closing deeper ones). */
static void
e9ui_menu_openSub(e9ui_context_t *ctx, int d, int i, int selectFirst)
{
    e9ui_menu_t *m = e9ui_menu_g.stack[d];
    e9ui_menu_t *sub = m->item[i].sub;
    e9ui_menu_g.depth = d + 1;
    if (!sub || sub->count == 0 || d + 1 >= E9UI_MENU_MAX_DEPTH) {
        return;
    }
    sub->hover = -1;
    if (selectFirst) {
        for (int k = 0; k < sub->count; k++) {
            if (!(sub->item[k].flags & E9UI_MENU_DISABLED) || sub->item[k].sub) {
                sub->hover = k;
                break;
            }
        }
    }
    e9ui_menu_place(sub, ctx, m->rect.x + m->rect.w - 2, m->item[i].rect.y - e9ui_scale_px(ctx, 4), m->rect.x + 2);
    e9ui_menu_g.stack[d + 1] = sub;
    e9ui_menu_g.depth = d + 2;
}

static int
e9ui_menu_inRect(const SDL_Rect *r, int x, int y)
{
    return x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h;
}

/* The deepest open menu holding (x, y), its item there (-1: none); -1 when outside them all. */
static int
e9ui_menu_hit(int x, int y, int *outItem)
{
    for (int d = e9ui_menu_g.depth - 1; d >= 0; d--) {
        e9ui_menu_t *m = e9ui_menu_g.stack[d];
        if (!e9ui_menu_inRect(&m->rect, x, y)) {
            continue;
        }
        *outItem = -1;
        for (int i = 0; i < m->count; i++) {
            if (!m->item[i].separator && e9ui_menu_inRect(&m->item[i].rect, x, y)) {
                *outItem = i;
                break;
            }
        }
        return d;
    }
    return -1;
}

/* Pick item i of the menu at depth d: open its submenu, or close everything and run it. */
static void
e9ui_menu_pick(e9ui_context_t *ctx, int d, int i)
{
    e9ui_menu_t *m = e9ui_menu_g.stack[d];
    e9ui_menu_item_t *it = &m->item[i];
    if (it->sub) {
        e9ui_menu_openSub(ctx, d, i, 0);
        return;
    }
    if ((it->flags & E9UI_MENU_DISABLED) || !it->fn) {
        return;
    }
    static char text[128];   /* the item's own text outlives the menu */
    e9ui_menu_fn fn = it->fn;
    void *user = it->user;
    int arg = it->arg;
    if (user == it->text) {
        snprintf(text, sizeof(text), "%s", it->text);
        user = text;
    }
    e9ui_menu_close();
    fn(user, arg);
}

static int
e9ui_menu_selectable(const e9ui_menu_item_t *it)
{
    return !it->separator && !it->header && (!(it->flags & E9UI_MENU_DISABLED) || it->sub);
}

static void
e9ui_menu_moveHover(e9ui_menu_t *m, int step)
{
    if (m->count == 0) {
        return;
    }
    int i = m->hover;
    for (int n = 0; n < m->count; n++) {
        i = i < 0 ? (step > 0 ? 0 : m->count - 1) : (i + step + m->count) % m->count;
        if (e9ui_menu_selectable(&m->item[i])) {
            m->hover = i;
            return;
        }
    }
}

int
e9ui_menu_handleEvent(e9ui_context_t *ctx, const SDL_Event *ev)
{
    if (!ev || e9ui_menu_g.depth <= 0) {
        return 0;
    }
    switch (ev->type) {
    case SDL_MOUSEMOTION: {
        int item = -1;
        int d = e9ui_menu_hit(ev->motion.x, ev->motion.y, &item);
        if (d >= 0) {
            e9ui_menu_t *m = e9ui_menu_g.stack[d];
            m->hover = item;
            if (item >= 0 && m->item[item].sub) {
                if (!(e9ui_menu_g.depth > d + 1 && e9ui_menu_g.stack[d + 1] == m->item[item].sub)) {
                    e9ui_menu_openSub(ctx, d, item, 0);
                }
            } else if (item >= 0) {
                e9ui_menu_g.depth = d + 1;   /* hovering a plain item closes deeper submenus */
            }
        }
        return 1;
    }
    case SDL_MOUSEBUTTONDOWN: {
        int item = -1;
        int d = e9ui_menu_hit(ev->button.x, ev->button.y, &item);
        if (d < 0) {
            e9ui_menu_close();
            /* a right click elsewhere goes on (it may open a new menu there); a left click only closes */
            return ev->button.button == SDL_BUTTON_RIGHT ? 0 : 1;
        }
        if (item >= 0) {
            e9ui_menu_pick(ctx, d, item);
        }
        return 1;
    }
    case SDL_MOUSEBUTTONUP:
    case SDL_MOUSEWHEEL:
        return 1;
    case SDL_KEYDOWN: {
        e9ui_menu_t *m = e9ui_menu_g.stack[e9ui_menu_g.depth - 1];
        int d = e9ui_menu_g.depth - 1;
        switch (ev->key.keysym.sym) {
        case SDLK_ESCAPE:
            if (d > 0) {
                e9ui_menu_g.depth = d;
            } else {
                e9ui_menu_close();
            }
            break;
        case SDLK_LEFT:
            if (d > 0) {
                e9ui_menu_g.depth = d;
            }
            break;
        case SDLK_UP:
            e9ui_menu_moveHover(m, -1);
            break;
        case SDLK_DOWN:
            e9ui_menu_moveHover(m, 1);
            break;
        case SDLK_RIGHT:
            if (m->hover >= 0 && m->item[m->hover].sub) {
                e9ui_menu_openSub(ctx, d, m->hover, 1);
            }
            break;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
        case SDLK_SPACE:
            if (m->hover >= 0) {
                if (m->item[m->hover].sub) {
                    e9ui_menu_openSub(ctx, d, m->hover, 1);
                } else {
                    e9ui_menu_pick(ctx, d, m->hover);
                }
            }
            break;
        default:
            break;
        }
        return 1;
    }
    case SDL_KEYUP:
    case SDL_TEXTINPUT:
        return 1;
    default:
        return 0;
    }
}

/* ------------------------------------------------------------------------------------------------------------ */
/* right-click anywhere                                                                                         */

void
e9ui_menu_setContextProvider(e9ui_menu_context_fn fn)
{
    e9ui_menu_g.provider = fn;
}

int
e9ui_menu_hasContextProvider(void)
{
    return e9ui_menu_g.provider != NULL;
}

int
e9ui_menu_buildContext(e9ui_menu_t *menu, e9ui_context_t *ctx, int x, int y)
{
    if (!menu || !e9ui_menu_g.provider) {
        return 0;
    }
    e9ui_menu_g.provider(menu, ctx, x, y);
    return 1;
}

void
e9ui_menu_claimRightClick(void)
{
    if (e9ui_menu_g.rightClickActive) {
        e9ui_menu_g.rightClickClaimed = 1;
    }
}

void
e9ui_menu_rightClickBegin(void)
{
    e9ui_menu_g.rightClickActive = 1;
    e9ui_menu_g.rightClickClaimed = 0;
}

void
e9ui_menu_rightClickEnd(e9ui_context_t *ctx, int x, int y)
{
    int claimed = e9ui_menu_g.rightClickClaimed;
    e9ui_menu_g.rightClickActive = 0;
    e9ui_menu_g.rightClickClaimed = 0;
    if (claimed || !e9ui_menu_g.provider || e9ui_menu_g.depth > 0) {
        return;
    }
    e9ui_menu_t *menu = e9ui_menu_create();
    if (!menu) {
        return;
    }
    e9ui_menu_g.provider(menu, ctx, x, y);
    e9ui_menu_popup(menu, ctx, x, y);
}

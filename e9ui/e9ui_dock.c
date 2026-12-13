/*
 * A dock area (see e9ui_dock.h): a tree of splits and tab groups over panels the dock owns. All panels are the
 * dock's children (so lookups by id, saving and focus work as before); the ones not shown are hidden. The grips
 * work like e9ui_split's. A panel is moved by dragging its titlebar or tab onto another panel (its edges split it,
 * its middle joins its tab group) or onto an edge of the dock; right-click on a titlebar or tab opens a menu to
 * float, hide, show and dock panels and reset the layout. A floating panel sits in an overlay window (e9ui_window)
 * whose body is a small proxy: the panel stays the dock's child, so lookups by id and saving still find it, and
 * dragging its own titlebar back over the dock docks it again.
 *
 * Tool windows (any e9ui_window, through e9ui_windowSetObserver) can be docked too, from the menu: they become panels
 * with ids w_<title>, shown through a proxy that lays out, draws and passes events to the window's body while the
 * window itself is hidden. A docked tool window that is closed stays in the layout as a placeholder that takes no
 * space, so it comes back to the same place when opened again.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "e9ui.h"
#include "e9ui_box.h"
#include "e9ui_dock.h"
#include "e9ui_menu.h"
#include "e9ui_window.h"

#define E9UI_DOCK_MAX_PANELS 64
#define E9UI_DOCK_MAX_CHILDREN 16
#define E9UI_DOCK_MAX_LAYOUTS 8
#define E9UI_DOCK_ID_MAX 32
#define E9UI_DOCK_LAYOUT_MAX 2048
#define E9UI_DOCK_CHUNK 200
#define E9UI_DOCK_MIN_SHARE 0.02f
#define E9UI_DOCK_MENU_MAX (E9UI_DOCK_MAX_PANELS + 4)

typedef enum e9ui_dock_kind {
    e9ui_dock_kind_split = 0,
    e9ui_dock_kind_tabs
} e9ui_dock_kind_t;

typedef enum e9ui_dock_drop {
    e9ui_dock_drop_none = 0,
    e9ui_dock_drop_tabs,      /* join a tab group */
    e9ui_dock_drop_side,      /* split a tab group, the panel on dropSide */
    e9ui_dock_drop_edge       /* along an edge of the whole dock */
} e9ui_dock_drop_t;

enum { e9ui_dock_side_left = 0, e9ui_dock_side_right, e9ui_dock_side_top, e9ui_dock_side_bottom };

typedef struct e9ui_dock_node {
    e9ui_dock_kind_t kind;
    e9ui_orient_t orient;                       /* split: vertical = stacked, horizontal = side by side */
    int count;
    struct e9ui_dock_node *child[E9UI_DOCK_MAX_CHILDREN];
    float share[E9UI_DOCK_MAX_CHILDREN];
    int panel[E9UI_DOCK_MAX_CHILDREN];          /* tabs: panel indices */
    int active;
    SDL_Rect rect;
    SDL_Rect strip;
    SDL_Rect tab[E9UI_DOCK_MAX_CHILDREN];
    SDL_Rect grip[E9UI_DOCK_MAX_CHILDREN];      /* split: grip after child i */
    SDL_Rect grab[E9UI_DOCK_MAX_CHILDREN];
    int size[E9UI_DOCK_MAX_CHILDREN];           /* split: laid-out size of child i along the axis */
    int fixedSize[E9UI_DOCK_MAX_CHILDREN];      /* split: child i is collapsed to this size (0: not) */
    int gripNext[E9UI_DOCK_MAX_CHILDREN];       /* split: the shown child after grip i; -1: no grip */
} e9ui_dock_node_t;

typedef struct e9ui_dock_panel {
    char id[E9UI_DOCK_ID_MAX];
    char *title;
    e9ui_component_t *comp;
    e9ui_component_t *handle;                   /* the box with the titlebar: comp or its first child */
    int fixed;
    int hidden;                                 /* hidden by the user (not in the tree) */
    int placed;
    int floating;                               /* in its own overlay window (not in the tree) */
    SDL_Rect floatRect;                         /* the window's place (saved; where to open it) */
    e9ui_window_t *win;
    e9ui_component_t *proxy;                    /* the window's body; NULL once the window is gone */
    int winGone;                                /* the window was closed from outside: dock the panel again */
    int openPending;                            /* open its window at the next layout pass */
    int tool;                                   /* a tool window's panel (id w_...) */
    e9ui_window_t *toolWin;                     /* the open tool window; NULL: a placeholder */
} e9ui_dock_panel_t;

/* Where a layout text puts each panel outside the tree. */
typedef struct e9ui_dock_place {
    int hidden;
    int floating;
    SDL_Rect rect;
} e9ui_dock_place_t;

typedef struct e9ui_dock_saved {
    char key[E9UI_DOCK_ID_MAX];
    char *text;
} e9ui_dock_saved_t;

typedef struct e9ui_dock_state {
    e9ui_dock_panel_t panel[E9UI_DOCK_MAX_PANELS];
    int panelCount;
    e9ui_dock_node_t *root;
    char *defaultLayout;
    char layoutKey[E9UI_DOCK_ID_MAX];
    e9ui_dock_saved_t saved[E9UI_DOCK_MAX_LAYOUTS];
    int pendingApply;
    int grip;
    int hitMargin;
    e9ui_dock_node_t *dragNode;
    int dragIndex;
    e9ui_dock_node_t *hoverNode;
    int hoverIndex;
    /* moving a panel */
    int pressPanel;                             /* pressed on its titlebar or tab; -1: none */
    int pressX;
    int pressY;
    int moving;
    int mouseX;
    int mouseY;
    e9ui_dock_drop_t drop;
    e9ui_dock_node_t *dropNode;
    int dropSide;
    SDL_Rect dropRect;
} e9ui_dock_state_t;

static SDL_Cursor *e9ui_dock_cursorNs = NULL;
static SDL_Cursor *e9ui_dock_cursorEw = NULL;
static SDL_Cursor *e9ui_dock_cursorArrow = NULL;
static SDL_Cursor *e9ui_dock_cursorMove = NULL;

static void
e9ui_dock_menuForget(e9ui_component_t *dock);

static void
e9ui_dock_closeFloat(e9ui_dock_state_t *st, int p);

static void
e9ui_dock_openFloats(e9ui_component_t *dock, e9ui_context_t *ctx);

void
e9ui_dock_resetCursors(void)
{
    SDL_Cursor **all[] = { &e9ui_dock_cursorNs, &e9ui_dock_cursorEw, &e9ui_dock_cursorArrow, &e9ui_dock_cursorMove };
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        if (*all[i]) {
            SDL_FreeCursor(*all[i]);
            *all[i] = NULL;
        }
    }
}

static void
e9ui_dock_ensureCursors(void)
{
    if (!e9ui_dock_cursorNs) {
        e9ui_dock_cursorNs = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_SIZENS);
    }
    if (!e9ui_dock_cursorEw) {
        e9ui_dock_cursorEw = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_SIZEWE);
    }
    if (!e9ui_dock_cursorArrow) {
        e9ui_dock_cursorArrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_ARROW);
    }
    if (!e9ui_dock_cursorMove) {
        e9ui_dock_cursorMove = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_SIZEALL);
    }
}

static int
e9ui_dock_windowHasFocus(const e9ui_context_t *ctx)
{
    if (!ctx || !ctx->window) {
        return 1;
    }
    SDL_Window *focused = SDL_GetKeyboardFocus();
    return (!focused || focused == ctx->window) ? 1 : 0;
}

static int
e9ui_dock_inRect(const SDL_Rect *r, int x, int y)
{
    return x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h;
}

static void
e9ui_dock_changed(e9ui_component_t *self, e9ui_context_t *ctx)
{
    if (!ctx && e9ui) {
        ctx = &e9ui->ctx;
    }
    if (ctx && ctx->onSplitChanged) {
        ctx->onSplitChanged(ctx, self, 0.0f);
    }
}

/* --- tree ----------------------------------------------------------------------------------------------- */

static e9ui_dock_node_t *
e9ui_dock_nodeNew(e9ui_dock_kind_t kind)
{
    e9ui_dock_node_t *n = (e9ui_dock_node_t *)alloc_calloc(1, sizeof(*n));
    if (n) {
        n->kind = kind;
    }
    return n;
}

static void
e9ui_dock_nodeFree(e9ui_dock_node_t *n)
{
    if (!n) {
        return;
    }
    if (n->kind == e9ui_dock_kind_split) {
        for (int i = 0; i < n->count; i++) {
            e9ui_dock_nodeFree(n->child[i]);
        }
    }
    alloc_free(n);
}

static e9ui_dock_node_t *
e9ui_dock_tabsOf(int panel)
{
    e9ui_dock_node_t *n = e9ui_dock_nodeNew(e9ui_dock_kind_tabs);
    if (n) {
        n->panel[0] = panel;
        n->count = 1;
    }
    return n;
}

static int
e9ui_dock_findPanel(const e9ui_dock_state_t *st, const char *id, size_t len)
{
    for (int i = 0; i < st->panelCount; i++) {
        if (strlen(st->panel[i].id) == len && strncmp(st->panel[i].id, id, len) == 0) {
            return i;
        }
    }
    return -1;
}

/* Whether a panel can be shown (a tool window's panel only while its window is open). */
static int
e9ui_dock_present(const e9ui_dock_panel_t *p)
{
    return p->comp && (!p->tool || p->toolWin);
}

static int
e9ui_dock_nodeShown(const e9ui_dock_state_t *st, const e9ui_dock_node_t *n)
{
    if (n->kind == e9ui_dock_kind_tabs) {
        for (int i = 0; i < n->count; i++) {
            if (e9ui_dock_present(&st->panel[n->panel[i]])) {
                return 1;
            }
        }
        return 0;
    }
    for (int i = 0; i < n->count; i++) {
        if (e9ui_dock_nodeShown(st, n->child[i])) {
            return 1;
        }
    }
    return 0;
}

static int
e9ui_dock_newToolPanel(e9ui_dock_state_t *st, const char *id, size_t len);

/* Drop empty tab groups and splits, and splits of one child; share out again to a total of 1. NULL if empty. */
static e9ui_dock_node_t *
e9ui_dock_normalize(e9ui_dock_node_t *n)
{
    if (!n) {
        return NULL;
    }
    if (n->kind == e9ui_dock_kind_tabs) {
        if (n->count == 0) {
            e9ui_dock_nodeFree(n);
            return NULL;
        }
        if (n->active < 0 || n->active >= n->count) {
            n->active = 0;
        }
        return n;
    }
    e9ui_dock_node_t *kids[E9UI_DOCK_MAX_CHILDREN];
    float shares[E9UI_DOCK_MAX_CHILDREN];
    int out = 0;
    for (int i = 0; i < n->count; i++) {
        e9ui_dock_node_t *c = e9ui_dock_normalize(n->child[i]);
        if (c) {
            /* a split inside a split of the same direction joins it, if there is room */
            if (c->kind == e9ui_dock_kind_split && c->orient == n->orient &&
                out + c->count + (n->count - i - 1) <= E9UI_DOCK_MAX_CHILDREN) {
                for (int k = 0; k < c->count; k++) {
                    kids[out] = c->child[k];
                    shares[out] = n->share[i] * c->share[k];
                    out++;
                }
                c->count = 0;
                e9ui_dock_nodeFree(c);
                continue;
            }
            kids[out] = c;
            shares[out] = n->share[i];
            out++;
        }
    }
    for (int i = 0; i < out; i++) {
        n->child[i] = kids[i];
        n->share[i] = shares[i];
    }
    n->count = out;
    if (out == 0) {
        e9ui_dock_nodeFree(n);
        return NULL;
    }
    if (out == 1) {
        e9ui_dock_node_t *only = n->child[0];
        n->count = 0;
        e9ui_dock_nodeFree(n);
        return only;
    }
    float total = 0.0f;
    for (int i = 0; i < out; i++) {
        if (n->share[i] < E9UI_DOCK_MIN_SHARE) {
            n->share[i] = E9UI_DOCK_MIN_SHARE;
        }
        total += n->share[i];
    }
    for (int i = 0; i < out; i++) {
        n->share[i] /= total;
    }
    return n;
}

static e9ui_dock_node_t *
e9ui_dock_lastTabs(e9ui_dock_node_t *n)
{
    if (!n) {
        return NULL;
    }
    if (n->kind == e9ui_dock_kind_tabs) {
        return n;
    }
    for (int i = n->count - 1; i >= 0; i--) {
        e9ui_dock_node_t *t = e9ui_dock_lastTabs(n->child[i]);
        if (t) {
            return t;
        }
    }
    return NULL;
}

/* The tab group holding a panel. */
static e9ui_dock_node_t *
e9ui_dock_groupOf(e9ui_dock_node_t *n, int panel, int *outIndex)
{
    if (!n) {
        return NULL;
    }
    if (n->kind == e9ui_dock_kind_tabs) {
        for (int i = 0; i < n->count; i++) {
            if (n->panel[i] == panel) {
                if (outIndex) {
                    *outIndex = i;
                }
                return n;
            }
        }
        return NULL;
    }
    for (int i = 0; i < n->count; i++) {
        e9ui_dock_node_t *g = e9ui_dock_groupOf(n->child[i], panel, outIndex);
        if (g) {
            return g;
        }
    }
    return NULL;
}

static e9ui_dock_node_t *
e9ui_dock_parentOf(e9ui_dock_node_t *n, const e9ui_dock_node_t *child, int *outIndex)
{
    if (!n || n->kind != e9ui_dock_kind_split) {
        return NULL;
    }
    for (int i = 0; i < n->count; i++) {
        if (n->child[i] == child) {
            *outIndex = i;
            return n;
        }
        e9ui_dock_node_t *p = e9ui_dock_parentOf(n->child[i], child, outIndex);
        if (p) {
            return p;
        }
    }
    return NULL;
}

/* Take a panel out of its tab group (which may be left empty: normalize afterwards). */
static void
e9ui_dock_takeOut(e9ui_dock_state_t *st, int panel)
{
    int idx = -1;
    e9ui_dock_node_t *g = e9ui_dock_groupOf(st->root, panel, &idx);
    if (!g) {
        return;
    }
    for (int i = idx; i + 1 < g->count; i++) {
        g->panel[i] = g->panel[i + 1];
    }
    g->count--;
    if (g->active > idx || g->active >= g->count) {
        g->active = g->active > 0 ? g->active - 1 : 0;
    }
}

/* Put a new tab group of one panel beside node t (side: e9ui_dock_side_*), splitting t's place. */
static void
e9ui_dock_insertBeside(e9ui_dock_state_t *st, e9ui_dock_node_t *t, int panel, int side)
{
    e9ui_orient_t orient = (side == e9ui_dock_side_left || side == e9ui_dock_side_right) ?
        e9ui_orient_horizontal : e9ui_orient_vertical;
    int before = side == e9ui_dock_side_left || side == e9ui_dock_side_top;
    e9ui_dock_node_t *add = e9ui_dock_tabsOf(panel);
    if (!add) {
        return;
    }
    int idx = -1;
    e9ui_dock_node_t *parent = e9ui_dock_parentOf(st->root, t, &idx);
    if (parent && parent->orient == orient && parent->count < E9UI_DOCK_MAX_CHILDREN) {
        float half = parent->share[idx] / 2.0f;
        parent->share[idx] = half;
        int at = before ? idx : idx + 1;
        for (int i = parent->count; i > at; i--) {
            parent->child[i] = parent->child[i - 1];
            parent->share[i] = parent->share[i - 1];
        }
        parent->child[at] = add;
        parent->share[at] = half;
        parent->count++;
        return;
    }
    e9ui_dock_node_t *s = e9ui_dock_nodeNew(e9ui_dock_kind_split);
    if (!s) {
        e9ui_dock_nodeFree(add);
        return;
    }
    s->orient = orient;
    s->count = 2;
    s->child[0] = before ? add : t;
    s->child[1] = before ? t : add;
    s->share[0] = s->share[1] = 0.5f;
    if (parent) {
        parent->child[idx] = s;
    } else {
        st->root = s;
    }
}

/* Put a new tab group of one panel along an edge of the whole dock, a quarter of it wide. */
static void
e9ui_dock_insertAtEdge(e9ui_dock_state_t *st, int panel, int side)
{
    e9ui_orient_t orient = (side == e9ui_dock_side_left || side == e9ui_dock_side_right) ?
        e9ui_orient_horizontal : e9ui_orient_vertical;
    int before = side == e9ui_dock_side_left || side == e9ui_dock_side_top;
    e9ui_dock_node_t *add = e9ui_dock_tabsOf(panel);
    if (!add) {
        return;
    }
    e9ui_dock_node_t *r = st->root;
    if (r && r->kind == e9ui_dock_kind_split && r->orient == orient && r->count < E9UI_DOCK_MAX_CHILDREN) {
        for (int i = 0; i < r->count; i++) {
            r->share[i] *= 0.75f;
        }
        int at = before ? 0 : r->count;
        for (int i = r->count; i > at; i--) {
            r->child[i] = r->child[i - 1];
            r->share[i] = r->share[i - 1];
        }
        r->child[at] = add;
        r->share[at] = 0.25f;
        r->count++;
        return;
    }
    e9ui_dock_node_t *s = e9ui_dock_nodeNew(e9ui_dock_kind_split);
    if (!s) {
        e9ui_dock_nodeFree(add);
        return;
    }
    s->orient = orient;
    s->count = 2;
    s->child[0] = before ? add : r;
    s->child[1] = before ? r : add;
    s->share[0] = before ? 0.25f : 0.75f;
    s->share[1] = before ? 0.75f : 0.25f;
    st->root = s;
}

/* --- layout text ---------------------------------------------------------------------------------------- */

typedef struct e9ui_dock_parser {
    const char *p;
    e9ui_dock_state_t *st;
    int bad;
} e9ui_dock_parser_t;

static int
e9ui_dock_isIdChar(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

static int
e9ui_dock_parseUnsigned(e9ui_dock_parser_t *ps, long *out)
{
    if (!isdigit((unsigned char)*ps->p)) {
        return 0;
    }
    long v = 0;
    while (isdigit((unsigned char)*ps->p)) {
        v = v * 10 + (*ps->p - '0');
        if (v > 1000000) {
            return 0;
        }
        ps->p++;
    }
    *out = v;
    return 1;
}

/* A panel id: the panel's index, -2 for an unknown id or a repeat (dropped), -1 on a syntax error. */
static int
e9ui_dock_parseId(e9ui_dock_parser_t *ps)
{
    const char *s = ps->p;
    while (e9ui_dock_isIdChar(*ps->p)) {
        ps->p++;
    }
    size_t len = (size_t)(ps->p - s);
    if (len == 0) {
        return -1;
    }
    int idx = e9ui_dock_findPanel(ps->st, s, len);
    if (idx < 0 && len > 2 && s[0] == 'w' && s[1] == '_') {
        idx = e9ui_dock_newToolPanel(ps->st, s, len);   /* a tool window not open now: a placeholder */
    }
    if (idx < 0 || ps->st->panel[idx].placed) {
        return -2;
    }
    ps->st->panel[idx].placed = 1;
    return idx;
}

static e9ui_dock_node_t *
e9ui_dock_parseNode(e9ui_dock_parser_t *ps, int depth)
{
    if (depth > 16) {
        ps->bad = 1;
        return NULL;
    }
    char c = *ps->p;
    if ((c == 'H' || c == 'V') && ps->p[1] == '(') {
        e9ui_dock_node_t *n = e9ui_dock_nodeNew(e9ui_dock_kind_split);
        if (!n) {
            ps->bad = 1;
            return NULL;
        }
        n->orient = c == 'H' ? e9ui_orient_horizontal : e9ui_orient_vertical;
        ps->p += 2;
        for (;;) {
            long share = 0;
            if (!e9ui_dock_parseUnsigned(ps, &share) || *ps->p != ':') {
                ps->bad = 1;
                break;
            }
            ps->p++;
            e9ui_dock_node_t *child = e9ui_dock_parseNode(ps, depth + 1);
            if (ps->bad) {
                e9ui_dock_nodeFree(child);
                break;
            }
            if (child) {
                if (n->count >= E9UI_DOCK_MAX_CHILDREN) {
                    e9ui_dock_nodeFree(child);
                    ps->bad = 1;
                    break;
                }
                n->child[n->count] = child;
                n->share[n->count] = (float)share / 1000.0f;
                n->count++;
            }
            if (*ps->p == ',') {
                ps->p++;
                continue;
            }
            if (*ps->p == ')') {
                ps->p++;
                break;
            }
            ps->bad = 1;
            break;
        }
        if (ps->bad) {
            e9ui_dock_nodeFree(n);
            return NULL;
        }
        return n;
    }
    if (c == 'T' && isdigit((unsigned char)ps->p[1])) {
        ps->p++;
        long active = 0;
        e9ui_dock_parseUnsigned(ps, &active);
        if (*ps->p != '(') {
            ps->bad = 1;
            return NULL;
        }
        ps->p++;
        e9ui_dock_node_t *n = e9ui_dock_nodeNew(e9ui_dock_kind_tabs);
        if (!n) {
            ps->bad = 1;
            return NULL;
        }
        int seen = 0;
        int activePanel = -1;
        for (;;) {
            int idx = e9ui_dock_parseId(ps);
            if (idx == -1) {
                ps->bad = 1;
                break;
            }
            if (idx >= 0 && n->count < E9UI_DOCK_MAX_CHILDREN) {
                if (seen == active) {
                    activePanel = n->count;
                }
                n->panel[n->count++] = idx;
            }
            seen++;
            if (*ps->p == ',') {
                ps->p++;
                continue;
            }
            if (*ps->p == ')') {
                ps->p++;
                break;
            }
            ps->bad = 1;
            break;
        }
        if (ps->bad) {
            e9ui_dock_nodeFree(n);
            return NULL;
        }
        n->active = activePanel >= 0 ? activePanel : 0;
        return n;
    }
    int idx = e9ui_dock_parseId(ps);
    if (idx == -1) {
        ps->bad = 1;
        return NULL;
    }
    if (idx == -2) {
        return NULL;
    }
    e9ui_dock_node_t *n = e9ui_dock_tabsOf(idx);
    if (!n) {
        ps->bad = 1;
    }
    return n;
}

static int
e9ui_dock_appendf(char *out, size_t cap, size_t *pos, const char *fmt, ...)
{
    if (*pos >= cap) {
        return 0;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + *pos, cap - *pos, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *pos) {
        *pos = cap;
        return 0;
    }
    *pos += (size_t)n;
    return 1;
}

static int
e9ui_dock_writeNode(const e9ui_dock_state_t *st, const e9ui_dock_node_t *n, char *out, size_t cap, size_t *pos)
{
    if (n->kind == e9ui_dock_kind_tabs) {
        if (n->count == 1) {
            return e9ui_dock_appendf(out, cap, pos, "%s", st->panel[n->panel[0]].id);
        }
        if (!e9ui_dock_appendf(out, cap, pos, "T%d(", n->active)) {
            return 0;
        }
        for (int i = 0; i < n->count; i++) {
            if (!e9ui_dock_appendf(out, cap, pos, "%s%s", i ? "," : "", st->panel[n->panel[i]].id)) {
                return 0;
            }
        }
        return e9ui_dock_appendf(out, cap, pos, ")");
    }
    if (!e9ui_dock_appendf(out, cap, pos, "%c(", n->orient == e9ui_orient_horizontal ? 'H' : 'V')) {
        return 0;
    }
    for (int i = 0; i < n->count; i++) {
        int share = (int)(n->share[i] * 1000.0f + 0.5f);
        if (!e9ui_dock_appendf(out, cap, pos, "%s%d:", i ? "," : "", share)) {
            return 0;
        }
        if (!e9ui_dock_writeNode(st, n->child[i], out, cap, pos)) {
            return 0;
        }
    }
    return e9ui_dock_appendf(out, cap, pos, ")");
}

/* Parse into a new tree and hidden list; NULL if it does not parse or a fixed panel is missing. Panels it leaves
 * out join the last tab group. */
static e9ui_dock_node_t *
e9ui_dock_build(e9ui_dock_state_t *st, const char *text, e9ui_dock_place_t *place)
{
    if (!text || !*text) {
        return NULL;
    }
    memset(place, 0, sizeof(*place) * E9UI_DOCK_MAX_PANELS);   /* placeholders made while parsing too */
    for (int i = 0; i < st->panelCount; i++) {
        st->panel[i].placed = 0;
    }
    e9ui_dock_parser_t ps = { text, st, 0 };
    e9ui_dock_node_t *root = e9ui_dock_parseNode(&ps, 0);
    if (!ps.bad && *ps.p == '/') {
        ps.p++;
        while (!ps.bad && *ps.p && *ps.p != '|') {
            int idx = e9ui_dock_parseId(&ps);
            if (idx == -1) {
                ps.bad = 1;
                break;
            }
            if (idx >= 0 && !st->panel[idx].tool) {
                if (st->panel[idx].fixed) {
                    st->panel[idx].placed = 0;   /* cannot be hidden: the text is refused below */
                } else {
                    place[idx].hidden = 1;
                }
            }
            if (*ps.p == ',') {
                ps.p++;
            } else if (*ps.p && *ps.p != '|') {
                ps.bad = 1;
            }
        }
    }
    /* floating panels: |id:x,y,w,h */
    while (!ps.bad && *ps.p == '|') {
        ps.p++;
        int idx = e9ui_dock_parseId(&ps);
        long v[4] = { 0, 0, 0, 0 };
        if (idx == -1 || *ps.p != ':') {
            ps.bad = 1;
            break;
        }
        ps.p++;
        for (int k = 0; k < 4 && !ps.bad; k++) {
            int neg = 0;
            if (*ps.p == '-') {
                neg = 1;
                ps.p++;
            }
            if (!e9ui_dock_parseUnsigned(&ps, &v[k])) {
                ps.bad = 1;
            }
            if (neg) {
                v[k] = -v[k];
            }
            if (k < 3 && !ps.bad) {
                if (*ps.p != ',') {
                    ps.bad = 1;
                } else {
                    ps.p++;
                }
            }
        }
        if (!ps.bad && idx >= 0 && !st->panel[idx].tool) {
            if (st->panel[idx].fixed) {
                st->panel[idx].placed = 0;   /* cannot float: refused below */
            } else {
                place[idx].floating = 1;
                place[idx].rect = (SDL_Rect){ (int)v[0], (int)v[1], (int)v[2], (int)v[3] };
            }
        }
    }
    if (ps.bad || *ps.p != '\0') {
        e9ui_dock_nodeFree(root);
        return NULL;
    }
    for (int i = 0; i < st->panelCount; i++) {
        if (st->panel[i].fixed && !st->panel[i].placed) {
            e9ui_dock_nodeFree(root);
            return NULL;
        }
    }
    root = e9ui_dock_normalize(root);
    e9ui_dock_node_t *tabs = e9ui_dock_lastTabs(root);
    for (int i = 0; i < st->panelCount; i++) {
        if (st->panel[i].placed || st->panel[i].tool) {
            continue;   /* a tool window left out is not docked */
        }
        if (!tabs || tabs->count >= E9UI_DOCK_MAX_CHILDREN) {
            e9ui_dock_nodeFree(root);
            return NULL;
        }
        tabs->panel[tabs->count++] = i;
        st->panel[i].placed = 1;
    }
    return root;
}

static void
e9ui_dock_endMove(e9ui_dock_state_t *st)
{
    st->pressPanel = -1;
    st->moving = 0;
    st->drop = e9ui_dock_drop_none;
    st->dropNode = NULL;
}

/* After any change to the tree: every panel hidden (layout shows the active tabs again). */
static void
e9ui_dock_treeChanged(e9ui_dock_state_t *st)
{
    st->dragNode = NULL;
    st->hoverNode = NULL;
    e9ui_dock_endMove(st);
    for (int i = 0; i < st->panelCount; i++) {
        e9ui_dock_panel_t *p = &st->panel[i];
        if (p->comp) {
            e9ui_setHidden(p->comp, p->floating ? 0 : 1);
        }
        if (p->tool && p->toolWin) {
            /* docked: shown by its panel, its own window hidden */
            e9ui_windowSetHidden(p->toolWin, e9ui_dock_groupOf(st->root, i, NULL) != NULL);
        }
    }
}

static void
e9ui_dock_applyTree(e9ui_dock_state_t *st, e9ui_dock_node_t *root, const e9ui_dock_place_t *place)
{
    e9ui_dock_nodeFree(st->root);
    st->root = root;
    for (int i = 0; i < st->panelCount; i++) {
        e9ui_dock_panel_t *p = &st->panel[i];
        if (p->floating && !place[i].floating) {
            e9ui_dock_closeFloat(st, i);
        }
        p->hidden = place[i].hidden;
        if (place[i].floating) {
            p->floatRect = place[i].rect;
            if (!p->floating) {
                p->floating = 1;
                p->openPending = 1;
            }
        }
    }
    e9ui_dock_treeChanged(st);
}

/* --- saved layouts (one per key) ------------------------------------------------------------------------- */

static e9ui_dock_saved_t *
e9ui_dock_saved(e9ui_dock_state_t *st, const char *key, size_t keyLen, int create)
{
    for (int i = 0; i < E9UI_DOCK_MAX_LAYOUTS; i++) {
        if (st->saved[i].key[0] && strlen(st->saved[i].key) == keyLen && strncmp(st->saved[i].key, key, keyLen) == 0) {
            return &st->saved[i];
        }
    }
    if (!create || keyLen == 0 || keyLen >= E9UI_DOCK_ID_MAX) {
        return NULL;
    }
    for (int i = 0; i < E9UI_DOCK_MAX_LAYOUTS; i++) {
        if (!st->saved[i].key[0]) {
            memcpy(st->saved[i].key, key, keyLen);
            st->saved[i].key[keyLen] = '\0';
            return &st->saved[i];
        }
    }
    return NULL;
}

static void
e9ui_dock_setSavedText(e9ui_dock_saved_t *s, const char *text, int append)
{
    size_t old = (append && s->text) ? strlen(s->text) : 0;
    size_t add = strlen(text);
    if (old + add >= E9UI_DOCK_LAYOUT_MAX) {
        return;
    }
    char *next = (char *)alloc_alloc(old + add + 1);
    if (!next) {
        return;
    }
    if (old) {
        memcpy(next, s->text, old);
    }
    memcpy(next + old, text, add + 1);
    if (s->text) {
        alloc_free(s->text);
    }
    s->text = next;
}

static void
e9ui_dock_persistSave(e9ui_component_t *self, e9ui_context_t *ctx, FILE *f)
{
    (void)ctx;
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)self->state;
    if (!st || !self->persist_id || !f) {
        return;
    }
    if (st->layoutKey[0] && st->root) {
        char text[E9UI_DOCK_LAYOUT_MAX];
        if (e9ui_dock_getLayout(self, text, sizeof(text))) {
            e9ui_dock_saved_t *s = e9ui_dock_saved(st, st->layoutKey, strlen(st->layoutKey), 1);
            if (s) {
                e9ui_dock_setSavedText(s, text, 0);
            }
        }
    }
    for (int i = 0; i < E9UI_DOCK_MAX_LAYOUTS; i++) {
        const e9ui_dock_saved_t *s = &st->saved[i];
        if (!s->key[0] || !s->text) {
            continue;
        }
        size_t len = strlen(s->text);
        for (size_t off = 0, part = 0; off < len; off += E9UI_DOCK_CHUNK, part++) {
            size_t n = len - off < E9UI_DOCK_CHUNK ? len - off : E9UI_DOCK_CHUNK;
            fprintf(f, "comp.%s.layout.%s.%u=%.*s\n", self->persist_id, s->key, (unsigned)part, (int)n, s->text + off);
        }
    }
}

/* key: layout.<layoutkey>.<part>; the parts arrive in order. */
static void
e9ui_dock_persistLoad(e9ui_component_t *self, e9ui_context_t *ctx, const char *key, const char *value)
{
    (void)ctx;
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)self->state;
    if (!st || !key || !value || strncmp(key, "layout.", 7) != 0) {
        return;
    }
    const char *lk = key + 7;
    const char *dot = strrchr(lk, '.');
    if (!dot || dot == lk) {
        return;
    }
    int part = atoi(dot + 1);
    e9ui_dock_saved_t *s = e9ui_dock_saved(st, lk, (size_t)(dot - lk), 1);
    if (!s) {
        return;
    }
    e9ui_dock_setSavedText(s, value, part > 0);
    if (st->layoutKey[0] && strcmp(s->key, st->layoutKey) == 0) {
        st->pendingApply = 1;
    }
}

/* --- layout ----------------------------------------------------------------------------------------------- */

static TTF_Font *
e9ui_dock_font(e9ui_context_t *ctx)
{
    return e9ui->theme.text.source ? e9ui->theme.text.source : (ctx ? ctx->font : NULL);
}

static int
e9ui_dock_stripHeight(e9ui_context_t *ctx)
{
    TTF_Font *font = e9ui_dock_font(ctx);
    int textH = font ? TTF_FontHeight(font) : 16;
    if (textH <= 0) {
        textH = 16;
    }
    return textH + e9ui_scale_px(ctx, 4) * 2;
}

static e9ui_component_t *
e9ui_dock_handleOf(e9ui_dock_panel_t *p)
{
    if (!p->handle && p->comp) {
        if (p->comp->name && strcmp(p->comp->name, "e9ui_box") == 0) {
            p->handle = p->comp;
        } else {
            e9ui_child_iterator iter;
            if (e9ui_child_iterateChildren(p->comp, &iter)) {
                for (e9ui_child_iterator *it = e9ui_child_interateNext(&iter); it; it = e9ui_child_interateNext(&iter)) {
                    if (it->child && it->child->name && strcmp(it->child->name, "e9ui_box") == 0) {
                        p->handle = it->child;
                        break;
                    }
                }
            }
        }
    }
    return p->handle;
}

/* A node's height when collapsed (a single panel whose box is collapsed, plus the panel's other parts, such as
 * the prompt under the console); 0 if not collapsed. */
static int
e9ui_dock_collapsedSize(e9ui_dock_state_t *st, const e9ui_dock_node_t *n, e9ui_context_t *ctx, int width)
{
    if (n->kind != e9ui_dock_kind_tabs || n->count == 0) {
        return 0;
    }
    e9ui_dock_panel_t *p = &st->panel[n->panel[n->active]];
    if (!e9ui_dock_present(p)) {
        return 0;
    }
    e9ui_component_t *c = p->comp;
    e9ui_component_t *h = e9ui_dock_handleOf(p);
    int size = 0;
    if (c && c->collapsed) {
        size = c->collapsedHeight > 0 ? c->collapsedHeight : 1;
    } else if (h && h != c && h->collapsed) {
        size = h->collapsedHeight > 0 ? h->collapsedHeight : 1;
        e9ui_child_iterator iter;
        if (e9ui_child_iterateChildren(c, &iter)) {
            for (e9ui_child_iterator *it = e9ui_child_interateNext(&iter); it; it = e9ui_child_interateNext(&iter)) {
                if (it->child && it->child != h && !e9ui_getHidden(it->child) && it->child->preferredHeight) {
                    size += it->child->preferredHeight(it->child, ctx, width);
                }
            }
        }
    } else {
        return 0;
    }
    if (n->count > 1) {
        size += e9ui_dock_stripHeight(ctx);
    }
    return size;
}

static void
e9ui_dock_layoutNode(e9ui_dock_state_t *st, e9ui_dock_node_t *n, e9ui_context_t *ctx, SDL_Rect r)
{
    n->rect = r;
    if (n->kind == e9ui_dock_kind_tabs) {
        int shown = 0;
        for (int i = 0; i < n->count; i++) {
            if (e9ui_dock_present(&st->panel[n->panel[i]])) {
                shown++;
            }
        }
        if (n->count > 0 && !e9ui_dock_present(&st->panel[n->panel[n->active]])) {
            for (int i = 0; i < n->count; i++) {
                if (e9ui_dock_present(&st->panel[n->panel[i]])) {
                    n->active = i;
                    break;
                }
            }
        }
        SDL_Rect body = r;
        n->strip = (SDL_Rect){ r.x, r.y, r.w, 0 };
        for (int i = 0; i < n->count; i++) {
            n->tab[i] = (SDL_Rect){ 0, 0, 0, 0 };
        }
        if (shown > 1) {
            int sh = e9ui_dock_stripHeight(ctx);
            if (sh > r.h) {
                sh = r.h;
            }
            n->strip.h = sh;
            body.y += sh;
            body.h -= sh;
            TTF_Font *font = e9ui_dock_font(ctx);
            int padX = e9ui_scale_px(ctx, 10);
            int x = r.x;
            for (int i = 0; i < n->count; i++) {
                if (!e9ui_dock_present(&st->panel[n->panel[i]])) {
                    continue;
                }
                const char *title = st->panel[n->panel[i]].title;
                int tw = 0;
                int th = 0;
                if (font && title) {
                    TTF_SizeUTF8(font, title, &tw, &th);
                }
                int w = tw + padX * 2;
                n->tab[i] = (SDL_Rect){ x, r.y, w, sh };
                x += w + 1;
            }
        }
        for (int i = 0; i < n->count; i++) {
            e9ui_dock_panel_t *p = &st->panel[n->panel[i]];
            e9ui_component_t *c = p->comp;
            if (!c) {
                continue;
            }
            if (i == n->active && shown > 0 && r.w > 0 && r.h > 0) {
                e9ui_setHidden(c, 0);
                if (c->layout) {
                    c->layout(c, ctx, (e9ui_rect_t){ body.x, body.y, body.w, body.h });
                }
            } else {
                e9ui_setHidden(c, 1);
            }
        }
        return;
    }
    int vertical = n->orient == e9ui_orient_vertical;
    int grip = e9ui_scale_px(ctx, st->grip);
    int margin = e9ui_scale_px(ctx, st->hitMargin);
    int shownFlag[E9UI_DOCK_MAX_CHILDREN];
    int shownCount = 0;
    for (int i = 0; i < n->count; i++) {
        shownFlag[i] = e9ui_dock_nodeShown(st, n->child[i]);
        shownCount += shownFlag[i];
    }
    int total = (vertical ? r.h : r.w) - grip * (shownCount > 1 ? shownCount - 1 : 0);
    if (total < 0) {
        total = 0;
    }
    /* collapsed children (stacked splits only) take their collapsed size; the rest share what is left; children with
     * nothing to show (closed tool windows) take none */
    int fixedTotal = 0;
    float flexShare = 0.0f;
    for (int i = 0; i < n->count; i++) {
        n->fixedSize[i] = (vertical && shownFlag[i]) ? e9ui_dock_collapsedSize(st, n->child[i], ctx, r.w) : 0;
        if (!shownFlag[i]) {
            continue;
        }
        if (n->fixedSize[i]) {
            fixedTotal += n->fixedSize[i];
        } else {
            flexShare += n->share[i];
        }
    }
    int flexTotal = total - fixedTotal;
    if (flexTotal < 0) {
        flexTotal = 0;
    }
    int used = 0;
    int lastFlex = -1;
    for (int i = 0; i < n->count; i++) {
        if (!shownFlag[i]) {
            n->size[i] = 0;
        } else if (n->fixedSize[i]) {
            n->size[i] = n->fixedSize[i];
        } else {
            n->size[i] = flexShare > 0.0f ? (int)((float)flexTotal * n->share[i] / flexShare) : 0;
            lastFlex = i;
        }
        used += n->size[i];
    }
    if (lastFlex >= 0) {
        n->size[lastFlex] += total - used;   /* rounding */
        if (n->size[lastFlex] < 0) {
            n->size[lastFlex] = 0;
        }
    }
    int pos = vertical ? r.y : r.x;
    int shownLeft = shownCount;
    for (int i = 0; i < n->count; i++) {
        n->grip[i] = n->grab[i] = (SDL_Rect){ 0, 0, 0, 0 };
        n->gripNext[i] = -1;
        if (!shownFlag[i]) {
            e9ui_dock_layoutNode(st, n->child[i], ctx, (SDL_Rect){ pos, pos, 0, 0 });
            continue;
        }
        SDL_Rect cr = vertical ? (SDL_Rect){ r.x, pos, r.w, n->size[i] } : (SDL_Rect){ pos, r.y, n->size[i], r.h };
        e9ui_dock_layoutNode(st, n->child[i], ctx, cr);
        pos += n->size[i];
        shownLeft--;
        if (shownLeft > 0) {
            for (int j = i + 1; j < n->count; j++) {
                if (shownFlag[j]) {
                    n->gripNext[i] = j;
                    break;
                }
            }
            n->grip[i] = vertical ? (SDL_Rect){ r.x, pos, r.w, grip } : (SDL_Rect){ pos, r.y, grip, r.h };
            n->grab[i] = n->grip[i];
            if (vertical) {
                n->grab[i].y -= margin;
                n->grab[i].h += margin * 2;
            } else {
                n->grab[i].x -= margin;
                n->grab[i].w += margin * 2;
            }
            pos += grip;
        }
    }
}

static void
e9ui_dock_layout(e9ui_component_t *self, e9ui_context_t *ctx, e9ui_rect_t bounds)
{
    self->bounds = bounds;
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)self->state;
    if (!st) {
        return;
    }
    if (st->pendingApply) {
        st->pendingApply = 0;
        e9ui_dock_place_t place[E9UI_DOCK_MAX_PANELS];
        e9ui_dock_saved_t *s = e9ui_dock_saved(st, st->layoutKey, strlen(st->layoutKey), 0);
        e9ui_dock_node_t *root = s ? e9ui_dock_build(st, s->text, place) : NULL;
        if (root) {
            e9ui_dock_applyTree(st, root, place);
        }
    }
    e9ui_dock_openFloats(self, ctx);
    if (st->root) {
        e9ui_dock_layoutNode(st, st->root, ctx, (SDL_Rect){ bounds.x, bounds.y, bounds.w, bounds.h });
    }
}

/* --- render ----------------------------------------------------------------------------------------------- */

static void
e9ui_dock_drawText(e9ui_context_t *ctx, const char *text, SDL_Color col, SDL_Rect box, int centre)
{
    TTF_Font *font = e9ui_dock_font(ctx);
    if (!font || !text || !*text) {
        return;
    }
    int tw = 0;
    int th = 0;
    SDL_Texture *tex = e9ui_text_cache_getText(ctx->renderer, font, text, col, &tw, &th);
    if (!tex) {
        return;
    }
    SDL_Rect clip = box;
    SDL_Rect prev;
    int hadClip = SDL_RenderIsClipEnabled(ctx->renderer) ? 1 : 0;
    if (hadClip) {
        SDL_RenderGetClipRect(ctx->renderer, &prev);
        if (!SDL_IntersectRect(&prev, &box, &clip)) {
            return;
        }
    }
    SDL_RenderSetClipRect(ctx->renderer, &clip);
    int x = centre ? box.x + (box.w - tw) / 2 : box.x + e9ui_scale_px(ctx, 8);
    SDL_Rect dst = { x, box.y + (box.h - th) / 2, tw, th };
    SDL_RenderCopy(ctx->renderer, tex, NULL, &dst);
    SDL_RenderSetClipRect(ctx->renderer, hadClip ? &prev : NULL);
}

static void
e9ui_dock_renderNode(e9ui_dock_state_t *st, e9ui_dock_node_t *n, e9ui_context_t *ctx)
{
    if (n->kind == e9ui_dock_kind_tabs) {
        if (n->count == 0) {
            return;
        }
        e9ui_component_t *c = st->panel[n->panel[n->active]].comp;
        if (c && c->render && !e9ui_getHidden(c)) {
            c->render(c, ctx);
        }
        if (n->strip.h > 0) {
            SDL_Color bg = e9ui->theme.titlebar.background;
            SDL_SetRenderDrawColor(ctx->renderer, (Uint8)(bg.r / 2), (Uint8)(bg.g / 2), (Uint8)(bg.b / 2), 255);
            SDL_RenderFillRect(ctx->renderer, &n->strip);
            for (int i = 0; i < n->count; i++) {
                SDL_Rect t = n->tab[i];
                if (t.w <= 0) {
                    continue;   /* a closed tool window */
                }
                if (t.x >= n->strip.x + n->strip.w) {
                    break;
                }
                if (t.x + t.w > n->strip.x + n->strip.w) {
                    t.w = n->strip.x + n->strip.w - t.x;
                }
                if (i == n->active) {
                    SDL_SetRenderDrawColor(ctx->renderer, bg.r, bg.g, bg.b, 255);
                    SDL_RenderFillRect(ctx->renderer, &t);
                    SDL_SetRenderDrawColor(ctx->renderer, 200, 200, 200, 255);
                    SDL_RenderDrawLine(ctx->renderer, t.x, t.y + t.h - 2, t.x + t.w - 1, t.y + t.h - 2);
                }
                SDL_Color col = e9ui->theme.titlebar.text;
                if (i != n->active) {
                    col.r = (Uint8)(col.r * 2 / 3);
                    col.g = (Uint8)(col.g * 2 / 3);
                    col.b = (Uint8)(col.b * 2 / 3);
                }
                e9ui_dock_drawText(ctx, st->panel[n->panel[i]].title, col, t, 1);
            }
        }
        return;
    }
    for (int i = 0; i < n->count; i++) {
        e9ui_dock_renderNode(st, n->child[i], ctx);
    }
    if (e9ui->transition.inTransition > 0) {
        return;
    }
    for (int i = 0; i + 1 < n->count; i++) {
        if (n->gripNext[i] < 0) {
            continue;
        }
        int hot = (st->hoverNode == n && st->hoverIndex == i) || (st->dragNode == n && st->dragIndex == i);
        Uint8 fillC = hot ? 60 : 40;
        Uint8 lineC = hot ? 140 : 90;
        SDL_Rect g = n->grip[i];
        SDL_SetRenderDrawColor(ctx->renderer, fillC, fillC, fillC, 255);
        SDL_RenderFillRect(ctx->renderer, &g);
        SDL_SetRenderDrawColor(ctx->renderer, lineC, lineC, lineC, 255);
        if (n->orient == e9ui_orient_vertical) {
            int y = g.y + g.h / 2;
            SDL_RenderDrawLine(ctx->renderer, g.x, y, g.x + g.w, y);
        } else {
            int x = g.x + g.w / 2;
            SDL_RenderDrawLine(ctx->renderer, x, g.y, x, g.y + g.h);
        }
    }
}

/* While moving a panel: where it would go, and its name by the pointer. */
static void
e9ui_dock_renderMove(e9ui_dock_state_t *st, e9ui_context_t *ctx)
{
    if (!st->moving || st->pressPanel < 0) {
        return;
    }
    SDL_BlendMode prevMode;
    SDL_GetRenderDrawBlendMode(ctx->renderer, &prevMode);
    SDL_SetRenderDrawBlendMode(ctx->renderer, SDL_BLENDMODE_BLEND);
    if (st->drop != e9ui_dock_drop_none) {
        SDL_SetRenderDrawColor(ctx->renderer, 70, 130, 220, 80);
        SDL_RenderFillRect(ctx->renderer, &st->dropRect);
        SDL_SetRenderDrawColor(ctx->renderer, 110, 170, 255, 220);
        SDL_RenderDrawRect(ctx->renderer, &st->dropRect);
    }
    const char *title = st->panel[st->pressPanel].title;
    TTF_Font *font = e9ui_dock_font(ctx);
    int tw = 0;
    int th = 0;
    if (font && title) {
        TTF_SizeUTF8(font, title, &tw, &th);
        int pad = e9ui_scale_px(ctx, 6);
        SDL_Rect label = { st->mouseX + e9ui_scale_px(ctx, 14), st->mouseY + e9ui_scale_px(ctx, 10), tw + pad * 2, th + pad };
        SDL_Color bg = e9ui->theme.titlebar.background;
        SDL_SetRenderDrawColor(ctx->renderer, bg.r, bg.g, bg.b, 230);
        SDL_RenderFillRect(ctx->renderer, &label);
        e9ui_dock_drawText(ctx, title, e9ui->theme.titlebar.text, label, 1);
    }
    SDL_SetRenderDrawBlendMode(ctx->renderer, prevMode);
}

static void
e9ui_dock_render(e9ui_component_t *self, e9ui_context_t *ctx)
{
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)self->state;
    if (st && st->root) {
        e9ui_dock_renderNode(st, st->root, ctx);
        e9ui_dock_renderMove(st, ctx);
    }
}

/* --- hit tests ---------------------------------------------------------------------------------------------- */

/* The grip under (x, y): its split node and index. */
static e9ui_dock_node_t *
e9ui_dock_gripAt(e9ui_dock_node_t *n, int x, int y, int *outIndex)
{
    if (!n || n->kind != e9ui_dock_kind_split) {
        return NULL;
    }
    for (int i = 0; i + 1 < n->count; i++) {
        int j = n->gripNext[i];
        if (j >= 0 && e9ui_dock_inRect(&n->grab[i], x, y) && !n->fixedSize[i] && !n->fixedSize[j]) {
            *outIndex = i;
            return n;
        }
    }
    for (int i = 0; i < n->count; i++) {
        if (e9ui_dock_inRect(&n->child[i]->rect, x, y)) {
            return e9ui_dock_gripAt(n->child[i], x, y, outIndex);
        }
    }
    return NULL;
}

/* The tab group under (x, y). */
static e9ui_dock_node_t *
e9ui_dock_groupAt(e9ui_dock_node_t *n, int x, int y)
{
    if (!n || !e9ui_dock_inRect(&n->rect, x, y)) {
        return NULL;
    }
    if (n->kind == e9ui_dock_kind_tabs) {
        return n;
    }
    for (int i = 0; i < n->count; i++) {
        e9ui_dock_node_t *g = e9ui_dock_groupAt(n->child[i], x, y);
        if (g) {
            return g;
        }
    }
    return NULL;
}

/* The tab under (x, y): its group, and the tab's index. */
static e9ui_dock_node_t *
e9ui_dock_tabAt(e9ui_dock_node_t *root, int x, int y, int *outIndex)
{
    e9ui_dock_node_t *g = e9ui_dock_groupAt(root, x, y);
    if (!g || g->strip.h <= 0 || !e9ui_dock_inRect(&g->strip, x, y)) {
        return NULL;
    }
    for (int i = 0; i < g->count; i++) {
        if (e9ui_dock_inRect(&g->tab[i], x, y)) {
            *outIndex = i;
            return g;
        }
    }
    return NULL;
}

/* The panel whose titlebar (not its fullscreen button) is under (x, y); -1 if none. */
static int
e9ui_dock_titlebarAt(e9ui_dock_state_t *st, e9ui_context_t *ctx, int x, int y)
{
    e9ui_dock_node_t *g = e9ui_dock_groupAt(st->root, x, y);
    if (!g || g->count == 0) {
        return -1;
    }
    int p = g->panel[g->active];
    e9ui_component_t *h = e9ui_dock_handleOf(&st->panel[p]);
    SDL_Rect title;
    SDL_Rect fs;
    if (!h || !e9ui_box_getTitlebarRects(h, ctx, &title, &fs)) {
        return -1;
    }
    if (!e9ui_dock_inRect(&title, x, y) || (fs.w > 0 && e9ui_dock_inRect(&fs, x, y))) {
        return -1;
    }
    return p;
}

/* --- moving panels ------------------------------------------------------------------------------------------ */

static void
e9ui_dock_findDrop(e9ui_dock_state_t *st, e9ui_component_t *self, e9ui_context_t *ctx, int x, int y)
{
    st->drop = e9ui_dock_drop_none;
    st->dropNode = NULL;
    SDL_Rect b = { self->bounds.x, self->bounds.y, self->bounds.w, self->bounds.h };
    if (!e9ui_dock_inRect(&b, x, y)) {
        return;
    }
    int edge = e9ui_scale_px(ctx, 24);
    int side = -1;
    if (x < b.x + edge) {
        side = e9ui_dock_side_left;
    } else if (x >= b.x + b.w - edge) {
        side = e9ui_dock_side_right;
    } else if (y < b.y + edge) {
        side = e9ui_dock_side_top;
    } else if (y >= b.y + b.h - edge) {
        side = e9ui_dock_side_bottom;
    }
    if (side >= 0) {
        st->drop = e9ui_dock_drop_edge;
        st->dropSide = side;
        st->dropRect = b;
        if (side == e9ui_dock_side_left || side == e9ui_dock_side_right) {
            st->dropRect.w = b.w / 4;
            if (side == e9ui_dock_side_right) {
                st->dropRect.x = b.x + b.w - st->dropRect.w;
            }
        } else {
            st->dropRect.h = b.h / 4;
            if (side == e9ui_dock_side_bottom) {
                st->dropRect.y = b.y + b.h - st->dropRect.h;
            }
        }
        return;
    }
    e9ui_dock_node_t *g = e9ui_dock_groupAt(st->root, x, y);
    if (!g || g->rect.w <= 0 || g->rect.h <= 0) {
        return;
    }
    int inGroup = -1;
    for (int i = 0; i < g->count; i++) {
        if (g->panel[i] == st->pressPanel) {
            inGroup = i;
        }
    }
    int others = 0;
    for (int i = 0; i < g->count; i++) {
        if (g->panel[i] != st->pressPanel && e9ui_dock_present(&st->panel[g->panel[i]])) {
            others++;
        }
    }
    if (inGroup >= 0 && others == 0) {
        return;   /* onto itself */
    }
    SDL_Rect r = g->rect;
    float fx = (float)(x - r.x) / (float)r.w;
    float fy = (float)(y - r.y) / (float)r.h;
    int inStrip = g->strip.h > 0 && e9ui_dock_inRect(&g->strip, x, y);
    if (inStrip || (fx > 0.3f && fx < 0.7f && fy > 0.3f && fy < 0.7f)) {
        if (inGroup >= 0) {
            return;   /* already one of its tabs */
        }
        st->drop = e9ui_dock_drop_tabs;
        st->dropNode = g;
        st->dropRect = r;
        return;
    }
    float dl = fx;
    float dr = 1.0f - fx;
    float dt = fy;
    float db = 1.0f - fy;
    side = e9ui_dock_side_left;
    float best = dl;
    if (dr < best) {
        best = dr;
        side = e9ui_dock_side_right;
    }
    if (dt < best) {
        best = dt;
        side = e9ui_dock_side_top;
    }
    if (db < best) {
        side = e9ui_dock_side_bottom;
    }
    st->drop = e9ui_dock_drop_side;
    st->dropNode = g;
    st->dropSide = side;
    st->dropRect = r;
    switch (side) {
    case e9ui_dock_side_left:
        st->dropRect.w = r.w / 2;
        break;
    case e9ui_dock_side_right:
        st->dropRect.w = r.w / 2;
        st->dropRect.x = r.x + r.w - st->dropRect.w;
        break;
    case e9ui_dock_side_top:
        st->dropRect.h = r.h / 2;
        break;
    default:
        st->dropRect.h = r.h / 2;
        st->dropRect.y = r.y + r.h - st->dropRect.h;
        break;
    }
}

static int
e9ui_dock_applyDrop(e9ui_dock_state_t *st)
{
    int p = st->pressPanel;
    if (p < 0 || st->drop == e9ui_dock_drop_none) {
        return 0;
    }
    if (st->panel[p].floating) {
        e9ui_dock_closeFloat(st, p);
    }
    e9ui_dock_takeOut(st, p);
    switch (st->drop) {
    case e9ui_dock_drop_tabs:
        if (st->dropNode->count < E9UI_DOCK_MAX_CHILDREN) {
            st->dropNode->panel[st->dropNode->count] = p;
            st->dropNode->active = st->dropNode->count;
            st->dropNode->count++;
        } else {
            e9ui_dock_insertBeside(st, st->dropNode, p, e9ui_dock_side_right);
        }
        break;
    case e9ui_dock_drop_side:
        e9ui_dock_insertBeside(st, st->dropNode, p, st->dropSide);
        break;
    default:
        e9ui_dock_insertAtEdge(st, p, st->dropSide);
        break;
    }
    st->root = e9ui_dock_normalize(st->root);
    e9ui_dock_treeChanged(st);
    return 1;
}

static void
e9ui_dock_dragGripTo(e9ui_dock_state_t *st, int mx, int my)
{
    e9ui_dock_node_t *n = st->dragNode;
    int i = st->dragIndex;
    if (!n || i < 0 || i + 1 >= n->count || n->gripNext[i] < 0) {
        return;
    }
    int k = n->gripNext[i];
    int vertical = n->orient == e9ui_orient_vertical;
    int start = vertical ? n->child[i]->rect.y : n->child[i]->rect.x;
    int pair = n->size[i] + n->size[k];
    if (pair <= 0) {
        return;
    }
    int a = (vertical ? my : mx) - start;
    int minPx = 24;
    if (minPx * 2 > pair) {
        minPx = pair / 2;
    }
    if (a < minPx) {
        a = minPx;
    }
    if (a > pair - minPx) {
        a = pair - minPx;
    }
    float both = n->share[i] + n->share[k];
    n->share[i] = both * (float)a / (float)pair;
    n->share[k] = both - n->share[i];
}

/* While a panel's titlebar or tab is held: past a few pixels it becomes a move, with a drop target. */
static int
e9ui_dock_moveMotion(e9ui_component_t *self, e9ui_context_t *ctx, int mx, int my, int held)
{
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)self->state;
    if (st->pressPanel < 0) {
        return 0;
    }
    if (!held) {
        e9ui_dock_endMove(st);   /* the release went elsewhere */
        return 0;
    }
    int slop = e9ui_scale_px(ctx, 8);
    if (!st->moving && (abs(mx - st->pressX) > slop || abs(my - st->pressY) > slop)) {
        st->moving = 1;
        /* the press is now a move: the box must not take its release as a click */
        e9ui_component_t *h = e9ui_dock_handleOf(&st->panel[st->pressPanel]);
        if (h) {
            h->mousePressed = 0;
        }
        e9ui_dock_ensureCursors();
        if (e9ui_dock_cursorMove) {
            e9ui_cursorCapture(ctx, self, e9ui_dock_cursorMove);
        }
    }
    if (!st->moving) {
        return 0;
    }
    st->mouseX = mx;
    st->mouseY = my;
    e9ui_dock_findDrop(st, self, ctx, mx, my);
    return 1;
}

static int
e9ui_dock_moveRelease(e9ui_component_t *self, e9ui_context_t *ctx, int x, int y)
{
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)self->state;
    if (!st->moving) {
        st->pressPanel = -1;
        return 0;
    }
    e9ui_cursorRelease(ctx, self);
    e9ui_dock_findDrop(st, self, ctx, x, y);
    if (e9ui_dock_applyDrop(st)) {
        e9ui_dock_layout(self, ctx, self->bounds);
        e9ui_dock_changed(self, ctx);
    }
    e9ui_dock_endMove(st);
    return 1;
}

/* --- floating panels ------------------------------------------------------------------------------------- */

typedef struct e9ui_dock_proxy_state {
    e9ui_component_t *dock;
    int panel;
} e9ui_dock_proxy_state_t;

static e9ui_dock_panel_t *
e9ui_dock_proxyPanel(e9ui_component_t *self)
{
    e9ui_dock_proxy_state_t *ps = (e9ui_dock_proxy_state_t *)self->state;
    if (!ps || !ps->dock || !ps->dock->state) {
        return NULL;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)ps->dock->state;
    if (ps->panel < 0 || ps->panel >= st->panelCount || st->panel[ps->panel].proxy != self) {
        return NULL;
    }
    return &st->panel[ps->panel];
}

static void
e9ui_dock_proxyLayout(e9ui_component_t *self, e9ui_context_t *ctx, e9ui_rect_t bounds)
{
    self->bounds = bounds;
    e9ui_dock_panel_t *p = e9ui_dock_proxyPanel(self);
    if (p && p->comp && p->comp->layout) {
        e9ui_setHidden(p->comp, 0);
        p->comp->layout(p->comp, ctx, bounds);
    }
}

static void
e9ui_dock_proxyRender(e9ui_component_t *self, e9ui_context_t *ctx)
{
    e9ui_dock_panel_t *p = e9ui_dock_proxyPanel(self);
    if (p && p->comp && p->comp->render) {
        p->comp->render(p->comp, ctx);
    }
}

static void
e9ui_dock_menuOpen(e9ui_component_t *dock, e9ui_context_t *ctx, int panel, int x, int y);

/* Events in a floating window: its panel's titlebar drags it back into the dock, right-click opens the menu; the
 * rest go to the panel. */
static int
e9ui_dock_proxyHandleEvent(e9ui_component_t *self, e9ui_context_t *ctx, const e9ui_event_t *ev)
{
    e9ui_dock_panel_t *p = e9ui_dock_proxyPanel(self);
    if (!p) {
        return 0;
    }
    e9ui_dock_proxy_state_t *ps = (e9ui_dock_proxy_state_t *)self->state;
    e9ui_component_t *dock = ps->dock;
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    if (ev->type == SDL_MOUSEBUTTONDOWN) {
        e9ui_component_t *h = e9ui_dock_handleOf(p);
        SDL_Rect title;
        SDL_Rect fs;
        if (h && e9ui_box_getTitlebarRects(h, ctx, &title, &fs) && e9ui_dock_inRect(&title, ev->button.x, ev->button.y) &&
            !(fs.w > 0 && e9ui_dock_inRect(&fs, ev->button.x, ev->button.y))) {
            if (ev->button.button == SDL_BUTTON_RIGHT) {
                if (!e9ui_menu_hasContextProvider()) {
                    e9ui_dock_menuOpen(dock, ctx, ps->panel, ev->button.x, ev->button.y);
                }
                return 1;   /* the app's menu opens instead (e9ui_menu) */
            }
            if (ev->button.button == SDL_BUTTON_LEFT) {
                st->pressPanel = ps->panel;
                st->pressX = ev->button.x;
                st->pressY = ev->button.y;
                st->moving = 0;
                return 1;
            }
        }
    }
    if (st->pressPanel == ps->panel) {
        if (ev->type == SDL_MOUSEMOTION) {
            if (e9ui_dock_moveMotion(dock, ctx, ev->motion.x, ev->motion.y, (ev->motion.state & SDL_BUTTON_LMASK) != 0)) {
                return 1;
            }
        } else if (ev->type == SDL_MOUSEBUTTONUP && ev->button.button == SDL_BUTTON_LEFT) {
            /* dropping away from the dock (or over this window) leaves it floating */
            e9ui_dock_moveRelease(dock, ctx, ev->button.x, ev->button.y);
            return 1;
        }
    }
    return p->comp ? e9ui_event_process(p->comp, ctx, ev) : 0;
}

static void
e9ui_dock_proxyDtor(e9ui_component_t *self, e9ui_context_t *ctx)
{
    (void)ctx;
    e9ui_dock_panel_t *p = e9ui_dock_proxyPanel(self);
    if (p) {
        /* the window went without us (all overlay windows closed): dock the panel at the next layout */
        p->proxy = NULL;
        p->winGone = 1;
    }
}

static void
e9ui_dock_floatCloseRequested(e9ui_window_t *window, void *user)
{
    e9ui_component_t *dock = (e9ui_component_t *)user;
    if (!dock || !dock->state) {
        return;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    for (int i = 0; i < st->panelCount; i++) {
        if (st->panel[i].win == window) {
            /* closing a floating panel hides it (the menu shows it again, docked) */
            e9ui_dock_closeFloat(st, i);
            st->panel[i].hidden = 1;
            e9ui_dock_treeChanged(st);
            e9ui_dock_changed(dock, NULL);
            return;
        }
    }
}

/* Close a panel's window (it is no longer floating, and in no tree: the caller puts it somewhere). */
static void
e9ui_dock_closeFloat(e9ui_dock_state_t *st, int p)
{
    e9ui_dock_panel_t *panel = &st->panel[p];
    if (panel->win && panel->proxy && e9ui_windowIsOpen(panel->win)) {
        e9ui_rect_t r = e9ui_windowGetRect(panel->win);
        if (r.w > 0 && r.h > 0) {
            panel->floatRect = (SDL_Rect){ r.x, r.y, r.w, r.h };
        }
    }
    panel->proxy = NULL;   /* first, so the proxy's dtor leaves the panel alone */
    if (panel->win) {
        e9ui_windowDestroy(panel->win);
        panel->win = NULL;
    }
    panel->floating = 0;
    panel->winGone = 0;
    panel->openPending = 0;
    if (panel->comp) {
        e9ui_setHidden(panel->comp, 1);
    }
}

static int
e9ui_dock_openFloat(e9ui_component_t *dock, e9ui_context_t *ctx, int p)
{
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    e9ui_dock_panel_t *panel = &st->panel[p];
    panel->openPending = 0;
    if (!ctx || !e9ui_getOverlayHost()) {
        return 0;
    }
    e9ui_window_t *win = e9ui_windowCreate(e9ui_window_backend_overlay);
    e9ui_component_t *proxy = (e9ui_component_t *)alloc_calloc(1, sizeof(*proxy));
    e9ui_dock_proxy_state_t *ps = (e9ui_dock_proxy_state_t *)alloc_calloc(1, sizeof(*ps));
    if (!win || !proxy || !ps) {
        if (win) {
            e9ui_windowDestroy(win);
        }
        if (proxy) {
            alloc_free(proxy);
        }
        if (ps) {
            alloc_free(ps);
        }
        return 0;
    }
    ps->dock = dock;
    ps->panel = p;
    proxy->name = "e9ui_dock_float";
    proxy->state = ps;
    proxy->layout = e9ui_dock_proxyLayout;
    proxy->render = e9ui_dock_proxyRender;
    proxy->handleEvent = e9ui_dock_proxyHandleEvent;
    proxy->dtor = e9ui_dock_proxyDtor;
    SDL_Rect r = panel->floatRect;
    int minW = e9ui_scale_px(ctx, 220);
    int minH = e9ui_scale_px(ctx, 140);
    if (r.w < minW || r.h < minH) {
        r.w = r.w < minW ? minW : r.w;
        r.h = r.h < minH ? minH : r.h;
    }
    /* keep it reachable inside the main window */
    e9ui_rect_t host = e9ui_getOverlayHost()->bounds;
    if (host.w > 0 && host.h > 0) {
        if (r.x + r.w > host.x + host.w) {
            r.x = host.x + host.w - r.w;
        }
        if (r.y + r.h > host.y + host.h) {
            r.y = host.y + host.h - r.h;
        }
        if (r.x < host.x) {
            r.x = host.x;
        }
        if (r.y < host.y) {
            r.y = host.y;
        }
    }
    panel->win = win;
    panel->proxy = proxy;
    panel->winGone = 0;
    e9ui_windowSetMinSize(win, minW, minH);
    if (!e9ui_windowOpen(win, panel->title, (e9ui_rect_t){ r.x, r.y, r.w, r.h }, proxy,
                         e9ui_dock_floatCloseRequested, dock, ctx)) {
        panel->proxy = NULL;
        alloc_free(ps);
        alloc_free(proxy);
        e9ui_windowDestroy(win);
        panel->win = NULL;
        return 0;
    }
    if (panel->comp) {
        e9ui_setHidden(panel->comp, 0);
    }
    return 1;
}

/* Each layout pass: open windows the saved layout asks for, and dock panels whose window was closed from outside. */
static void
e9ui_dock_openFloats(e9ui_component_t *dock, e9ui_context_t *ctx)
{
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    int changed = 0;
    for (int i = 0; i < st->panelCount; i++) {
        e9ui_dock_panel_t *p = &st->panel[i];
        if (!p->floating) {
            continue;
        }
        if (p->winGone) {
            e9ui_dock_closeFloat(st, i);
            e9ui_dock_node_t *tabs = e9ui_dock_lastTabs(st->root);
            if (tabs && tabs->count < E9UI_DOCK_MAX_CHILDREN) {
                tabs->panel[tabs->count++] = i;
            } else {
                p->hidden = 1;
            }
            changed = 1;
        } else if (p->openPending && !e9ui_dock_openFloat(dock, ctx, i)) {
            /* no window: dock it instead */
            e9ui_dock_closeFloat(st, i);
            e9ui_dock_node_t *tabs = e9ui_dock_lastTabs(st->root);
            if (tabs && tabs->count < E9UI_DOCK_MAX_CHILDREN) {
                tabs->panel[tabs->count++] = i;
            } else {
                p->hidden = 1;
            }
            changed = 1;
        }
    }
    if (changed) {
        e9ui_dock_treeChanged(st);
    }
}

/* --- tool windows ------------------------------------------------------------------------------------------ */

static int
e9ui_dock_newToolPanel(e9ui_dock_state_t *st, const char *id, size_t len)
{
    if (st->panelCount >= E9UI_DOCK_MAX_PANELS || len == 0 || len >= E9UI_DOCK_ID_MAX) {
        return -1;
    }
    e9ui_dock_panel_t *p = &st->panel[st->panelCount];
    memset(p, 0, sizeof(*p));
    memcpy(p->id, id, len);
    p->id[len] = '\0';
    p->title = alloc_strdup(p->id + 2);
    p->tool = 1;
    return st->panelCount++;
}

/* w_ and the title in lower case, letters and digits, other runs as one _. */
static void
e9ui_dock_toolId(const char *title, char *out, size_t cap)
{
    size_t o = 0;
    int gap = 0;
    out[o++] = 'w';
    out[o++] = '_';
    for (size_t i = 0; title && title[i] && o + 1 < cap; i++) {
        char c = (char)tolower((unsigned char)title[i]);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            if (gap && o > 2) {
                out[o++] = '_';
                if (o + 1 >= cap) {
                    break;
                }
            }
            out[o++] = c;
            gap = 0;
        } else {
            gap = 1;
        }
    }
    out[o] = '\0';
}

typedef struct e9ui_dock_toolview_state {
    e9ui_component_t *dock;
    int panel;
    int pressed;   /* a button went down inside the view: the body gets the rest of that press */
} e9ui_dock_toolview_state_t;

static e9ui_component_t *
e9ui_dock_toolBody(e9ui_component_t *self)
{
    e9ui_dock_toolview_state_t *ts = (e9ui_dock_toolview_state_t *)self->state;
    if (!ts || !ts->dock || !ts->dock->state) {
        return NULL;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)ts->dock->state;
    if (ts->panel < 0 || ts->panel >= st->panelCount || !st->panel[ts->panel].toolWin) {
        return NULL;
    }
    return e9ui_windowGetBody(st->panel[ts->panel].toolWin);
}

static void
e9ui_dock_toolLayout(e9ui_component_t *self, e9ui_context_t *ctx, e9ui_rect_t bounds)
{
    self->bounds = bounds;
    e9ui_component_t *body = e9ui_dock_toolBody(self);
    if (body && body->layout) {
        body->layout(body, ctx, bounds);
    }
}

static void
e9ui_dock_toolRender(e9ui_component_t *self, e9ui_context_t *ctx)
{
    e9ui_component_t *body = e9ui_dock_toolBody(self);
    if (body && body->render) {
        SDL_Rect clip = { self->bounds.x, self->bounds.y, self->bounds.w, self->bounds.h };
        SDL_Rect prev;
        int hadClip = SDL_RenderIsClipEnabled(ctx->renderer) ? 1 : 0;
        if (hadClip) {
            SDL_RenderGetClipRect(ctx->renderer, &prev);
        }
        SDL_RenderSetClipRect(ctx->renderer, &clip);
        body->render(body, ctx);
        SDL_RenderSetClipRect(ctx->renderer, hadClip ? &prev : NULL);
    }
}

static int
e9ui_dock_toolHandleEvent(e9ui_component_t *self, e9ui_context_t *ctx, const e9ui_event_t *ev)
{
    e9ui_dock_toolview_state_t *ts = (e9ui_dock_toolview_state_t *)self->state;
    e9ui_component_t *body = e9ui_dock_toolBody(self);
    if (!body || !ts) {
        return 0;
    }
    /* The body was written for its own window, so it may take presses anywhere: give it only those inside the
     * view (not the box's titlebar, which moves the panel), and the motion and release that follow them. */
    if (ev->type == SDL_MOUSEBUTTONDOWN) {
        SDL_Rect r = { self->bounds.x, self->bounds.y, self->bounds.w, self->bounds.h };
        if (!e9ui_dock_inRect(&r, ev->button.x, ev->button.y)) {
            return 0;
        }
        ts->pressed = 1;
    } else if (ev->type == SDL_MOUSEBUTTONUP) {
        if (!ts->pressed) {
            return 0;
        }
        ts->pressed = 0;
    } else if (ev->type == SDL_MOUSEMOTION && (ev->motion.state & SDL_BUTTON_LMASK) && !ts->pressed) {
        return 0;
    }
    return e9ui_event_process(body, ctx, ev);
}

/* The panel shown for a tool window: a box with its title over a view of the window's body. */
static e9ui_component_t *
e9ui_dock_makeToolPanel(e9ui_component_t *dock, int panel, const char *title)
{
    e9ui_component_t *view = (e9ui_component_t *)alloc_calloc(1, sizeof(*view));
    e9ui_dock_toolview_state_t *ts = (e9ui_dock_toolview_state_t *)alloc_calloc(1, sizeof(*ts));
    if (!view || !ts) {
        if (view) {
            alloc_free(view);
        }
        if (ts) {
            alloc_free(ts);
        }
        return NULL;
    }
    ts->dock = dock;
    ts->panel = panel;
    view->name = "e9ui_dock_toolview";
    view->state = ts;
    view->layout = e9ui_dock_toolLayout;
    view->render = e9ui_dock_toolRender;
    view->handleEvent = e9ui_dock_toolHandleEvent;
    e9ui_component_t *box = e9ui_box_make(view);
    if (!box) {
        return NULL;
    }
    e9ui_box_setTitlebar(box, title, NULL);
    return box;
}

/* Every overlay window that opens or closes (e9ui_windowSetObserver). */
static void
e9ui_dock_windowObserver(e9ui_window_t *window, int opened, void *user)
{
    e9ui_component_t *dock = (e9ui_component_t *)user;
    if (!dock || !dock->state) {
        return;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    if (!opened) {
        for (int i = 0; i < st->panelCount; i++) {
            if (st->panel[i].tool && st->panel[i].toolWin == window) {
                st->panel[i].toolWin = NULL;   /* a placeholder now: keeps its place for next time */
                if (st->pressPanel == i) {
                    e9ui_dock_endMove(st);
                }
                if (st->panel[i].comp) {
                    e9ui_setHidden(st->panel[i].comp, 1);
                }
            }
        }
        return;
    }
    e9ui_component_t *body = e9ui_windowGetBody(window);
    const char *title = e9ui_windowGetTitle(window);
    if (!body || (body->name && strcmp(body->name, "e9ui_dock_float") == 0) || !title || !*title) {
        return;   /* our own floating panels, or nothing to show */
    }
    char id[E9UI_DOCK_ID_MAX];
    e9ui_dock_toolId(title, id, sizeof(id));
    if (strlen(id) <= 2) {
        return;
    }
    int p = e9ui_dock_findPanel(st, id, strlen(id));
    if (p < 0) {
        p = e9ui_dock_newToolPanel(st, id, strlen(id));
        if (p < 0) {
            return;
        }
    }
    e9ui_dock_panel_t *panel = &st->panel[p];
    if (!panel->tool) {
        return;
    }
    panel->toolWin = window;
    if (!panel->title || strcmp(panel->title, title) != 0) {
        if (panel->title) {
            alloc_free(panel->title);
        }
        panel->title = alloc_strdup(title);
    }
    if (!panel->comp) {
        panel->comp = e9ui_dock_makeToolPanel(dock, p, title);
        if (!panel->comp) {
            return;
        }
        panel->handle = NULL;
        e9ui_child_add(dock, panel->comp, NULL);
    } else {
        e9ui_box_setTitlebar(panel->comp, title, NULL);
    }
    e9ui_setHidden(panel->comp, 1);
    int docked = e9ui_dock_groupOf(st->root, p, NULL) != NULL;
    e9ui_windowSetHidden(window, docked);
    if (docked) {
        /* bring its tab to the front */
        int idx = -1;
        e9ui_dock_node_t *g = e9ui_dock_groupOf(st->root, p, &idx);
        if (g) {
            g->active = idx;
        }
    }
}

/* Dock an open tool window (into the last tab group) or undock it (its window shows again where it was). */
static int
e9ui_dock_toolDock(e9ui_component_t *dock, int p, int docked)
{
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    e9ui_dock_panel_t *panel = &st->panel[p];
    int in = e9ui_dock_groupOf(st->root, p, NULL) != NULL;
    if (docked) {
        if (!panel->toolWin) {
            return 0;
        }
        if (!in) {
            e9ui_dock_node_t *tabs = e9ui_dock_lastTabs(st->root);
            if (!tabs) {
                return 0;
            }
            if (tabs->count < E9UI_DOCK_MAX_CHILDREN) {
                tabs->panel[tabs->count] = p;
                tabs->active = tabs->count;
                tabs->count++;
            } else {
                e9ui_dock_insertBeside(st, tabs, p, e9ui_dock_side_bottom);
            }
        }
    } else if (in) {
        e9ui_dock_takeOut(st, p);
        st->root = e9ui_dock_normalize(st->root);
    }
    e9ui_dock_treeChanged(st);
    e9ui_dock_changed(dock, NULL);
    return 1;
}

/* --- the right-click menu (one, in the overlay host) ------------------------------------------------------- */

typedef enum e9ui_dock_action {
    e9ui_dock_action_none = 0,
    e9ui_dock_action_hide,
    e9ui_dock_action_show,
    e9ui_dock_action_float,
    e9ui_dock_action_dock,
    e9ui_dock_action_close,
    e9ui_dock_action_reset,
    e9ui_dock_action_extra
} e9ui_dock_action_t;

static e9ui_dock_menu_extra_label_fn e9ui_dock_menuExtraLabel = NULL;
static e9ui_dock_menu_extra_action_fn e9ui_dock_menuExtraAction = NULL;

void
e9ui_dock_setMenuExtra(e9ui_dock_menu_extra_label_fn label, e9ui_dock_menu_extra_action_fn action)
{
    e9ui_dock_menuExtraLabel = label;
    e9ui_dock_menuExtraAction = action;
}

typedef struct e9ui_dock_menu_item {
    char label[96];
    e9ui_dock_action_t action;
    int panel;
    int enabled;
    SDL_Rect rect;
} e9ui_dock_menu_item_t;

typedef struct e9ui_dock_menu_state {
    e9ui_component_t *dock;
    int open;
    int x;
    int y;
    int count;
    int hover;
    SDL_Rect rect;
    e9ui_dock_menu_item_t item[E9UI_DOCK_MENU_MAX];
} e9ui_dock_menu_state_t;

static e9ui_component_t *e9ui_dock_menuComp = NULL;

static void
e9ui_dock_menuClose(void)
{
    if (!e9ui_dock_menuComp) {
        return;
    }
    e9ui_dock_menu_state_t *ms = (e9ui_dock_menu_state_t *)e9ui_dock_menuComp->state;
    if (ms) {
        ms->open = 0;
        ms->hover = -1;
    }
    e9ui_setHidden(e9ui_dock_menuComp, 1);
}

static void
e9ui_dock_menuForget(e9ui_component_t *dock)
{
    if (!e9ui_dock_menuComp) {
        return;
    }
    e9ui_dock_menu_state_t *ms = (e9ui_dock_menu_state_t *)e9ui_dock_menuComp->state;
    if (ms && ms->dock == dock) {
        ms->dock = NULL;
        e9ui_dock_menuClose();
    }
}

static void
e9ui_dock_menuLayout(e9ui_component_t *self, e9ui_context_t *ctx, e9ui_rect_t bounds)
{
    self->bounds = bounds;
    e9ui_dock_menu_state_t *ms = (e9ui_dock_menu_state_t *)self->state;
    if (!ms || !ms->open) {
        return;
    }
    TTF_Font *font = e9ui_dock_font(ctx);
    int textH = font ? TTF_FontHeight(font) : 16;
    int pad = e9ui_scale_px(ctx, 6);
    int itemH = textH + pad * 2;
    int sepH = pad * 2;
    int w = e9ui_scale_px(ctx, 140);
    int h = pad;
    for (int i = 0; i < ms->count; i++) {
        int tw = 0;
        int th = 0;
        if (font && ms->item[i].label[0]) {
            TTF_SizeUTF8(font, ms->item[i].label, &tw, &th);
        }
        if (tw + e9ui_scale_px(ctx, 32) > w) {
            w = tw + e9ui_scale_px(ctx, 32);
        }
        h += ms->item[i].action == e9ui_dock_action_none ? sepH : itemH;
    }
    h += pad;
    int x = ms->x;
    int y = ms->y;
    if (x + w > bounds.x + bounds.w) {
        x = bounds.x + bounds.w - w;
    }
    if (y + h > bounds.y + bounds.h) {
        y = bounds.y + bounds.h - h;
    }
    if (x < bounds.x) {
        x = bounds.x;
    }
    if (y < bounds.y) {
        y = bounds.y;
    }
    ms->rect = (SDL_Rect){ x, y, w, h };
    int iy = y + pad;
    for (int i = 0; i < ms->count; i++) {
        int ih = ms->item[i].action == e9ui_dock_action_none ? sepH : itemH;
        ms->item[i].rect = (SDL_Rect){ x, iy, w, ih };
        iy += ih;
    }
}

static void
e9ui_dock_menuRender(e9ui_component_t *self, e9ui_context_t *ctx)
{
    e9ui_dock_menu_state_t *ms = (e9ui_dock_menu_state_t *)self->state;
    if (!ms || !ms->open) {
        return;
    }
    SDL_Color bg = e9ui->theme.titlebar.background;
    SDL_SetRenderDrawColor(ctx->renderer, (Uint8)(bg.r * 3 / 4), (Uint8)(bg.g * 3 / 4), (Uint8)(bg.b * 3 / 4), 255);
    SDL_RenderFillRect(ctx->renderer, &ms->rect);
    SDL_SetRenderDrawColor(ctx->renderer, 110, 110, 110, 255);
    SDL_RenderDrawRect(ctx->renderer, &ms->rect);
    for (int i = 0; i < ms->count; i++) {
        e9ui_dock_menu_item_t *it = &ms->item[i];
        if (it->action == e9ui_dock_action_none) {
            int y = it->rect.y + it->rect.h / 2;
            SDL_SetRenderDrawColor(ctx->renderer, 80, 80, 80, 255);
            SDL_RenderDrawLine(ctx->renderer, it->rect.x + 4, y, it->rect.x + it->rect.w - 5, y);
            continue;
        }
        if (i == ms->hover && it->enabled) {
            SDL_SetRenderDrawColor(ctx->renderer, 60, 100, 170, 255);
            SDL_Rect hr = { it->rect.x + 2, it->rect.y, it->rect.w - 4, it->rect.h };
            SDL_RenderFillRect(ctx->renderer, &hr);
        }
        SDL_Color col = e9ui->theme.titlebar.text;
        if (!it->enabled) {
            col.r = (Uint8)(col.r / 2);
            col.g = (Uint8)(col.g / 2);
            col.b = (Uint8)(col.b / 2);
        }
        SDL_Rect tr = it->rect;
        tr.x += e9ui_scale_px(ctx, 8);
        tr.w -= e9ui_scale_px(ctx, 8);
        e9ui_dock_drawText(ctx, it->label, col, tr, 0);
    }
}

static int
e9ui_dock_menuItemAt(e9ui_dock_menu_state_t *ms, int x, int y)
{
    for (int i = 0; i < ms->count; i++) {
        if (ms->item[i].action != e9ui_dock_action_none && e9ui_dock_inRect(&ms->item[i].rect, x, y)) {
            return i;
        }
    }
    return -1;
}

static int
e9ui_dock_menuHandleEvent(e9ui_component_t *self, e9ui_context_t *ctx, const e9ui_event_t *ev)
{
    (void)ctx;
    e9ui_dock_menu_state_t *ms = (e9ui_dock_menu_state_t *)self->state;
    if (!ms || !ms->open) {
        return 0;
    }
    switch (ev->type) {
    case SDL_MOUSEMOTION:
        ms->hover = e9ui_dock_menuItemAt(ms, ev->motion.x, ev->motion.y);
        return 1;
    case SDL_MOUSEBUTTONDOWN: {
        int i = e9ui_dock_menuItemAt(ms, ev->button.x, ev->button.y);
        if (i < 0) {
            if (!e9ui_dock_inRect(&ms->rect, ev->button.x, ev->button.y)) {
                e9ui_dock_menuClose();
            }
            return 1;
        }
        if (ev->button.button != SDL_BUTTON_LEFT || !ms->item[i].enabled) {
            return 1;
        }
        e9ui_component_t *dock = ms->dock;
        e9ui_dock_menu_item_t it = ms->item[i];
        e9ui_dock_menuClose();
        if (!dock || !dock->state) {
            return 1;
        }
        e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
        if (it.panel >= 0 && it.panel < st->panelCount) {
            if (it.action == e9ui_dock_action_hide) {
                e9ui_dock_showPanel(dock, st->panel[it.panel].id, 0);
            } else if (it.action == e9ui_dock_action_show) {
                e9ui_dock_showPanel(dock, st->panel[it.panel].id, 1);
            } else if (it.action == e9ui_dock_action_float) {
                e9ui_dock_floatPanel(dock, st->panel[it.panel].id, 1);
            } else if (it.action == e9ui_dock_action_dock) {
                e9ui_dock_floatPanel(dock, st->panel[it.panel].id, 0);
            } else if (it.action == e9ui_dock_action_close) {
                e9ui_dock_showPanel(dock, st->panel[it.panel].id, 0);
            } else if (it.action == e9ui_dock_action_extra && e9ui_dock_menuExtraAction) {
                e9ui_dock_menuExtraAction(st->panel[it.panel].id);
            }
        }
        if (it.action == e9ui_dock_action_reset) {
            e9ui_dock_resetLayout(dock);
        }
        return 1;
    }
    case SDL_MOUSEBUTTONUP:
    case SDL_MOUSEWHEEL:
        return 1;
    case SDL_KEYDOWN:
        if (ev->key.keysym.sym == SDLK_ESCAPE) {
            e9ui_dock_menuClose();
            return 1;
        }
        return 0;
    default:
        return 0;
    }
}

static void
e9ui_dock_menuDtor(e9ui_component_t *self, e9ui_context_t *ctx)
{
    (void)ctx;
    if (self == e9ui_dock_menuComp) {
        e9ui_dock_menuComp = NULL;
    }
}

static void
e9ui_dock_menuAdd(e9ui_dock_menu_state_t *ms, e9ui_dock_action_t action, int panel, int enabled, const char *fmt, ...)
{
    if (ms->count >= E9UI_DOCK_MENU_MAX) {
        return;
    }
    e9ui_dock_menu_item_t *it = &ms->item[ms->count++];
    memset(it, 0, sizeof(*it));
    it->action = action;
    it->panel = panel;
    it->enabled = enabled;
    if (fmt) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(it->label, sizeof(it->label), fmt, ap);
        va_end(ap);
    }
}

static void
e9ui_dock_menuOpen(e9ui_component_t *dock, e9ui_context_t *ctx, int panel, int x, int y)
{
    e9ui_component_t *host = e9ui_getOverlayHost();
    if (!host) {
        return;
    }
    if (e9ui_dock_menuComp) {
        /* made again each time, so it is above windows opened since */
        e9ui_childRemove(host, e9ui_dock_menuComp, ctx);
        e9ui_dock_menuComp = NULL;
    }
    {
        e9ui_component_t *comp = (e9ui_component_t *)alloc_calloc(1, sizeof(*comp));
        e9ui_dock_menu_state_t *ms = (e9ui_dock_menu_state_t *)alloc_calloc(1, sizeof(*ms));
        if (!comp || !ms) {
            if (comp) {
                alloc_free(comp);
            }
            if (ms) {
                alloc_free(ms);
            }
            return;
        }
        comp->name = "e9ui_dock_menu";
        comp->state = ms;
        comp->layout = e9ui_dock_menuLayout;
        comp->render = e9ui_dock_menuRender;
        comp->handleEvent = e9ui_dock_menuHandleEvent;
        comp->dtor = e9ui_dock_menuDtor;
        e9ui_child_add(host, comp, NULL);
        e9ui_dock_menuComp = comp;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    e9ui_dock_menu_state_t *ms = (e9ui_dock_menu_state_t *)e9ui_dock_menuComp->state;
    ms->dock = dock;
    ms->count = 0;
    ms->hover = -1;
    ms->x = x;
    ms->y = y;
    if (panel >= 0) {
        e9ui_dock_panel_t *pp = &st->panel[panel];
        if (pp->tool) {
            e9ui_dock_menuAdd(ms, e9ui_dock_action_float, panel, 1, "Undock %s", pp->title);
            e9ui_dock_menuAdd(ms, e9ui_dock_action_close, panel, 1, "Close %s", pp->title);
        } else if (pp->floating) {
            e9ui_dock_menuAdd(ms, e9ui_dock_action_dock, panel, 1, "Dock %s", pp->title);
        } else {
            e9ui_dock_menuAdd(ms, e9ui_dock_action_float, panel, !pp->fixed, "Float %s", pp->title);
        }
        if (!pp->tool) {
            e9ui_dock_menuAdd(ms, e9ui_dock_action_hide, panel, !pp->fixed, "Hide %s", pp->title);
        }
        const char *extra = e9ui_dock_menuExtraLabel ? e9ui_dock_menuExtraLabel(pp->id) : NULL;
        if (extra && extra[0]) {
            e9ui_dock_menuAdd(ms, e9ui_dock_action_extra, panel, 1, "%s", extra);
        }
    }
    int anyHidden = 0;
    for (int i = 0; i < st->panelCount; i++) {
        if (st->panel[i].hidden) {
            if (!anyHidden && ms->count > 0) {
                e9ui_dock_menuAdd(ms, e9ui_dock_action_none, -1, 0, NULL);
            }
            anyHidden = 1;
            e9ui_dock_menuAdd(ms, e9ui_dock_action_show, i, 1, "Show %s", st->panel[i].title);
        }
    }
    int anyTool = 0;
    for (int i = 0; i < st->panelCount; i++) {
        e9ui_dock_panel_t *tp = &st->panel[i];
        if (tp->tool && tp->toolWin && !e9ui_dock_groupOf(st->root, i, NULL)) {
            if (!anyTool && ms->count > 0) {
                e9ui_dock_menuAdd(ms, e9ui_dock_action_none, -1, 0, NULL);
            }
            anyTool = 1;
            e9ui_dock_menuAdd(ms, e9ui_dock_action_dock, i, 1, "Dock %s", tp->title);
        }
    }
    if (ms->count > 0) {
        e9ui_dock_menuAdd(ms, e9ui_dock_action_none, -1, 0, NULL);
    }
    e9ui_dock_menuAdd(ms, e9ui_dock_action_reset, -1, 1, "Reset layout");
    ms->open = 1;
    e9ui_setHidden(e9ui_dock_menuComp, 0);
    e9ui_dock_menuLayout(e9ui_dock_menuComp, ctx, host->bounds);
}

/* --- events ----------------------------------------------------------------------------------------------- */

static int
e9ui_dock_handleEvent(e9ui_component_t *self, e9ui_context_t *ctx, const e9ui_event_t *ev)
{
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)self->state;
    if (!st || !st->root) {
        return 0;
    }
    if (ev->type == SDL_MOUSEBUTTONDOWN && ev->button.button == SDL_BUTTON_RIGHT) {
        int idx = -1;
        e9ui_dock_node_t *t = e9ui_dock_tabAt(st->root, ev->button.x, ev->button.y, &idx);
        int panel = t ? t->panel[idx] : e9ui_dock_titlebarAt(st, ctx, ev->button.x, ev->button.y);
        if (panel >= 0) {
            if (!e9ui_menu_hasContextProvider()) {
                e9ui_dock_menuOpen(self, ctx, panel, ev->button.x, ev->button.y);
            }
            return 1;   /* the app's menu opens instead (e9ui_menu) */
        }
        return 0;
    }
    if (ev->type == SDL_MOUSEBUTTONDOWN && ev->button.button == SDL_BUTTON_LEFT) {
        int idx = -1;
        e9ui_dock_node_t *g = e9ui_dock_gripAt(st->root, ev->button.x, ev->button.y, &idx);
        if (g) {
            st->dragNode = g;
            st->dragIndex = idx;
            e9ui_dock_ensureCursors();
            SDL_Cursor *cur = g->orient == e9ui_orient_vertical ? e9ui_dock_cursorNs : e9ui_dock_cursorEw;
            if (cur) {
                e9ui_cursorCapture(ctx, self, cur);
            }
            return 1;
        }
        e9ui_dock_node_t *t = e9ui_dock_tabAt(st->root, ev->button.x, ev->button.y, &idx);
        if (t) {
            if (t->active != idx) {
                t->active = idx;
                e9ui_dock_layout(self, ctx, self->bounds);
                e9ui_dock_changed(self, ctx);
            }
            st->pressPanel = t->panel[idx];
            st->pressX = ev->button.x;
            st->pressY = ev->button.y;
            st->moving = 0;
            return 1;
        }
        int p = e9ui_dock_titlebarAt(st, ctx, ev->button.x, ev->button.y);
        if (p >= 0) {
            /* not consumed: a click still collapses the box; it becomes a move once the pointer travels */
            st->pressPanel = p;
            st->pressX = ev->button.x;
            st->pressY = ev->button.y;
            st->moving = 0;
        }
        return 0;
    }
    if (ev->type == SDL_MOUSEBUTTONUP && ev->button.button == SDL_BUTTON_LEFT) {
        if (st->dragNode) {
            st->dragNode = NULL;
            e9ui_cursorRelease(ctx, self);
            e9ui_dock_changed(self, ctx);
            return 1;
        }
        return e9ui_dock_moveRelease(self, ctx, ev->button.x, ev->button.y);
    }
    if (ev->type == SDL_MOUSEMOTION) {
        int mx = ev->motion.x;
        int my = ev->motion.y;
        if (st->dragNode) {
            e9ui_dock_dragGripTo(st, mx, my);
            e9ui_dock_layout(self, ctx, self->bounds);
            return 1;
        }
        if (e9ui_dock_moveMotion(self, ctx, mx, my, (ev->motion.state & SDL_BUTTON_LMASK) != 0)) {
            return 1;
        }
        int idx = -1;
        e9ui_dock_node_t *g = e9ui_dock_gripAt(st->root, mx, my, &idx);
        int wasHover = st->hoverNode != NULL;
        st->hoverNode = g;
        st->hoverIndex = idx;
        e9ui_dock_ensureCursors();
        if (g && e9ui_dock_windowHasFocus(ctx)) {
            SDL_Cursor *cur = g->orient == e9ui_orient_vertical ? e9ui_dock_cursorNs : e9ui_dock_cursorEw;
            if (cur) {
                e9ui_cursorRequest(ctx, self, cur);
            }
        } else if (wasHover && (!ctx || !ctx->cursorOverride) && e9ui_dock_cursorArrow) {
            SDL_SetCursor(e9ui_dock_cursorArrow);
        }
    }
    return 0;
}

/* --- public ----------------------------------------------------------------------------------------------- */

static void
e9ui_dock_dtor(e9ui_component_t *self, e9ui_context_t *ctx)
{
    (void)ctx;
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)self->state;
    e9ui_dock_menuForget(self);
    e9ui_windowSetObserver(NULL, NULL);
    if (!st) {
        return;
    }
    for (int i = 0; i < st->panelCount; i++) {
        e9ui_dock_panel_t *p = &st->panel[i];
        if (p->proxy && p->proxy->state) {
            ((e9ui_dock_proxy_state_t *)p->proxy->state)->dock = NULL;
        }
        p->proxy = NULL;
        if (p->tool && p->toolWin && e9ui_getOverlayHost()) {
            e9ui_windowSetHidden(p->toolWin, 0);
        }
        if (p->win && e9ui_getOverlayHost()) {
            e9ui_windowDestroy(p->win);   /* a window without its panel would show nothing */
        }
        p->win = NULL;
    }
    e9ui_dock_nodeFree(st->root);
    st->root = NULL;
    for (int i = 0; i < st->panelCount; i++) {
        if (st->panel[i].title) {
            alloc_free(st->panel[i].title);
        }
    }
    for (int i = 0; i < E9UI_DOCK_MAX_LAYOUTS; i++) {
        if (st->saved[i].text) {
            alloc_free(st->saved[i].text);
        }
    }
    if (st->defaultLayout) {
        alloc_free(st->defaultLayout);
    }
}

e9ui_component_t *
e9ui_dock_make(void)
{
    e9ui_component_t *comp = (e9ui_component_t *)alloc_calloc(1, sizeof(*comp));
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)alloc_calloc(1, sizeof(*st));
    if (!comp || !st) {
        if (comp) {
            alloc_free(comp);
        }
        if (st) {
            alloc_free(st);
        }
        return NULL;
    }
    st->grip = 6;
    st->hitMargin = 3;
    st->pressPanel = -1;
    comp->name = "e9ui_dock";
    comp->state = st;
    comp->layout = e9ui_dock_layout;
    comp->render = e9ui_dock_render;
    comp->handleEvent = e9ui_dock_handleEvent;
    comp->dtor = e9ui_dock_dtor;
    comp->persistSave = e9ui_dock_persistSave;
    comp->persistLoad = e9ui_dock_persistLoad;
    e9ui_windowSetObserver(e9ui_dock_windowObserver, comp);
    return comp;
}

int
e9ui_dock_addPanel(e9ui_component_t *dock, const char *id, const char *title, e9ui_component_t *panel, int fixed)
{
    if (!dock || !dock->state || !id || !panel) {
        return 0;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    size_t len = strlen(id);
    if (st->panelCount >= E9UI_DOCK_MAX_PANELS || len == 0 || len >= E9UI_DOCK_ID_MAX ||
        e9ui_dock_findPanel(st, id, len) >= 0) {
        return 0;
    }
    for (size_t i = 0; i < len; i++) {
        if (!e9ui_dock_isIdChar(id[i])) {
            return 0;
        }
    }
    e9ui_dock_panel_t *p = &st->panel[st->panelCount++];
    memcpy(p->id, id, len + 1);
    p->title = alloc_strdup(title ? title : id);
    p->comp = panel;
    p->fixed = fixed ? 1 : 0;
    e9ui_child_add(dock, panel, NULL);
    e9ui_setHidden(panel, 1);
    return 1;
}

int
e9ui_dock_setLayout(e9ui_component_t *dock, const char *layout)
{
    if (!dock || !dock->state) {
        return 0;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    e9ui_dock_place_t place[E9UI_DOCK_MAX_PANELS];
    e9ui_dock_node_t *root = e9ui_dock_build(st, layout, place);
    if (!root) {
        return 0;
    }
    e9ui_dock_applyTree(st, root, place);
    st->pendingApply = 0;
    return 1;
}

void
e9ui_dock_setDefaultLayout(e9ui_component_t *dock, const char *layout)
{
    if (!dock || !dock->state || !layout) {
        return;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    if (st->defaultLayout) {
        alloc_free(st->defaultLayout);
    }
    st->defaultLayout = alloc_strdup(layout);
    e9ui_dock_setLayout(dock, layout);
}

void
e9ui_dock_setLayoutKey(e9ui_component_t *dock, const char *key)
{
    if (!dock || !dock->state || !key) {
        return;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    size_t o = 0;
    for (size_t i = 0; key[i] && o + 1 < sizeof(st->layoutKey); i++) {
        char c = (char)tolower((unsigned char)key[i]);
        if (e9ui_dock_isIdChar(c)) {
            st->layoutKey[o++] = c;
        }
    }
    st->layoutKey[o] = '\0';
}

int
e9ui_dock_getLayout(e9ui_component_t *dock, char *out, size_t cap)
{
    if (!dock || !dock->state || !out || cap == 0) {
        return 0;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    out[0] = '\0';
    if (!st->root) {
        return 0;
    }
    size_t pos = 0;
    if (!e9ui_dock_writeNode(st, st->root, out, cap, &pos)) {
        out[0] = '\0';
        return 0;
    }
    int first = 1;
    for (int i = 0; i < st->panelCount; i++) {
        if (st->panel[i].hidden) {
            if (!e9ui_dock_appendf(out, cap, &pos, "%s%s", first ? "/" : ",", st->panel[i].id)) {
                out[0] = '\0';
                return 0;
            }
            first = 0;
        }
    }
    for (int i = 0; i < st->panelCount; i++) {
        e9ui_dock_panel_t *p = &st->panel[i];
        if (!p->floating) {
            continue;
        }
        if (p->win && p->proxy && e9ui_windowIsOpen(p->win)) {
            e9ui_rect_t r = e9ui_windowGetRect(p->win);
            if (r.w > 0 && r.h > 0) {
                p->floatRect = (SDL_Rect){ r.x, r.y, r.w, r.h };
            }
        }
        if (!e9ui_dock_appendf(out, cap, &pos, "|%s:%d,%d,%d,%d", p->id, p->floatRect.x, p->floatRect.y,
                               p->floatRect.w, p->floatRect.h)) {
            out[0] = '\0';
            return 0;
        }
    }
    return 1;
}

void
e9ui_dock_resetLayout(e9ui_component_t *dock)
{
    if (!dock || !dock->state) {
        return;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    if (st->defaultLayout && e9ui_dock_setLayout(dock, st->defaultLayout)) {
        e9ui_dock_changed(dock, NULL);
    }
}

int
e9ui_dock_showPanel(e9ui_component_t *dock, const char *id, int show)
{
    if (!dock || !dock->state || !id) {
        return 0;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    int p = e9ui_dock_findPanel(st, id, strlen(id));
    if (p < 0) {
        return 0;
    }
    e9ui_dock_panel_t *panel = &st->panel[p];
    if (panel->tool) {
        if (show) {
            return panel->toolWin ? e9ui_dock_toolDock(dock, p, 1) : 0;   /* a closed tool window cannot be opened here */
        }
        if (panel->toolWin) {
            e9ui_windowRequestClose(panel->toolWin);   /* its place in the layout stays for next time */
        }
        return 1;
    }
    if (show) {
        if (panel->floating) {
            return 1;
        }
        if (!panel->hidden) {
            /* shown already: bring its tab to the front */
            int idx = -1;
            e9ui_dock_node_t *g = e9ui_dock_groupOf(st->root, p, &idx);
            if (g) {
                g->active = idx;
            }
            return 1;
        }
        e9ui_dock_node_t *tabs = e9ui_dock_lastTabs(st->root);
        if (!tabs) {
            return 0;
        }
        if (tabs->count < E9UI_DOCK_MAX_CHILDREN) {
            tabs->panel[tabs->count] = p;
            tabs->active = tabs->count;
            tabs->count++;
        } else {
            e9ui_dock_insertBeside(st, tabs, p, e9ui_dock_side_bottom);
        }
        panel->hidden = 0;
    } else {
        if (panel->fixed) {
            return 0;
        }
        if (panel->hidden) {
            return 1;
        }
        if (panel->floating) {
            e9ui_dock_closeFloat(st, p);
        }
        e9ui_dock_takeOut(st, p);
        st->root = e9ui_dock_normalize(st->root);
        panel->hidden = 1;
    }
    e9ui_dock_treeChanged(st);
    e9ui_dock_changed(dock, NULL);
    return 1;
}

int
e9ui_dock_panelCount(e9ui_component_t *dock)
{
    return (dock && dock->state) ? ((e9ui_dock_state_t *)dock->state)->panelCount : 0;
}

int
e9ui_dock_panelInfo(e9ui_component_t *dock, int index, const char **id, const char **title, int *hidden, int *fixed)
{
    if (!dock || !dock->state) {
        return 0;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    if (index < 0 || index >= st->panelCount) {
        return 0;
    }
    if (id) {
        *id = st->panel[index].id;
    }
    if (title) {
        *title = st->panel[index].title;
    }
    if (hidden) {
        *hidden = st->panel[index].hidden;
    }
    if (fixed) {
        *fixed = st->panel[index].fixed;
    }
    return 1;
}

int
e9ui_dock_panelState(e9ui_component_t *dock, int index, int *floating, int *tool, int *open, int *docked)
{
    if (!dock || !dock->state) {
        return 0;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    if (index < 0 || index >= st->panelCount) {
        return 0;
    }
    const e9ui_dock_panel_t *panel = &st->panel[index];
    if (floating) {
        *floating = panel->floating;
    }
    if (tool) {
        *tool = panel->tool;
    }
    if (open) {
        *open = panel->tool ? (panel->toolWin != NULL) : 1;
    }
    if (docked) {
        *docked = e9ui_dock_groupOf(st->root, index, NULL) != NULL;
    }
    return 1;
}

int
e9ui_dock_floatPanel(e9ui_component_t *dock, const char *id, int floating)
{
    if (!dock || !dock->state || !id) {
        return 0;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    int p = e9ui_dock_findPanel(st, id, strlen(id));
    if (p < 0) {
        return 0;
    }
    e9ui_dock_panel_t *panel = &st->panel[p];
    if (panel->tool) {
        return e9ui_dock_toolDock(dock, p, !floating);
    }
    if (floating) {
        if (panel->fixed) {
            return 0;
        }
        if (panel->floating) {
            return 1;
        }
        if (!panel->hidden && panel->comp && panel->comp->bounds.w > 0) {
            /* open where it was, a little in from its old place */
            panel->floatRect = (SDL_Rect){ panel->comp->bounds.x + 24, panel->comp->bounds.y + 24,
                                           panel->comp->bounds.w, panel->comp->bounds.h };
        } else if (panel->floatRect.w <= 0) {
            panel->floatRect = (SDL_Rect){ dock->bounds.x + dock->bounds.w / 3, dock->bounds.y + dock->bounds.h / 3,
                                           dock->bounds.w / 3, dock->bounds.h / 3 };
        }
        if (!panel->hidden) {
            e9ui_dock_takeOut(st, p);
            st->root = e9ui_dock_normalize(st->root);
        }
        panel->hidden = 0;
        panel->floating = 1;
        panel->openPending = 1;
        e9ui_dock_treeChanged(st);
        e9ui_dock_openFloats(dock, e9ui ? &e9ui->ctx : NULL);
    } else {
        if (!panel->floating) {
            return 1;
        }
        e9ui_dock_closeFloat(st, p);
        e9ui_dock_node_t *tabs = e9ui_dock_lastTabs(st->root);
        if (!tabs) {
            return 0;
        }
        if (tabs->count < E9UI_DOCK_MAX_CHILDREN) {
            tabs->panel[tabs->count] = p;
            tabs->active = tabs->count;
            tabs->count++;
        } else {
            e9ui_dock_insertBeside(st, tabs, p, e9ui_dock_side_bottom);
        }
        e9ui_dock_treeChanged(st);
    }
    e9ui_dock_changed(dock, NULL);
    return 1;
}

/* --- for an app's own menu (e9ui_menu) ---------------------------------------------------------------------- */

int
e9ui_dock_panelAt(e9ui_component_t *dock, int x, int y)
{
    if (!dock || !dock->state) {
        return -1;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    e9ui_window_t *w = e9ui_windowAt(x, y);
    if (w) {
        for (int i = 0; i < st->panelCount; i++) {
            if (st->panel[i].win == w || st->panel[i].toolWin == w) {
                return i;   /* a floating panel or tool window */
            }
        }
        return -1;          /* another window over the dock */
    }
    int idx = -1;
    e9ui_dock_node_t *t = e9ui_dock_tabAt(st->root, x, y, &idx);
    if (t) {
        return t->panel[idx];
    }
    e9ui_dock_node_t *g = e9ui_dock_groupAt(st->root, x, y);
    if (g && g->count > 0 && g->active >= 0 && g->active < g->count) {
        return g->panel[g->active];
    }
    return -1;
}

const char *
e9ui_dock_menuExtraFor(const char *panelId)
{
    return e9ui_dock_menuExtraLabel && panelId ? e9ui_dock_menuExtraLabel(panelId) : NULL;
}

void
e9ui_dock_runMenuExtra(const char *panelId)
{
    if (e9ui_dock_menuExtraAction && panelId) {
        e9ui_dock_menuExtraAction(panelId);
    }
}

int
e9ui_dock_locatePanel(e9ui_component_t *dock, e9ui_context_t *ctx, const char *id)
{
    if (!dock || !dock->state || !id) {
        return 0;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    for (int i = 0; i < st->panelCount; i++) {
        e9ui_dock_panel_t *p = &st->panel[i];
        if (strcmp(p->id, id) != 0) {
            continue;
        }
        if (p->floating && p->win) {
            e9ui_windowBringOnScreen(p->win, ctx);
            return 1;
        }
        if (p->tool && p->toolWin && !e9ui_dock_groupOf(st->root, i, NULL)) {
            e9ui_windowBringOnScreen(p->toolWin, ctx);
            return 1;
        }
        return e9ui_dock_showPanel(dock, id, 1);   /* docked or hidden: shown, its tab in front */
    }
    return 0;
}

e9ui_window_t *
e9ui_dock_panelWindow(e9ui_component_t *dock, int index)
{
    if (!dock || !dock->state) {
        return NULL;
    }
    e9ui_dock_state_t *st = (e9ui_dock_state_t *)dock->state;
    return index >= 0 && index < st->panelCount && st->panel[index].tool ? st->panel[index].toolWin : NULL;
}

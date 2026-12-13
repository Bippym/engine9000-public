/*
 * The Amiga SYSTEM window (see amiga_system_ui.h). Each tab is built as a list of text lines (some clickable, one
 * kind a memory bar) from the latest reading, refreshed every few frames, and drawn with a scrollbar.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "context_menu.h"
#include "e9ui_menu.h"
#include "alloc.h"
#include "amiga_system_ui.h"
#include "config.h"
#include "console_cmd.h"
#include "debug.h"
#include "debugger.h"
#include "e9ui.h"
#include "e9ui_text_cache.h"
#include "libretro_host.h"
#include "libretro_host_amiga_system.h"
#include "memory.h"
#include "module.h"
#include "source_pane.h"
#include "target.h"
#include "ui.h"

#define AMIGA_SYSTEM_UI_MIN_WIDTH 520
#define AMIGA_SYSTEM_UI_MIN_HEIGHT 320
#define AMIGA_SYSTEM_UI_PANEL_ID "w_system"
#define AMIGA_SYSTEM_UI_MAX_BUTTONS 24
#define AMIGA_SYSTEM_UI_MAX_LINES 1600
#define AMIGA_SYSTEM_UI_REFRESH_FRAMES 10

enum {
    AMIGA_SYSTEM_UI_TAB_MACHINE = 0,
    AMIGA_SYSTEM_UI_TAB_MEMORY,
    AMIGA_SYSTEM_UI_TAB_TASKS,
    AMIGA_SYSTEM_UI_TAB_LIBS,
    AMIGA_SYSTEM_UI_TAB_INTS,
    AMIGA_SYSTEM_UI_TAB_COUNT
};

static const char *const amiga_system_ui_tabNames[AMIGA_SYSTEM_UI_TAB_COUNT] = {
    "Machine", "Memory", "Tasks", "Libraries", "Interrupts"
};
static const char *const amiga_system_ui_tabKeys[AMIGA_SYSTEM_UI_TAB_COUNT] = {
    "machine", "memory", "tasks", "libs", "interrupts"
};

enum {
    AMIGA_SYSTEM_UI_BTN_TAB = 1,
    AMIGA_SYSTEM_UI_BTN_TRACK,
    AMIGA_SYSTEM_UI_BTN_BREAK,
    AMIGA_SYSTEM_UI_BTN_DOCK,
    AMIGA_SYSTEM_UI_BTN_VIEW,           /* the selected region in the memory panel */
};

enum {
    AMIGA_SYSTEM_UI_ACT_NONE = 0,
    AMIGA_SYSTEM_UI_ACT_REGION,         /* value: start, value2: end */
    AMIGA_SYSTEM_UI_ACT_MEM,            /* value: address */
    AMIGA_SYSTEM_UI_ACT_CODE,           /* value: address (also shown in memory with the right button) */
    AMIGA_SYSTEM_UI_ACT_CALLS,
};

typedef struct amiga_system_ui_button {
    SDL_Rect rect;
    int action;
    int value;
} amiga_system_ui_button_t;

typedef struct amiga_system_ui_line {
    char text[220];
    SDL_Color col;
    int action;
    uint32_t value;
    uint32_t value2;
    int bar;                /* a memory bar for [value, value2) */
    int selected;
    SDL_Rect rect;          /* on screen, this frame */
} amiga_system_ui_line_t;

typedef struct amiga_system_ui_state {
    e9ui_window_state_t windowState;
    e9ui_component_t *body;
    int tab;
    uint64_t lastFrame;
    int has;
    uint32_t selStart;      /* the selected memory region */
    uint32_t selEnd;
    int scrollY;
    int contentH;
    int viewH;
    SDL_Rect vTrack;
    int dragging;
    amiga_system_ui_button_t buttons[AMIGA_SYSTEM_UI_MAX_BUTTONS];
    int buttonCount;
    amiga_system_ui_line_t lines[AMIGA_SYSTEM_UI_MAX_LINES];
    int lineCount;
    char tip[600];
} amiga_system_ui_state_t;

static amiga_system_ui_state_t *amiga_system_ui = NULL;
static int amiga_system_ui_savedTab = AMIGA_SYSTEM_UI_TAB_MACHINE;
static e9ui_window_state_t amiga_system_ui_savedRect = {
    .winX = E9UI_WINDOW_COORD_UNSET,
    .winY = E9UI_WINDOW_COORD_UNSET,
    .openMinWidthPx = AMIGA_SYSTEM_UI_MIN_WIDTH,
    .openMinHeightPx = AMIGA_SYSTEM_UI_MIN_HEIGHT,
    .openCenterWhenNoSaved = 1,
};

static const SDL_Color amiga_system_ui_fg = { 220, 220, 228, 255 };
static const SDL_Color amiga_system_ui_dim = { 140, 146, 156, 255 };
static const SDL_Color amiga_system_ui_head = { 255, 210, 90, 255 };
static const SDL_Color amiga_system_ui_good = { 120, 220, 130, 255 };
static const SDL_Color amiga_system_ui_bad = { 255, 120, 110, 255 };
static const SDL_Color amiga_system_ui_link = { 150, 200, 255, 255 };
static const SDL_Color amiga_system_ui_old = { 170, 150, 120, 255 };

static SDL_Color
amiga_system_ui_kindColor(int kind)
{
    static const SDL_Color c[AMIGA_SYS_OWN_KINDS] = {
        { 40, 96, 52, 255 },    /* free */
        { 90, 160, 255, 255 },  /* bitplanes */
        { 255, 170, 60, 255 },  /* copper */
        { 220, 90, 220, 255 },  /* sprite */
        { 80, 220, 200, 255 },  /* audio */
        { 200, 200, 80, 255 },  /* disk */
        { 255, 110, 110, 255 }, /* blit */
        { 170, 170, 170, 255 }, /* stack */
        { 120, 220, 120, 255 }, /* code */
        { 160, 255, 160, 255 }, /* module */
        { 200, 150, 255, 255 }, /* library */
        { 255, 70, 70, 255 },   /* handler */
        { 255, 255, 255, 255 }, /* pc */
        { 255, 220, 120, 255 }, /* exec */
    };
    return kind >= 0 && kind < AMIGA_SYS_OWN_KINDS ? c[kind] : amiga_system_ui_fg;
}

/* ------------------------------------------------------------------------------------------------------------ */
/* drawing helpers */

static void
amiga_system_ui_fill(SDL_Renderer *r, int x, int y, int w, int h, Uint8 cr, Uint8 cg, Uint8 cb)
{
    SDL_SetRenderDrawColor(r, cr, cg, cb, 255);
    SDL_Rect rc = { x, y, w, h };
    SDL_RenderFillRect(r, &rc);
}

static int
amiga_system_ui_textWidth(e9ui_context_t *ctx, TTF_Font *font, const char *text)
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
amiga_system_ui_text(e9ui_context_t *ctx, TTF_Font *font, int x, int y, int maxW, const char *text, SDL_Color col)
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
amiga_system_ui_button(e9ui_context_t *ctx, TTF_Font *font, int x, int y, const char *label, int active, int action,
                       int value)
{
    amiga_system_ui_state_t *st = amiga_system_ui;
    int padX = e9ui_scale_px(ctx, 6);
    int w = amiga_system_ui_textWidth(ctx, font, label) + padX * 2;
    int h = TTF_FontHeight(font) + e9ui_scale_px(ctx, 2);
    SDL_Point mp = { ctx->mouseX, ctx->mouseY };
    SDL_Rect rc = { x, y, w, h };
    int hover = SDL_PointInRect(&mp, &rc);
    amiga_system_ui_fill(ctx->renderer, x, y, w, h, active ? 70 : (hover ? 52 : 36), active ? 86 : (hover ? 56 : 38),
                         active ? 130 : (hover ? 66 : 46));
    SDL_Color col = active ? (SDL_Color){ 255, 255, 255, 255 } : (SDL_Color){ 200, 204, 212, 255 };
    amiga_system_ui_text(ctx, font, x + padX, y + e9ui_scale_px(ctx, 1), w, label, col);
    if (st->buttonCount < AMIGA_SYSTEM_UI_MAX_BUTTONS) {
        st->buttons[st->buttonCount++] = (amiga_system_ui_button_t){ rc, action, value };
    }
    return w;
}

static int
amiga_system_ui_isDocked(void)
{
    for (int i = 0; i < ui_layoutPanelCount(); i++) {
        ui_layout_panel_t p;
        if (ui_layoutPanel(i, &p) && p.id && strcmp(p.id, AMIGA_SYSTEM_UI_PANEL_ID) == 0) {
            return p.docked && !p.floating;
        }
    }
    return 0;
}

static void
amiga_system_ui_dockToggle(void)
{
    char a0[] = "layout";
    char a1[8];
    char a2[] = AMIGA_SYSTEM_UI_PANEL_ID;
    snprintf(a1, sizeof(a1), "%s", amiga_system_ui_isDocked() ? "float" : "dock");
    char *argv[3] = { a0, a1, a2 };
    char err[256];
    if (!ui_layoutRun(3, argv, err, sizeof(err))) {
        debug_error("system: %s", err);
    }
}

/* ------------------------------------------------------------------------------------------------------------ */
/* lines */

static amiga_system_ui_line_t *
amiga_system_ui_line(SDL_Color col, int action, uint32_t value, const char *fmt, ...) __attribute__((format(printf, 4, 5)));

static amiga_system_ui_line_t *
amiga_system_ui_line(SDL_Color col, int action, uint32_t value, const char *fmt, ...)
{
    amiga_system_ui_state_t *st = amiga_system_ui;
    if (st->lineCount >= AMIGA_SYSTEM_UI_MAX_LINES) {
        return NULL;
    }
    amiga_system_ui_line_t *l = &st->lines[st->lineCount++];
    memset(l, 0, sizeof(*l));
    l->col = col;
    l->action = action;
    l->value = value;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(l->text, sizeof(l->text), fmt, ap);
    va_end(ap);
    return l;
}

static void
amiga_system_ui_blank(void)
{
    (void)amiga_system_ui_line(amiga_system_ui_fg, 0, 0, " ");
}

static void
amiga_system_ui_size(uint32_t bytes, char *out, size_t cap)
{
    if (bytes >= 1024u * 1024u && (bytes % (1024u * 1024u)) == 0) {
        snprintf(out, cap, "%u MB", (unsigned)(bytes >> 20));
    } else if (bytes >= 10240u) {
        snprintf(out, cap, "%u KB", (unsigned)(bytes >> 10));
    } else {
        snprintf(out, cap, "%u B", (unsigned)bytes);
    }
}

static void
amiga_system_ui_sym(uint32_t addr, char *out, size_t cap)
{
    char sym[128];
    out[0] = '\0';
    if (module_describeAddr(addr, sym, (int)sizeof(sym))) {
        snprintf(out, cap, " %s", sym);
    }
}

/* The OS reading to show: the live one while exec is valid, else the snapshot. */
static const amiga_sys_os_t *
amiga_system_ui_os(const amiga_sys_t *s, int *old)
{
    *old = 0;
    if (s->os.valid && s->state < AMIGA_SYS_OS_GONE) {
        *old = s->state >= AMIGA_SYS_OS_VECTORS;
        return &s->os;
    }
    if (s->hasSnapshot) {
        *old = 1;
        return &s->snapshot;
    }
    return NULL;
}

static void
amiga_system_ui_osNote(const amiga_sys_t *s, const amiga_sys_os_t *os, int old)
{
    if (!os) {
        (void)amiga_system_ui_line(amiga_system_ui_bad, 0, 0, "exec was never seen running (turn on Track from boot, "
                                                              "then reset)");
    } else if (old) {
        (void)amiga_system_ui_line(amiga_system_ui_old, 0, 0, "as exec last was, at frame %llu (the OS %s)",
                                   (unsigned long long)os->frameNo, s->state == AMIGA_SYS_OS_GONE ? "is gone" :
                                   "is no longer in charge");
    }
}

static void
amiga_system_ui_buildMachine(const amiga_sys_t *s)
{
    const e9k_debug_ami_system_t *m = &s->machine;
    char a[32];
    char b[32];
    (void)amiga_system_ui_line(amiga_system_ui_head, 0, 0, "MACHINE");
    (void)amiga_system_ui_line(amiga_system_ui_fg, 0, 0, "Model      %s", s->modelName);
    (void)amiga_system_ui_line(amiga_system_ui_fg, 0, 0, "CPU        %s", s->cpuName);
    if (s->hasMachine) {
        (void)amiga_system_ui_line(amiga_system_ui_fg, 0, 0, "           %s mode, IPL %d, VBR $%08X, USP $%08X, SSP $%08X",
                                   m->supervisor ? "supervisor" : "user", m->intmask, (unsigned)m->vbr, (unsigned)m->usp,
                                   (unsigned)m->isp);
    }
    (void)amiga_system_ui_line(amiga_system_ui_fg, 0, 0, "Chipset    %s", s->chipsetName);
    if (s->kick.found) {
        (void)amiga_system_ui_line(amiga_system_ui_fg, AMIGA_SYSTEM_UI_ACT_MEM, s->kick.base,
                                   "Kickstart  %s, %u KB at $%06X, checksum %s", s->kick.name,
                                   (unsigned)(s->kick.size >> 10), (unsigned)s->kick.base,
                                   s->kick.checksumOk ? "ok" : "BAD");
        if (s->kick.idString[0]) {
            (void)amiga_system_ui_line(amiga_system_ui_dim, 0, 0, "           %s", s->kick.idString);
        }
    } else {
        (void)amiga_system_ui_line(amiga_system_ui_bad, 0, 0, "Kickstart  not found at $F80000/$FC0000");
    }
    if (s->hasMachine && m->romFile[0]) {
        (void)amiga_system_ui_line(amiga_system_ui_dim, 0, 0, "           %s", m->romFile);
    }
    if (s->hasMachine) {
        amiga_system_ui_blank();
        (void)amiga_system_ui_line(amiga_system_ui_head, 0, 0, "RAM (configured)");
        amiga_system_ui_size(m->chipSize, a, sizeof(a));
        (void)amiga_system_ui_line(amiga_system_ui_fg, AMIGA_SYSTEM_UI_ACT_MEM, 0, "Chip       %s at $000000", a);
        if (m->slowSize) {
            amiga_system_ui_size(m->slowSize, a, sizeof(a));
            (void)amiga_system_ui_line(amiga_system_ui_fg, AMIGA_SYSTEM_UI_ACT_MEM, 0xC00000u, "Slow       %s at $C00000",
                                       a);
        }
        for (int i = 0; i < E9K_DEBUG_AMI_SYSTEM_RAMBOARDS; i++) {
            if (m->fastSize[i]) {
                amiga_system_ui_size(m->fastSize[i], a, sizeof(a));
                (void)amiga_system_ui_line(amiga_system_ui_fg, 0, 0, "Fast Z2    %s (board %d)", a, i + 1);
            }
        }
        for (int i = 0; i < E9K_DEBUG_AMI_SYSTEM_RAMBOARDS; i++) {
            if (m->z3Size[i]) {
                amiga_system_ui_size(m->z3Size[i], a, sizeof(a));
                (void)amiga_system_ui_line(amiga_system_ui_fg, 0, 0, "Fast Z3    %s (board %d)%s", a, i + 1,
                                           m->addressSpace24 ? ", not reachable: 24-bit CPU" : "");
            }
        }
        if (m->mbLowSize || m->mbHighSize) {
            amiga_system_ui_size(m->mbLowSize, a, sizeof(a));
            amiga_system_ui_size(m->mbHighSize, b, sizeof(b));
            (void)amiga_system_ui_line(amiga_system_ui_fg, 0, 0, "Motherboard fast  %s low, %s high", a, b);
        }
    }
    int old = 0;
    const amiga_sys_os_t *os = amiga_system_ui_os(s, &old);
    if (os) {
        amiga_system_ui_blank();
        (void)amiga_system_ui_line(amiga_system_ui_head, 0, 0, "EXEC");
        amiga_system_ui_osNote(s, os, old);
        (void)amiga_system_ui_line(amiga_system_ui_fg, AMIGA_SYSTEM_UI_ACT_MEM, os->execBase,
                                   "ExecBase   $%08X, %s", (unsigned)os->execBase, os->idString[0] ? os->idString : "exec");
        char attn[96];
        snprintf(attn, sizeof(attn), "%s%s%s%s", (os->attnFlags & 0x80) ? "68060" :
                 ((os->attnFlags & 8) ? "68040" : ((os->attnFlags & 4) ? "68030" : ((os->attnFlags & 2) ? "68020" :
                 ((os->attnFlags & 1) ? "68010" : "68000")))),
                 (os->attnFlags & 0x10) ? " 68881" : "", (os->attnFlags & 0x20) ? " 68882" : "",
                 (os->attnFlags & 0x40) ? " FPU40" : "");
        (void)amiga_system_ui_line(amiga_system_ui_fg, 0, 0, "AttnFlags  $%04X (%s), VBlank %u Hz, power %u Hz",
                                   os->attnFlags, attn, os->vblankFreq, os->powerFreq);
        amiga_system_ui_size(os->maxLocMem, a, sizeof(a));
        (void)amiga_system_ui_line(amiga_system_ui_fg, 0, 0, "MaxLocMem  %s, system stack $%06X-$%06X", a,
                                   (unsigned)os->sysStkLower, (unsigned)os->sysStkUpper);
    }
    amiga_system_ui_blank();
    (void)amiga_system_ui_line(amiga_system_ui_head, 0, 0, "MEMORY MAP (the core's banks)");
    for (int i = 0; i < s->bankCount; i++) {
        const e9k_debug_ami_bank_t *bk = &s->banks[i];
        char kind[40];
        snprintf(kind, sizeof(kind), "%s%s%s%s", (bk->flags & E9K_DEBUG_AMI_BANK_CHIPRAM) ? "chip " : "",
                 (bk->flags & E9K_DEBUG_AMI_BANK_RAM) ? "RAM" : ((bk->flags & E9K_DEBUG_AMI_BANK_ROM) ? "ROM" : ""),
                 (bk->flags & E9K_DEBUG_AMI_BANK_IO) ? "I/O" : "", (bk->flags & E9K_DEBUG_AMI_BANK_CIA) ? " CIA" : "");
        amiga_system_ui_size(bk->size, a, sizeof(a));
        char mirror[32] = "";
        if (bk->mirrorOf != 0xffffffffu) {
            snprintf(mirror, sizeof(mirror), " mirror of $%06X", (unsigned)bk->mirrorOf);
        }
        (void)amiga_system_ui_line(bk->mirrorOf != 0xffffffffu ? amiga_system_ui_dim : amiga_system_ui_fg,
                                   AMIGA_SYSTEM_UI_ACT_MEM, bk->start, "$%08X-$%08X %8s  %-9s %s%s", (unsigned)bk->start,
                                   (unsigned)(bk->start + bk->size - 1), a, kind, bk->name, mirror);
    }
}

static void
amiga_system_ui_regionLine(const char *name, uint32_t lower, uint32_t upper, const char *extra, int old)
{
    amiga_system_ui_state_t *st = amiga_system_ui;
    char sz[32];
    amiga_system_ui_size(upper - lower, sz, sizeof(sz));
    amiga_system_ui_line_t *l = amiga_system_ui_line(old ? amiga_system_ui_old : amiga_system_ui_fg,
                                                     AMIGA_SYSTEM_UI_ACT_REGION, lower, "%-20s $%08X-$%08X %8s  %s",
                                                     name, (unsigned)lower, (unsigned)(upper - 1), sz, extra);
    if (!l) {
        return;
    }
    l->value2 = upper;
    l->selected = st->selStart == lower && st->selEnd == upper;
    amiga_system_ui_line_t *bar = amiga_system_ui_line(amiga_system_ui_fg, AMIGA_SYSTEM_UI_ACT_REGION, lower, " ");
    if (bar) {
        bar->value2 = upper;
        bar->bar = 1;
    }
}

static void
amiga_system_ui_buildMemory(const amiga_sys_t *s)
{
    amiga_system_ui_state_t *st = amiga_system_ui;
    int old = 0;
    const amiga_sys_os_t *os = amiga_system_ui_os(s, &old);
    (void)amiga_system_ui_line(amiga_system_ui_head, 0, 0, "EXEC MEMORY REGIONS (click one for its map)");
    amiga_system_ui_osNote(s, os, old);
    int any = 0;
    for (int i = 0; os && i < os->regionCount; i++) {
        const amiga_sys_region_t *r = &os->regions[i];
        char memf[64];
        char fr[32];
        char lg[32];
        char extra[160];
        libretro_host_amiga_systemMemfText(r->attributes, memf, sizeof(memf));
        amiga_system_ui_size(r->free, fr, sizeof(fr));
        amiga_system_ui_size(r->largest, lg, sizeof(lg));
        uint32_t size = r->upper > r->lower ? r->upper - r->lower : 1;
        snprintf(extra, sizeof(extra), "%s, pri %d, free %s (%u%%), largest %s, %d chunks", memf, r->pri, fr,
                 (unsigned)((uint64_t)r->free * 100u / size), lg, r->chunkCount);
        amiga_system_ui_regionLine(r->name[0] ? r->name : "region", r->lower, r->upper, extra, old);
        any = 1;
    }
    if (!any && os) {
        (void)amiga_system_ui_line(amiga_system_ui_dim, 0, 0, "(none)");
    }
    amiga_system_ui_blank();
    (void)amiga_system_ui_line(amiga_system_ui_head, 0, 0, "RAM (the hardware)");
    for (int i = 0; i < s->bankCount; i++) {
        const e9k_debug_ami_bank_t *bk = &s->banks[i];
        if (!(bk->flags & E9K_DEBUG_AMI_BANK_RAM) || bk->mirrorOf != 0xffffffffu) {
            continue;
        }
        uint32_t len = bk->bankSize && bk->bankSize < bk->size ? bk->bankSize : bk->size;
        amiga_system_ui_regionLine(bk->name, bk->start, bk->start + len,
                                   (bk->flags & E9K_DEBUG_AMI_BANK_CHIPRAM) ? "chip RAM" : "RAM", 0);
    }
    if (!st->selEnd) {
        return;
    }
    /* the selected region: what uses it */
    static amiga_sys_owner_t owners[AMIGA_SYS_OWNERS];
    int n = libretro_host_amiga_systemOwnersIn(s, st->selStart, st->selEnd, owners, AMIGA_SYS_OWNERS);
    uint32_t freeBytes = 0;
    int freeCount = 0;
    for (int i = 0; i < n; i++) {
        if (owners[i].kind == AMIGA_SYS_OWN_FREE) {
            freeBytes += owners[i].end - owners[i].start;
            freeCount++;
        }
    }
    amiga_system_ui_blank();
    char fb[32];
    amiga_system_ui_size(freeBytes, fb, sizeof(fb));
    (void)amiga_system_ui_line(amiga_system_ui_head, 0, 0, "IN $%08X-$%08X: %d users, %d free chunks (%s)",
                               (unsigned)st->selStart, (unsigned)(st->selEnd - 1), n - freeCount, freeCount, fb);
    amiga_system_ui_line_t *bar = amiga_system_ui_line(amiga_system_ui_fg, AMIGA_SYSTEM_UI_ACT_NONE, st->selStart, " ");
    if (bar) {
        bar->value2 = st->selEnd;
        bar->bar = 1;
    }
    for (int i = 0; i < n; i++) {
        const amiga_sys_owner_t *o = &owners[i];
        if (o->kind == AMIGA_SYS_OWN_FREE && freeCount > 40) {
            continue;
        }
        char sz[32];
        amiga_system_ui_size(o->end - o->start, sz, sizeof(sz));
        int code = o->kind == AMIGA_SYS_OWN_CODE || o->kind == AMIGA_SYS_OWN_MODULE || o->kind == AMIGA_SYS_OWN_HANDLER ||
                   o->kind == AMIGA_SYS_OWN_PC;
        SDL_Color col = amiga_system_ui_kindColor(o->kind);
        if (o->fromSnapshot) {
            col = (SDL_Color){ (Uint8)(col.r * 3 / 4), (Uint8)(col.g * 3 / 4), (Uint8)(col.b * 3 / 4), 255 };
        }
        (void)amiga_system_ui_line(col, code ? AMIGA_SYSTEM_UI_ACT_CODE : AMIGA_SYSTEM_UI_ACT_MEM, o->start,
                                   "$%08X-$%08X %8s  %-9s %s%s", (unsigned)o->start, (unsigned)(o->end - 1), sz,
                                   libretro_host_amiga_systemOwnerKindName(o->kind), o->name,
                                   o->fromSnapshot ? " (before the takeover)" : "");
    }
    if (freeCount > 40) {
        (void)amiga_system_ui_line(amiga_system_ui_dim, 0, 0, "(%d free chunks not listed)", freeCount);
    }
}

static void
amiga_system_ui_buildTasks(const amiga_sys_t *s)
{
    int old = 0;
    const amiga_sys_os_t *os = amiga_system_ui_os(s, &old);
    (void)amiga_system_ui_line(amiga_system_ui_head, 0, 0, "TASKS (click: code, right-click: stack in memory)");
    amiga_system_ui_osNote(s, os, old);
    if (os) {
        (void)amiga_system_ui_line(amiga_system_ui_dim, 0, 0, "%-24s %-7s %4s %-9s %-19s %5s %-9s %s", "name", "type",
                                   "pri", "state", "stack", "used", "waits", "program");
        for (int i = 0; i < os->taskCount; i++) {
            const amiga_sys_task_t *t = &os->tasks[i];
            char nm[64];
            snprintf(nm, sizeof(nm), "%s%s%s", t->name[0] ? t->name : "?", t->command[0] ? " > " : "", t->command);
            uint32_t span = t->spUpper > t->spLower ? t->spUpper - t->spLower : 0;
            int used = span && t->spReg >= t->spLower && t->spReg <= t->spUpper ?
                       (int)((uint64_t)(t->spUpper - t->spReg) * 100u / span) : -1;
            char usedText[8];
            snprintf(usedText, sizeof(usedText), used >= 0 ? "%d%%" : "?", used);
            char prog[64] = "";
            if (t->segCount) {
                uint32_t total = 0;
                for (int k = 0; k < t->segCount; k++) {
                    total += t->segs[k].size;
                }
                char sz[32];
                amiga_system_ui_size(total, sz, sizeof(sz));
                snprintf(prog, sizeof(prog), "%d seg%s at $%06X, %s", t->segCount, t->segCount == 1 ? "" : "s",
                         (unsigned)t->segs[0].start, sz);
            }
            SDL_Color col = old ? amiga_system_ui_old : (t->state == 2 ? amiga_system_ui_good : amiga_system_ui_fg);
            amiga_system_ui_line_t *l = amiga_system_ui_line(
                col, t->segCount ? AMIGA_SYSTEM_UI_ACT_CODE : AMIGA_SYSTEM_UI_ACT_MEM,
                t->segCount ? t->segs[0].start : t->spReg, "%-24.24s %-7s %4d %-9s $%06X-$%06X %5s $%08X %s", nm,
                t->type == 13 ? (t->cli ? "CLI" : "process") : "task", t->pri,
                libretro_host_amiga_systemTaskStateName(t->state), (unsigned)t->spLower, (unsigned)t->spUpper,
                usedText, (unsigned)t->sigWait, prog);
            if (l) {
                l->value2 = t->spReg;
            }
        }
    }
    amiga_system_ui_blank();
    (void)amiga_system_ui_line(amiga_system_ui_head, 0, 0, "RUNNING NOW (from the CPU, OS or not)");
    char sym[140];
    amiga_system_ui_sym(s->pc, sym, sizeof(sym));
    (void)amiga_system_ui_line(amiga_system_ui_fg, AMIGA_SYSTEM_UI_ACT_CODE, s->pc, "PC   $%06X%s", (unsigned)s->pc, sym);
    if (s->hasMachine) {
        int t = os ? libretro_host_amiga_systemTaskForStack(os, s->machine.usp) : -1;
        (void)amiga_system_ui_line(amiga_system_ui_fg, AMIGA_SYSTEM_UI_ACT_MEM, s->machine.usp, "USP  $%08X%s%s",
                                   (unsigned)s->machine.usp, t >= 0 ? "  in the stack of " : "",
                                   t >= 0 ? os->tasks[t].name : "");
        (void)amiga_system_ui_line(amiga_system_ui_fg, AMIGA_SYSTEM_UI_ACT_MEM, s->machine.isp, "SSP  $%08X%s",
                                   (unsigned)s->machine.isp, s->machine.supervisor ? "  (in supervisor mode now)" : "");
    }
    for (int i = 0; i < module_count(); i++) {
        module_info_t mi;
        module_hunk_info_t hi;
        if (module_getInfo(i, &mi) && module_getHunkInfo(i, 0, &hi) && hi.hasBase) {
            (void)amiga_system_ui_line(amiga_system_ui_link, AMIGA_SYSTEM_UI_ACT_CODE, hi.base,
                                       "module %s at $%06X (%d hunks)", mi.name, (unsigned)hi.base, mi.hunkCount);
        }
    }
}

static void
amiga_system_ui_libList(const char *title, const amiga_sys_lib_t *libs, int count, int old)
{
    (void)amiga_system_ui_line(amiga_system_ui_head, 0, 0, "%s (%d)", title, count);
    for (int i = 0; i < count; i++) {
        const amiga_sys_lib_t *l = &libs[i];
        (void)amiga_system_ui_line(old ? amiga_system_ui_old : amiga_system_ui_fg, AMIGA_SYSTEM_UI_ACT_MEM, l->addr,
                                   "%-26.26s %3u.%-5u $%08X open %-3u %s", l->name[0] ? l->name : "?", l->version,
                                   l->revision, (unsigned)l->addr, l->openCnt, l->idString);
    }
}

static void
amiga_system_ui_buildLibs(const amiga_sys_t *s)
{
    int old = 0;
    const amiga_sys_os_t *os = amiga_system_ui_os(s, &old);
    amiga_system_ui_osNote(s, os, old);
    if (!os) {
        return;
    }
    amiga_system_ui_libList("LIBRARIES", os->libs, os->libCount, old);
    amiga_system_ui_blank();
    amiga_system_ui_libList("DEVICES", os->devs, os->devCount, old);
    amiga_system_ui_blank();
    amiga_system_ui_libList("RESOURCES", os->res, os->resCount, old);
}

static void
amiga_system_ui_buildInts(const amiga_sys_t *s)
{
    char sym[140];
    (void)amiga_system_ui_line(amiga_system_ui_head, 0, 0, "CPU INTERRUPT VECTORS (VBR $%08X)",
                               s->hasMachine ? (unsigned)s->machine.vbr : 0u);
    for (int l = 0; l < 7; l++) {
        const amiga_sys_vector_t *v = &s->vectors[l];
        amiga_system_ui_sym(v->handler, sym, sizeof(sym));
        (void)amiga_system_ui_line(v->inRom ? amiga_system_ui_fg : amiga_system_ui_bad, AMIGA_SYSTEM_UI_ACT_CODE,
                                   v->handler, "level %d  $%06X -> $%08X  %-4s%s", v->level, (unsigned)v->addr,
                                   (unsigned)v->handler, v->inRom ? "ROM" : "own", sym);
    }
    if (s->hasMachine) {
        const e9k_debug_ami_system_t *m = &s->machine;
        char on[160] = "";
        size_t n = 0;
        for (int i = 0; i < 14; i++) {
            if (m->intena & (1u << i)) {
                n += (size_t)snprintf(on + n, sizeof(on) - n, "%s ", libretro_host_amiga_systemIntName(i));
            }
        }
        (void)amiga_system_ui_line(amiga_system_ui_fg, 0, 0, "INTENA $%04X: master %s; %s", m->intena,
                                   (m->intena & 0x4000) ? "on" : "OFF", on);
        (void)amiga_system_ui_line(amiga_system_ui_fg, 0, 0, "INTREQ $%04X  DMACON $%04X  CPU IPL mask %d", m->intreq,
                                   m->dmacon, m->intmask);
    }
    (void)amiga_system_ui_line(amiga_system_ui_link, AMIGA_SYSTEM_UI_ACT_CALLS, 0,
                               "> time per routine and handler this frame (FRAME CALLS, needs history)");
    int old = 0;
    const amiga_sys_os_t *os = amiga_system_ui_os(s, &old);
    amiga_system_ui_blank();
    (void)amiga_system_ui_line(amiga_system_ui_head, 0, 0, "EXEC INTERRUPT SERVERS AND HANDLERS");
    amiga_system_ui_osNote(s, os, old);
    for (int i = 0; os && i < os->serverCount; i++) {
        const amiga_sys_server_t *sv = &os->servers[i];
        amiga_system_ui_sym(sv->code, sym, sizeof(sym));
        (void)amiga_system_ui_line(old ? amiga_system_ui_old : amiga_system_ui_fg, AMIGA_SYSTEM_UI_ACT_CODE, sv->code,
                                   "%-7s %-7s pri %4d  code $%08X data $%08X  %s%s",
                                   libretro_host_amiga_systemIntName(sv->intNum), sv->isServer ? "server" : "handler",
                                   sv->pri, (unsigned)sv->code, (unsigned)sv->data, sv->name[0] ? sv->name : "?", sym);
    }
}

static void
amiga_system_ui_build(const amiga_sys_t *s)
{
    amiga_system_ui_state_t *st = amiga_system_ui;
    st->lineCount = 0;
    switch (st->tab) {
    case AMIGA_SYSTEM_UI_TAB_MEMORY: amiga_system_ui_buildMemory(s); break;
    case AMIGA_SYSTEM_UI_TAB_TASKS: amiga_system_ui_buildTasks(s); break;
    case AMIGA_SYSTEM_UI_TAB_LIBS: amiga_system_ui_buildLibs(s); break;
    case AMIGA_SYSTEM_UI_TAB_INTS: amiga_system_ui_buildInts(s); break;
    default: amiga_system_ui_buildMachine(s); break;
    }
}

/* ------------------------------------------------------------------------------------------------------------ */
/* rendering */

static void
amiga_system_ui_drawBar(SDL_Renderer *r, const amiga_sys_t *s, SDL_Rect rc, uint32_t start, uint32_t end)
{
    amiga_system_ui_fill(r, rc.x, rc.y, rc.w, rc.h, 58, 60, 70);
    if (end <= start || rc.w <= 0) {
        return;
    }
    static amiga_sys_owner_t owners[AMIGA_SYS_OWNERS];
    int n = libretro_host_amiga_systemOwnersIn(s, start, end, owners, AMIGA_SYS_OWNERS);
    double span = (double)(end - start);
    /* free first, the users over it */
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n; i++) {
            const amiga_sys_owner_t *o = &owners[i];
            if ((o->kind == AMIGA_SYS_OWN_FREE) != (pass == 0)) {
                continue;
            }
            uint32_t a = o->start < start ? start : o->start;
            uint32_t b = o->end > end ? end : o->end;
            int x0 = rc.x + (int)((double)(a - start) / span * rc.w);
            int x1 = rc.x + (int)((double)(b - start) / span * rc.w);
            if (x1 <= x0) {
                x1 = x0 + 1;
            }
            SDL_Color c = amiga_system_ui_kindColor(o->kind);
            amiga_system_ui_fill(r, x0, rc.y, x1 - x0, rc.h, c.r, c.g, c.b);
        }
    }
}

static void
amiga_system_ui_barTip(const amiga_sys_t *s, const amiga_system_ui_line_t *l, int mx)
{
    amiga_system_ui_state_t *st = amiga_system_ui;
    if (l->rect.w <= 0) {
        return;
    }
    uint32_t addr = l->value + (uint32_t)((double)(mx - l->rect.x) / l->rect.w * (double)(l->value2 - l->value));
    addr &= ~1u;
    size_t n = (size_t)snprintf(st->tip, sizeof(st->tip), "$%08X", (unsigned)addr);
    int found = 0;
    uint32_t tol = (uint32_t)((double)(l->value2 - l->value) / (l->rect.w ? l->rect.w : 1)) + 1;
    for (int i = 0; i < s->ownerCount && n < sizeof(st->tip) - 80; i++) {
        const amiga_sys_owner_t *o = &s->owners[i];
        if (addr + tol > o->start && addr < o->end + tol && o->end > l->value && o->start < l->value2) {
            n += (size_t)snprintf(st->tip + n, sizeof(st->tip) - n, "\n%s: %s ($%06X-$%06X)%s",
                                  libretro_host_amiga_systemOwnerKindName(o->kind), o->name, (unsigned)o->start,
                                  (unsigned)(o->end - 1), o->fromSnapshot ? ", before the takeover" : "");
            found = 1;
        }
    }
    if (!found) {
        snprintf(st->tip + n, sizeof(st->tip) - n, "\nnothing known uses this");
    }
}

static void
amiga_system_ui_restoreClip(SDL_Renderer *r, int hadClip, const SDL_Rect *prev)
{
    SDL_RenderSetClipRect(r, hadClip ? prev : NULL);
}

static void
amiga_system_ui_bodyRender(e9ui_component_t *self, e9ui_context_t *ctx)
{
    amiga_system_ui_state_t *st = amiga_system_ui;
    if (!self || !ctx || !ctx->renderer || !st) {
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
    amiga_system_ui_fill(r, b.x, b.y, b.w, b.h, 8, 8, 10);
    int lineH = TTF_FontHeight(font);
    int pad = e9ui_scale_px(ctx, 8);
    int gap = e9ui_scale_px(ctx, 4);
    st->buttonCount = 0;
    st->tip[0] = '\0';
    int by = b.y + pad;
    int bx = b.x + pad;
    for (int t = 0; t < AMIGA_SYSTEM_UI_TAB_COUNT; t++) {
        bx += amiga_system_ui_button(ctx, font, bx, by, amiga_system_ui_tabNames[t], st->tab == t, AMIGA_SYSTEM_UI_BTN_TAB,
                                     t) + gap;
    }
    bx += gap * 3;
    bx += amiga_system_ui_button(ctx, font, bx, by, "Track from boot", libretro_host_amiga_systemGetTracking(),
                                 AMIGA_SYSTEM_UI_BTN_TRACK, 0) + gap;
    bx += amiga_system_ui_button(ctx, font, bx, by, "Break on takeover", libretro_host_amiga_systemGetBreakOnTakeover(),
                                 AMIGA_SYSTEM_UI_BTN_BREAK, 0) + gap;
    if (st->tab == AMIGA_SYSTEM_UI_TAB_MEMORY && st->selEnd) {
        bx += amiga_system_ui_button(ctx, font, bx, by, "View", 0, AMIGA_SYSTEM_UI_BTN_VIEW, 0) + gap;
    }
    {
        const char *dockLabel = amiga_system_ui_isDocked() ? "Float" : "Dock";
        int dw = amiga_system_ui_textWidth(ctx, font, dockLabel) + e9ui_scale_px(ctx, 12);
        amiga_system_ui_button(ctx, font, b.x + b.w - pad - dw, by, dockLabel, 0, AMIGA_SYSTEM_UI_BTN_DOCK, 0);
    }
    int top = by + lineH + e9ui_scale_px(ctx, 2) + pad / 2;
    const amiga_sys_t *s = libretro_host_amiga_system();
    if (!st->has || !s) {
        amiga_system_ui_text(ctx, font, b.x + pad, top, b.w - 2 * pad, "NO AMIGA RUNNING", amiga_system_ui_fg);
        e9ui_setTooltip(self, NULL);
        amiga_system_ui_restoreClip(r, hadClip, &prevClip);
        return;
    }
    /* the OS status line */
    char status[300];
    SDL_Color stCol = s->state == AMIGA_SYS_OS_RUNNING ? amiga_system_ui_good :
                      (s->state <= AMIGA_SYS_OS_DISABLED ? amiga_system_ui_head : amiga_system_ui_bad);
    if (s->takenFrame) {
        char sym[120];
        amiga_system_ui_sym(s->takenPc, sym, sizeof(sym));
        snprintf(status, sizeof(status), "OS: %s. Taken over at frame %llu, PC $%06X%s: %s",
                 libretro_host_amiga_systemStateName(s->state), (unsigned long long)s->takenFrame, (unsigned)s->takenPc,
                 sym, s->takenWhy);
    } else {
        snprintf(status, sizeof(status), "OS: %s (since frame %llu)", libretro_host_amiga_systemStateName(s->state),
                 (unsigned long long)s->stateSince);
    }
    amiga_system_ui_text(ctx, font, b.x + pad, top, b.w - 2 * pad, status, stCol);
    top += lineH + pad / 2;

    /* the lines */
    int sbW = e9ui_scale_px(ctx, 10);
    int viewTop = top;
    st->viewH = b.y + b.h - pad - viewTop;
    st->contentH = st->lineCount * lineH;
    if (st->scrollY > st->contentH - st->viewH) {
        st->scrollY = st->contentH - st->viewH;
    }
    if (st->scrollY < 0) {
        st->scrollY = 0;
    }
    SDL_Rect inner = { b.x, viewTop, b.w, st->viewH };
    SDL_RenderSetClipRect(r, &inner);
    SDL_Point mp = { ctx->mouseX, ctx->mouseY };
    int textW = b.w - 2 * pad - sbW;
    for (int i = 0; i < st->lineCount; i++) {
        amiga_system_ui_line_t *l = &st->lines[i];
        int y = viewTop + i * lineH - st->scrollY;
        l->rect = (SDL_Rect){ b.x + pad, y, textW, lineH };
        if (y + lineH < viewTop || y > viewTop + st->viewH) {
            l->rect.w = 0;
            continue;
        }
        if (l->bar) {
            SDL_Rect rc = { b.x + pad + e9ui_scale_px(ctx, 12), y + lineH / 5, textW - e9ui_scale_px(ctx, 12),
                            lineH * 3 / 5 };
            l->rect = rc;
            amiga_system_ui_drawBar(r, s, rc, l->value, l->value2);
            if (SDL_PointInRect(&mp, &rc)) {
                amiga_system_ui_barTip(s, l, mp.x);
            }
            continue;
        }
        int hover = l->action && SDL_PointInRect(&mp, &l->rect);
        if (l->selected) {
            amiga_system_ui_fill(r, b.x + pad / 2, y, b.w - pad - sbW, lineH, 44, 56, 92);
        } else if (hover) {
            amiga_system_ui_fill(r, b.x + pad / 2, y, b.w - pad - sbW, lineH, 30, 34, 46);
        }
        amiga_system_ui_text(ctx, font, b.x + pad, y, textW, l->text, l->col);
    }
    SDL_RenderSetClipRect(r, &clip);
    st->vTrack = (SDL_Rect){ b.x + b.w - sbW - 2, viewTop, sbW, st->viewH };
    if (st->contentH > st->viewH && st->viewH > 0) {
        amiga_system_ui_fill(r, st->vTrack.x, st->vTrack.y, st->vTrack.w, st->vTrack.h, 22, 22, 28);
        int thumb = (int)((long long)st->vTrack.h * st->viewH / st->contentH);
        thumb = thumb < 20 ? 20 : thumb;
        int pos = (int)((long long)(st->vTrack.h - thumb) * st->scrollY / (st->contentH - st->viewH));
        amiga_system_ui_fill(r, st->vTrack.x + 1, st->vTrack.y + pos, st->vTrack.w - 2, thumb, 90, 94, 108);
    }
    e9ui_setTooltip(self, st->tip[0] ? st->tip : NULL);
    amiga_system_ui_restoreClip(r, hadClip, &prevClip);
}

static void
amiga_system_ui_scrollTo(int mouseY)
{
    amiga_system_ui_state_t *st = amiga_system_ui;
    SDL_Rect t = st->vTrack;
    if (st->contentH <= st->viewH || t.h <= 0) {
        return;
    }
    int thumb = (int)((long long)t.h * st->viewH / st->contentH);
    thumb = thumb < 20 ? 20 : thumb;
    if (t.h - thumb <= 0) {
        return;
    }
    st->scrollY = (int)((long long)(mouseY - t.y - thumb / 2) * (st->contentH - st->viewH) / (t.h - thumb));
    st->scrollY = st->scrollY < 0 ? 0 : st->scrollY;
}

static void
amiga_system_ui_rebuild(void)
{
    const amiga_sys_t *s = libretro_host_amiga_system();
    if (amiga_system_ui && s && amiga_system_ui->has) {
        amiga_system_ui_build(s);
    }
}

static void
amiga_system_ui_showCode(uint32_t addr)
{
    source_pane_markAddress(addr);
    ui_centerSourceOnAddress(addr);
}

static int
amiga_system_ui_bodyHandleEvent(e9ui_component_t *self, e9ui_context_t *ctx, const e9ui_event_t *ev)
{
    amiga_system_ui_state_t *st = amiga_system_ui;
    if (!st) {
        return 0;
    }
    SDL_Point mp = { ctx->mouseX, ctx->mouseY };
    SDL_Rect body = { self->bounds.x, self->bounds.y, self->bounds.w, self->bounds.h };
    int lineH = TTF_FontHeight(e9ui->theme.text.source ? e9ui->theme.text.source : ctx->font);
    if (ev->type == SDL_MOUSEWHEEL) {
        if (!SDL_PointInRect(&mp, &body)) {
            return 0;
        }
        st->scrollY -= ev->wheel.y * lineH * 3;
        st->scrollY = st->scrollY < 0 ? 0 : st->scrollY;
        return 1;
    }
    if (ev->type == SDL_MOUSEMOTION && st->dragging) {
        amiga_system_ui_scrollTo(ev->motion.y);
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
    int right = ev->button.button == SDL_BUTTON_RIGHT;
    if (!right && ev->button.button != SDL_BUTTON_LEFT) {
        return 0;
    }
    for (int i = 0; i < st->buttonCount && !right; i++) {
        if (!SDL_PointInRect(&p, &st->buttons[i].rect)) {
            continue;
        }
        switch (st->buttons[i].action) {
        case AMIGA_SYSTEM_UI_BTN_TAB:
            st->tab = st->buttons[i].value;
            amiga_system_ui_savedTab = st->tab;
            st->scrollY = 0;
            config_saveConfig();
            break;
        case AMIGA_SYSTEM_UI_BTN_TRACK:
            libretro_host_amiga_systemSetTracking(!libretro_host_amiga_systemGetTracking());
            break;
        case AMIGA_SYSTEM_UI_BTN_BREAK:
            libretro_host_amiga_systemSetBreakOnTakeover(!libretro_host_amiga_systemGetBreakOnTakeover());
            break;
        case AMIGA_SYSTEM_UI_BTN_VIEW:
            memory_showAddress(st->selStart);
            break;
        case AMIGA_SYSTEM_UI_BTN_DOCK:
            amiga_system_ui_dockToggle();
            break;
        default:
            break;
        }
        amiga_system_ui_rebuild();
        return 1;
    }
    if (st->contentH > st->viewH && SDL_PointInRect(&p, &st->vTrack) && !right) {
        st->dragging = 1;
        amiga_system_ui_scrollTo(p.y);
        return 1;
    }
    for (int i = 0; i < st->lineCount; i++) {
        amiga_system_ui_line_t *l = &st->lines[i];
        if (!l->action || l->rect.w <= 0 || !SDL_PointInRect(&p, &l->rect)) {
            continue;
        }
        if (right) {
            e9ui_menu_claimRightClick();   /* a line with an action: its own right-click */
        }
        switch (l->action) {
        case AMIGA_SYSTEM_UI_ACT_REGION:
            if (right) {
                memory_showAddress(l->value);
            } else if (st->selStart == l->value && st->selEnd == l->value2) {
                st->selStart = st->selEnd = 0;
            } else {
                st->selStart = l->value;
                st->selEnd = l->value2;
            }
            break;
        case AMIGA_SYSTEM_UI_ACT_MEM:
            memory_showAddress(l->value);
            break;
        case AMIGA_SYSTEM_UI_ACT_CODE:
            if (right) {
                memory_showAddress(l->value2 ? l->value2 : l->value);
            } else {
                amiga_system_ui_showCode(l->value);
            }
            break;
        case AMIGA_SYSTEM_UI_ACT_CALLS: {
            char line[64];
            uint64_t f = libretro_host_getFrameCount();
            snprintf(line, sizeof(line), "stats calls %llu", (unsigned long long)(f ? f - 1 : 0));
            console_cmd_sendLine(line);
            break;
        }
        default:
            break;
        }
        amiga_system_ui_rebuild();
        return 1;
    }
    return 0;
}

static void
amiga_system_ui_bodyLayout(e9ui_component_t *self, e9ui_context_t *ctx, e9ui_rect_t bounds)
{
    (void)ctx;
    self->bounds = bounds;
}

static e9ui_component_t *
amiga_system_ui_makeBody(void)
{
    e9ui_component_t *body = (e9ui_component_t *)alloc_calloc(1, sizeof(*body));
    if (!body) {
        return NULL;
    }
    body->name = "amiga_system_ui_body";
    body->layout = amiga_system_ui_bodyLayout;
    body->render = amiga_system_ui_bodyRender;
    body->handleEvent = amiga_system_ui_bodyHandleEvent;
    return body;
}

static void
amiga_system_ui_windowCloseRequested(e9ui_window_t *window, void *user)
{
    (void)window;
    (void)user;
    amiga_system_ui_toggle();
}

static void
amiga_system_ui_saveRect(void)
{
    amiga_system_ui_state_t *st = amiga_system_ui;
    if (st && st->windowState.open && e9ui_windowCaptureStateRectChanged(&st->windowState, &e9ui->ctx)) {
        amiga_system_ui_savedRect = st->windowState;
        config_saveConfig();
    }
}

/* The window's own options on the right-click menu (context_menu.c). */
static void
amiga_system_ui_fillMenu(struct e9ui_menu *menu, void *user)
{
    (void)user;
    static const char *const tabs[][2] = {
        { "Machine", "system tab machine" }, { "Memory", "system tab memory" }, { "Tasks", "system tab tasks" },
        { "Libraries", "system tab libs" }, { "Interrupts", "system tab interrupts" },
    };
    int tab = amiga_system_ui ? amiga_system_ui->tab : -1;
    for (int i = 0; i < 5; i++) {
        context_menu_addCommand(menu, tabs[i][0], NULL, tab == i ? E9UI_MENU_CHECKED : 0, tabs[i][1]);
    }
    e9ui_menu_addSeparator(menu);
    int track = libretro_host_amiga_systemGetTracking();
    int brk = libretro_host_amiga_systemGetBreakOnTakeover();
    context_menu_addCommand(menu, "Track from boot", NULL, track ? E9UI_MENU_CHECKED : 0,
                            track ? "system track off" : "system track on");
    context_menu_addCommand(menu, "Break on takeover", NULL, brk ? E9UI_MENU_CHECKED : 0,
                            brk ? "system break off" : "system break on");
    context_menu_addCommand(menu, "Forget the takeover", NULL, 0, "system reset");
    context_menu_addCommand(menu, "Summary to the console", NULL, 0, "system info");
}

void
amiga_system_ui_toggle(void)
{
    if (!amiga_system_ui || !amiga_system_ui->windowState.open) {
        if (!amiga_system_ui) {
            amiga_system_ui = (amiga_system_ui_state_t *)calloc(1, sizeof(*amiga_system_ui));
            if (!amiga_system_ui) {
                return;
            }
        }
        amiga_system_ui_state_t *st = amiga_system_ui;
        st->windowState = amiga_system_ui_savedRect;
        st->windowState.windowHost = e9ui_windowCreate(e9ui_window_backend_overlay);
        if (!st->windowState.windowHost) {
            return;
        }
        e9ui_windowSetMinSize(st->windowState.windowHost, AMIGA_SYSTEM_UI_MIN_WIDTH, AMIGA_SYSTEM_UI_MIN_HEIGHT);
        st->body = amiga_system_ui_makeBody();
        if (!st->body) {
            e9ui_windowDestroy(st->windowState.windowHost);
            st->windowState.windowHost = NULL;
            return;
        }
        e9ui_rect_t def = { e9ui_scale_px(&e9ui->ctx, 160), e9ui_scale_px(&e9ui->ctx, 90),
                            e9ui_scale_px(&e9ui->ctx, 1000), e9ui_scale_px(&e9ui->ctx, 660) };
        e9ui_rect_t rect = e9ui_windowResolveStateOpenRect(&e9ui->ctx, def, &st->windowState);
        e9ui_windowOpen(st->windowState.windowHost, "SYSTEM", rect, st->body, amiga_system_ui_windowCloseRequested, NULL,
                        &e9ui->ctx);
        e9ui_windowSetMenuFiller(st->windowState.windowHost, amiga_system_ui_fillMenu, NULL);
        st->windowState.open = 1;
        st->tab = amiga_system_ui_savedTab;
        st->has = 0;
        st->lastFrame = 0;
        st->dragging = 0;
        amiga_system_ui_update();
    } else {
        amiga_system_ui_state_t *st = amiga_system_ui;
        amiga_system_ui_saveRect();
        if (st->windowState.windowHost) {
            e9ui_windowDestroy(st->windowState.windowHost);
            st->windowState.windowHost = NULL;
        }
        st->body = NULL;
        st->windowState.open = 0;
        st->has = 0;
    }
}

int
amiga_system_ui_isOpen(void)
{
    return amiga_system_ui && amiga_system_ui->windowState.open ? 1 : 0;
}

void
amiga_system_ui_update(void)
{
    amiga_system_ui_state_t *st = amiga_system_ui;
    if (!st || !st->windowState.open) {
        return;
    }
    amiga_system_ui_saveRect();
    uint64_t frame = libretro_host_getFrameCount();
    if (st->has && frame >= st->lastFrame && frame - st->lastFrame < AMIGA_SYSTEM_UI_REFRESH_FRAMES) {
        return;
    }
    if (st->has && frame == st->lastFrame) {
        return;
    }
    st->lastFrame = frame;
    const amiga_sys_t *s = libretro_host_amiga_systemRefresh();
    st->has = s ? 1 : 0;
    if (s) {
        amiga_system_ui_build(s);
    }
}

/* ------------------------------------------------------------------------------------------------------------ */
/* console */

static void
amiga_system_ui_printInfo(const amiga_sys_t *s)
{
    debug_printf("system: %s, %s, %s", s->modelName, s->cpuName, s->chipsetName);
    if (s->kick.found) {
        debug_printf("system: Kickstart %s at $%06X, checksum %s%s%s", s->kick.name, (unsigned)s->kick.base,
                     s->kick.checksumOk ? "ok" : "BAD", s->kick.idString[0] ? ", " : "", s->kick.idString);
    }
    if (s->hasMachine) {
        debug_printf("system: chip %u KB, slow %u KB, fast %u KB, Z3 %u KB", (unsigned)(s->machine.chipSize >> 10),
                     (unsigned)(s->machine.slowSize >> 10), (unsigned)(s->machine.fastSize[0] >> 10),
                     (unsigned)(s->machine.z3Size[0] >> 10));
    }
    debug_printf("system: OS %s since frame %llu", libretro_host_amiga_systemStateName(s->state),
                 (unsigned long long)s->stateSince);
    if (s->takenFrame) {
        debug_printf("system: taken over at frame %llu, PC $%06X: %s", (unsigned long long)s->takenFrame,
                     (unsigned)s->takenPc, s->takenWhy);
    }
    int old = 0;
    const amiga_sys_os_t *os = s->os.valid && s->state < AMIGA_SYS_OS_GONE ? &s->os : (s->hasSnapshot ? &s->snapshot : NULL);
    old = os == &s->snapshot;
    if (os) {
        debug_printf("system: exec %u.%u at $%08X%s: %d regions, %d tasks, %d libraries, %d devices", os->version,
                     os->revision, (unsigned)os->execBase, old ? " (as it last was)" : "", os->regionCount,
                     os->taskCount, os->libCount, os->devCount);
    }
}

int
amiga_system_ui_command(int argc, char **argv)
{
    if (target != target_amiga()) {
        debug_error("system: Amiga only");
        return 0;
    }
    const char *sub = argc >= 2 ? argv[1] : "";
    if (strcmp(sub, "tab") == 0 && argc >= 3) {
        for (int t = 0; t < AMIGA_SYSTEM_UI_TAB_COUNT; t++) {
            if (strcmp(argv[2], amiga_system_ui_tabKeys[t]) == 0) {
                amiga_system_ui_savedTab = t;
                if (amiga_system_ui) {
                    amiga_system_ui->tab = t;
                    amiga_system_ui->scrollY = 0;
                    amiga_system_ui_rebuild();
                }
                config_saveConfig();
                debug_printf("system: %s tab", argv[2]);
                return 1;
            }
        }
        debug_error("system: tab machine|memory|tasks|libs|interrupts");
        return 0;
    }
    if (strcmp(sub, "track") == 0 && argc >= 3) {
        libretro_host_amiga_systemSetTracking(strcmp(argv[2], "on") == 0);
        debug_printf("system: tracking the OS %s", libretro_host_amiga_systemGetTracking() ? "on" : "off");
        return 1;
    }
    if (strcmp(sub, "break") == 0 && argc >= 3) {
        libretro_host_amiga_systemSetBreakOnTakeover(strcmp(argv[2], "on") == 0);
        debug_printf("system: break on OS takeover %s", libretro_host_amiga_systemGetBreakOnTakeover() ? "on" : "off");
        return 1;
    }
    if (strcmp(sub, "region") == 0 && argc >= 3) {
        const amiga_sys_t *s = libretro_host_amiga_systemRefresh();
        uint32_t addr = (uint32_t)strtoul(argv[2][0] == '$' ? argv[2] + 1 : argv[2], NULL, argv[2][0] == '$' ? 16 : 0);
        uint32_t lo = 0;
        uint32_t hi = 0;
        int old = 0;
        const amiga_sys_os_t *os = s ? amiga_system_ui_os(s, &old) : NULL;
        for (int i = 0; os && i < os->regionCount && !hi; i++) {
            if (addr >= os->regions[i].lower && addr < os->regions[i].upper) {
                lo = os->regions[i].lower;
                hi = os->regions[i].upper;
            }
        }
        for (int i = 0; s && i < s->bankCount && !hi; i++) {
            const e9k_debug_ami_bank_t *bk = &s->banks[i];
            uint32_t len = bk->bankSize && bk->bankSize < bk->size ? bk->bankSize : bk->size;
            if ((bk->flags & E9K_DEBUG_AMI_BANK_RAM) && bk->mirrorOf == 0xffffffffu && addr >= bk->start &&
                addr < bk->start + len) {
                lo = bk->start;
                hi = bk->start + len;
            }
        }
        if (!hi) {
            debug_error("system: no memory region holds $%08X", (unsigned)addr);
            return 0;
        }
        if (!amiga_system_ui_isOpen()) {
            amiga_system_ui_toggle();
        }
        amiga_system_ui->selStart = lo;
        amiga_system_ui->selEnd = hi;
        amiga_system_ui->tab = amiga_system_ui_savedTab = AMIGA_SYSTEM_UI_TAB_MEMORY;
        amiga_system_ui_rebuild();
        debug_printf("system: region $%08X-$%08X", (unsigned)lo, (unsigned)(hi - 1));
        return 1;
    }
    if (strcmp(sub, "reset") == 0) {
        libretro_host_amiga_systemReset();
        debug_printf("system: takeover and snapshot forgotten");
        return 1;
    }
    if (strcmp(sub, "info") == 0) {
        const amiga_sys_t *s = libretro_host_amiga_systemRefresh();
        if (!s) {
            debug_error("system: no Amiga core running");
            return 0;
        }
        amiga_system_ui_printInfo(s);
        return 1;
    }
    int want = !amiga_system_ui_isOpen();
    if (strcmp(sub, "on") == 0) {
        want = 1;
    } else if (strcmp(sub, "off") == 0) {
        want = 0;
    } else if (sub[0]) {
        debug_error("system: [on|off] | info | tab machine|memory|tasks|libs|interrupts | region <addr> | track on|off | "
                    "break on|off | reset");
        return 0;
    }
    if (want != amiga_system_ui_isOpen()) {
        amiga_system_ui_toggle();
    }
    debug_printf("system: window %s", amiga_system_ui_isOpen() ? "open" : "closed");
    return 1;
}

void
amiga_system_ui_persistConfig(FILE *file)
{
    if (!file) {
        return;
    }
    if (amiga_system_ui && amiga_system_ui->windowState.open) {
        amiga_system_ui_savedRect = amiga_system_ui->windowState;
    }
    e9ui_windowPersistStateRect(file, "comp.amiga_system_ui", &amiga_system_ui_savedRect, &e9ui->ctx);
    fprintf(file, "comp.amiga_system_ui.tab=%d\n", amiga_system_ui_savedTab);
}

int
amiga_system_ui_loadConfigProperty(const char *prop, const char *value)
{
    if (!prop || !value) {
        return 0;
    }
    int v = atoi(value);
    e9ui_window_state_t *ws = &amiga_system_ui_savedRect;
    if (strcmp(prop, "tab") == 0) {
        amiga_system_ui_savedTab = v >= 0 && v < AMIGA_SYSTEM_UI_TAB_COUNT ? v : 0;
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

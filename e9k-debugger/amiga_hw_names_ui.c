/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * See COPYING for license details
 */

#include <stdio.h>
#include <string.h>

#include "amiga_hw_names_ui.h"
#include "amiga_hw_names.h"
#include "amiga_lvo.h"
#include "libretro_host.h"
#include "config.h"
#include "debug.h"
#include "e9ui_text_cache.h"
#include "target.h"

#define AMIGA_HW_NAMES_UI_MAX_HITS 128

typedef struct amiga_hw_names_ui_hit {
    e9ui_component_t *owner;
    SDL_Rect rect;
    int isLib;
    amiga_hw_note_t note;
    amiga_lvo_note_t lib;
    int atPc;
} amiga_hw_names_ui_hit_t;

static amiga_hw_names_ui_hit_t amiga_hw_names_ui_hits[AMIGA_HW_NAMES_UI_MAX_HITS];
static int amiga_hw_names_ui_hitCount = 0;
static char amiga_hw_names_ui_tip[1024];
static e9ui_component_t *amiga_hw_names_ui_tipOwner = NULL;
static amiga_hw_names_ctx_t amiga_hw_names_ui_ctx;
static amiga_lvo_ctx_t amiga_hw_names_ui_libCtx;

/* notes worked out by prepareLine for the line about to be drawn */
static int amiga_hw_names_ui_prepared = 0;
static uint32_t amiga_hw_names_ui_preparedAddr = 0;
static int amiga_hw_names_ui_preparedHw = 0;
static int amiga_hw_names_ui_preparedLib = 0;
static int amiga_hw_names_ui_preparedInline = 0;
static amiga_hw_note_t amiga_hw_names_ui_preparedNote;
static amiga_lvo_note_t amiga_hw_names_ui_preparedLibNote;

static int
amiga_hw_names_ui_hwActive(void)
{
    return amiga_hw_names_isEnabled() && target == target_amiga();
}

static int
amiga_hw_names_ui_libActive(void)
{
    return amiga_lvo_isEnabled() && target == target_amiga();
}

int
amiga_hw_names_ui_active(void)
{
    return amiga_hw_names_ui_hwActive() || amiga_hw_names_ui_libActive();
}

static int
amiga_hw_names_ui_readMem(uint32_t addr, void *out, size_t len, void *user)
{
    (void)user;
    return libretro_host_debugReadMemory(addr, out, len) ? 1 : 0;
}

static int
amiga_hw_names_ui_readRegs(uint32_t out[18], void *user)
{
    (void)user;
    size_t count = 0;
    return libretro_host_readRegs(out, 18, &count) && count >= 18;
}

const amiga_lvo_mem_t *
amiga_hw_names_ui_machine(void)
{
    static const amiga_lvo_mem_t mem = { amiga_hw_names_ui_readMem, amiga_hw_names_ui_readRegs, NULL };
    return &mem;
}

void
amiga_hw_names_ui_beginFrame(e9ui_component_t *owner)
{
    amiga_hw_names_ctxReset(&amiga_hw_names_ui_ctx);
    amiga_lvo_ctxReset(&amiga_hw_names_ui_libCtx);
    amiga_hw_names_ui_prepared = 0;
    int w = 0;
    for (int i = 0; i < amiga_hw_names_ui_hitCount; ++i) {
        if (amiga_hw_names_ui_hits[i].owner != owner) {
            amiga_hw_names_ui_hits[w++] = amiga_hw_names_ui_hits[i];
        }
    }
    amiga_hw_names_ui_hitCount = w;
}

static int
amiga_hw_names_ui_drawText(SDL_Renderer *renderer, TTF_Font *font, const char *text, SDL_Color col, int x, int y)
{
    int tw = 0;
    int th = 0;
    if (!text || !text[0]) {
        return 0;
    }
    SDL_Texture *tex = e9ui_text_cache_getText(renderer, font, text, col, &tw, &th);
    if (tex) {
        SDL_Rect dst = { x, y, tw, th };
        SDL_RenderCopy(renderer, tex, NULL, &dst);
    }
    return tw;
}

static SDL_Color
amiga_hw_names_ui_rgb(uint32_t rgb)
{
    return (SDL_Color){ (Uint8)(rgb >> 16), (Uint8)(rgb >> 8), (Uint8)rgb, 255 };
}

const char *
amiga_hw_names_ui_prepareLine(const char *ins, uint32_t addr, char *buf, size_t cap)
{
    amiga_hw_names_ui_prepared = 0;
    if (!ins || !amiga_hw_names_ui_active()) {
        return ins;
    }
    amiga_hw_names_ui_prepared = 1;
    amiga_hw_names_ui_preparedAddr = addr;
    amiga_hw_names_ui_preparedHw = 0;
    amiga_hw_names_ui_preparedLib = 0;
    amiga_hw_names_ui_preparedInline = 0;
    /* both followers see every line, so their registers stay right */
    if (amiga_hw_names_ui_hwActive()) {
        amiga_hw_names_ui_preparedHw = amiga_hw_names_annotateCtx(ins, &amiga_hw_names_ui_ctx,
                                                                  &amiga_hw_names_ui_preparedNote);
    }
    if (amiga_hw_names_ui_libActive()) {
        amiga_hw_names_ui_preparedLib = amiga_lvo_annotate(ins, addr, &amiga_hw_names_ui_libCtx,
                                                           amiga_hw_names_ui_machine(),
                                                           &amiga_hw_names_ui_preparedLibNote);
    }
    if (amiga_hw_names_ui_preparedLib && amiga_lvo_isInline() && buf && cap &&
        amiga_lvo_rewrite(ins, &amiga_hw_names_ui_preparedLibNote, buf, cap)) {
        amiga_hw_names_ui_preparedInline = 1;
        return buf;
    }
    return ins;
}

int
amiga_hw_names_ui_drawNote(e9ui_context_t *ctx, e9ui_component_t *owner, TTF_Font *font, const char *ins,
                           const char *drawnLine, uint32_t addr, int textX, int y, int lineHeight)
{
    amiga_hw_note_t note;
    amiga_lvo_note_t lib;
    int haveHw = 0;
    int haveLib = 0;
    if (!ctx || !ctx->renderer || !font || !ins) {
        return 0;
    }
    int inlined = 0;
    if (amiga_hw_names_ui_prepared && amiga_hw_names_ui_preparedAddr == addr) {
        haveHw = amiga_hw_names_ui_preparedHw;
        haveLib = amiga_hw_names_ui_preparedLib;
        inlined = amiga_hw_names_ui_preparedInline;
        note = amiga_hw_names_ui_preparedNote;
        lib = amiga_hw_names_ui_preparedLibNote;
        amiga_hw_names_ui_prepared = 0;
    } else {
        /* both followers see every line, so their registers stay right */
        if (amiga_hw_names_ui_hwActive()) {
            haveHw = amiga_hw_names_annotateCtx(ins, &amiga_hw_names_ui_ctx, &note);
        }
        if (amiga_hw_names_ui_libActive()) {
            haveLib = amiga_lvo_annotate(ins, addr, &amiga_hw_names_ui_libCtx, amiga_hw_names_ui_machine(), &lib);
        }
    }
    if (!haveHw && !haveLib) {
        return 0;
    }
    SDL_Renderer *renderer = ctx->renderer;
    const SDL_Color comment = { 120, 150, 120, 255 };
    int lineW = 0;
    int lineH = 0;
    TTF_SizeText(font, drawnLine ? drawnLine : ins, &lineW, &lineH);
    int spaceW = 0;
    TTF_SizeText(font, "  ", &spaceW, &lineH);
    /* line the notes up: a column 30 characters into the instruction, or after a longer one */
    int x0 = textX + lineW + spaceW;
    if (drawnLine) {
        size_t lead = strlen(drawnLine) > strlen(ins) ? strlen(drawnLine) - strlen(ins) : 0;
        char cols[96];
        size_t n = lead + 30 < sizeof(cols) ? lead + 30 : sizeof(cols) - 1;
        memset(cols, '0', n);
        cols[n] = '\0';
        int colW = 0;
        TTF_SizeText(font, cols, &colW, &lineH);
        if (textX + colW > x0) {
            x0 = textX + colW;
        }
    }
    int x = x0;

    x += amiga_hw_names_ui_drawText(renderer, font, "; ", comment, x, y);
    if (haveHw) {
        x += amiga_hw_names_ui_drawText(renderer, font, note.name, amiga_hw_names_ui_rgb(note.nameColor), x, y);
        if (note.text[0]) {
            char text[sizeof(note.text) + 2];
            snprintf(text, sizeof(text), "%s%s", note.text[0] == ':' ? "" : " ", note.text);
            x += amiga_hw_names_ui_drawText(renderer, font, text, comment, x, y);
        }
        int box = lineH > 6 ? lineH - 4 : lineH;
        for (int i = 0; i < note.swatchCount; ++i) {
            SDL_Color c = amiga_hw_names_ui_rgb(note.swatch[i]);
            SDL_Rect r = { x + spaceW / 2, y + (lineH - box) / 2, box * 2, box };
            SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, 255);
            SDL_RenderFillRect(renderer, &r);
            SDL_SetRenderDrawColor(renderer, 150, 150, 160, 255);
            SDL_RenderDrawRect(renderer, &r);
            x = r.x + r.w;
        }
    } else {
        /* "exec AllocMem(byteSize/d0, ...)": the library in its colour, the call in the comment colour */
        char text[384];
        if (inlined) {
            amiga_lvo_formatArgs(&lib, text, sizeof(text));
        } else {
            amiga_lvo_format(&lib, text, sizeof(text));
        }
        size_t stemLen = strcspn(text, " :");
        char stem[48];
        snprintf(stem, sizeof(stem), "%.*s", (int)stemLen, text);
        x += amiga_hw_names_ui_drawText(renderer, font, stem, amiga_hw_names_ui_rgb(amiga_lvo_libColor(lib.lib)), x, y);
        x += amiga_hw_names_ui_drawText(renderer, font, text + stemLen, comment, x, y);
    }

    if (amiga_hw_names_ui_hitCount < AMIGA_HW_NAMES_UI_MAX_HITS) {
        amiga_hw_names_ui_hit_t *hit = &amiga_hw_names_ui_hits[amiga_hw_names_ui_hitCount++];
        memset(hit, 0, sizeof(*hit));
        hit->owner = owner;
        hit->rect = (SDL_Rect){ x0, y, x - x0, lineHeight > 0 ? lineHeight : lineH };
        hit->isLib = !haveHw;
        if (haveHw) {
            hit->note = note;
        } else {
            uint32_t regs[18];
            hit->lib = lib;
            hit->atPc = amiga_hw_names_ui_readRegs(regs, NULL) && (regs[17] & 0x00FFFFFFu) == (addr & 0x00FFFFFFu);
        }
    }
    return 1;
}

int
amiga_hw_names_ui_hover(e9ui_component_t *owner, int mx, int my)
{
    int found = -1;
    if (amiga_hw_names_ui_active()) {
        for (int i = 0; i < amiga_hw_names_ui_hitCount; ++i) {
            const amiga_hw_names_ui_hit_t *hit = &amiga_hw_names_ui_hits[i];
            if (hit->owner == owner && mx >= hit->rect.x && mx < hit->rect.x + hit->rect.w &&
                my >= hit->rect.y && my < hit->rect.y + hit->rect.h) {
                found = i;
                break;
            }
        }
    }
    if (found < 0) {
        if (amiga_hw_names_ui_tipOwner == owner) {
            e9ui_setTooltip(owner, NULL);
            amiga_hw_names_ui_tipOwner = NULL;
        }
        return 0;
    }
    char tip[sizeof(amiga_hw_names_ui_tip)];
    const amiga_hw_names_ui_hit_t *hit = &amiga_hw_names_ui_hits[found];
    if (hit->isLib) {
        uint32_t regs[18];
        int haveRegs = hit->atPc && amiga_hw_names_ui_readRegs(regs, NULL);
        amiga_lvo_tooltip(&hit->lib, haveRegs ? regs : NULL, tip, sizeof(tip));
    } else {
        amiga_hw_names_tooltip(&hit->note, tip, sizeof(tip));
    }
    if (amiga_hw_names_ui_tipOwner != owner || strcmp(tip, amiga_hw_names_ui_tip) != 0) {
        memcpy(amiga_hw_names_ui_tip, tip, sizeof(tip));
        amiga_hw_names_ui_tipOwner = owner;
        e9ui_setTooltip(owner, amiga_hw_names_ui_tip);
    }
    return 1;
}

/* Console: libnames, libnames on|off, libnames fd <dir>, libnames <instruction> */
int
amiga_hw_names_ui_libCommand(int argc, char **argv)
{
    if (argc < 2) {
        debug_printf("libnames: %s, inline %s (library calls in the disassembly; libnames on|off, libnames inline "
                     "on|off, libnames fd <dir>)%s%s",
                     amiga_lvo_isEnabled() ? "on" : "off", amiga_lvo_isInline() ? "on" : "off",
                     amiga_lvo_fdDir()[0] ? "; .fd files from " : "",
                     amiga_lvo_fdDir());
        return 1;
    }
    if (argc == 2 && (strcmp(argv[1], "on") == 0 || strcmp(argv[1], "off") == 0)) {
        amiga_lvo_setEnabled(strcmp(argv[1], "on") == 0);
        config_saveConfig();
        debug_printf("libnames: %s", amiga_lvo_isEnabled() ? "on" : "off");
        return 1;
    }
    if (argc >= 2 && strcmp(argv[1], "inline") == 0) {
        if (argc == 3 && (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "off") == 0)) {
            amiga_lvo_setInline(strcmp(argv[2], "on") == 0);
            config_saveConfig();
        }
        debug_printf("libnames inline: %s (the function's name in the instruction: jsr (a6,AllocMem))",
                     amiga_lvo_isInline() ? "on" : "off");
        return 1;
    }
    if (argc == 3 && strcmp(argv[1], "fd") == 0) {
        int n = amiga_lvo_loadFdDir(argv[2]);
        if (n <= 0) {
            debug_error("libnames: no .fd files read from %s", argv[2]);
            return 0;
        }
        config_saveConfig();
        debug_printf("libnames: %d libraries read from %s", n, argv[2]);
        return 1;
    }
    char line[256] = "";
    size_t len = 0;
    for (int i = 1; i < argc && len + 1 < sizeof(line); ++i) {
        int n = snprintf(line + len, sizeof(line) - len, "%s%s", i > 1 ? " " : "", argv[i]);
        if (n < 0) {
            break;
        }
        len += (size_t)n;
        if (len >= sizeof(line)) {
            len = sizeof(line) - 1;
        }
    }
    amiga_lvo_note_t note;
    uint32_t regs[18];
    uint32_t pc = amiga_hw_names_ui_readRegs(regs, NULL) ? regs[17] : 0;
    if (!amiga_lvo_annotate(line, pc, NULL, amiga_hw_names_ui_machine(), &note)) {
        debug_printf("libnames: no library call in \"%s\"", line);
        return 1;
    }
    char text[384];
    amiga_lvo_format(&note, text, sizeof(text));
    debug_printf("libnames: %s", text);
    return 1;
}

int
amiga_hw_names_ui_command(int argc, char **argv)
{
    if (argc < 2) {
        debug_printf("hwnames: %s (hardware register names in the disassembly; hwnames on|off)",
                     amiga_hw_names_isEnabled() ? "on" : "off");
        return 1;
    }
    if (argc == 2 && (strcmp(argv[1], "on") == 0 || strcmp(argv[1], "off") == 0)) {
        amiga_hw_names_setEnabled(strcmp(argv[1], "on") == 0);
        config_saveConfig();
        debug_printf("hwnames: %s", amiga_hw_names_isEnabled() ? "on" : "off");
        return 1;
    }
    char line[256] = "";
    size_t len = 0;
    for (int i = 1; i < argc && len + 1 < sizeof(line); ++i) {
        int n = snprintf(line + len, sizeof(line) - len, "%s%s", i > 1 ? " " : "", argv[i]);
        if (n < 0) {
            break;
        }
        len += (size_t)n;
        if (len >= sizeof(line)) {
            len = sizeof(line) - 1;
        }
    }
    amiga_hw_note_t note;
    if (!amiga_hw_names_annotate(line, &note)) {
        debug_printf("hwnames: no hardware register in \"%s\"", line);
        return 1;
    }
    char text[160];
    amiga_hw_names_format(&note, text, sizeof(text));
    debug_printf("hwnames: %s", text);
    return 1;
}

/*
 * The Amiga's bitplanes as the last frame fetched them (see libretro_host_amiga_planes.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libretro_host.h"
#include "libretro_host_amiga_planes.h"
#include "libretro_host_internal.h"

typedef int (*libretro_host_amiga_planes_hpos_fn_t)(int kind, int value);

static void *libretro_host_amiga_planes_lib;
static libretro_host_amiga_planes_hpos_fn_t libretro_host_amiga_planes_hpos;

static uint16_t
libretro_host_amiga_planes_reg(const e9k_debug_ami_custom_reg_state_t *regs, unsigned offset)
{
    return regs[(offset & 0x1FEu) >> 1].value;
}

/* The pointer step most lines share (fetched bytes + modulo); 0 when no two lines in a row were fetched. */
static int
libretro_host_amiga_planes_usualStep(const uint32_t *ptr, int n)
{
    int best = 0;
    int bestCount = 0;
    for (int y = 1; y < n; y++) {
        if (ptr[y] == LIBRETRO_HOST_AMIGA_PLANES_NO_PTR || ptr[y - 1] == LIBRETRO_HOST_AMIGA_PLANES_NO_PTR) {
            continue;
        }
        int step = (int)(ptr[y] - ptr[y - 1]);
        if (step == best) {
            bestCount++;
            continue;
        }
        int count = 0;
        for (int k = 1; k < n && count <= bestCount; k++) {
            if (ptr[k] != LIBRETRO_HOST_AMIGA_PLANES_NO_PTR && ptr[k - 1] != LIBRETRO_HOST_AMIGA_PLANES_NO_PTR &&
                (int)(ptr[k] - ptr[k - 1]) == step) {
                count++;
            }
        }
        if (count > bestCount) {
            best = step;
            bestCount = count;
        }
    }
    return best;
}

/* Fetched bytes a line from DDFSTRT/DDFSTOP and FMODE, for when the pointer steps do not say. */
static int
libretro_host_amiga_planes_ddfBytes(const libretro_host_amiga_planes_t *pl)
{
    int span = (int)(pl->ddfstop & 0xFC) - (int)(pl->ddfstrt & 0xFC);
    if (span < 0) {
        return 0;
    }
    int words = pl->hires || pl->shres ? span / 4 + 2 : span / 8 + 1;
    int fetch = (pl->fmode & 3) == 3 ? 4 : (pl->fmode & 3) ? 2 : 1;
    if (fetch > 1) {
        /* wider fetches round the width up to their size */
        int unit = fetch;
        words = (words + unit - 1) / unit * unit;
    }
    return words * 2;
}

bool
libretro_host_amiga_planesCapture(libretro_host_amiga_planes_t *out)
{
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    const e9k_debug_ami_custom_reg_state_t *regs = libretro_host_amiga_getCustomRegs();
    const e9k_debug_ami_video_line_state_t *states = libretro_host_amiga_getVideoLineStates();
    int lineCount = 0;
    if (!regs || !states || !libretro_host_amiga_getVideoLineCount(&lineCount) || lineCount <= 0) {
        return false;
    }
    out->frameNo = libretro_host_getFrameCount();
    out->bplcon0 = libretro_host_amiga_planes_reg(regs, 0x100);
    out->bplcon1 = libretro_host_amiga_planes_reg(regs, 0x102);
    out->bplcon2 = libretro_host_amiga_planes_reg(regs, 0x104);
    out->bplcon3 = libretro_host_amiga_planes_reg(regs, 0x106);
    out->bplcon4 = libretro_host_amiga_planes_reg(regs, 0x10C);
    out->bpl1mod = libretro_host_amiga_planes_reg(regs, 0x108);
    out->bpl2mod = libretro_host_amiga_planes_reg(regs, 0x10A);
    out->ddfstrt = libretro_host_amiga_planes_reg(regs, 0x092);
    out->ddfstop = libretro_host_amiga_planes_reg(regs, 0x094);
    out->diwstrt = libretro_host_amiga_planes_reg(regs, 0x08E);
    out->diwstop = libretro_host_amiga_planes_reg(regs, 0x090);
    out->diwhigh = libretro_host_amiga_planes_reg(regs, 0x1E4);
    out->diwhighWritten = regs[0x1E4 >> 1].pc != 0;
    out->fmode = libretro_host_amiga_planes_reg(regs, 0x1FC);
    out->aga = regs[0x1FC >> 1].pc != 0 || regs[0x10C >> 1].pc != 0;

    uint16_t c0 = out->bplcon0;
    out->planeCount = ((c0 >> 12) & 7) | ((c0 & 0x0010) ? 8 : 0);
    if (out->planeCount > 8) {
        out->planeCount = 8;
    }
    out->hires = (c0 & 0x8000) != 0;
    out->shres = (c0 & 0x0040) != 0;
    out->ham = (c0 & 0x0800) != 0;
    out->dpf = (c0 & 0x0400) != 0;
    out->lace = (c0 & 0x0004) != 0;
    out->ehb = out->planeCount == 6 && !out->ham && !out->dpf && !(out->bplcon2 & 0x0200);
    out->pf1Scroll = out->bplcon1 & 15;
    out->pf2Scroll = (out->bplcon1 >> 4) & 15;

    out->diwVStart = out->diwstrt >> 8;
    out->diwHStart = out->diwstrt & 0xFF;
    out->diwVStop = (out->diwstop >> 8) | ((out->diwstop & 0x8000) ? 0 : 0x100);
    out->diwHStop = (out->diwstop & 0xFF) | 0x100;
    if (out->diwhighWritten) {
        out->diwVStart = (out->diwstrt >> 8) | ((out->diwhigh & 7) << 8);
        out->diwVStop = (out->diwstop >> 8) | (((out->diwhigh >> 8) & 7) << 8);
        out->diwHStart = (out->diwstrt & 0xFF) | ((out->diwhigh & 0x20) ? 0x100 : 0);
        out->diwHStop = (out->diwstop & 0xFF) | ((out->diwhigh & 0x2000) ? 0x100 : 0);
    }

    if (lineCount > LIBRETRO_HOST_AMIGA_PLANES_MAX_LINES) {
        lineCount = LIBRETRO_HOST_AMIGA_PLANES_MAX_LINES;
    }
    out->videoLines = lineCount;
    out->fetchFirst = -1;
    out->fetchLast = -1;
    for (int p = 0; p < LIBRETRO_HOST_AMIGA_PLANES_MAX; p++) {
        for (int y = 0; y < lineCount; y++) {
            out->ptr[p][y] = LIBRETRO_HOST_AMIGA_PLANES_NO_PTR;
        }
    }
    for (int y = 0; y < lineCount; y++) {
        int coreLine = -1;
        if (!libretro_host_amiga_videoLineToCoreLine(y, &coreLine) || coreLine < 0) {
            continue;
        }
        const e9k_debug_ami_video_line_state_t *ls = &states[coreLine];
        for (int p = 0; p < LIBRETRO_HOST_AMIGA_PLANES_MAX; p++) {
            uint32_t v = ls->ptr[p];
            if (v == E9K_DEBUG_AMI_VIDEO_LINE_INVALID_PTR) {
                continue;
            }
            out->ptr[p][y] = v & 0x00FFFFFFu;
            if (out->fetchFirst < 0) {
                out->fetchFirst = y;
            }
            out->fetchLast = y;
        }
    }
    int ddfBytes = libretro_host_amiga_planes_ddfBytes(out);
    for (int p = 0; p < LIBRETRO_HOST_AMIGA_PLANES_MAX; p++) {
        libretro_host_amiga_plane_t *pi = &out->plane[p];
        const uint32_t *ptr = out->ptr[p];
        pi->firstLine = -1;
        pi->lastLine = -1;
        pi->modulo = (int16_t)((p & 1) ? out->bpl2mod : out->bpl1mod);
        for (int y = 0; y < lineCount; y++) {
            if (ptr[y] == LIBRETRO_HOST_AMIGA_PLANES_NO_PTR) {
                continue;
            }
            if (pi->firstLine < 0) {
                pi->firstLine = y;
                pi->firstPtr = ptr[y];
            }
            pi->lastLine = y;
            pi->lines++;
        }
        if (!pi->lines) {
            continue;
        }
        pi->step = libretro_host_amiga_planes_usualStep(ptr, lineCount);
        pi->bytesPerLine = pi->step - pi->modulo;
        if (pi->bytesPerLine <= 0 || pi->bytesPerLine > 256 || (pi->bytesPerLine & 1)) {
            pi->bytesPerLine = ddfBytes;
        }
        for (int y = pi->firstLine + 1; y <= pi->lastLine; y++) {
            if (ptr[y] == LIBRETRO_HOST_AMIGA_PLANES_NO_PTR) {
                continue;
            }
            int prev = y - 1;
            while (prev >= pi->firstLine && ptr[prev] == LIBRETRO_HOST_AMIGA_PLANES_NO_PTR) {
                prev--;
            }
            if (prev < pi->firstLine) {
                continue;
            }
            if ((int)(ptr[y] - ptr[prev]) != pi->step * (y - prev)) {
                if (pi->jumpCount < LIBRETRO_HOST_AMIGA_PLANES_MAX_JUMPS) {
                    pi->jumpLine[pi->jumpCount] = y;
                    pi->jumpPtr[pi->jumpCount] = ptr[y];
                }
                pi->jumpCount++;
            }
        }
    }
    return true;
}

int
libretro_host_amiga_planesPixels(const libretro_host_amiga_planes_t *pl, int p, uint8_t *out, int maxW, int maxH,
                                 int *outH)
{
    if (outH) {
        *outH = 0;
    }
    if (!pl || p < 0 || p >= LIBRETRO_HOST_AMIGA_PLANES_MAX || !out) {
        return 0;
    }
    const libretro_host_amiga_plane_t *pi = &pl->plane[p];
    if (!pi->lines || pi->bytesPerLine <= 0) {
        return 0;
    }
    int bytes = pi->bytesPerLine;
    int w = bytes * 8;
    if (w > maxW) {
        bytes = maxW / 8;
        w = bytes * 8;
    }
    int h = pi->lastLine - pi->firstLine + 1;
    if (h > maxH) {
        h = maxH;
    }
    if (w <= 0 || h <= 0) {
        return 0;
    }
    uint8_t row[256];
    for (int r = 0; r < h; r++) {
        uint8_t *dst = out + (size_t)r * (size_t)w;
        uint32_t ptr = pl->ptr[p][pi->firstLine + r];
        if (ptr == LIBRETRO_HOST_AMIGA_PLANES_NO_PTR || !libretro_host_debugReadMemory(ptr, row, (size_t)bytes)) {
            memset(dst, 0, (size_t)w);
            continue;
        }
        for (int x = 0; x < w; x++) {
            dst[x] = (uint8_t)((row[x >> 3] >> (7 - (x & 7))) & 1);
        }
    }
    if (outH) {
        *outH = h;
    }
    return w;
}

bool
libretro_host_amiga_planesHposToVideoX(int kind, int value, int *outX)
{
    if (libretro_host_amiga_planes_lib != libretro_host.lib) {
        libretro_host_amiga_planes_lib = libretro_host.lib;
        libretro_host_amiga_planes_hpos = libretro_host.lib ? (libretro_host_amiga_planes_hpos_fn_t)
            libretro_host_loadSymbol("e9k_debug_amiga_hpos_to_video_x") : NULL;
    }
    if (!libretro_host_amiga_planes_hpos) {
        return false;
    }
    if (outX) {
        *outX = libretro_host_amiga_planes_hpos(kind, value);
    }
    return true;
}

void
libretro_host_amiga_planesModeText(const libretro_host_amiga_planes_t *pl, char *out, size_t cap)
{
    if (!pl || !out || !cap) {
        return;
    }
    const char *res = pl->shres ? "super hires" : pl->hires ? "hires" : "lores";
    if (pl->dpf) {
        int pf1 = (pl->planeCount + 1) / 2;
        snprintf(out, cap, "%d planes (%d+%d dual playfield) %s%s%s", pl->planeCount, pf1, pl->planeCount - pf1, res,
                 pl->lace ? " lace" : "", pl->ham ? " HAM" : "");
    } else {
        snprintf(out, cap, "%d plane%s %s%s%s%s", pl->planeCount, pl->planeCount == 1 ? "" : "s", res,
                 pl->ham ? " HAM" : "", pl->ehb ? " EHB" : "", pl->lace ? " lace" : "");
    }
}

#define LIBRETRO_HOST_AMIGA_BLITS_SPANS_MAX 65536

static int
libretro_host_amiga_blits_callerCompare(const void *a, const void *b)
{
    const libretro_host_amiga_blit_caller_t *ca = (const libretro_host_amiga_blit_caller_t *)a;
    const libretro_host_amiga_blit_caller_t *cb = (const libretro_host_amiga_blit_caller_t *)b;
    if (ca->words != cb->words) {
        return ca->words > cb->words ? -1 : 1;
    }
    return ca->first < cb->first ? -1 : (ca->first > cb->first);
}

bool
libretro_host_amiga_blitsCapture(libretro_host_amiga_blits_t *out)
{
    if (!out) {
        return false;
    }
    out->blitCount = 0;
    out->callerCount = 0;
    out->dropped = 0;
    int enabled = 0;
    if (!libretro_host_amiga_getBlitterDebug(&enabled) || !enabled) {
        return false;
    }
    static e9k_debug_ami_blitter_vis_span_t *spans;
    if (!spans) {
        spans = (e9k_debug_ami_blitter_vis_span_t *)malloc(LIBRETRO_HOST_AMIGA_BLITS_SPANS_MAX * sizeof(*spans));
        if (!spans) {
            return false;
        }
    }
    uint32_t w = 0;
    uint32_t h = 0;
    size_t n = libretro_host_amiga_readBlitterVisSpans(spans, LIBRETRO_HOST_AMIGA_BLITS_SPANS_MAX, &w, &h);
    if (n > LIBRETRO_HOST_AMIGA_BLITS_SPANS_MAX) {
        n = LIBRETRO_HOST_AMIGA_BLITS_SPANS_MAX;
    }
    out->frameNo = libretro_host_getFrameCount();
    out->frameW = (int)w;
    out->frameH = (int)h;
    int last = -1;
    for (size_t i = 0; i < n; i++) {
        const e9k_debug_ami_blitter_vis_span_t *sp = &spans[i];
        if (!sp->blitId) {
            continue;
        }
        int bi = -1;
        if (last >= 0 && out->blits[last].info.blitId == sp->blitId) {
            bi = last;
        } else {
            for (int k = out->blitCount - 1; k >= 0; k--) {
                if (out->blits[k].info.blitId == sp->blitId) {
                    bi = k;
                    break;
                }
            }
        }
        int xEnd = sp->xEnd >= sp->x ? sp->xEnd : sp->x;
        if (bi < 0) {
            if (out->blitCount >= LIBRETRO_HOST_AMIGA_BLITS_MAX) {
                out->dropped++;
                continue;
            }
            bi = out->blitCount++;
            libretro_host_amiga_blit_t *b = &out->blits[bi];
            b->info = *sp;
            b->x0 = sp->x;
            b->x1 = xEnd;
            b->y0 = sp->y;
            b->y1 = sp->y;
            b->caller = -1;
        } else {
            libretro_host_amiga_blit_t *b = &out->blits[bi];
            b->x0 = sp->x < b->x0 ? sp->x : b->x0;
            b->x1 = xEnd > b->x1 ? xEnd : b->x1;
            b->y0 = sp->y < b->y0 ? sp->y : b->y0;
            b->y1 = sp->y > b->y1 ? sp->y : b->y1;
        }
        last = bi;
    }
    for (int i = 0; i < out->blitCount; i++) {
        libretro_host_amiga_blit_t *b = &out->blits[i];
        uint32_t addr = b->info.sourceAddr & 0x00FFFFFFu;
        int copper = b->info.sourceIsCopper ? 1 : 0;
        int ci = -1;
        for (int k = 0; k < out->callerCount; k++) {
            if (out->callers[k].addr == addr && out->callers[k].copper == copper) {
                ci = k;
                break;
            }
        }
        if (ci < 0) {
            if (out->callerCount >= LIBRETRO_HOST_AMIGA_BLITS_CALLERS_MAX) {
                ci = out->callerCount - 1;   /* the last one takes the rest */
            } else {
                ci = out->callerCount++;
                libretro_host_amiga_blit_caller_t *c = &out->callers[ci];
                memset(c, 0, sizeof(*c));
                c->addr = addr;
                c->copper = copper;
                c->first = i;
                c->channels = b->info.sourceChannelsMask;
                c->minterm = b->info.minterm;
                c->x0 = b->x0;
                c->y0 = b->y0;
                c->x1 = b->x1;
                c->y1 = b->y1;
            }
        }
        libretro_host_amiga_blit_caller_t *c = &out->callers[ci];
        c->blits++;
        c->words += (uint32_t)b->info.widthWords * (uint32_t)(b->info.heightLines ? b->info.heightLines : 1);
        if (b->info.sourceChannelsMask != c->channels || b->info.minterm != c->minterm) {
            c->mixed = 1;
        }
        c->x0 = b->x0 < c->x0 ? b->x0 : c->x0;
        c->y0 = b->y0 < c->y0 ? b->y0 : c->y0;
        c->x1 = b->x1 > c->x1 ? b->x1 : c->x1;
        c->y1 = b->y1 > c->y1 ? b->y1 : c->y1;
        b->caller = ci;
    }
    /* sort callers (keep each blit's caller index right) */
    int order[LIBRETRO_HOST_AMIGA_BLITS_CALLERS_MAX];
    libretro_host_amiga_blit_caller_t sorted[LIBRETRO_HOST_AMIGA_BLITS_CALLERS_MAX];
    memcpy(sorted, out->callers, (size_t)out->callerCount * sizeof(sorted[0]));
    qsort(sorted, (size_t)out->callerCount, sizeof(sorted[0]), libretro_host_amiga_blits_callerCompare);
    for (int k = 0; k < out->callerCount; k++) {
        for (int j = 0; j < out->callerCount; j++) {
            if (out->callers[k].addr == sorted[j].addr && out->callers[k].copper == sorted[j].copper) {
                order[k] = j;
                break;
            }
        }
    }
    for (int i = 0; i < out->blitCount; i++) {
        if (out->blits[i].caller >= 0) {
            out->blits[i].caller = order[out->blits[i].caller];
        }
    }
    memcpy(out->callers, sorted, (size_t)out->callerCount * sizeof(sorted[0]));
    return true;
}

/*
 * The Amiga's bitplanes as the last frame fetched them, for the PLANES window and the remote `planes` command: the
 * display registers (last values written), and each plane's pointer at the first fetch of every picture line (the
 * core's per-line record, ami9000 custom.c firstbpl), so modulos, scrolling and split screens that reload the
 * pointers part way down all show as they were fetched. Read on demand: when the machine is paused at a frame's end,
 * that frame.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LIBRETRO_HOST_AMIGA_PLANES_MAX 8
#define LIBRETRO_HOST_AMIGA_PLANES_MAX_LINES 1024
#define LIBRETRO_HOST_AMIGA_PLANES_MAX_JUMPS 16
#define LIBRETRO_HOST_AMIGA_PLANES_NO_PTR 0xffffffffu

typedef struct libretro_host_amiga_plane {
    int lines;              /* picture lines this plane was fetched on */
    int firstLine;          /* video lines, -1 when none */
    int lastLine;
    uint32_t firstPtr;      /* the pointer on the first fetched line */
    int step;               /* the usual pointer step from line to line (fetched bytes + modulo) */
    int bytesPerLine;       /* fetched bytes a line: step minus modulo, or from DDF when the step is not usable */
    int modulo;             /* BPL1MOD for planes 1, 3, 5, 7; BPL2MOD for 2, 4, 6, 8 */
    int jumpCount;          /* lines where the pointer did not move by the usual step (reloads, split screens) */
    int jumpLine[LIBRETRO_HOST_AMIGA_PLANES_MAX_JUMPS];
    uint32_t jumpPtr[LIBRETRO_HOST_AMIGA_PLANES_MAX_JUMPS];
} libretro_host_amiga_plane_t;

typedef struct libretro_host_amiga_planes {
    uint64_t frameNo;
    int aga;
    uint16_t bplcon0, bplcon1, bplcon2, bplcon3, bplcon4;
    uint16_t bpl1mod, bpl2mod;
    uint16_t ddfstrt, ddfstop;
    uint16_t diwstrt, diwstop, diwhigh;
    uint16_t fmode;
    int diwhighWritten;
    int planeCount;         /* from BPLCON0 */
    int hires, shres, lace, ham, dpf, ehb;
    int pf1Scroll, pf2Scroll;   /* BPLCON1 delays (lores pixels; AGA's finer bits ignored) */
    int videoLines;         /* lines in the picture */
    int fetchFirst, fetchLast;  /* video lines with any plane fetched; -1 when none */
    int diwHStart, diwHStop, diwVStart, diwVStop;   /* DIW decoded (lores pixels, raster lines) */
    libretro_host_amiga_plane_t plane[LIBRETRO_HOST_AMIGA_PLANES_MAX];
    uint32_t ptr[LIBRETRO_HOST_AMIGA_PLANES_MAX][LIBRETRO_HOST_AMIGA_PLANES_MAX_LINES];  /* per video line */
} libretro_host_amiga_planes_t;

/* Fill out from the core's current state; false when the core does not report it. */
bool
libretro_host_amiga_planesCapture(libretro_host_amiga_planes_t *out);

/* Plane p's pixels as 0/1 bytes, width = bytesPerLine * 8 (at most maxW), one row per video line from the first to
 * the last fetched line (rows without a fetch are 0). Returns the width, 0 when the plane has nothing. */
int
libretro_host_amiga_planesPixels(const libretro_host_amiga_planes_t *pl, int p, uint8_t *out, int maxW, int maxH,
                                 int *outH);

/* A DIW (kind 0, lores pixels) or DDF (kind 1, colour clocks) position as x in the frame shown; false when the core
 * cannot say (older core). */
bool
libretro_host_amiga_planesHposToVideoX(int kind, int value, int *outX);

/* BPLCON0 as words: "5 planes lores", "4+4 dual playfield hires HAM lace" ... */
void
libretro_host_amiga_planesModeText(const libretro_host_amiga_planes_t *pl, char *out, size_t cap);

/* The blits whose results showed in the last frame's picture (the Blitter Visualiser's record; it must be on, in its
 * overlay mode), each with its area in the frame and who started it, grouped by caller (most words first). */
#define LIBRETRO_HOST_AMIGA_BLITS_MAX 1024
#define LIBRETRO_HOST_AMIGA_BLITS_CALLERS_MAX 128

#include "e9k-lib.h"

typedef struct libretro_host_amiga_blit {
    e9k_debug_ami_blitter_vis_span_t info;  /* the blit's registers (x/y/xEnd: its first span) */
    int x0, y0, x1, y1;                     /* its area in the frame (inclusive) */
    int caller;                             /* index into callers */
} libretro_host_amiga_blit_t;

typedef struct libretro_host_amiga_blit_caller {
    uint32_t addr;          /* the code that wrote BLTSIZE, or the copper move */
    int copper;
    int blits;
    uint32_t words;         /* width x height words over its blits */
    int first;              /* its first blit (index into blits) */
    uint8_t channels;       /* the first blit's channels (8 A, 4 B, 2 C, 1 D, as BLTCON0) and minterm */
    uint8_t minterm;
    int mixed;              /* its blits differ in channels or minterm */
    int x0, y0, x1, y1;     /* the area its blits covered */
} libretro_host_amiga_blit_caller_t;

typedef struct libretro_host_amiga_blits {
    uint64_t frameNo;
    int frameW, frameH;     /* the frame the areas are in */
    int blitCount;
    int dropped;            /* blits past LIBRETRO_HOST_AMIGA_BLITS_MAX */
    libretro_host_amiga_blit_t blits[LIBRETRO_HOST_AMIGA_BLITS_MAX];
    int callerCount;
    libretro_host_amiga_blit_caller_t callers[LIBRETRO_HOST_AMIGA_BLITS_CALLERS_MAX];
} libretro_host_amiga_blits_t;

/* False when the Blitter Visualiser is off (or the core has none). */
bool
libretro_host_amiga_blitsCapture(libretro_host_amiga_blits_t *out);

/*
 * Amiga chipset timing for the per-frame tools (blit lists, phase waterfall, call trees, frame statistics): lines
 * a frame, colour clocks a line and a second, frames a second, for PAL and NTSC machines alike and for a PAL
 * machine a game switched to 60 Hz. Taken from the core when it can say (this branch's ami9000), else worked out
 * from the raster line count and the frame rate the core reports.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>

#define AMIGA_TIMING_CLOCK_PAL 3546895.0
#define AMIGA_TIMING_CLOCK_NTSC 3579545.0

typedef struct amiga_timing {
    int linesPerFrame;       /* raster lines this frame (PAL 312/313, NTSC 262/263) */
    double clocksPerLine;    /* colour clocks a line on average (PAL 227, NTSC 227.5: lines alternate 227 and 228) */
    double chipsetClock;     /* colour clocks a second */
    double fps;              /* video frames a second */
    int ntsc;                /* the chipset runs at the NTSC rate */
    int fromCore;            /* the core said (else worked out) */
} amiga_timing_t;

void
amiga_timing_get(amiga_timing_t *out);

/* Milliseconds for `clocks` colour clocks, and for `lines` raster lines. */
double
amiga_timing_msForClocks(const amiga_timing_t *t, double clocks);

double
amiga_timing_msForLines(const amiga_timing_t *t, double lines);

/* "PAL 50.0 Hz, 313 lines" / "NTSC 59.8 Hz, 263 lines". */
void
amiga_timing_describe(const amiga_timing_t *t, char *out, size_t cap);

/* Video frames in `seconds` (at least 1). */
unsigned
amiga_timing_framesFor(double seconds);

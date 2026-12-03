/*
 * Amiga chipset timing (see amiga_timing.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "amiga_timing.h"

#include <stdio.h>
#include <string.h>

#include "e9k-lib.h"
#include "libretro_host.h"

void
amiga_timing_get(amiga_timing_t *out)
{
    memset(out, 0, sizeof(*out));
    e9k_debug_ami_timing_t t;
    if (libretro_host_amiga_readTiming(&t) && t.chipsetClock && t.maxhpos && t.maxvpos) {
        out->fromCore = 1;
        out->ntsc = t.ntsc ? 1 : 0;
        out->chipsetClock = (double)t.chipsetClock;
        out->linesPerFrame = t.maxvpos;
        /* NTSC lines alternate 227 and 228 colour clocks, and maxhpos is whichever line the beam is on */
        out->clocksPerLine = t.ntsc && (t.maxhpos == 227 || t.maxhpos == 228) ? 227.5 : (double)t.maxhpos;
        out->fps = t.vblankHz > 1.0f ? (double)t.vblankHz
                                    : out->chipsetClock / (out->clocksPerLine * (double)out->linesPerFrame);
        return;
    }
    /* an older core: the raster line count says PAL or NTSC */
    int lines = 0;
    double fps = libretro_host_getTimingFps();
    if (!libretro_host_amiga_getRasterLineCount(&lines) || lines <= 0) {
        lines = fps > 55.0 ? 263 : 313;
    }
    out->ntsc = lines < 290;
    out->linesPerFrame = lines;
    out->clocksPerLine = out->ntsc ? 227.5 : 227.0;
    out->chipsetClock = out->ntsc ? AMIGA_TIMING_CLOCK_NTSC : AMIGA_TIMING_CLOCK_PAL;
    out->fps = out->chipsetClock / (out->clocksPerLine * (double)lines);
}

double
amiga_timing_msForClocks(const amiga_timing_t *t, double clocks)
{
    return t->chipsetClock > 0.0 ? clocks * 1000.0 / t->chipsetClock : 0.0;
}

double
amiga_timing_msForLines(const amiga_timing_t *t, double lines)
{
    return amiga_timing_msForClocks(t, lines * t->clocksPerLine);
}

unsigned
amiga_timing_framesFor(double seconds)
{
    double fps = libretro_host_getTimingFps();
    if (fps < 1.0) {
        fps = 50.0;
    }
    double f = seconds * fps;
    return f < 1.0 ? 1u : (unsigned)(f + 0.5);
}

void
amiga_timing_describe(const amiga_timing_t *t, char *out, size_t cap)
{
    snprintf(out, cap, "%s %.1f Hz, %d lines", t->ntsc ? "NTSC" : "PAL", t->fps, t->linesPerFrame);
}

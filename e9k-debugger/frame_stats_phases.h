/*
 * Phase waterfall: where the time of one pass of a game's main loop went, phase by phase, on the raster.
 * The game marks its phases by writing an id to the marker register (move.w #id,$dff1fe: a no-op register,
 * so harmless on real hardware) or the user names PCs (`stats phases add <sym>`). A capture replays a slow
 * game frame from the time-travel history (frame_stats_blits.c) and this cuts it at the markers: each phase
 * gets its raster lines, milliseconds, the blits started in it with their DMA cycles, and the interrupts
 * acknowledged in it, and says which phase crossed the vertical blank.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "frame_stats_blits.h"

/* PC markers (kept for the session). Returns the marker's index, or -1 when the list is full. */
int
frame_stats_phases_addPc(uint32_t pc, const char *name);

/* Remove the PC marker with this name, or at this address. Returns 1 when one went. */
int
frame_stats_phases_removePc(const char *name, uint32_t pc, int byPc);

void
frame_stats_phases_clear(void);

int
frame_stats_phases_pcCount(void);

/* Marker `index`: its PC and name ("" when unnamed). Returns 0 past the end. */
int
frame_stats_phases_pcAt(int index, uint32_t *outPc, const char **outName);

/* A name for marker-register id `id` ("" clears it). */
void
frame_stats_phases_nameWrite(uint16_t id, const char *name);

/* How many marker-register ids have names, and the one at `index`. */
int
frame_stats_phases_writeNameCount(void);

int
frame_stats_phases_writeNameAt(int index, uint16_t *outId, const char **outName);

/* The name a mark is shown under: its given name, the PC marker's symbol, or "marker $0003". */
void
frame_stats_phases_markName(const frame_stats_mark_t *m, char *out, size_t cap);

typedef struct frame_stats_phase {
    char name[64];
    uint8_t kind;                /* FRAME_STATS_MARK_WRITE or _PC; the first phase of a capture with no marker
                                  * before it is FRAME_STATS_MARK_INT and named "(before the first marker)" */
    uint16_t id;
    uint32_t pc;
    uint8_t exact;               /* its start position came from the register log */
    uint64_t frame;              /* where it started */
    uint16_t line, hpos;
    double start, end;           /* raster lines from line 0 of the pass's first frame (past a frame's last line
                                  * they carry on: 320 is 7 lines into the next frame on PAL) */
    double ms;
    uint32_t blits, blitWords, blitCycles;   /* blits started in it, their words and blitter DMA cycles */
    uint32_t intAcks[3];         /* vertical blank, copper, blitter interrupts acknowledged in it */
    int crossedVbl;              /* a frame began during it */
} frame_stats_phase_t;

typedef struct frame_stats_waterfall {
    uint64_t from, to;           /* the frames replayed */
    char loopName[64];           /* the marker that starts each pass */
    int passes;                  /* passes completed in the capture (0: the capture had no full pass; the phases
                                  * then cover from the first marker to the end) */
    uint64_t passFrame;          /* the frame the shown (longest) pass began in */
    double passStart;            /* its start, in lines from line 0 of from */
    double lines, ms;            /* its length */
    int linesPerFrame;
    double frames;               /* lines / linesPerFrame */
    int markCount;               /* phase markers in the capture (writes and PCs) */
    frame_stats_phase_t *phases;
    int count;
    frame_stats_blit_list_t list;   /* the capture (blits, marks) */
} frame_stats_waterfall_t;

/* Replay from..to (at most 50 frames) and cut its longest loop pass into phases. `start` names the marker
 * that begins a pass (NULL: the first PC marker added, else the lowest marker id seen). Returns 1 (with a
 * note in `err` when it is worth knowing, such as no markers), or 0 with a reason in `err`. */
int
frame_stats_waterfall(uint64_t from, uint64_t to, const char *start, frame_stats_waterfall_t *out, char *err,
                      size_t errCap);

void
frame_stats_waterfallFree(frame_stats_waterfall_t *wf);

/* The frames to replay for a "stats waterfall" frame spec (as stats blits takes, one more frame either side
 * so the pass around it is complete). */
int
frame_stats_waterfallResolve(const char *arg, uint64_t *outFrom, uint64_t *outTo, int *outEpisode, char *err,
                             size_t errCap);

/*
 * Frame capture (blit list and phase markers): replay a few recorded frames from the time-travel history with the Amiga custom register log
 * and DMA recorder on, and list every blit started in them: who started it (CPU instruction or copper),
 * its size, channels, minterm, pointers and modulos, where on screen it started and finished, and the
 * blitter DMA cycles it really used (counted from the DMA recorder). Used to see what a slow game frame's
 * blits are: big BOBs, small restores, or the same blit done twice. The same replay notes phase markers
 * (CPU writes to the marker register, interrupt acknowledges, and given PCs, caught with breakpoints that
 * exist only during the replay) for the phase waterfall (frame_stats_phases.c).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#define FRAME_STATS_BLITS_MAX_FRAMES 50
#define FRAME_STATS_BLITS_NO_LINE 0xFFFFu

typedef struct frame_stats_blit {
    uint64_t frame;          /* video frame it started on */
    uint32_t pc;             /* CPU: the instruction that wrote BLTSIZE; copper: the copper list address */
    uint8_t copper;          /* started by the copper */
    uint8_t finished;        /* its last DMA cycle was seen before the next blit or the end of the capture */
    uint16_t line, hpos;     /* where it started (raster line, colour clock) */
    uint64_t endFrame;       /* where its last blitter DMA cycle was (when dmaSlots > 0) */
    uint16_t endLine, endHpos;
    uint16_t width, height;  /* words, lines (line mode: the line's length) */
    uint16_t con0, con1;
    uint16_t afwm, alwm;
    uint32_t pt[4];          /* A, B, C, D pointers as last written */
    int16_t mod[4];          /* A, B, C, D modulos in bytes */
    uint32_t dmaSlots;       /* blitter DMA cycles it used */
    uint32_t repeatOf;       /* 1-based index of an earlier blit in the list with the same D pointer, size,
                              * BLTCON0 and BLTCON1 since the last buffer swap (the same work done twice for one
                              * picture, such as a clear), 0 when none */
    uint8_t carried;         /* started before the listed frames (its DMA cycles count from `from` on) */
} frame_stats_blit_t;

/* Phase markers */
enum {
    FRAME_STATS_MARK_WRITE = 0,   /* the CPU wrote to the marker register ($DFF1FE, a no-op register): id = value */
    FRAME_STATS_MARK_PC,          /* a marker PC ran: id = its index in the PC marker list */
    FRAME_STATS_MARK_INT          /* the CPU acknowledged interrupts (cleared INTREQ bits): id = the bits */
};
#define FRAME_STATS_MARK_REG 0x1FE
#define FRAME_STATS_MAX_PC_MARKERS 64

typedef struct frame_stats_mark {
    uint64_t frame;
    uint16_t line, hpos;     /* raster position */
    uint8_t kind;
    uint8_t exact;           /* the position is exact: from the register log, or for PC markers where the DMA
                              * recorder had got to when the breakpoint stopped it (else worked out from the
                              * cycle counter, a few lines out) */
    uint16_t id;
    uint32_t pc;             /* the instruction that wrote, or the marker PC */
    uint32_t sinceFrameStart;   /* PC markers: colour clocks since the frame began */
} frame_stats_mark_t;

typedef struct frame_stats_blit_list {
    uint64_t from, to;            /* the video frames listed */
    frame_stats_blit_t *blits;
    size_t count;
    uint32_t dmaSlots;            /* blitter DMA cycles in from..to */
    uint32_t carriedSlots;        /* ...of which by a blit started before `from` */
    uint32_t dmaFrames;           /* frames in from..to the DMA recorder covered */
    uint8_t estimated;            /* the DMA recorder saw no blitter cycles (the blitter is not cycle-exact in
                                   * this configuration): each blit's dmaSlots is words x channels used instead */
    frame_stats_mark_t *marks;    /* in time order */
    size_t markCount;
    int linesPerFrame;            /* raster lines a frame */
    double clocksPerLine;         /* colour clocks a line (measured from the frames' lengths) */
    double chipsetClock;          /* colour clocks a second (PAL or NTSC rate, as the core ran it) */
    uint16_t swapLine[FRAME_STATS_BLITS_MAX_FRAMES];   /* line of the CPU's last write to a copper list or
                                                        * bitplane-1 pointer per frame (from + i), 0xFFFF: none */
} frame_stats_blit_list_t;

/* Replay from..to (inclusive, at most 50 frames) and list the blits started in it. Goes back to the frame
 * it started on (paused). Returns 1, or 0 with a reason in `err` (`err` also notes a capture cut short). */
int
frame_stats_captureBlits(uint64_t from, uint64_t to, frame_stats_blit_list_t *out, char *err, size_t errCap);

void
frame_stats_blitListFree(frame_stats_blit_list_t *list);

/* Where the beam is now, while paused part-way through a frame with the DMA recorder on: the last slot it
 * filled. Returns 0 when it cannot tell. */
int
frame_stats_beamNow(uint16_t *outLine, uint16_t *outHpos);

/* PC markers for the next captures (breakpoints during the replay only). */
void
frame_stats_blits_setPcMarkers(const uint32_t *pcs, int count);

/* The video frames of the game frame shown at `frame` (a frame-statistics frame that showed a new picture,
 * or the first such frame after it): from the frame after the previous picture to that frame, with one more
 * frame before it (the work for a picture is often finished just before it is shown). Returns 1, or 0 when
 * the statistics do not cover it. */
int
frame_stats_gameFrameRange(uint64_t frame, uint64_t *outFrom, uint64_t *outTo);

/* "AB-D" style channel list, "L" appended in line mode, "F" for fill mode. */
void
frame_stats_blitChannels(const frame_stats_blit_t *b, char *out, size_t cap);

/* Words the blit moves per channel pass (width x height). */
uint32_t
frame_stats_blitWords(const frame_stats_blit_t *b);

/* Blits grouped by who started them, busiest (DMA cycles) first. */
typedef struct frame_stats_blit_group {
    uint32_t pc;
    uint8_t copper;
    uint32_t count;
    uint32_t words;
    uint32_t dmaSlots;
    uint32_t repeats;        /* of these, repeats of an earlier blit */
    uint16_t minW, maxW, minH, maxH;
} frame_stats_blit_group_t;

int
frame_stats_blitGroups(const frame_stats_blit_list_t *list, frame_stats_blit_group_t *out, int max);

/* Symbol for `pc` ("sym+$12" or "$021FCC"), "copper $xxxxxx" for copper-started blits. */
void
frame_stats_blitWho(uint32_t pc, int copper, char *out, size_t cap);

/* Hook: each frame's custom register log (frame_stats_onCustomLogFrame forwards it). */
void
frame_stats_blits_onCustomLogFrame(const void *entries, size_t count);

/* Which frames "stats blits" lists: "<frame>" (the game frame shown at or after it), "<from>-<to>", or
 * "#<n>" (the slowest game frame of slowdown episode n). Returns 1, or 0 with a reason in `err`.
 * `outEpisode` gets n, or 0. */
int
frame_stats_blitsResolve(const char *arg, uint64_t *outFrom, uint64_t *outTo, int *outEpisode, char *err, size_t errCap);

/* Microseconds for `cycles` blitter DMA cycles (one colour clock each). */
double
frame_stats_blitMicros(uint32_t cycles);

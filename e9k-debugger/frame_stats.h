/*
 * Per-frame statistics for finding slowdown (Amiga chipset load and game frame rate).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

/* DMA slot owners, as the Amiga core's DMA recorder reports them. */
enum {
    FRAME_STATS_CPU = 0,
    FRAME_STATS_COPPER,
    FRAME_STATS_AUDIO,
    FRAME_STATS_BLITTER,
    FRAME_STATS_BITPLANE,
    FRAME_STATS_SPRITE,
    FRAME_STATS_DISK,
    FRAME_STATS_OTHER,      /* refresh, conflicts */
    FRAME_STATS_IDLE,
    FRAME_STATS_OWNERS
};

typedef struct frame_stats_record {
    uint64_t frame;              /* the frame that ended here (e9k frame number) */
    uint32_t slots[FRAME_STATS_OWNERS];
    uint32_t slotTotal;          /* 0 when no DMA data was available for this frame */
    uint32_t customWrites;       /* custom register writes this frame */
    uint32_t copperWrites;       /* ...of which by the copper */
    uint8_t flip;                /* the game showed a new frame: the displayed bitplane buffer changed
                                  * (double buffering), or for games that never swap bitplanes, what
                                  * the copper set up for the display */
    uint8_t updateFrames;        /* at a flip: how many video frames that game frame took */
    uint8_t valid;
    /* tracking as it stood at the end of this frame, so a seek can carry on from here */
    uint8_t haveSig;
    uint8_t haveFlip;
    uint32_t sig;
    uint32_t copList;
    uint32_t cpuBpl;
    uint64_t lastFlipFrame;
    /* the displayed picture: where bitplane 1 was fetched from first and last this frame */
    uint32_t bplFirst;
    uint32_t bplLast;
    uint8_t haveBpl;
    uint8_t byBitplanes;         /* flip judged by bitplane buffer swaps (else by the copper hash) */
    uint8_t havePrevBpl;         /* bitplane tracking as it stood at the end of this frame */
    uint8_t haveBplFlip;
    uint32_t prevBpl;
    uint64_t lastBplFlip;
    /* chipset work started this frame (Amiga custom register writes) */
    uint16_t blits;              /* blits started (BLTSIZE / BLTSIZH writes) */
    uint32_t blitWords;          /* their size in words (width x height) */
    uint8_t intAcks[3];          /* interrupts the CPU acknowledged: vertical blank, copper, blitter */
    uint16_t displayLine;        /* line of the CPU's last write to the copper list or bitplane-1
                                  * pointer (a buffer swap), FRAME_STATS_NO_LINE when none */
} frame_stats_record_t;

#define FRAME_STATS_NO_LINE 0xFFFFu
enum { FRAME_STATS_INT_VERTB = 0, FRAME_STATS_INT_COPER, FRAME_STATS_INT_BLIT };

/* Start/stop collecting. Starting switches on the Amiga core's DMA recorder (it costs speed). */
void
frame_stats_setEnabled(int enabled);

int
frame_stats_isEnabled(void);

/* Pause recording (stops collecting and switches the DMA recorder off again, keeping what was
 * recorded), or start a fresh recording: that clears the statistics and the time-travel history,
 * so both cover only what comes next. Starting also switches statistics on. */
void
frame_stats_setRecording(int recording);

/* On and recording (not paused). */
int
frame_stats_isRecording(void);

/* The last DMA frame's layout as the core reported it (diagnostics). */
void
frame_stats_getDmaLayout(int *hpos, int *vpos, uint32_t *records);

void
frame_stats_clear(void);

/* Hooks: before each frame executes (closes the frame that just ended), and each frame's
 * custom register write log (Amiga). */
void
frame_stats_beforeFrame(uint64_t frame);

void
frame_stats_onCustomLogFrame(const void *entries, size_t count);

/* The record for `frame`, or NULL. */
const frame_stats_record_t *
frame_stats_get(uint64_t frame);

/* Oldest and newest frame with a record. Returns 0 when there are none. */
int
frame_stats_range(uint64_t *oldest, uint64_t *newest);

/* How many frames are kept (a ring: older frames drop out). Changing it clears the statistics;
 * the size is clamped to 256 .. 4M frames. 1 on success. */
int
frame_stats_setCapacity(size_t frames);

size_t
frame_stats_getCapacity(void);

/* Bytes per kept frame (capacity * this = memory used). */
size_t
frame_stats_recordBytes(void);

/* Markers: lines of the game's debug text (the core's debug console) noted against the frame they
 * appeared on while recording, to line slowdown up with what the game was doing. Replays after a
 * seek do not add the same line twice. Lines not starting with the prefix (when set) are skipped. */
typedef struct frame_stats_marker {
    uint64_t frame;
    char text[80];
} frame_stats_marker_t;

void
frame_stats_noteText(uint64_t frame, const char *text);

/* Markers still inside the recorded range, oldest first. */
int
frame_stats_markerCount(void);

const frame_stats_marker_t *
frame_stats_markerAt(int index);

void
frame_stats_setMarkerPrefix(const char *prefix);

const char *
frame_stats_getMarkerPrefix(void);

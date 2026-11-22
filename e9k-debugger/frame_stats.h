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
    uint8_t flip;                /* the game showed a new frame (display buffer changed) */
    uint8_t updateFrames;        /* at a flip: how many video frames that game frame took */
    uint8_t valid;
    /* tracking as it stood at the end of this frame, so a seek can carry on from here */
    uint8_t haveSig;
    uint8_t haveFlip;
    uint32_t sig;
    uint32_t copList;
    uint32_t cpuBpl;
    uint64_t lastFlipFrame;
} frame_stats_record_t;

/* Start/stop collecting. Starting switches on the Amiga core's DMA recorder (it costs speed). */
void
frame_stats_setEnabled(int enabled);

int
frame_stats_isEnabled(void);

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

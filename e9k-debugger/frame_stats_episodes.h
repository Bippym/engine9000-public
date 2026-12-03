/*
 * Slowdown episodes: the stretches of a frame-statistics recording where the game ran slower than
 * usual, each compared with the normal frames around it (bus use by owner, register writes, game
 * frame rate), and a CSV export of the per-frame records.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "frame_stats.h"

typedef struct frame_stats_episode {
    uint64_t start, end;          /* video frames (inclusive) */
    uint32_t gameFrames;          /* game frames shown during it */
    uint32_t slowGameFrames;      /* ...of which slower than usual */
    uint32_t worst;               /* most video frames one game frame took */
    uint32_t lost;                /* video frames beyond what the usual rate needs */
    double fps, baseFps;          /* game frame rate in the episode, and around it */
    int haveDma;
    double share[FRAME_STATS_OWNERS], baseShare[FRAME_STATS_OWNERS];   /* % of DMA slots */
    double busy, baseBusy;        /* % of slots not idle */
    double writes, baseWrites;    /* custom register writes per video frame */
    double copperWrites, baseCopperWrites;
    uint32_t baseFrames;          /* normal frames the comparison used */
    uint64_t worstFrame;          /* the video frame the slowest game frame ended on */
    double blits, baseBlits;      /* blits started per video frame */
    double blitWords, baseBlitWords;   /* blit size in words per video frame */
    double intAcks[3], baseIntAcks[3]; /* interrupts acknowledged per video frame (vertb, copper, blitter) */
    double displayLine, baseDisplayLine;   /* mean line of the CPU's buffer-swap writes, -1: none */
} frame_stats_episode_t;

/* The most video frames a slow game frame can take: longer is a pause (a second: 50 PAL, 60 NTSC). */
unsigned
frame_stats_pauseFrames(void);

/* "cpu", "copper", ... */
const char *
frame_stats_ownerName(int owner);

/* The most common number of video frames a game frame takes in lo..hi (1 when unknown). */
int
frame_stats_usualUpdate(uint64_t lo, uint64_t hi);

/* Find the episodes in lo..hi. Slow game frames (more video frames than usual, up to 50: longer is
 * a pause) less than a second apart join one episode. Returns how many there are and fills `out`
 * with the newest `max` of them, oldest first. `usual` is the usual update (0: worked out). */
int
frame_stats_findEpisodes(uint64_t lo, uint64_t hi, int usual, frame_stats_episode_t *out, int max);

/* Episode `number` (1 = oldest) of lo..hi into `out`. Returns how many episodes there are, or 0 when
 * `number` is not one of them. */
int
frame_stats_getEpisode(uint64_t lo, uint64_t hi, int number, frame_stats_episode_t *out);

/* One line on how the episode differs from the frames around it, such as
 * "blitter 22%->41%, copper writes x3.1". */
void
frame_stats_episodeSummary(const frame_stats_episode_t *ep, char *out, size_t cap);

/* Write one CSV row per recorded frame in lo..hi. Returns the rows written, -1 on error. */
long
frame_stats_exportCsv(const char *path, uint64_t lo, uint64_t hi);

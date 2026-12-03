/*
 * FRAME CALLS window: one game frame's time per routine (frame_stats_calls.c) as a flame chart on the raster,
 * a call tree and a list by routine, optionally against a normal game frame.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdint.h>

/* Replay frames from..to (episode: the episode they belong to, 0 when none; used for the normal-frame diff)
 * and show them. Returns 0 headless or when the capture failed (the reason is printed). */
int
frame_stats_calls_ui_open(uint64_t from, uint64_t to, int episode);

void
frame_stats_calls_ui_close(void);

int
frame_stats_calls_ui_isOpen(void);

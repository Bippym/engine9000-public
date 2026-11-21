/*
 * Frame statistics chart window (see frame_stats.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

/* A floating, resizable window with a line chart of the per-frame statistics: bus use by owner
 * (CPU, copper, blitter, bitplanes, sprites, audio, disk, ...) and the game frame rate, on the
 * rolling history's time scale. Click a legend entry to show or hide its line; click or drag in
 * the chart to seek to that frame. */
int
frame_stats_ui_open(void);

void
frame_stats_ui_close(void);

int
frame_stats_ui_isOpen(void);

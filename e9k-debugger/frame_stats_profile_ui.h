/*
 * MORE DETAIL window (the chart's More detail button, right-click on the chart, or "stats slowdowns"):
 * the slowdown episodes of the frame-statistics recording, one row each (frames,
 * length, game frame rate against the frames around it, frames lost, what changed). Click an episode for
 * its details in the pane beside the list (the chart shows it; right-click seeks there); open it with its arrow to profile it: it is replayed from
 * the time-travel history with the profiler on, together with the normal frames before it, and opens to
 * where the CPU spent its time, during against around and the change, by function (or label, source line
 * or address; code without symbols in blocks of nearby addresses). A function opens to its hottest
 * addresses with their source line or instruction. Click a function or address to show it in the source
 * pane (marked in the disassembly); right-click for disassembly, breakpoints, copying the address, or
 * seeking or autostepping from the episode's start. A floating e9ui overlay window.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdint.h>

int
frame_stats_profile_ui_open(void);

void
frame_stats_profile_ui_close(void);

int
frame_stats_profile_ui_isOpen(void);

/* Open the window with episode `number` (1 = oldest) opened and profiled. 1 on success, 0 on error
 * (printed). */
int
frame_stats_profile_ui_openEpisode(int number);

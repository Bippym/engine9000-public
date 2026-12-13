/*
 * Frame statistics chart window (see frame_stats.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdint.h>
#include <stdio.h>

/* A floating, resizable window with a line chart of the per-frame statistics: bus use by owner
 * (CPU, copper, blitter, bitplanes, sprites, audio, disk, ...) and the game frame rate, on the
 * same frame scale as the rolling history. The chart shows a fixed span (10 s by default) that
 * scrolls with the newest frame; the wheel zooms around the cursor, Shift+wheel or a right-button
 * drag pans, and -, +, All and Live buttons change the span or follow the newest frame again. Pause
 * stops recording; Record (the same button) starts a fresh recording. An
 * overview strip below shows everything recorded with a box for the part on the chart (drag it).
 * Click a legend entry to show or hide its line; click or drag in the chart to seek to that frame. */
int
frame_stats_ui_open(void);

void
frame_stats_ui_close(void);

int
frame_stats_ui_isOpen(void);

/* Glass: see-through backgrounds while the window sits over the game picture and the mouse is not over it.
 * percent: how much of the picture shows through, 10-90 (0 keeps it). Off by default. */
void
frame_stats_ui_setGlass(int on, int percent);

int
frame_stats_ui_getGlass(int *percent);

void
frame_stats_ui_persistConfig(FILE *file);

int
frame_stats_ui_loadConfigProperty(const char *prop, const char *value);

/* The chart's span in seconds; 0 or less shows everything recorded. Both follow the newest frame. */
void
frame_stats_ui_setSpan(double seconds);

/* The span in seconds, 0 when showing everything. */
double
frame_stats_ui_getSpan(void);

/* Follow the newest frame again. */
void
frame_stats_ui_live(void);

/* Pause recording (what was recorded stays), or start a fresh recording: that clears the statistics
 * and the time-travel history first (frame_stats_setRecording). */
void
frame_stats_ui_setPaused(int paused);

int
frame_stats_ui_isPaused(void);

/* The "Stats" button for the Amiga's buttons beside the picture: shows or hides the chart (it does
 * not start recording). While statistics are recording it turns red and pulses, also with the chart
 * closed. Call frame_stats_ui_refreshButton() once a frame to keep it up to date. */
struct e9ui_component;
struct e9ui_component *
frame_stats_ui_makeButton(struct e9ui_component *focusTarget);

void
frame_stats_ui_refreshButton(void);

/* Select slowdown episode `number` (1 = oldest): shade it on the chart and put it in view; with `seek`,
 * also seek to its start (about a fifth of a second). Used by the MORE DETAIL window. */
void
frame_stats_ui_selectEpisode(int number, int seek);

/* The loop range (frames start-end, inclusive; Shift+drag in the chart, or I and O): playing it seeks
 * to its start and runs, and again each time the end is reached, until stopped, paused or a breakpoint. */
void
frame_stats_ui_setLoop(uint64_t start, uint64_t end);

void
frame_stats_ui_clearLoop(void);

/* 1 with a range; start, end and playing may be NULL. */
int
frame_stats_ui_getLoop(uint64_t *start, uint64_t *end, int *playing);

int
frame_stats_ui_playLoop(int on);

/* Once a main loop pass, after the emulated frames (runtime_runLoop). */
void
frame_stats_ui_loopPoll(void);

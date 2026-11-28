/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * Modified November 2026 by Mark Green (github.com/Bippym/engine9000-public):
 *   playback speed.
 *
 * See COPYING for license details
 */

#pragma once

#include "debugger.h"

void
runtime_executeFrame(debugger_run_mode_t mode, int restoreFrame);

int
runtime_refreshCurrentFrameFromPrevious(void);

void
runtime_onVblank(void *user);

void
runtime_resetFrameTiming(void);

void
runtime_runLoop(void);

void
runtime_onVideoFrame(int videoAvailable);

#define RUNTIME_PLAYBACK_SPEED_MIN 0.05
#define RUNTIME_PLAYBACK_SPEED_MAX 8.0

/* Playback speed: 1 = real time, below 1 slow motion, above 1 faster. The sound is muted away from 1x.
 * Fast-forward (warp) ignores it. */
void
runtime_setPlaybackSpeed(double speed);

double
runtime_getPlaybackSpeed(void);

/* Run the next emulated frame as the main loop does (inputs, history, replay); a paused core
 * returns part-way through it. For step_player.c. */
void
runtime_runNextFrame(void);

/* Put back a breakpoint lifted so a step could leave it (debugger_suppressBreakpointAtPC). */
void
runtime_restoreSuppressedBreakpointNow(void);

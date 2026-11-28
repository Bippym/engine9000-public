/*
 * Step player: steps the program by itself at a set rate (source lines, instructions or
 * step-overs a second), so the code, registers and memory can be watched as it runs. After a
 * seek it walks forward through the recorded run, the journalled inputs replaying as it goes.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

typedef enum {
    STEP_PLAYER_LINE = 0,   /* next source line (code without source runs through at full speed) */
    STEP_PLAYER_INSTR,      /* one instruction */
    STEP_PLAYER_OVER        /* next source line, running calls through */
} step_player_mode_t;

typedef enum {
    STEP_PLAYER_STEPPED = 0,   /* stopped where the step ends */
    STEP_PLAYER_HIT,           /* a breakpoint or watchpoint stopped it */
    STEP_PLAYER_RUNNING,       /* still running after the frames allowed (left running) */
    STEP_PLAYER_UNSUPPORTED    /* the core cannot step that way */
} step_player_result_t;

#define STEP_PLAYER_RATE_MIN 0.1
#define STEP_PLAYER_RATE_MAX 1000.0

/* Start (pauses a running game first) or change the rate; rate in steps a second. */
void
step_player_start(double rate, step_player_mode_t mode);

void
step_player_stop(const char *reason);

int
step_player_isActive(void);

double
step_player_getRate(void);

step_player_mode_t
step_player_getMode(void);

/* What a step is, for the next start (while on, use step_player_start). */
void
step_player_setMode(step_player_mode_t mode);

const char *
step_player_modeName(step_player_mode_t mode);

int
step_player_parseMode(const char *text, step_player_mode_t *out);

/* 1 when a source-line step can work (a program with line debug info is loaded). */
int
step_player_haveSource(void);

/* One step, run here until it ends or `maxFrames` frames have passed (then left running:
 * finishStep runs it further, abortStep pauses it). The core must be paused. A watchpoint
 * stop prints its "watchbreak:" line. */
step_player_result_t
step_player_stepOnce(step_player_mode_t mode, int maxFrames);

step_player_result_t
step_player_finishStep(int maxFrames);

void
step_player_abortStep(void);

/* Main loop hooks (runtime.c): poll each pass before the emulation runs; onPaused when a
 * running core stopped (hit = a breakpoint or watchpoint). */
void
step_player_poll(double dt);

void
step_player_onPaused(int hit);

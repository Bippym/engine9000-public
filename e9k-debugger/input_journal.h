/*
 * Input journal for time travel.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

/* Input journal: every input that reaches the core (window, gamepad, console, remote control) is
 * logged with the frame it takes effect on. After the machine is restored to an earlier frame
 * (time travel), the inputs that followed are replayed on the same frames, so the program runs as
 * it did. A new input while there is a recorded future discards that future (a new timeline). */

typedef enum {
    INPUT_JOURNAL_JOYPAD = 0,
    INPUT_JOURNAL_CLEAR,
    INPUT_JOURNAL_KEY,
    INPUT_JOURNAL_MOUSE_BUTTON,
    INPUT_JOURNAL_MOUSE_MOTION
} input_journal_kind_t;

/* Hooks in libretro_host's input setters: log one input (ignored while the journal replays). */
void
input_journal_joypad(uint64_t frame, unsigned port, unsigned id, int pressed);

void
input_journal_clear(uint64_t frame);

void
input_journal_key(uint64_t frame, unsigned keycode, uint32_t character, uint16_t modifiers, int pressed);

void
input_journal_mouseButton(uint64_t frame, unsigned port, unsigned id, int pressed);

void
input_journal_mouseMotion(uint64_t frame, unsigned port, int dx, int dy);

/* Called before frame `frame` executes: apply the recorded inputs for it, if any. */
void
input_journal_replayFrame(uint64_t frame);

/* The machine was restored to `frame`: make the held inputs match that moment and replay the
 * inputs recorded after it from now on. Returns 1 when the inputs are known exactly. */
int
input_journal_seek(uint64_t frame);

/* Replay after a seek (default off, like upstream). Off: a seek drops the recorded future instead. */
void
input_journal_setReplay(int enabled);

int
input_journal_getReplay(void);

/* Forget the log (a new history). What is held now stays held. */
void
input_journal_reset(void);

/* Counts live inputs (not replayed ones): a change means the timeline diverged. */
uint64_t
input_journal_getLiveCount(void);

typedef struct {
    size_t logged;       /* events in the journal */
    size_t toReplay;     /* events after the current point, waiting to be replayed */
    int complete;        /* 0 if the last seek went back further than the journal reaches */
    uint64_t lostThrough; /* inputs up to this frame were dropped when the journal filled (0: none) */
    int replay;          /* input_journal_getReplay() */
} input_journal_info_t;

void
input_journal_getInfo(input_journal_info_t *out);

/*
 * Time travel: seek, rewind and replay over the rolling state buffer.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdint.h>

/* Time travel on top of the rolling state buffer (state_buffer.c) and the input journal
 * (input_journal.c). Shared by the console commands (history, seek, rewind), remote control
 * and the UI's seek bar. */

/* Pause and restore the machine to recorded frame `want` (the nearest older one if the thinned
 * history no longer holds it). The frames after it stay: running on replays the recorded inputs
 * and walks along them, until it passes the old end or a new input starts a new timeline (with
 * replay off they are dropped when execution resumes). Returns NULL on success, else an error. */
const char *
time_travel_seek(uint64_t want, uint64_t *outRestored);

/* Called by the runtime before each frame executes: drops the history after a seek once
 * execution moves on, then replays the inputs recorded for this frame. */
void
time_travel_beforeFrame(uint64_t frame);

/* The UI restored `frame` itself (seek bar, frame step back): replay the inputs after it.
 * Does nothing with replay off (the seek bar then behaves as upstream). Returns 1 when a replay started (keep the frames after it: do not trim the history). */
int
time_travel_uiSeeked(uint64_t frame);

/* Where the current frame lies in the recorded range, 0..1 (-1: no history), for the seek bar. */
float
time_travel_positionPercent(void);

/* Something that follows execution through seeks (the frame statistics). */
typedef struct {
    void (*beforeFrame)(uint64_t frame);
    void (*seeked)(uint64_t frame);
} time_travel_observer_t;

void
time_travel_setObserver(const time_travel_observer_t *observer);

/* A (re)started debugger: forget seeks and inputs. */
void
time_travel_reset(void);

/* history on / off / clear. */
void
time_travel_setHistory(int enabled);

void
time_travel_clearHistory(void);

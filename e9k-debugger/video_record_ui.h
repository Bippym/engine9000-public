/*
 * Live video recording in the GUI: the toolbar REC button, the picture menu's Record video item, the video_record
 * hotkey and the status bar's REC timer, all over video_record.c.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>

#include "e9ui.h"

/* The toolbar button: REC, pulsing red while a recording runs (started from here, the console or remote). */
e9ui_component_t *
video_record_ui_makeButton(void);

/* Start a recording to the default file (videos folder, automatic name), or stop the running one and say where it
 * went (console line and a transient message). */
void
video_record_ui_toggle(void);

/* Each main loop pass: the button follows the recorder's state. */
void
video_record_ui_poll(void);

/* For the status bar: " REC 0:42" (with held/lost counts once there are any), or "" when not recording. Returns
 * the length written. */
size_t
video_record_ui_statusText(char *out, size_t cap);

/*
 * Video export in the GUI: runs `video export` as a job (video_export_begin) with a progress window and Cancel,
 * and prints the outcome in the console.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "video_export.h"

/* Start an export job: with a window, a progress window (bar, frames, time left, Cancel / Esc) over it while it
 * runs; headless, the job alone. The console gets the outcome when it ends. Returns 0 with a reason in `err`. */
int
video_export_ui_start(uint64_t from, uint64_t to, const char *path, int scale, char *err, size_t errCap);

/* An export's outcome as console lines (also for the blocking export). */
void
video_export_ui_printResult(int ok, int cancelled, const char *path, const video_export_result_t *r, const char *err);

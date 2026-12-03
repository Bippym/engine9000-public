/*
 * The Amiga AUDIO window (amiga_audio_vis.c): Paula channel meters, output level and spectrum, channel mutes.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <SDL.h>
#include <stdio.h>

#include "e9k-lib.h"

void
amiga_audio_vis_toggle(void);

int
amiga_audio_vis_isOpen(void);

void
amiga_audio_vis_render(const e9k_debug_ami_audio_frame_t *frame);

void
amiga_audio_vis_persistConfig(FILE *file);

int
amiga_audio_vis_loadConfigProperty(const char *prop, const char *value);

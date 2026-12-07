/*
 * The Amiga SPRITES window: every hardware sprite the last frame showed, one row a channel, each sprite enlarged in
 * its colours with its control words, colours and where they came from (DMA, copper, CPU). Updates every frame.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdint.h>
#include <stdio.h>

#include "e9k-lib.h"

void
amiga_sprites_ui_toggle(void);

int
amiga_sprites_ui_isOpen(void);

/* Each frame while open: take the newest sprite frame. */
void
amiga_sprites_ui_update(void);

/* A sprite's picture as a PNG at its own size (pair: an attached sprite with its partner, 15 colours); 0 on error. */
int
amiga_sprites_ui_writePng(const e9k_debug_ami_sprite_frame_t *f, int index, int pair, const char *path, char *err,
                          size_t errCap);

/* The channel hovered or picked in the window (its sprites outlined on the picture), or -1. */
int
amiga_sprites_ui_selectedChannel(void);

/* Console: sprites [on|off] | zoom fit|1|2|4|8 | pause|live | hide|show|solo <0-7> | all */
int
amiga_sprites_ui_command(int argc, char **argv);

void
amiga_sprites_ui_persistConfig(FILE *file);

int
amiga_sprites_ui_loadConfigProperty(const char *prop, const char *value);

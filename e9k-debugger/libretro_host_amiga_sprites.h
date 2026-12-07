/*
 * The Amiga core's hardware sprites for the SPRITES window and the remote `sprites` command
 * (ami9000/libretro/e9k_sprites.c). Gathering is on while any user wants it; each emulated frame's sprites are
 * fetched once (target_amiga_onVblank) and kept for all of them.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "e9k-lib.h"

#define LIBRETRO_HOST_AMIGA_SPRITES_USER_WINDOW 1
#define LIBRETRO_HOST_AMIGA_SPRITES_USER_REMOTE 2

/* Start or stop wanting the sprites for one user; false if the core does not report them. */
bool
libretro_host_amiga_spritesUse(int user, int on);

/* Whether a user (0: anyone) wants them. */
int
libretro_host_amiga_spritesInUse(int user);

/* Once per emulated frame: fetch the frame's sprites while anyone wants them. */
void
libretro_host_amiga_spritesPoll(void);

/* The newest fetched frame; NULL before the first. */
const e9k_debug_ami_sprite_frame_t *
libretro_host_amiga_spritesLast(void);

/* A sprite's pixel colour indexes (0 transparent, else 1-3, or 1-15 for an attached pair given its even partner),
 * width x lineCount bytes into out (cap bytes). Returns the width in pixels, 0 when nothing fits. */
int
libretro_host_amiga_spritesPixels(const e9k_debug_ami_sprite_frame_t *frame, const e9k_debug_ami_sprite_t *s,
                                  const e9k_debug_ami_sprite_t *partner, uint8_t *out, size_t cap);

/* The even channel sprite an attached odd one pairs with (same lines), or NULL. */
const e9k_debug_ami_sprite_t *
libretro_host_amiga_spritesPartner(const e9k_debug_ami_sprite_frame_t *frame, const e9k_debug_ami_sprite_t *s);

/* The colour (0xRRGGBB) of pixel index p (1-3, or 1-15 attached) of a sprite. */
uint32_t
libretro_host_amiga_spritesColor(const e9k_debug_ami_sprite_t *s, int p, int attached);

/* "DMA", "copper", "CPU" */
const char *
libretro_host_amiga_spritesSourceName(int source);

/* Which sources wrote a sprite's lines: bit (1 << E9K_DEBUG_AMI_SPRITE_SRC_*) each. */
int
libretro_host_amiga_spritesLineSources(const e9k_debug_ami_sprite_frame_t *frame, const e9k_debug_ami_sprite_t *s);

/* "DMA", "copper + DMA", ... for a mask from libretro_host_amiga_spritesLineSources. */
void
libretro_host_amiga_spritesSourcesText(int mask, char *out, size_t cap);

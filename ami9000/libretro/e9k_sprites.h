/*
 * Hardware sprites for the debugger's SPRITES window: every sprite each channel showed this frame, with its control
 * words, data lines, colours and who set them, gathered while the debugger switches it on
 * (e9k_debug_amiga_set_sprite_window).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdint.h>

extern int e9k_sprites_on;

/* SPRxPOS (isCtl 0) or SPRxCTL (isCtl 1) given to channel num on line vpos. source: E9K_DEBUG_AMI_SPRITE_SRC_*;
   addr: the DMA address, copper instruction or CPU PC. */
void
e9k_sprites_ctrl(int num, int isCtl, uint16_t v, int vpos, int source, uint32_t addr);

/* SPRxDATA (isB 0) or SPRxDATB (isB 1): the sprite's words for line vpos, as wide as the sprite. */
void
e9k_sprites_data(int num, int isB, const uint16_t *words, int width, int vpos, int source, uint32_t addr);

/* At the vertical blank: the frame's sprites are ready for the debugger. */
void
e9k_sprites_frameEnd(void);

/* In custom.c: channel num's 16-colour bank now (0xRRGGBB) and the sprite registers. */
void
custom_e9kSpriteColors(int num, uint32_t out[16]);

void
custom_e9kSpriteRegs(uint16_t *bplcon3, uint16_t *bplcon4, uint16_t *fmode, uint16_t *dmacon, int *aga, int *width);

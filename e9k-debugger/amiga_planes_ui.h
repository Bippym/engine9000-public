/*
 * The Amiga PLANES window: the bitplanes as the last frame fetched them, and the blits that showed in it.
 *
 * Bitplanes tab: the display registers decoded (planes, resolution, HAM/EHB/dual playfield, scroll, modulos, DDF,
 * DIW), then a card per plane: its picture from chip RAM line by line from the pointers the core recorded (so modulos
 * and split screens show as fetched), pointer and symbol, bytes a line, modulo, lines where the pointer jumped, and an
 * on box (the custom chip window's Bitplane boxes; Shift+click: only this one). Outline draws the display window
 * (DIW), the fetched area and the pointer jumps on the picture. Hover a plane for the pixel's address and bit; click to
 * show it in memory.
 * Blits tab: the blits whose results showed in the frame (the Blitter Visualiser's record), grouped by caller: blits,
 * words, size, channels and minterm, the area. Hover a caller to show only its areas on the picture; click for BLIT
 * INFO and its code in the disassembly; right-click to set a breakpoint there. "Colour by caller" colours the
 * visualiser's areas by caller.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <SDL.h>
#include <stdio.h>

#include "e9ui.h"

void
amiga_planes_ui_toggle(void);

int
amiga_planes_ui_isOpen(void);

/* Once a drawn frame: take the new frame's planes and blits. */
void
amiga_planes_ui_update(void);

/* The outlines over the emulator picture (dst: where the frame is drawn). */
void
amiga_planes_ui_renderOverlay(e9ui_context_t *ctx, const SDL_Rect *dst);

/* Console `planes ...`. */
int
amiga_planes_ui_command(int argc, char **argv);

void
amiga_planes_ui_persistConfig(FILE *file);

int
amiga_planes_ui_loadConfigProperty(const char *prop, const char *value);

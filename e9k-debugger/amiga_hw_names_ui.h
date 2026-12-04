/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * See COPYING for license details
 */

#pragma once

#include <SDL.h>
#include <SDL_ttf.h>

#include <stdint.h>

#include "e9ui.h"

/* Hardware register and library call notes drawn after disassembled lines (Amiga only, when amiga_hw_names
 * or amiga_lvo is on). */

int
amiga_hw_names_ui_active(void);

/* Call at the start of a view's render: forgets that view's note positions (for hover tooltips). */
void
amiga_hw_names_ui_beginFrame(e9ui_component_t *owner);

/*
 * Runs the note followers over a line before it is drawn; returns the line to draw (ins, or ins with a library
 * call's offset replaced by the function's name when amiga_lvo inline is on, written to buf). The next drawNote
 * for the same addr uses these notes.
 */
const char *
amiga_hw_names_ui_prepareLine(const char *ins, uint32_t addr, char *buf, size_t cap);

/*
 * Draws "; NAME text" after drawnLine (the text already drawn at textX) when ins names a hardware
 * register. Returns 1 when a note was drawn.
 */
int
amiga_hw_names_ui_drawNote(e9ui_context_t *ctx, e9ui_component_t *owner, TTF_Font *font, const char *ins,
                           const char *drawnLine, uint32_t addr, int textX, int y, int lineHeight);

/* Sets owner's tooltip when (mx,my) is over a note; returns 1 when it is. */
int
amiga_hw_names_ui_hover(e9ui_component_t *owner, int mx, int my);

/* Console: hwnames, hwnames on|off, hwnames <disassembled line> (names the register in it). */
int
amiga_hw_names_ui_command(int argc, char **argv);

/* Console: libnames, libnames on|off, libnames fd <dir>, libnames <instruction>. */
int
amiga_hw_names_ui_libCommand(int argc, char **argv);

/* The machine's memory and registers for amiga_lvo (remote disasm uses it too). */
struct amiga_lvo_mem;
const struct amiga_lvo_mem *
amiga_hw_names_ui_machine(void);

/*
 * Profile heat: the share of CPU time of each address and source line of the profile being looked at
 * (the MORE DETAIL window's selected episode), for the disassembly and source views to shade and label.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include <SDL.h>
#include <SDL_ttf.h>

#include "analyse.h"

/* Take the shares from a profile (cost = cycles, or samples when `useCycles` is 0). `owner` names the
 * profile so the same one is not loaded twice. */
void
profile_heat_set(const void *owner, const analyse_profile_sample_entry *entries, size_t count, int useCycles);

void
profile_heat_clear(void);

const void *
profile_heat_owner(void);

/* % of CPU time at this address / source line, 0 when none. */
double
profile_heat_pc(uint32_t pc);

double
profile_heat_line(const char *file, int line);

/* Shade a row and print its share at its right end (a no-op under 0.05%). */
void
profile_heat_drawRow(SDL_Renderer *renderer, TTF_Font *font, int x, int y, int w, int h, double pct);

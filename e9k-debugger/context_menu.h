/*
 * The right-click menu's contents (see context_menu.c).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

/* Right-click anywhere opens the menu from now on. */
void
context_menu_init(void);

#include "e9ui_menu.h"

/* An item that runs a console line (for windows' own options, e9ui_windowSetMenuFiller). */
void
context_menu_addCommand(e9ui_menu_t *menu, const char *label, const char *hint, int flags, const char *line);

/* Open the menu at (x, y) (the Menu hotkey). */
void
context_menu_openAt(int x, int y);

/* Console: menu [x y] | menu run <x> <y> <Item/Sub item/...> */
int
context_menu_command(int argc, char **argv);

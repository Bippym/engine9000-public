/*
 * The Amiga SYSTEM window: the machine (model, CPU, chipset, Kickstart, RAM, memory map), exec's memory regions with
 * a map of what uses each one, tasks, libraries/devices/resources and interrupts, like a task manager. It says
 * whether the OS is still running; once a game has taken the machine over it shows exec as it last was and what
 * the hardware is using now. Opened from the overlay's System button or console "system".
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdio.h>

void
amiga_system_ui_toggle(void);

int
amiga_system_ui_isOpen(void);

void
amiga_system_ui_update(void);

int
amiga_system_ui_command(int argc, char **argv);

void
amiga_system_ui_persistConfig(FILE *file);

int
amiga_system_ui_loadConfigProperty(const char *prop, const char *value);

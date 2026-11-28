/*
 * Remote control in the GUI: a toolbar button, a port setting and a reminder (see remote_ui.c).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdio.h>

#include "remote.h"
#include "e9ui.h"

#if E9K_ENABLE_REMOTE

/* The "Remote" toolbar button: off starts the server (asking for the port first), on stops it. */
e9ui_component_t *
remote_ui_makeButton(void);

/* At start-up, after the UI is built: start the server again if the user left it on last time
 * (and no --remote-port was given), and pop up a reminder that it is on. */
void
remote_ui_startup(void);

/* Update the button after the server was started or stopped elsewhere (--remote-port). */
void
remote_ui_refresh(void);

/* Settings file: comp.remote.enabled / comp.remote.port. */
void
remote_ui_persistConfig(FILE *f);

void
remote_ui_loadConfigProperty(const char *prop, const char *value);

#else

static inline e9ui_component_t *
remote_ui_makeButton(void)
{
    return NULL;
}

static inline void
remote_ui_startup(void)
{
}

static inline void
remote_ui_refresh(void)
{
}

static inline void
remote_ui_persistConfig(FILE *f)
{
    (void)f;
}

static inline void
remote_ui_loadConfigProperty(const char *prop, const char *value)
{
    (void)prop;
    (void)value;
}

#endif

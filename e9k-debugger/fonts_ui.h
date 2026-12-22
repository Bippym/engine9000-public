/*
 * The Fonts page of the Settings window.
 *
 * See COPYING for license details
 */

#pragma once

#include "e9ui.h"

/* For a button's click: opens the page over the Settings window. */
void
fonts_ui_open(e9ui_context_t *ctx, void *user);

int
fonts_ui_isOpen(void);

/* Closes the page and puts the fonts back as they were when it opened. */
void
fonts_ui_cancel(void);

/* Once a main loop pass, outside event handling: applies a change made on the page. */
void
fonts_ui_poll(e9ui_context_t *ctx);

/* The window is going away. */
void
fonts_ui_shutdown(void);

/*
 * The Amiga core's custom register logger, shared between its users.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

typedef enum {
    AMIGA_LOGGER_WINDOW = 0,   /* the custom log window */
    AMIGA_LOGGER_REMOTE,       /* remote control's customlog */
    AMIGA_LOGGER_STATS,        /* frame statistics */
    AMIGA_LOGGER_BLITS,        /* blit lists (frame_stats_blits.c), while a capture replays */
    AMIGA_LOGGER_CLIENTS
} amiga_logger_client_t;

/* The core has one switch: it stays on while any client wants it. Returns 0 if the core has none. */
int
amiga_logger_want(amiga_logger_client_t client, int on);

int
amiga_logger_isOn(void);

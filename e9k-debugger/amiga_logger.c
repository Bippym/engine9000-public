/*
 * The Amiga core's custom register logger (see amiga_logger.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "amiga_logger.h"

#include "libretro_host.h"

static unsigned amiga_logger_wanted;

int
amiga_logger_want(amiga_logger_client_t client, int on)
{
    if (on) {
        amiga_logger_wanted |= 1u << client;
    } else {
        amiga_logger_wanted &= ~(1u << client);
    }
    return libretro_host_debugSetDebugOption(E9K_DEBUG_OPTION_AMIGA_CUSTOM_LOGGER,
                                             amiga_logger_wanted ? 1u : 0u, NULL) ? 1 : 0;
}

int
amiga_logger_isOn(void)
{
    return amiga_logger_wanted ? 1 : 0;
}

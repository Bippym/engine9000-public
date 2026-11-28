/*
 * Remote control server for e9k-debugger.
 *
 * Listens on 127.0.0.1:<port> (enabled with --remote-port PORT) and accepts
 * one text command per line. Every command gets exactly one JSON reply line.
 * See docs/remote-control.md for the protocol.
 *
 * Copyright © 2026 Mark Green
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifndef E9K_ENABLE_REMOTE
#define E9K_ENABLE_REMOTE 0
#endif

#if E9K_ENABLE_REMOTE

/* Start listening. Returns 1 on success. Safe to call when already running. */
int
remote_init(int port);

/* Poll sockets and service commands. Call once per main loop iteration. */
void
remote_poll(void);

/* Close all sockets. */
void
remote_shutdown(void);

/* Whether the server is listening, on which port (0 when not), and whether a client is connected. */
int
remote_isActive(void);

int
remote_getPort(void);

int
remote_hasClient(void);

/* Called by debug_printf/debug_error for every console output line. */
void
remote_onDebugOutput(int isError, const char *text);

/* Whether a running command's frame count ("frames", "run frames=") is reached. The main loop
 * checks it between catch-up frames so it does not run past. */
int
remote_wantsFrameStop(void);

/* Called with each frame's Amiga custom register write log (entries are
 * e9k_debug_ami_custom_log_entry_t). Keeps a copy of the latest frame. */
void
remote_onCustomLogFrame(const void *entries, size_t count, uint32_t dropped, uint64_t frameNo);

#else /* built without the remote control server (the default; make E9K_ENABLE_REMOTE=1 builds it): the hooks do nothing */

static inline int
remote_init(int port)
{
    (void)port;
    return 0;
}

static inline void
remote_poll(void)
{
}

static inline void
remote_shutdown(void)
{
}

static inline void
remote_onDebugOutput(int isError, const char *text)
{
    (void)isError;
    (void)text;
}

static inline int
remote_wantsFrameStop(void)
{
    return 0;
}

static inline void
remote_onCustomLogFrame(const void *entries, size_t count, uint32_t dropped, uint64_t frameNo)
{
    (void)entries;
    (void)count;
    (void)dropped;
    (void)frameNo;
}

#endif

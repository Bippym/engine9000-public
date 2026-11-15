/*
 * Remote control server for e9k-debugger.
 *
 * Listens on 127.0.0.1:<port> (enabled with --remote-port PORT) and accepts
 * one text command per line. Every command gets exactly one JSON reply line.
 * See docs/remote-control.md for the protocol.
 *
 * See COPYING for license details
 */

#pragma once

/* Start listening. Returns 1 on success. Safe to call when already running. */
int
remote_init(int port);

/* Poll sockets and service commands. Call once per main loop iteration. */
void
remote_poll(void);

/* Close all sockets. */
void
remote_shutdown(void);

/* Called by debug_printf/debug_error for every console output line. */
void
remote_onDebugOutput(int isError, const char *text);

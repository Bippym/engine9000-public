/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * Modified November 2026 by Mark Green (github.com/Bippym/engine9000-public):
 *   console_cmd_break_resolveLocation() declared.
 *
 * See COPYING for license details
 */

#pragma once

void
console_cmd_sendLine(const char *s);

void
console_cmd_sendInterrupt(void);

int
console_cmd_complete(const char *line, int cursor, char ***out_list, int *out_count, int *out_prefix_pos);

void
console_cmd_freeCompletions(char **list, int count);

/* Resolve a breakpoint-style location (file:line, symbol, address) to a runtime address. */
#include <stdint.h>
int
console_cmd_break_resolveLocation(const char *who, const char *arg, uint32_t *outAddr);



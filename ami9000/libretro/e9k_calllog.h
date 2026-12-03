/*
 * Call log: the CPU's calls, returns, exceptions and RTEs with cycle counts and stack pointers, recorded while
 * the debugger switches it on (e9k-debugger's per-frame call trees, frame_stats_calls.c).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdint.h>

extern int e9k_calllog_on;

/* Before each instruction (from e9k_debug_instructionHook): pc of the instruction about to run. */
void
e9k_calllog_instruction(uint32_t pc24, uint16_t opcode);

/* An exception is being taken (from newcpu.c ExceptionX): nr, and the pc it interrupts. */
void
e9k_calllog_exception(int nr, uint32_t pc);

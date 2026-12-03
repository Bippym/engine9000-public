/*
 * Call log (see e9k_calllog.h), and the chipset timing the debugger's per-frame tools convert with
 * (e9k_debug_amiga_read_timing).
 *
 * The hook runs before each instruction, so a call or return is logged at the instruction after it: a call's
 * event names the routine it entered, a return's where it went back to, both with the cycle count and A7 then.
 * The debugger builds the call tree from these, matching returns to calls by stack pointer, so code that leaves
 * a routine some other way (pea+rts, a jump table, a longjmp) does not throw it off. An interrupt between a call
 * and the routine's first instruction keeps the call pending until its RTE.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "e9k_calllog.h"
#include "e9k_debug.h"

#include "libretro.h"

#include "sysconfig.h"
#include "sysdeps.h"
#include "options.h"
#include "events.h"
#include "uae.h"
#include "memory.h"
#include "custom.h"
#include "newcpu.h"

#include <stdlib.h>
#include <string.h>

#define E9K_DEBUG_EXPORT RETRO_API
#define E9K_CALLLOG_CAP (1u << 21)      /* events kept until read (48 MB) */
#define E9K_CALLLOG_SAVED 16

enum { E9K_CALLLOG_PREV_NONE = 0, E9K_CALLLOG_PREV_CALL, E9K_CALLLOG_PREV_RETURN, E9K_CALLLOG_PREV_RTE };

int e9k_calllog_on = 0;
static e9k_debug_call_event_t *e9k_calllog_ring;
static size_t e9k_calllog_head, e9k_calllog_count;
static uint32_t e9k_calllog_dropped;
static int e9k_calllog_prev;            /* what the previous instruction was */
static uint32_t e9k_calllog_prevPc;
static int e9k_calllog_excPending;
static uint8_t e9k_calllog_excVector;
static uint32_t e9k_calllog_excFrom;
static struct {
    int prev;
    uint32_t prevPc;
} e9k_calllog_saved[E9K_CALLLOG_SAVED];  /* what an exception interrupted, back at its RTE */
static int e9k_calllog_savedDepth;

static void
e9k_calllog_push(uint8_t kind, uint32_t pc, uint32_t from, uint8_t vector)
{
    if (e9k_calllog_count >= E9K_CALLLOG_CAP) {
        if (e9k_calllog_dropped != 0xFFFFFFFFu) {
            e9k_calllog_dropped++;
        }
        return;
    }
    e9k_debug_call_event_t *e = &e9k_calllog_ring[(e9k_calllog_head + e9k_calllog_count) % E9K_CALLLOG_CAP];
    evt_t c = get_cycles();
    e->cycles = (uint64_t)(c / (evt_t)CYCLE_UNIT);
    e->pc = pc & 0x00FFFFFFu;
    e->from = from & 0x00FFFFFFu;
    e->sp = (uint32_t)m68k_areg(regs, 7);
    e->kind = kind;
    e->vector = vector;
    e->supervisor = regs.s ? 1 : 0;
    e->reserved = 0;
    e9k_calllog_count++;
}

static int
e9k_calllog_classify(uint16_t opcode)
{
    if ((opcode & 0xFFC0u) == 0x4E80u) {   /* JSR <ea>: control addressing modes only */
        int mode = (opcode >> 3) & 7, reg = opcode & 7;
        if (mode == 2 || mode == 5 || mode == 6 || (mode == 7 && reg <= 3)) {
            return E9K_CALLLOG_PREV_CALL;
        }
        return E9K_CALLLOG_PREV_NONE;
    }
    if ((opcode & 0xFF00u) == 0x6100u) {   /* BSR */
        return E9K_CALLLOG_PREV_CALL;
    }
    if (opcode == 0x4E75u || opcode == 0x4E74u || opcode == 0x4E77u) {   /* RTS, RTD, RTR */
        return E9K_CALLLOG_PREV_RETURN;
    }
    if (opcode == 0x4E73u) {
        return E9K_CALLLOG_PREV_RTE;
    }
    return E9K_CALLLOG_PREV_NONE;
}

void
e9k_calllog_instruction(uint32_t pc24, uint16_t opcode)
{
    if (e9k_calllog_excPending) {
        e9k_calllog_excPending = 0;
        e9k_calllog_push(E9K_DEBUG_CALL_EVENT_EXCEPTION, pc24, e9k_calllog_excFrom, e9k_calllog_excVector);
    } else if (e9k_calllog_prev == E9K_CALLLOG_PREV_CALL) {
        e9k_calllog_push(E9K_DEBUG_CALL_EVENT_CALL, pc24, e9k_calllog_prevPc, 0);
    } else if (e9k_calllog_prev == E9K_CALLLOG_PREV_RETURN) {
        e9k_calllog_push(E9K_DEBUG_CALL_EVENT_RETURN, pc24, e9k_calllog_prevPc, 0);
    } else if (e9k_calllog_prev == E9K_CALLLOG_PREV_RTE) {
        e9k_calllog_push(E9K_DEBUG_CALL_EVENT_RTE, pc24, e9k_calllog_prevPc, 0);
        if (e9k_calllog_savedDepth > 0) {
            /* back where the exception came in: a call it interrupted enters its routine now */
            e9k_calllog_savedDepth--;
            if (e9k_calllog_saved[e9k_calllog_savedDepth].prev == E9K_CALLLOG_PREV_CALL) {
                e9k_calllog_push(E9K_DEBUG_CALL_EVENT_CALL, pc24, e9k_calllog_saved[e9k_calllog_savedDepth].prevPc, 0);
            }
        }
    }
    e9k_calllog_prev = e9k_calllog_classify(opcode);
    e9k_calllog_prevPc = pc24;
}

void
e9k_calllog_exception(int nr, uint32_t pc)
{
    if (!e9k_calllog_on) {
        return;
    }
    if (e9k_calllog_savedDepth < E9K_CALLLOG_SAVED) {
        e9k_calllog_saved[e9k_calllog_savedDepth].prev = e9k_calllog_prev;
        e9k_calllog_saved[e9k_calllog_savedDepth].prevPc = e9k_calllog_prevPc;
        e9k_calllog_savedDepth++;
    }
    e9k_calllog_prev = E9K_CALLLOG_PREV_NONE;
    e9k_calllog_excPending = 1;
    e9k_calllog_excVector = (uint8_t)(nr > 255 ? 255 : (nr < 0 ? 0 : nr));
    e9k_calllog_excFrom = pc;
}

E9K_DEBUG_EXPORT int
e9k_debug_set_call_log(int enabled)
{
    if (enabled && !e9k_calllog_ring) {
        e9k_calllog_ring = (e9k_debug_call_event_t *)malloc(sizeof(e9k_debug_call_event_t) * E9K_CALLLOG_CAP);
        if (!e9k_calllog_ring) {
            return 0;
        }
    }
    e9k_calllog_head = e9k_calllog_count = 0;
    e9k_calllog_dropped = 0;
    e9k_calllog_prev = E9K_CALLLOG_PREV_NONE;
    e9k_calllog_excPending = 0;
    e9k_calllog_savedDepth = 0;
    e9k_calllog_on = enabled ? 1 : 0;
    if (!enabled && e9k_calllog_ring) {
        free(e9k_calllog_ring);
        e9k_calllog_ring = NULL;
    }
    return 1;
}

E9K_DEBUG_EXPORT size_t
e9k_debug_read_call_events(e9k_debug_call_event_t *out, size_t cap, uint32_t *outDropped)
{
    size_t n = 0;
    while (out && n < cap && e9k_calllog_count > 0) {
        out[n++] = e9k_calllog_ring[e9k_calllog_head];
        e9k_calllog_head = (e9k_calllog_head + 1) % E9K_CALLLOG_CAP;
        e9k_calllog_count--;
    }
    if (outDropped) {
        *outDropped = e9k_calllog_dropped;
        e9k_calllog_dropped = 0;
    }
    return n;
}

/* ------------------------------------------------------------------------ */
/* chipset timing                                                           */

E9K_DEBUG_EXPORT int
e9k_debug_amiga_read_timing(e9k_debug_ami_timing_t *out)
{
    if (!out) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    /* as custom.c decides it: ECS/AGA Agnus by BEAMCON0's PAL bit, OCS by the machine; the libretro build runs the
     * chipset clock that goes with it */
    int ntsc = ecs_agnus ? !(beamcon0 & BEAMCON0_PAL) : (currprefs.ntscmode ? 1 : 0);
    out->ntsc = (uint8_t)ntsc;
    out->chipsetClock = ntsc ? CHIPSET_CLOCK_NTSC : CHIPSET_CLOCK_PAL;
    out->maxhpos = (uint16_t)maxhpos;
    out->maxvpos = (uint16_t)current_maxvpos();
    out->vblankHz = vblank_hz;
    return 1;
}

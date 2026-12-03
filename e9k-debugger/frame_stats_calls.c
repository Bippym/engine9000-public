/*
 * Per-frame call tree (see frame_stats_calls.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "frame_stats_calls.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "amiga_timing.h"
#include "e9k-lib.h"
#include "frame_stats.h"
#include "frame_stats_blits.h"
#include "frame_stats_episodes.h"
#include "frame_stats_profile.h"
#include "libretro_host.h"
#include "module.h"
#include "state_buffer.h"

#define FRAME_STATS_CALLS_MAX_FRAMES 50u
#define FRAME_STATS_CALLS_WARMUP 1u          /* replayed first, so the routines already running are known */
#define FRAME_STATS_CALLS_MAX_EVENTS (16u * 1024u * 1024u)
#define FRAME_STATS_CALLS_MAX_SPANS 400000u
#define FRAME_STATS_CALLS_MAX_STACK 1024
#define FRAME_STATS_CALLS_READ 65536u

/* ------------------------------------------------------------------------ */
/* capture                                                                  */

static struct {
    e9k_debug_call_event_t *events;
    size_t count, cap;
    uint32_t dropped;
    int full;
    uint64_t from, to;
    uint64_t frameEnd[FRAME_STATS_CALLS_MAX_FRAMES + FRAME_STATS_CALLS_WARMUP + 2];   /* clocks at each frame's end */
    uint64_t seekTo;
    uint64_t startClocks;
    uint32_t beamOffset;      /* clocks from line 0 to where a frame hook runs */
    int haveOffset;
    int dmaForced, dmaPrevMode;
} frame_stats_calls_cap;

static void
frame_stats_calls_drain(void)
{
    static e9k_debug_call_event_t buf[FRAME_STATS_CALLS_READ];
    for (;;) {
        uint32_t dropped = 0;
        size_t n = libretro_host_debugReadCallEvents(buf, FRAME_STATS_CALLS_READ, &dropped);
        frame_stats_calls_cap.dropped += dropped;
        if (n == 0) {
            return;
        }
        if (frame_stats_calls_cap.count + n > frame_stats_calls_cap.cap) {
            size_t cap = frame_stats_calls_cap.cap ? frame_stats_calls_cap.cap * 2 : 262144;
            while (cap < frame_stats_calls_cap.count + n) {
                cap *= 2;
            }
            if (cap > FRAME_STATS_CALLS_MAX_EVENTS) {
                cap = FRAME_STATS_CALLS_MAX_EVENTS;
            }
            e9k_debug_call_event_t *grown =
                cap > frame_stats_calls_cap.cap
                    ? (e9k_debug_call_event_t *)realloc(frame_stats_calls_cap.events, cap * sizeof(*grown))
                    : NULL;
            if (grown) {
                frame_stats_calls_cap.events = grown;
                frame_stats_calls_cap.cap = cap;
            }
        }
        size_t room = frame_stats_calls_cap.cap - frame_stats_calls_cap.count;
        if (n > room) {
            frame_stats_calls_cap.full = 1;
            n = room;
        }
        memcpy(frame_stats_calls_cap.events + frame_stats_calls_cap.count, buf, n * sizeof(buf[0]));
        frame_stats_calls_cap.count += n;
        if (n < FRAME_STATS_CALLS_READ) {
            return;
        }
    }
}

static int
frame_stats_calls_start(void *user, char *err, size_t errCap)
{
    (void)user;
    int *debugDma = NULL;
    frame_stats_calls_cap.dmaForced = 0;
    if (libretro_host_amiga_getDmaAddr(&debugDma) && debugDma && *debugDma == 0) {
        frame_stats_calls_cap.dmaPrevMode = *debugDma;   /* for where the beam is at each frame hook */
        *debugDma = (int)E9K_DEBUG_AMI_DMA_DEBUG_MODE_COLLECT_ONLY;
        frame_stats_calls_cap.dmaForced = 1;
    }
    if (!libretro_host_debugSetCallLog(1)) {
        if (err && errCap) {
            snprintf(err, errCap, "the core has no call log (needs this branch's ami9000)");
        }
        return 0;
    }
    frame_stats_calls_cap.startClocks = libretro_host_debugReadCycleCount();
    return 1;
}

static void
frame_stats_calls_frame(void *user, uint64_t ended)
{
    (void)user;
    frame_stats_calls_drain();
    uint64_t now = libretro_host_debugReadCycleCount();
    uint16_t line = 0, hpos = 0;
    if (!frame_stats_calls_cap.haveOffset && frame_stats_beamNow(&line, &hpos) && line < 20) {
        /* the hook runs a little after the frame's line 0: the next frame has started already */
        amiga_timing_t timing;
        amiga_timing_get(&timing);
        frame_stats_calls_cap.beamOffset = (uint32_t)((double)line * timing.clocksPerLine) + hpos;
        frame_stats_calls_cap.haveOffset = 1;
    }
    if (ended >= frame_stats_calls_cap.seekTo && ended - frame_stats_calls_cap.seekTo < sizeof(frame_stats_calls_cap.frameEnd) /
                                                                                         sizeof(frame_stats_calls_cap.frameEnd[0])) {
        frame_stats_calls_cap.frameEnd[ended - frame_stats_calls_cap.seekTo] = now;
    }
}

static void
frame_stats_calls_finish(void *user)
{
    (void)user;
    frame_stats_calls_drain();
    (void)libretro_host_debugSetCallLog(0);
    int *debugDma = NULL;
    if (frame_stats_calls_cap.dmaForced && libretro_host_amiga_getDmaAddr(&debugDma) && debugDma &&
        *debugDma == (int)E9K_DEBUG_AMI_DMA_DEBUG_MODE_COLLECT_ONLY) {
        *debugDma = frame_stats_calls_cap.dmaPrevMode;
    }
    frame_stats_calls_cap.dmaForced = 0;
}

/* ------------------------------------------------------------------------ */
/* the tree                                                                 */

typedef struct {
    int node;
    int fn;
    uint8_t kind;          /* FRAME_STATS_CALL_FN_* */
    uint32_t sp;
    uint64_t start;        /* clocks */
} frame_stats_calls_frame_t;

typedef struct {
    frame_stats_calls_t *out;
    int fnCap, nodeCap;
    size_t spanCap;
    uint32_t *hashKey;     /* fn lookup: entry | kind << 24 */
    int *hashFn;
    int hashCap;
    frame_stats_calls_frame_t stack[FRAME_STATS_CALLS_MAX_STACK];
    int depth;
    uint64_t winStart, winEnd, last;
    double lineBase;       /* clocks of line 0 of `from` */
} frame_stats_calls_build_t;

static void
frame_stats_calls_name(uint32_t entry, int kind, uint8_t vector, char *out, size_t cap)
{
    char desc[160];
    int haveSym = module_describeAddrEx(entry, desc, (int)sizeof(desc), NULL);
    if (kind == FRAME_STATS_CALL_FN_EXCEPTION) {
        char what[48];
        if (vector >= 25 && vector <= 31) {
            snprintf(what, sizeof(what), "level %d interrupt", vector - 24);
        } else if (vector >= 32 && vector <= 47) {
            snprintf(what, sizeof(what), "trap #%d", vector - 32);
        } else {
            snprintf(what, sizeof(what), "exception %d", vector);
        }
        if (haveSym) {
            snprintf(out, cap, "%s (%s)", desc, what);
        } else {
            snprintf(out, cap, "%s $%06X", what, (unsigned)entry);
        }
        return;
    }
    if (kind == FRAME_STATS_CALL_FN_IMPLICIT) {
        if (haveSym) {
            char *plus = strchr(desc, '+');
            if (plus) {
                *plus = '\0';   /* the routine it was in */
            }
            snprintf(out, cap, "%s", desc);
        } else {
            snprintf(out, cap, "(code at $%06X)", (unsigned)entry);
        }
        return;
    }
    if (haveSym) {
        snprintf(out, cap, "%s", desc);
    } else {
        snprintf(out, cap, "$%06X", (unsigned)entry);
    }
}

static int
frame_stats_calls_fnFor(frame_stats_calls_build_t *b, uint32_t entry, int kind, uint8_t vector)
{
    if (kind == FRAME_STATS_CALL_FN_IMPLICIT) {
        /* one per routine it was in, so returns into the same routine meet the same entry */
        char name[96];
        frame_stats_calls_name(entry, kind, vector, name, sizeof(name));
        for (int i = 0; i < b->out->fnCount; ++i) {
            if (b->out->fns[i].kind == FRAME_STATS_CALL_FN_IMPLICIT && strcmp(b->out->fns[i].name, name) == 0) {
                return i;
            }
        }
    } else {
        uint32_t key = (entry & 0x00FFFFFFu) | ((uint32_t)kind << 24);
        for (int h = (int)((key * 2654435761u) % (uint32_t)b->hashCap);; h = (h + 1) % b->hashCap) {
            if (b->hashFn[h] < 0) {
                break;
            }
            if (b->hashKey[h] == key) {
                return b->hashFn[h];
            }
        }
    }
    if (b->out->fnCount >= b->fnCap) {
        int cap = b->fnCap ? b->fnCap * 2 : 1024;
        frame_stats_call_fn_t *grown = (frame_stats_call_fn_t *)realloc(b->out->fns, (size_t)cap * sizeof(*grown));
        if (!grown) {
            return 0;
        }
        b->out->fns = grown;
        b->fnCap = cap;
    }
    int idx = b->out->fnCount++;
    frame_stats_call_fn_t *fn = &b->out->fns[idx];
    memset(fn, 0, sizeof(*fn));
    fn->entry = entry & 0x00FFFFFFu;
    fn->kind = (uint8_t)kind;
    fn->vector = vector;
    frame_stats_calls_name(fn->entry, kind, vector, fn->name, sizeof(fn->name));
    if (kind != FRAME_STATS_CALL_FN_IMPLICIT) {
        if (b->out->fnCount * 2 > b->hashCap) {
            /* grow the table */
            int cap = b->hashCap * 2;
            uint32_t *keys = (uint32_t *)malloc((size_t)cap * sizeof(*keys));
            int *fns = (int *)malloc((size_t)cap * sizeof(*fns));
            if (keys && fns) {
                for (int i = 0; i < cap; ++i) {
                    fns[i] = -1;
                }
                for (int i = 0; i < b->hashCap; ++i) {
                    if (b->hashFn[i] >= 0) {
                        int h = (int)((b->hashKey[i] * 2654435761u) % (uint32_t)cap);
                        while (fns[h] >= 0) {
                            h = (h + 1) % cap;
                        }
                        keys[h] = b->hashKey[i];
                        fns[h] = b->hashFn[i];
                    }
                }
                free(b->hashKey);
                free(b->hashFn);
                b->hashKey = keys;
                b->hashFn = fns;
                b->hashCap = cap;
            } else {
                free(keys);
                free(fns);
            }
        }
        uint32_t key = fn->entry | ((uint32_t)kind << 24);
        int h = (int)((key * 2654435761u) % (uint32_t)b->hashCap);
        while (b->hashFn[h] >= 0) {
            h = (h + 1) % b->hashCap;
        }
        b->hashKey[h] = key;
        b->hashFn[h] = idx;
    }
    return idx;
}

/* The child of `parent` (-1: top level) for `fn`, made when new. */
static int
frame_stats_calls_child(frame_stats_calls_build_t *b, int parent, int fn)
{
    frame_stats_calls_t *o = b->out;
    int first = -1;
    if (parent >= 0) {
        first = o->nodes[parent].firstChild;
    } else {
        for (int i = 0; i < o->nodeCount; ++i) {
            if (o->nodes[i].parent < 0) {
                first = i;
                break;
            }
        }
    }
    int lastSibling = -1;
    for (int c = first; c >= 0; c = o->nodes[c].nextSibling) {
        if (o->nodes[c].fn == fn) {
            return c;
        }
        lastSibling = c;
    }
    if (o->nodeCount >= b->nodeCap) {
        int cap = b->nodeCap ? b->nodeCap * 2 : 4096;
        frame_stats_call_node_t *grown = (frame_stats_call_node_t *)realloc(o->nodes, (size_t)cap * sizeof(*grown));
        if (!grown) {
            return parent >= 0 ? parent : 0;
        }
        o->nodes = grown;
        b->nodeCap = cap;
    }
    int idx = o->nodeCount++;
    frame_stats_call_node_t *n = &o->nodes[idx];
    memset(n, 0, sizeof(*n));
    n->fn = fn;
    n->parent = parent;
    n->firstChild = -1;
    n->nextSibling = -1;
    n->depth = parent >= 0 ? o->nodes[parent].depth + 1 : 0;
    if (lastSibling >= 0) {
        o->nodes[lastSibling].nextSibling = idx;
    } else if (parent >= 0) {
        o->nodes[parent].firstChild = idx;
    }
    if (n->depth > o->maxDepth) {
        o->maxDepth = n->depth;
    }
    return idx;
}

static uint64_t
frame_stats_calls_clip(const frame_stats_calls_build_t *b, uint64_t a, uint64_t c)
{
    if (a < b->winStart) {
        a = b->winStart;
    }
    if (c > b->winEnd) {
        c = b->winEnd;
    }
    return c > a ? c - a : 0;
}

/* Time since the last event belongs to the routine on top. */
static void
frame_stats_calls_advance(frame_stats_calls_build_t *b, uint64_t t)
{
    if (b->depth > 0) {
        uint64_t d = frame_stats_calls_clip(b, b->last, t);
        frame_stats_calls_frame_t *top = &b->stack[b->depth - 1];
        b->out->nodes[top->node].self += d;
        b->out->fns[top->fn].self += d;
    }
    b->last = t;
}

static void
frame_stats_calls_push(frame_stats_calls_build_t *b, int fn, uint8_t kind, uint32_t sp, uint64_t t)
{
    if (b->depth >= FRAME_STATS_CALLS_MAX_STACK) {
        return;
    }
    int parent = b->depth > 0 ? b->stack[b->depth - 1].node : -1;
    frame_stats_calls_frame_t *f = &b->stack[b->depth++];
    f->fn = fn;
    f->kind = kind;
    f->sp = sp;
    f->start = t;
    f->node = frame_stats_calls_child(b, parent, fn);
}

static void
frame_stats_calls_pop(frame_stats_calls_build_t *b, uint64_t t, int counts)
{
    frame_stats_calls_frame_t *f = &b->stack[--b->depth];
    uint64_t d = frame_stats_calls_clip(b, f->start, t);
    frame_stats_calls_t *o = b->out;
    o->nodes[f->node].inclusive += d;
    int outer = 1;   /* recursion: only the outermost call of a routine counts towards its inclusive time */
    for (int i = 0; i < b->depth && outer; ++i) {
        outer = b->stack[i].fn != f->fn;
    }
    if (outer) {
        o->fns[f->fn].inclusive += d;
    }
    if (counts && t > b->winStart && f->start < b->winEnd) {
        o->nodes[f->node].calls++;
        o->fns[f->fn].calls++;
    }
    if (d > 0) {
        if (o->spanCount >= b->spanCap) {
            size_t cap = b->spanCap ? b->spanCap * 2 : 65536;
            if (cap > FRAME_STATS_CALLS_MAX_SPANS) {
                cap = FRAME_STATS_CALLS_MAX_SPANS;
            }
            frame_stats_call_span_t *grown =
                cap > b->spanCap ? (frame_stats_call_span_t *)realloc(o->spans, cap * sizeof(*grown)) : NULL;
            if (grown) {
                o->spans = grown;
                b->spanCap = cap;
            }
        }
        if (o->spanCount < b->spanCap) {
            frame_stats_call_span_t *s = &o->spans[o->spanCount++];
            uint64_t a = f->start < b->winStart ? b->winStart : f->start, c = t > b->winEnd ? b->winEnd : t;
            s->node = f->node;
            s->start = (float)(((double)a - b->lineBase) / o->clocksPerLine);
            s->end = (float)(((double)c - b->lineBase) / o->clocksPerLine);
        } else {
            o->spansCut = 1;
        }
    }
}

/* The innermost exception frame on the stack, -1 when none. */
static int
frame_stats_calls_exceptionLevel(const frame_stats_calls_build_t *b)
{
    for (int i = b->depth - 1; i >= 0; --i) {
        if (b->stack[i].kind == FRAME_STATS_CALL_FN_EXCEPTION) {
            return i;
        }
    }
    return -1;
}

static void
frame_stats_calls_event(frame_stats_calls_build_t *b, const e9k_debug_call_event_t *e)
{
    frame_stats_calls_advance(b, e->cycles);
    switch (e->kind) {
    case E9K_DEBUG_CALL_EVENT_CALL:
        frame_stats_calls_push(b, frame_stats_calls_fnFor(b, e->pc, FRAME_STATS_CALL_FN_ROUTINE, 0),
                               FRAME_STATS_CALL_FN_ROUTINE, e->sp, e->cycles);
        break;
    case E9K_DEBUG_CALL_EVENT_EXCEPTION:
        frame_stats_calls_push(b, frame_stats_calls_fnFor(b, e->pc, FRAME_STATS_CALL_FN_EXCEPTION, e->vector),
                               FRAME_STATS_CALL_FN_EXCEPTION, e->sp, e->cycles);
        break;
    case E9K_DEBUG_CALL_EVENT_RETURN: {
        /* the calls this return leaves: each was made with the stack pointer below where it is now */
        int floor = frame_stats_calls_exceptionLevel(b) + 1;
        int popped = 0;
        while (b->depth > floor && b->stack[b->depth - 1].kind == FRAME_STATS_CALL_FN_ROUTINE &&
               b->stack[b->depth - 1].sp < e->sp) {
            frame_stats_calls_pop(b, e->cycles, 1);
            popped = 1;
        }
        if (!popped && (b->depth == floor || b->stack[b->depth - 1].kind == FRAME_STATS_CALL_FN_IMPLICIT)) {
            /* returned into code called before the capture began: that is what runs now */
            if (b->depth > floor) {
                frame_stats_calls_pop(b, e->cycles, 0);
            }
            frame_stats_calls_push(b, frame_stats_calls_fnFor(b, e->pc, FRAME_STATS_CALL_FN_IMPLICIT, 0),
                                   FRAME_STATS_CALL_FN_IMPLICIT, e->sp, e->cycles);
            b->out->unmatched++;
        }
        break;
    }
    case E9K_DEBUG_CALL_EVENT_RTE: {
        int level = frame_stats_calls_exceptionLevel(b);
        if (level >= 0) {
            while (b->depth > level) {
                frame_stats_calls_pop(b, e->cycles, 1);
            }
        } else {
            /* the capture began inside a handler: what it interrupted runs now */
            while (b->depth > 0) {
                frame_stats_calls_pop(b, e->cycles, 0);
            }
            frame_stats_calls_push(b, frame_stats_calls_fnFor(b, e->pc, FRAME_STATS_CALL_FN_IMPLICIT, 0),
                                   FRAME_STATS_CALL_FN_IMPLICIT, e->sp, e->cycles);
            b->out->unmatched++;
        }
        break;
    }
    default:
        break;
    }
}

static int
frame_stats_calls_fail(char *err, size_t errCap, const char *why)
{
    if (err && errCap) {
        snprintf(err, errCap, "%s", why);
    }
    return 0;
}

int
frame_stats_callsAvailable(void)
{
    return libretro_host_debugHasCallLog();
}

int
frame_stats_captureCalls(uint64_t from, uint64_t to, frame_stats_calls_t *out, char *err, size_t errCap)
{
    memset(out, 0, sizeof(*out));
    if (err && errCap) {
        err[0] = '\0';
    }
    if (to < from || to - from >= FRAME_STATS_CALLS_MAX_FRAMES) {
        return frame_stats_calls_fail(err, errCap, "give at most 50 frames");
    }
    if (!libretro_host_debugHasCallLog()) {
        return frame_stats_calls_fail(err, errCap, "the core has no call log (needs this branch's ami9000)");
    }
    state_buffer_info_t info;
    state_buffer_getInfo(&info);
    uint64_t seekTo = from > info.oldestFrameNo + FRAME_STATS_CALLS_WARMUP ? from - FRAME_STATS_CALLS_WARMUP : from;
    memset(&frame_stats_calls_cap, 0, sizeof(frame_stats_calls_cap));
    frame_stats_calls_cap.from = from;
    frame_stats_calls_cap.to = to;
    frame_stats_calls_cap.seekTo = seekTo;
    frame_stats_replay_hooks_t hooks = { frame_stats_calls_start, frame_stats_calls_frame, frame_stats_calls_finish, NULL,
                                         NULL };
    uint64_t reached = 0;
    char replayErr[160] = "";
    if (!frame_stats_replayFrames(seekTo, to, &hooks, &reached, replayErr, sizeof(replayErr))) {
        free(frame_stats_calls_cap.events);
        frame_stats_calls_cap.events = NULL;
        return frame_stats_calls_fail(err, errCap, replayErr);
    }

    /* the window: from the end of the frame before `from` (where `from` began) to the end of `to` */
    size_t iFrom = (size_t)(from - seekTo), iTo = (size_t)(to - seekTo);
    uint64_t winStart = iFrom > 0 ? frame_stats_calls_cap.frameEnd[iFrom - 1] : frame_stats_calls_cap.startClocks;
    uint64_t winEnd = frame_stats_calls_cap.frameEnd[iTo];
    if (winEnd <= winStart) {
        free(frame_stats_calls_cap.events);
        frame_stats_calls_cap.events = NULL;
        return frame_stats_calls_fail(err, errCap, replayErr[0] ? replayErr : "the replay did not reach those frames");
    }
    amiga_timing_t timing;
    amiga_timing_get(&timing);   /* PAL, NTSC, or a PAL machine switched to 60 Hz */
    int lines = timing.linesPerFrame;
    out->from = from;
    out->to = to;
    out->total = winEnd - winStart;
    out->linesPerFrame = lines;
    out->clocksPerLine = (double)out->total / (double)(to - from + 1) / (double)lines;
    if (out->clocksPerLine < 100.0 || out->clocksPerLine > 400.0) {
        out->clocksPerLine = timing.clocksPerLine;
    }
    out->lineMs = amiga_timing_msForLines(&timing, 1.0) * out->clocksPerLine / timing.clocksPerLine;
    out->events = (uint32_t)frame_stats_calls_cap.count;
    out->dropped = frame_stats_calls_cap.dropped;

    frame_stats_calls_build_t *b = (frame_stats_calls_build_t *)calloc(1, sizeof(*b));
    if (!b) {
        free(frame_stats_calls_cap.events);
        frame_stats_calls_cap.events = NULL;
        return frame_stats_calls_fail(err, errCap, "out of memory");
    }
    b->out = out;
    b->hashCap = 4096;
    b->hashKey = (uint32_t *)malloc((size_t)b->hashCap * sizeof(uint32_t));
    b->hashFn = (int *)malloc((size_t)b->hashCap * sizeof(int));
    for (int i = 0; b->hashFn && i < b->hashCap; ++i) {
        b->hashFn[i] = -1;
    }
    b->winStart = winStart;
    b->winEnd = winEnd;
    b->lineBase = (double)winStart - (double)frame_stats_calls_cap.beamOffset;
    b->last = frame_stats_calls_cap.startClocks;
    /* whatever ran when the replay began, until the events say more */
    uint32_t firstPc = frame_stats_calls_cap.count ? frame_stats_calls_cap.events[0].from : 0;
    frame_stats_calls_push(b, frame_stats_calls_fnFor(b, firstPc, FRAME_STATS_CALL_FN_IMPLICIT, 0), FRAME_STATS_CALL_FN_IMPLICIT,
                           0xFFFFFFFFu, frame_stats_calls_cap.startClocks);
    for (size_t i = 0; b->hashFn && i < frame_stats_calls_cap.count; ++i) {
        const e9k_debug_call_event_t *e = &frame_stats_calls_cap.events[i];
        if (e->cycles > winEnd) {
            break;
        }
        frame_stats_calls_event(b, e);
    }
    frame_stats_calls_advance(b, winEnd);
    while (b->depth > 0) {
        frame_stats_calls_pop(b, winEnd, 0);   /* still running at the end: not counted as a call */
    }
    free(b->hashKey);
    free(b->hashFn);
    free(b);
    free(frame_stats_calls_cap.events);
    frame_stats_calls_cap.events = NULL;
    if (err && errCap) {
        if (out->dropped || frame_stats_calls_cap.full) {
            snprintf(err, errCap, "the call log overflowed (%u events dropped): fewer frames give exact figures", out->dropped);
        } else if (replayErr[0]) {
            snprintf(err, errCap, "%s", replayErr);
        }
    }
    return 1;
}

void
frame_stats_callsFree(frame_stats_calls_t *calls)
{
    if (calls) {
        free(calls->fns);
        free(calls->nodes);
        free(calls->spans);
        memset(calls, 0, sizeof(*calls));
    }
}

static const frame_stats_calls_t *frame_stats_calls_sortSet;

static int
frame_stats_calls_compareInclusive(const void *a, const void *b)
{
    const frame_stats_call_fn_t *x = &frame_stats_calls_sortSet->fns[*(const int *)a];
    const frame_stats_call_fn_t *y = &frame_stats_calls_sortSet->fns[*(const int *)b];
    if (x->inclusive != y->inclusive) {
        return x->inclusive < y->inclusive ? 1 : -1;
    }
    return x->self < y->self ? 1 : (x->self > y->self ? -1 : 0);
}

int
frame_stats_callsByInclusive(const frame_stats_calls_t *calls, int *order, int max)
{
    int n = 0;
    for (int i = 0; i < calls->fnCount; ++i) {
        order[n++] = i;
    }
    frame_stats_calls_sortSet = calls;
    qsort(order, (size_t)n, sizeof(int), frame_stats_calls_compareInclusive);
    return n < max ? n : max;
}

uint64_t
frame_stats_callsInclusiveOf(const frame_stats_calls_t *calls, const char *name, uint32_t *outCalls)
{
    for (int i = 0; i < calls->fnCount; ++i) {
        if (strcmp(calls->fns[i].name, name) == 0) {
            if (outCalls) {
                *outCalls = calls->fns[i].calls;
            }
            return calls->fns[i].inclusive;
        }
    }
    if (outCalls) {
        *outCalls = 0;
    }
    return 0;
}

int
frame_stats_callsResolve(const char *arg, int normal, uint64_t *outFrom, uint64_t *outTo, int *outEpisode, char *err,
                         size_t errCap)
{
    if (!frame_stats_blitsResolve(arg, outFrom, outTo, outEpisode, err, errCap)) {
        return 0;
    }
    int exact = arg && strchr(arg + 1, '-') != NULL;
    if (!exact && *outTo > *outFrom) {
        (*outFrom)++;   /* just the game frame's own video frames, so frames compare like for like */
    }
    if (!normal) {
        return 1;
    }
    /* a normal game frame just before the episode: the newest one that took the usual time */
    uint64_t lo = 0, hi = 0;
    frame_stats_episode_t ep;
    if (!*outEpisode || !frame_stats_range(&lo, &hi) || !frame_stats_getEpisode(lo, hi, *outEpisode, &ep)) {
        return frame_stats_calls_fail(err, errCap, "a normal frame is picked for an episode: give #<n>");
    }
    int usual = frame_stats_usualUpdate(lo, hi);
    uint64_t f = ep.start > lo ? ep.start - 1 : lo;
    for (; f > lo; --f) {
        const frame_stats_record_t *r = frame_stats_get(f);
        if (r && r->flip && r->updateFrames == (unsigned)usual) {
            break;
        }
    }
    if (f <= lo && !(frame_stats_get(lo) && frame_stats_get(lo)->flip)) {
        f = ep.end + 1;
        for (; f < hi; ++f) {
            const frame_stats_record_t *r = frame_stats_get(f);
            if (r && r->flip && r->updateFrames == (unsigned)usual) {
                break;
            }
        }
    }
    if (!frame_stats_gameFrameRange(f, outFrom, outTo)) {
        return frame_stats_calls_fail(err, errCap, "no normal frame near it");
    }
    if (*outTo > *outFrom) {
        (*outFrom)++;
    }
    return 1;
}

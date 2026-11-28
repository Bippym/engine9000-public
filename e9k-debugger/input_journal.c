/*
 * Input journal for time travel (see input_journal.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "input_journal.h"

#include <stdlib.h>
#include <string.h>

#include "libretro_host.h"

#define INPUT_JOURNAL_MAX 262144u   /* E9K_INPUT_JOURNAL_MAX overrides */
#define INPUT_JOURNAL_HELD_MAX 256

typedef struct {
    uint64_t frame;
    uint8_t kind;
    uint8_t pressed;
    uint16_t modifiers;
    unsigned port;
    unsigned id;          /* joypad / mouse button id, or keycode */
    uint32_t character;
    int dx;
    int dy;
} input_journal_event_t;

typedef struct {
    uint8_t kind;
    unsigned port;
    unsigned id;
    uint32_t character;
    uint16_t modifiers;
} input_journal_held_t;

static struct {
    input_journal_event_t *events;
    size_t count;
    size_t cap;
    size_t cursor;        /* events [0, cursor) have taken effect */
    size_t max;
    /* When the log is full its older half is folded into `base`: what was held after those events. */
    input_journal_held_t base[INPUT_JOURNAL_HELD_MAX];
    size_t baseCount;
    int lost;
    uint64_t lostThrough; /* inputs up to this frame can no longer be replayed */
    int seekInexact;      /* the last seek went back further than the log reaches */
    int replaying;        /* applying journal events: do not log them again */
    int replay;           /* replay the recorded inputs after a seek (default off) */
    uint64_t liveCount;   /* live (not replayed) inputs logged so far */
    input_journal_held_t held[INPUT_JOURNAL_HELD_MAX];   /* what is held now */
    size_t heldCount;
} input_journal;

static int
input_journal_sameHeld(const input_journal_held_t *h, uint8_t kind, unsigned port, unsigned id)
{
    return h->kind == kind && h->port == port && h->id == id;
}

/* Track what is held; returns 0 when the event changes nothing (a repeat). */
static int
input_journal_trackHeld(uint8_t kind, unsigned port, unsigned id, int pressed, uint32_t character, uint16_t modifiers)
{
    size_t k = 0;
    while (k < input_journal.heldCount && !input_journal_sameHeld(&input_journal.held[k], kind, port, id)) {
        k++;
    }
    if (pressed) {
        if (k < input_journal.heldCount) {
            return kind == INPUT_JOURNAL_KEY;   /* key repeats still reach the core */
        }
        if (input_journal.heldCount < INPUT_JOURNAL_HELD_MAX) {
            input_journal_held_t *h = &input_journal.held[input_journal.heldCount++];
            h->kind = kind;
            h->port = port;
            h->id = id;
            h->character = character;
            h->modifiers = modifiers;
        }
        return 1;
    }
    if (k == input_journal.heldCount) {
        return kind == INPUT_JOURNAL_KEY;
    }
    input_journal.held[k] = input_journal.held[--input_journal.heldCount];
    return 1;
}

static void
input_journal_releaseJoypads(void)
{
    size_t w = 0;
    for (size_t i = 0; i < input_journal.heldCount; ++i) {
        if (input_journal.held[i].kind != INPUT_JOURNAL_JOYPAD) {
            input_journal.held[w++] = input_journal.held[i];
        }
    }
    input_journal.heldCount = w;
}

/* What is held after `count` events, starting from what `held` holds. */
static size_t
input_journal_fold(input_journal_held_t *held, size_t n, const input_journal_event_t *events, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        const input_journal_event_t *ev = &events[i];
        if (ev->kind == INPUT_JOURNAL_MOUSE_MOTION) {
            continue;
        }
        if (ev->kind == INPUT_JOURNAL_CLEAR) {
            size_t w = 0;
            for (size_t k = 0; k < n; ++k) {
                if (held[k].kind != INPUT_JOURNAL_JOYPAD) {
                    held[w++] = held[k];
                }
            }
            n = w;
            continue;
        }
        size_t k = 0;
        while (k < n && !input_journal_sameHeld(&held[k], ev->kind, ev->port, ev->id)) {
            k++;
        }
        if (ev->pressed && k == n && n < INPUT_JOURNAL_HELD_MAX) {
            held[n].kind = ev->kind;
            held[n].port = ev->port;
            held[n].id = ev->id;
            held[n].character = ev->character;
            held[n].modifiers = ev->modifiers;
            n++;
        } else if (!ev->pressed && k < n) {
            held[k] = held[--n];
        }
    }
    return n;
}

static size_t
input_journal_limit(void)
{
    if (input_journal.max == 0) {
        const char *env = getenv("E9K_INPUT_JOURNAL_MAX");
        unsigned long v = env ? strtoul(env, NULL, 10) : 0;
        input_journal.max = (v >= 2 && v < INPUT_JOURNAL_MAX) ? (size_t)v : INPUT_JOURNAL_MAX;
    }
    return input_journal.max;
}

static void
input_journal_dropOldest(void)
{
    size_t n = (input_journal.count + 1) / 2;
    if (n == 0) {
        return;
    }
    input_journal.baseCount = input_journal_fold(input_journal.base, input_journal.baseCount, input_journal.events, n);
    input_journal.lost = 1;
    input_journal.lostThrough = input_journal.events[n - 1].frame;
    input_journal.count -= n;
    memmove(input_journal.events, input_journal.events + n, input_journal.count * sizeof(*input_journal.events));
    input_journal.cursor = input_journal.count;
}

static void
input_journal_add(const input_journal_event_t *ev)
{
    input_journal.liveCount++;
    if (input_journal.cursor < input_journal.count) {
        input_journal.count = input_journal.cursor;   /* a new input: the recorded future is gone */
    }
    if (input_journal.count >= input_journal_limit()) {
        input_journal_dropOldest();
    }
    if (input_journal.count == input_journal.cap) {
        size_t cap = input_journal.cap ? input_journal.cap * 2 : 1024;
        input_journal_event_t *grown = (input_journal_event_t *)realloc(input_journal.events, cap * sizeof(*grown));
        if (grown) {
            input_journal.events = grown;
            input_journal.cap = cap;
        } else if (input_journal.count) {
            input_journal_dropOldest();
        } else {
            return;
        }
    }
    input_journal.events[input_journal.count++] = *ev;
    input_journal.cursor = input_journal.count;
}

static void
input_journal_log(uint64_t frame, uint8_t kind, unsigned port, unsigned id, int pressed,
                  uint32_t character, uint16_t modifiers, int dx, int dy)
{
    if (input_journal.replaying) {
        return;
    }
    if (kind != INPUT_JOURNAL_MOUSE_MOTION && kind != INPUT_JOURNAL_CLEAR &&
        !input_journal_trackHeld(kind, port, id, pressed, character, modifiers)) {
        return;
    }
    if (kind == INPUT_JOURNAL_CLEAR) {
        input_journal_releaseJoypads();
    }
    input_journal_event_t ev;
    memset(&ev, 0, sizeof(ev));
    ev.frame = frame;
    ev.kind = kind;
    ev.port = port;
    ev.id = id;
    ev.pressed = pressed ? 1 : 0;
    ev.character = character;
    ev.modifiers = modifiers;
    ev.dx = dx;
    ev.dy = dy;
    input_journal_add(&ev);
}

void
input_journal_joypad(uint64_t frame, unsigned port, unsigned id, int pressed)
{
    input_journal_log(frame, INPUT_JOURNAL_JOYPAD, port, id, pressed, 0, 0, 0, 0);
}

void
input_journal_clear(uint64_t frame)
{
    input_journal_log(frame, INPUT_JOURNAL_CLEAR, 0, 0, 0, 0, 0, 0, 0);
}

void
input_journal_key(uint64_t frame, unsigned keycode, uint32_t character, uint16_t modifiers, int pressed)
{
    input_journal_log(frame, INPUT_JOURNAL_KEY, 0, keycode, pressed, character, modifiers, 0, 0);
}

void
input_journal_mouseButton(uint64_t frame, unsigned port, unsigned id, int pressed)
{
    input_journal_log(frame, INPUT_JOURNAL_MOUSE_BUTTON, port, id, pressed, 0, 0, 0, 0);
}

void
input_journal_mouseMotion(uint64_t frame, unsigned port, int dx, int dy)
{
    input_journal_log(frame, INPUT_JOURNAL_MOUSE_MOTION, port, 0, 0, 0, 0, dx, dy);
}

static void
input_journal_apply(uint8_t kind, unsigned port, unsigned id, int pressed, uint32_t character,
                    uint16_t modifiers, int dx, int dy)
{
    input_journal.replaying = 1;
    switch (kind) {
    case INPUT_JOURNAL_JOYPAD:
        libretro_host_setJoypadState(port, id, pressed);
        break;
    case INPUT_JOURNAL_CLEAR:
        libretro_host_clearJoypadState();
        break;
    case INPUT_JOURNAL_KEY:
        libretro_host_sendKeyEvent(id, pressed ? character : 0, modifiers, pressed);
        break;
    case INPUT_JOURNAL_MOUSE_BUTTON:
        libretro_host_setMouseButton(port, id, pressed);
        break;
    default:
        libretro_host_addMouseMotion(port, dx, dy);
        break;
    }
    input_journal.replaying = 0;
}

void
input_journal_replayFrame(uint64_t frame)
{
    if (input_journal.cursor >= input_journal.count) {
        return;
    }
    while (input_journal.cursor < input_journal.count && input_journal.events[input_journal.cursor].frame < frame) {
        input_journal.cursor++;
    }
    while (input_journal.cursor < input_journal.count && input_journal.events[input_journal.cursor].frame == frame) {
        const input_journal_event_t *ev = &input_journal.events[input_journal.cursor++];
        if (ev->kind == INPUT_JOURNAL_CLEAR) {
            input_journal_releaseJoypads();
        } else if (ev->kind != INPUT_JOURNAL_MOUSE_MOTION) {
            (void)input_journal_trackHeld(ev->kind, ev->port, ev->id, ev->pressed, ev->character, ev->modifiers);
        }
        input_journal_apply(ev->kind, ev->port, ev->id, ev->pressed, ev->character, ev->modifiers, ev->dx, ev->dy);
    }
}

int
input_journal_seek(uint64_t frame)
{
    size_t end = input_journal.count;
    while (end > 0 && input_journal.events[end - 1].frame > frame) {
        end--;
    }
    /* what was held at `frame` */
    input_journal_held_t then[INPUT_JOURNAL_HELD_MAX];
    memcpy(then, input_journal.base, input_journal.baseCount * sizeof(then[0]));
    size_t nThen = input_journal_fold(then, input_journal.baseCount, input_journal.events, end);
    /* release what is held now but was not then, press what was held then */
    input_journal_held_t now[INPUT_JOURNAL_HELD_MAX];
    size_t nNow = input_journal.heldCount;
    memcpy(now, input_journal.held, nNow * sizeof(now[0]));
    for (size_t i = 0; i < nNow; ++i) {
        size_t k = 0;
        while (k < nThen && !input_journal_sameHeld(&then[k], now[i].kind, now[i].port, now[i].id)) {
            k++;
        }
        if (k == nThen) {
            input_journal_apply(now[i].kind, now[i].port, now[i].id, 0, 0, now[i].modifiers, 0, 0);
        }
    }
    for (size_t i = 0; i < nThen; ++i) {
        size_t k = 0;
        while (k < nNow && !input_journal_sameHeld(&now[k], then[i].kind, then[i].port, then[i].id)) {
            k++;
        }
        if (k == nNow) {
            input_journal_apply(then[i].kind, then[i].port, then[i].id, 1, then[i].character, then[i].modifiers, 0, 0);
        }
    }
    memcpy(input_journal.held, then, nThen * sizeof(then[0]));
    input_journal.heldCount = nThen;
    if (!input_journal.replay) {
        input_journal.count = end;
    }
    input_journal.cursor = end;
    input_journal.seekInexact = input_journal.lost && frame < input_journal.lostThrough;
    return !input_journal.seekInexact;
}

void
input_journal_setReplay(int enabled)
{
    input_journal.replay = enabled ? 1 : 0;
}

int
input_journal_getReplay(void)
{
    return input_journal.replay ? 1 : 0;
}

void
input_journal_reset(void)
{
    input_journal.count = 0;
    input_journal.cursor = 0;
    input_journal.lost = 0;
    input_journal.lostThrough = 0;
    input_journal.seekInexact = 0;
    memcpy(input_journal.base, input_journal.held, input_journal.heldCount * sizeof(input_journal.base[0]));
    input_journal.baseCount = input_journal.heldCount;
}

void
input_journal_getInfo(input_journal_info_t *out)
{
    if (!out) {
        return;
    }
    out->logged = input_journal.count;
    out->toReplay = input_journal.count - input_journal.cursor;
    out->complete = input_journal.seekInexact ? 0 : 1;
    out->lostThrough = input_journal.lostThrough;
    out->replay = input_journal_getReplay();
}

uint64_t
input_journal_getLiveCount(void)
{
    return input_journal.liveCount;
}

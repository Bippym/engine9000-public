/*
 * The Amiga core's hardware sprites (see libretro_host_amiga_sprites.h). The exports are looked up once per loaded
 * core.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libretro_host_amiga_sprites.h"
#include "libretro_host_internal.h"

typedef void (*libretro_host_amiga_sprites_set_fn_t)(int enabled);
typedef size_t (*libretro_host_amiga_sprites_get_fn_t)(e9k_debug_ami_sprite_frame_t *out, size_t cap);

static void *libretro_host_amiga_sprites_lib;
static libretro_host_amiga_sprites_set_fn_t libretro_host_amiga_sprites_set;
static libretro_host_amiga_sprites_get_fn_t libretro_host_amiga_sprites_get;
static int libretro_host_amiga_sprites_users;
static e9k_debug_ami_sprite_frame_t *libretro_host_amiga_sprites_frame;
static int libretro_host_amiga_sprites_hasFrame;

static void
libretro_host_amiga_sprites_resolve(void)
{
    if (libretro_host_amiga_sprites_lib == libretro_host.lib) {
        return;
    }
    libretro_host_amiga_sprites_lib = libretro_host.lib;
    libretro_host_amiga_sprites_set = NULL;
    libretro_host_amiga_sprites_get = NULL;
    libretro_host_amiga_sprites_hasFrame = 0;
    if (!libretro_host.lib) {
        return;
    }
    libretro_host_amiga_sprites_set = (libretro_host_amiga_sprites_set_fn_t)
        libretro_host_loadSymbol("e9k_debug_amiga_set_sprite_window");
    libretro_host_amiga_sprites_get = (libretro_host_amiga_sprites_get_fn_t)
        libretro_host_loadSymbol("e9k_debug_amiga_get_sprite_frame");
    if (libretro_host_amiga_sprites_set && libretro_host_amiga_sprites_users) {
        libretro_host_amiga_sprites_set(1);
    }
}

bool
libretro_host_amiga_spritesUse(int user, int on)
{
    int before = libretro_host_amiga_sprites_users;
    if (on) {
        libretro_host_amiga_sprites_users |= user;
    } else {
        libretro_host_amiga_sprites_users &= ~user;
    }
    libretro_host_amiga_sprites_resolve();
    if (!libretro_host_amiga_sprites_set || !libretro_host_amiga_sprites_get) {
        return false;
    }
    if (!before != !libretro_host_amiga_sprites_users) {
        libretro_host_amiga_sprites_set(libretro_host_amiga_sprites_users ? 1 : 0);
        libretro_host_amiga_sprites_hasFrame = 0;
    }
    return true;
}

int
libretro_host_amiga_spritesInUse(int user)
{
    return user ? ((libretro_host_amiga_sprites_users & user) ? 1 : 0) : (libretro_host_amiga_sprites_users ? 1 : 0);
}

void
libretro_host_amiga_spritesPoll(void)
{
    if (!libretro_host_amiga_sprites_users) {
        return;
    }
    libretro_host_amiga_sprites_resolve();
    if (!libretro_host_amiga_sprites_get) {
        return;
    }
    if (!libretro_host_amiga_sprites_frame) {
        libretro_host_amiga_sprites_frame = (e9k_debug_ami_sprite_frame_t *)calloc(1, sizeof(*libretro_host_amiga_sprites_frame));
        if (!libretro_host_amiga_sprites_frame) {
            return;
        }
    }
    if (libretro_host_amiga_sprites_get(libretro_host_amiga_sprites_frame, sizeof(*libretro_host_amiga_sprites_frame)) ==
        sizeof(*libretro_host_amiga_sprites_frame)) {
        libretro_host_amiga_sprites_hasFrame = 1;
    }
}

const e9k_debug_ami_sprite_frame_t *
libretro_host_amiga_spritesLast(void)
{
    return libretro_host_amiga_sprites_hasFrame ? libretro_host_amiga_sprites_frame : NULL;
}

const e9k_debug_ami_sprite_t *
libretro_host_amiga_spritesPartner(const e9k_debug_ami_sprite_frame_t *frame, const e9k_debug_ami_sprite_t *s)
{
    if (!frame || !s || !s->attached || !(s->channel & 1) || s->lineCount == 0) {
        return NULL;
    }
    const e9k_debug_ami_sprite_line_t *first = &frame->lines[s->lineFirst];
    const e9k_debug_ami_sprite_t *best = NULL;
    for (uint32_t i = 0; i < frame->count && i < E9K_DEBUG_AMI_SPRITE_MAX; i++) {
        const e9k_debug_ami_sprite_t *e = &frame->sprites[i];
        if (e->channel != s->channel - 1 || e->lineCount == 0) {
            continue;
        }
        uint16_t ev = frame->lines[e->lineFirst].vpos;
        uint16_t el = frame->lines[e->lineFirst + e->lineCount - 1].vpos;
        if (first->vpos >= ev && first->vpos <= el) {
            best = e;
            break;
        }
    }
    return best;
}

static int
libretro_host_amiga_sprites_bit(const uint16_t *words, int x)
{
    return (words[x >> 4] >> (15 - (x & 15))) & 1;
}

int
libretro_host_amiga_spritesPixels(const e9k_debug_ami_sprite_frame_t *frame, const e9k_debug_ami_sprite_t *s,
                                  const e9k_debug_ami_sprite_t *partner, uint8_t *out, size_t cap)
{
    if (!frame || !s || !out) {
        return 0;
    }
    int w = s->width == 64 ? 64 : s->width == 32 ? 32 : 16;
    if (partner && partner->width > w) {
        w = partner->width == 64 ? 64 : 32;
    }
    if ((size_t)w * s->lineCount > cap) {
        return 0;
    }
    for (int y = 0; y < s->lineCount; y++) {
        const e9k_debug_ami_sprite_line_t *line = &frame->lines[s->lineFirst + y];
        const e9k_debug_ami_sprite_line_t *pl = NULL;
        if (partner) {
            for (int k = 0; k < partner->lineCount; k++) {
                if (frame->lines[partner->lineFirst + k].vpos == line->vpos) {
                    pl = &frame->lines[partner->lineFirst + k];
                    break;
                }
            }
        }
        for (int x = 0; x < w; x++) {
            int p = 0;
            if (x < (s->width ? s->width : 16)) {
                p = libretro_host_amiga_sprites_bit(line->a, x) | (libretro_host_amiga_sprites_bit(line->b, x) << 1);
            }
            if (partner) {
                int q = 0;
                if (pl && x < (partner->width ? partner->width : 16)) {
                    q = libretro_host_amiga_sprites_bit(pl->a, x) | (libretro_host_amiga_sprites_bit(pl->b, x) << 1);
                }
                p = (p << 2) | q;
            }
            out[(size_t)y * (size_t)w + (size_t)x] = (uint8_t)p;
        }
    }
    return w;
}

uint32_t
libretro_host_amiga_spritesColor(const e9k_debug_ami_sprite_t *s, int p, int attached)
{
    if (!s || p <= 0) {
        return 0;
    }
    if (attached) {
        return s->colors[p & 15];
    }
    return s->colors[((s->channel >> 1) * 4 + (p & 3)) & 15];
}

const char *
libretro_host_amiga_spritesSourceName(int source)
{
    switch (source) {
        case E9K_DEBUG_AMI_SPRITE_SRC_COPPER: return "copper";
        case E9K_DEBUG_AMI_SPRITE_SRC_CPU: return "CPU";
        default: return "DMA";
    }
}

int
libretro_host_amiga_spritesLineSources(const e9k_debug_ami_sprite_frame_t *frame, const e9k_debug_ami_sprite_t *s)
{
    int mask = 0;
    if (!frame || !s) {
        return 0;
    }
    for (int k = 0; k < s->lineCount; k++) {
        int src = frame->lines[s->lineFirst + k].source;
        if (src >= 0 && src < 8) {
            mask |= 1 << src;
        }
    }
    return mask;
}

void
libretro_host_amiga_spritesSourcesText(int mask, char *out, size_t cap)
{
    static const int order[3] = { E9K_DEBUG_AMI_SPRITE_SRC_COPPER, E9K_DEBUG_AMI_SPRITE_SRC_CPU,
                                  E9K_DEBUG_AMI_SPRITE_SRC_DMA };
    size_t len = 0;
    if (!out || !cap) {
        return;
    }
    out[0] = '\0';
    for (int i = 0; i < 3; i++) {
        if (mask & (1 << order[i])) {
            len += (size_t)snprintf(out + len, len < cap ? cap - len : 0, "%s%s", len ? " + " : "",
                                    libretro_host_amiga_spritesSourceName(order[i]));
        }
    }
}

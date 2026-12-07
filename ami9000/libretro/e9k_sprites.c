/*
 * Hardware sprites for the debugger (see e9k_sprites.h). Off until the debugger asks for it; then each sprite
 * control or data word reaching a channel (sprite DMA, copper, CPU) is noted: control words start a sprite, data
 * words add its lines. At the vertical blank the frame is kept for e9k_debug_amiga_get_sprite_frame.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "e9k_sprites.h"
#include "e9k_debug.h"

#include "libretro.h"

#include <string.h>

#define E9K_DEBUG_EXPORT RETRO_API

int e9k_sprites_on = 0;

static e9k_debug_ami_sprite_frame_t e9k_sprites_work;
static e9k_debug_ami_sprite_frame_t e9k_sprites_ready;
static int e9k_sprites_hasReady = 0;
static uint64_t e9k_sprites_frameNo = 0;

/* per channel: the sprite showing now in work (-1: none), and the last control words seen (they stay across
   frames, for sprites the CPU feeds without new control words) */
static int e9k_sprites_cur[8];
static uint16_t e9k_sprites_pos[8];
static uint16_t e9k_sprites_ctl[8];
static uint32_t e9k_sprites_posAddr[8];
static uint8_t e9k_sprites_posSrc[8];
static int e9k_sprites_lastLine[8];
static uint16_t e9k_sprites_datb[8][4];   /* the last SPRxDATB words: the chip latches them until DATA arms */
static uint8_t e9k_sprites_owner[E9K_DEBUG_AMI_SPRITE_LINES];

static void
e9k_sprites_resetWork(void)
{
    e9k_sprites_work.count = 0;
    e9k_sprites_work.lineCount = 0;
    e9k_sprites_work.dropped = 0;
    for (int i = 0; i < 8; i++) {
        e9k_sprites_cur[i] = -1;
        e9k_sprites_lastLine[i] = -1;
    }
}

static void
e9k_sprites_decode(e9k_debug_ami_sprite_t *s)
{
    uint16_t pos = s->pos;
    uint16_t ctl = s->ctl;
    s->vstart = (uint16_t)((pos >> 8) | ((ctl & 0x04) << 6) | ((ctl & 0x40) << 3));
    s->vstop = (uint16_t)((ctl >> 8) | ((ctl & 0x02) << 7) | ((ctl & 0x20) << 4));
    s->hstart = (uint16_t)(((pos & 0xFF) << 1) | (ctl & 0x01));
    s->hfine = (uint8_t)((ctl >> 3) & 0x03);
    s->attached = (uint8_t)(((s->channel & 1) && (ctl & 0x80)) ? 1 : 0);
}

static e9k_debug_ami_sprite_t *
e9k_sprites_start(int num, int vpos, int source, uint32_t addr)
{
    e9k_debug_ami_sprite_frame_t *f = &e9k_sprites_work;
    if (f->count >= E9K_DEBUG_AMI_SPRITE_MAX) {
        f->dropped++;
        e9k_sprites_cur[num] = -1;
        return NULL;
    }
    e9k_debug_ami_sprite_t *s = &f->sprites[f->count];
    memset(s, 0, sizeof(*s));
    s->channel = (uint8_t)num;
    s->pos = e9k_sprites_pos[num];
    s->ctl = e9k_sprites_ctl[num];
    s->ctlLine = (uint16_t)vpos;
    s->source = (uint8_t)source;
    s->ctlAddr = source == E9K_DEBUG_AMI_SPRITE_SRC_DMA ? addr - 2 : (e9k_sprites_posAddr[num] ? e9k_sprites_posAddr[num] : addr);
    s->lineFirst = (uint16_t)f->lineCount;
    uint16_t bplcon3 = 0, bplcon4 = 0, fmode = 0, dmacon = 0;
    int aga = 0, width = 16;
    custom_e9kSpriteRegs(&bplcon3, &bplcon4, &fmode, &dmacon, &aga, &width);
    s->width = (uint8_t)(width == 32 || width == 64 ? width : 16);
    s->res = (uint8_t)(aga ? ((bplcon3 >> 6) & 3) : 0);
    e9k_sprites_decode(s);
    e9k_sprites_cur[num] = (int)f->count;
    f->count++;
    return s;
}

void
e9k_sprites_ctrl(int num, int isCtl, uint16_t v, int vpos, int source, uint32_t addr)
{
    if (num < 0 || num > 7) {
        return;
    }
    if (!isCtl) {
        e9k_sprites_pos[num] = v;
        e9k_sprites_posAddr[num] = addr;
        e9k_sprites_posSrc[num] = (uint8_t)source;
        /* a new position for a sprite already showing (the copper moving it on the same line) */
        int cur = e9k_sprites_cur[num];
        if (cur >= 0 && e9k_sprites_work.sprites[cur].lineCount == 0) {
            e9k_debug_ami_sprite_t *s = &e9k_sprites_work.sprites[cur];
            s->pos = v;
            e9k_sprites_decode(s);
        }
        return;
    }
    e9k_sprites_ctl[num] = v;
    /* POS and CTL both zero: the end of a DMA sprite list */
    if (e9k_sprites_pos[num] == 0 && v == 0) {
        e9k_sprites_cur[num] = -1;
        return;
    }
    e9k_sprites_start(num, vpos, source, addr);
}

void
e9k_sprites_data(int num, int isB, const uint16_t *words, int width, int vpos, int source, uint32_t addr)
{
    if (num < 0 || num > 7 || !words) {
        return;
    }
    e9k_debug_ami_sprite_frame_t *f = &e9k_sprites_work;
    int n = width >= 64 ? 4 : width >= 32 ? 2 : 1;
    if (isB) {
        for (int i = 0; i < n; i++) {
            e9k_sprites_datb[num][i] = words[i];
        }
    }
    int manual = source != E9K_DEBUG_AMI_SPRITE_SRC_DMA;
    int cur = e9k_sprites_cur[num];
    e9k_debug_ami_sprite_line_t *line = NULL;
    if (cur >= 0) {
        int last = e9k_sprites_lastLine[num];
        if (f->sprites[cur].lineCount > 0 && last >= 0 && e9k_sprites_owner[last] == cur &&
            f->lines[last].vpos == (uint16_t)vpos) {
            line = &f->lines[last];
        }
    }
    if (manual && isB && !line) {
        /* a CPU or copper DATB write only latches; the DATA write after it arms the sprite and makes the line */
        return;
    }
    if (cur < 0) {
        /* data without control words this frame: the CPU or copper feeding the channel by hand */
        if (!e9k_sprites_start(num, vpos, source, addr)) {
            return;
        }
        cur = e9k_sprites_cur[num];
    }
    e9k_debug_ami_sprite_t *s = &f->sprites[cur];
    if (!line) {
        if (f->lineCount >= E9K_DEBUG_AMI_SPRITE_LINES) {
            f->dropped++;
            return;
        }
        /* lines of all channels arrive interleaved; frameEnd groups them by sprite */
        e9k_sprites_owner[f->lineCount] = (uint8_t)cur;
        e9k_sprites_lastLine[num] = (int)f->lineCount;
        line = &f->lines[f->lineCount++];
        memset(line, 0, sizeof(*line));
        line->vpos = (uint16_t)vpos;
        if (s->lineCount == 0) {
            s->dataAddr = addr;
            s->dataSource = (uint8_t)source;
            custom_e9kSpriteColors(num, s->colors);
        }
        s->lineCount++;
    }
    if (width == 32 || width == 64) {
        s->width = (uint8_t)width;
    }
    for (int i = 0; i < n; i++) {
        if (isB) {
            line->b[i] = words[i];
        } else {
            line->a[i] = words[i];
            if (manual && !(line->written & 2)) {
                line->b[i] = e9k_sprites_datb[num][i];   /* DATA arms with the latched DATB */
            }
        }
    }
    line->written |= (uint8_t)(isB ? 2 : 1);
    line->source = (uint8_t)source;
}

void
e9k_sprites_frameEnd(void)
{
    e9k_debug_ami_sprite_frame_t *f = &e9k_sprites_work;
    uint16_t bplcon3 = 0, bplcon4 = 0, fmode = 0, dmacon = 0;
    int aga = 0, width = 16;
    custom_e9kSpriteRegs(&bplcon3, &bplcon4, &fmode, &dmacon, &aga, &width);
    f->bplcon3 = bplcon3;
    f->bplcon4 = bplcon4;
    f->fmode = fmode;
    f->dmacon = dmacon;
    f->aga = (uint8_t)aga;
    f->frameNo = e9k_sprites_frameNo++;
    e9k_debug_ami_sprite_frame_t *r = &e9k_sprites_ready;
    size_t head = offsetof(e9k_debug_ami_sprite_frame_t, sprites);
    memcpy(r, f, head);
    memcpy(r->sprites, f->sprites, f->count * sizeof(f->sprites[0]));
    /* each sprite's lines together, in the order they came */
    uint32_t n = 0;
    for (uint32_t si = 0; si < f->count; si++) {
        r->sprites[si].lineFirst = (uint16_t)n;
        uint16_t got = 0;
        for (uint32_t li = 0; li < f->lineCount && got < f->sprites[si].lineCount; li++) {
            if (e9k_sprites_owner[li] == si) {
                r->lines[n++] = f->lines[li];
                got++;
            }
        }
        r->sprites[si].lineCount = got;
    }
    r->lineCount = n;
    e9k_sprites_hasReady = 1;
    e9k_sprites_resetWork();
}

E9K_DEBUG_EXPORT void
e9k_debug_amiga_set_sprite_window(int enabled)
{
    e9k_sprites_resetWork();
    e9k_sprites_hasReady = 0;
    e9k_sprites_on = enabled ? 1 : 0;
}

/* Copies the last complete frame; returns its size, 0 when there is none (or out is too small). */
E9K_DEBUG_EXPORT size_t
e9k_debug_amiga_get_sprite_frame(e9k_debug_ami_sprite_frame_t *out, size_t cap)
{
    if (!out || cap < sizeof(*out) || !e9k_sprites_on || !e9k_sprites_hasReady) {
        return 0;
    }
    const e9k_debug_ami_sprite_frame_t *r = &e9k_sprites_ready;
    size_t head = offsetof(e9k_debug_ami_sprite_frame_t, sprites);
    memcpy(out, r, head);
    memcpy(out->sprites, r->sprites, r->count * sizeof(r->sprites[0]));
    memcpy(out->lines, r->lines, r->lineCount * sizeof(r->lines[0]));
    return sizeof(*out);
}

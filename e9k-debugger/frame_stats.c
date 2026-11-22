/*
 * Per-frame statistics for finding slowdown (see frame_stats.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "frame_stats.h"

#include <stdlib.h>
#include <string.h>

#include "amiga_logger.h"
#include "e9k-lib.h"
#include "libretro_host.h"
#include "time_travel.h"

#define FRAME_STATS_CAPACITY 32768u   /* about 11 minutes of PAL frames */

/* WinUAE DMA record types (sources/src/include/debug.h) */
#define FRAME_STATS_REC_REFRESH 1
#define FRAME_STATS_REC_CPU 2
#define FRAME_STATS_REC_COPPER 3
#define FRAME_STATS_REC_AUDIO 4
#define FRAME_STATS_REC_BLITTER 5
#define FRAME_STATS_REC_BITPLANE 6
#define FRAME_STATS_REC_SPRITE 7
#define FRAME_STATS_REC_DISK 8

/* Custom register offsets used to spot a new displayed frame. */
#define FRAME_STATS_COP1LCH 0x080
#define FRAME_STATS_COP1LCL 0x082
#define FRAME_STATS_BPL1PTH 0x0E0
#define FRAME_STATS_BPL1PTL 0x0E2

static struct {
    int enabled;
    int dmaForced;            /* we switched the DMA recorder on */
    int dmaPrevMode;
    frame_stats_record_t *ring;
    int32_t lastDmaFrameNumber;
    e9k_debug_ami_dma_debug_frame_info_t lastDmaInfo;

    /* the frame in progress */
    uint32_t customWrites;
    uint32_t copperWrites;
    uint32_t displaySig;
    int haveDisplaySig;

    uint32_t copList;         /* last copper list the CPU set (persists across frames) */
    uint32_t cpuBpl;          /* last bitplane-1 pointer the CPU set */
    uint32_t prevDisplaySig;
    int havePrevDisplaySig;
    uint64_t lastFlipFrame;
    int haveLastFlip;
    uint64_t lastEnded;
    int haveLastEnded;
    uint64_t keepFrame;   /* recorded before a seek: see frame_stats_seeked */
    int haveKeep;
} frame_stats;

static void
frame_stats_resetFrame(void)
{
    frame_stats.customWrites = 0;
    frame_stats.copperWrites = 0;
    frame_stats.displaySig = 0;
    frame_stats.haveDisplaySig = 0;
}

void
frame_stats_clear(void)
{
    if (frame_stats.ring) {
        memset(frame_stats.ring, 0, FRAME_STATS_CAPACITY * sizeof(frame_stats_record_t));
    }
    frame_stats.lastDmaFrameNumber = -1;
    frame_stats.havePrevDisplaySig = 0;
    frame_stats.haveLastFlip = 0;
    frame_stats.haveLastEnded = 0;
    frame_stats.haveKeep = 0;
    frame_stats.copList = 0;
    frame_stats.cpuBpl = 0;
    frame_stats_resetFrame();
}

static void
frame_stats_loadTracking(const frame_stats_record_t *rec)
{
    frame_stats.havePrevDisplaySig = rec ? rec->haveSig : 0;
    frame_stats.prevDisplaySig = rec ? rec->sig : 0;
    frame_stats.copList = rec ? rec->copList : 0;
    frame_stats.cpuBpl = rec ? rec->cpuBpl : 0;
    frame_stats.haveLastFlip = rec ? rec->haveFlip : 0;
    frame_stats.lastFlipFrame = rec ? rec->lastFlipFrame : 0;
}

/* The machine was put back at the end of `frame`: carry on as it stood there. A frame ends a few
 * lines into the next one, so the first writes of frame + 1 (where the copper sets up the display)
 * happened before the state was saved and are not logged again: keep that frame's record. */
static void
frame_stats_seeked(uint64_t frame)
{
    if (!frame_stats.enabled) {
        return;
    }
    const frame_stats_record_t *rec = frame_stats_get(frame);
    frame_stats.keepFrame = frame + 1;
    frame_stats.haveKeep = frame_stats_get(frame + 1) != NULL;
    frame_stats_resetFrame();   /* drops what the frame run to show the picture wrote */
    frame_stats.lastDmaFrameNumber = -1;
    frame_stats.lastEnded = frame;   /* its record is already right */
    frame_stats.haveLastEnded = 1;
    frame_stats_loadTracking(rec);
}

static const time_travel_observer_t frame_stats_observer = { frame_stats_beforeFrame, frame_stats_seeked };

void
frame_stats_setEnabled(int enabled)
{
    int *debugDma = NULL;
    if (enabled && !frame_stats.enabled) {
        if (!frame_stats.ring) {
            frame_stats.ring = (frame_stats_record_t *)calloc(FRAME_STATS_CAPACITY, sizeof(frame_stats_record_t));
            if (!frame_stats.ring) {
                return;
            }
        }
        frame_stats_clear();
        if (libretro_host_amiga_getDmaAddr(&debugDma) && debugDma && *debugDma == 0) {
            frame_stats.dmaPrevMode = *debugDma;
            *debugDma = (int)E9K_DEBUG_AMI_DMA_DEBUG_MODE_COLLECT_ONLY;
            frame_stats.dmaForced = 1;
        }
        /* the custom register write log tells when the game shows a new frame */
        (void)amiga_logger_want(AMIGA_LOGGER_STATS, 1);
        time_travel_setObserver(&frame_stats_observer);
        frame_stats.enabled = 1;
    } else if (!enabled && frame_stats.enabled) {
        if (frame_stats.dmaForced && libretro_host_amiga_getDmaAddr(&debugDma) && debugDma &&
            *debugDma == (int)E9K_DEBUG_AMI_DMA_DEBUG_MODE_COLLECT_ONLY) {
            *debugDma = frame_stats.dmaPrevMode;
        }
        frame_stats.dmaForced = 0;
        (void)amiga_logger_want(AMIGA_LOGGER_STATS, 0);
        time_travel_setObserver(NULL);
        frame_stats.enabled = 0;
    }
}

void
frame_stats_getDmaLayout(int *hpos, int *vpos, uint32_t *records)
{
    *hpos = frame_stats.lastDmaInfo.hposCount;
    *vpos = frame_stats.lastDmaInfo.vposCount;
    *records = frame_stats.lastDmaInfo.recordCount;
}

int
frame_stats_isEnabled(void)
{
    return frame_stats.enabled;
}

void
frame_stats_onCustomLogFrame(const void *entries, size_t count)
{
    if (!frame_stats.enabled || !entries) {
        return;
    }
    /* What the display shows this frame, as one hash: every register write the copper program made
     * (bitplane pointers of double-buffered games, the colours of copper-chunky 3D engines), plus
     * bitplane pointers and copper lists the CPU set directly. It changes when a new frame is shown. */
    const e9k_debug_ami_custom_log_entry_t *e = (const e9k_debug_ami_custom_log_entry_t *)entries;
    uint32_t hash = 2166136261u;
    int any = 0;
    for (size_t i = 0; i < count; ++i) {
        frame_stats.customWrites++;
        uint16_t reg = e[i].reg;
        if (!e[i].sourceIsCopper) {
            /* CPU writes count by the value they leave, not by happening this frame */
            if (reg == FRAME_STATS_COP1LCH) {
                frame_stats.copList = (frame_stats.copList & 0xFFFFu) | ((uint32_t)e[i].value << 16);
            } else if (reg == FRAME_STATS_COP1LCL) {
                frame_stats.copList = (frame_stats.copList & 0xFFFF0000u) | e[i].value;
            } else if (reg == FRAME_STATS_BPL1PTH) {
                frame_stats.cpuBpl = (frame_stats.cpuBpl & 0xFFFFu) | ((uint32_t)e[i].value << 16);
            } else if (reg == FRAME_STATS_BPL1PTL) {
                frame_stats.cpuBpl = (frame_stats.cpuBpl & 0xFFFF0000u) | e[i].value;
            }
            any = 1;
            continue;
        }
        frame_stats.copperWrites++;
        uint32_t word = ((uint32_t)reg << 16) | e[i].value;
        for (int b = 0; b < 4; ++b) {
            hash = (hash ^ ((word >> (b * 8)) & 0xFFu)) * 16777619u;
        }
        any = 1;
    }
    if (any) {
        frame_stats.displaySig = hash ^ (frame_stats.copList * 2654435761u) ^ (frame_stats.cpuBpl * 40503u);
        frame_stats.haveDisplaySig = 1;
    }
}

static frame_stats_record_t *
frame_stats_slot(uint64_t frame)
{
    return frame_stats.ring ? &frame_stats.ring[frame % FRAME_STATS_CAPACITY] : NULL;
}

static void
frame_stats_countDma(frame_stats_record_t *rec)
{
    const e9k_debug_ami_dma_debug_frame_view_t *view =
        libretro_host_amiga_getDmaDebugFrameView(E9K_DEBUG_AMI_DMA_DEBUG_FRAME_LATEST_COMPLETE);
    if (!view || !view->records || view->info.recordCount == 0 || view->info.frameNumber < 0 ||
        view->info.frameNumber == frame_stats.lastDmaFrameNumber) {
        return;
    }
    frame_stats.lastDmaFrameNumber = view->info.frameNumber;
    frame_stats.lastDmaInfo = view->info;
    int stride = view->info.hposCount > 0 ? view->info.hposCount : 288;
    size_t rows = view->info.recordCount / (size_t)stride;
    int rasterLines = 0;   /* the buffer has room for more lines than a frame has */
    if (view->info.vposCount > 0 && (size_t)view->info.vposCount < rows) {
        rows = (size_t)view->info.vposCount;
    }
    if (libretro_host_amiga_getRasterLineCount(&rasterLines) && rasterLines > 0 && (size_t)rasterLines < rows) {
        rows = (size_t)rasterLines;
    }
    for (size_t row = 0; row < rows; ++row) {
        const e9k_debug_ami_dma_debug_raw_record_t *line = &view->records[row * (size_t)stride];
        for (int x = 0; x < stride; ++x) {
            const e9k_debug_ami_dma_debug_raw_record_t *r = &line[x];
            if (r->end) {
                break;
            }
            int owner = FRAME_STATS_IDLE;
            if (r->reg != 0xffffu) {
                switch (r->type) {
                case FRAME_STATS_REC_CPU: owner = FRAME_STATS_CPU; break;
                case FRAME_STATS_REC_COPPER: owner = FRAME_STATS_COPPER; break;
                case FRAME_STATS_REC_AUDIO: owner = FRAME_STATS_AUDIO; break;
                case FRAME_STATS_REC_BLITTER: owner = FRAME_STATS_BLITTER; break;
                case FRAME_STATS_REC_BITPLANE: owner = FRAME_STATS_BITPLANE; break;
                case FRAME_STATS_REC_SPRITE: owner = FRAME_STATS_SPRITE; break;
                case FRAME_STATS_REC_DISK: owner = FRAME_STATS_DISK; break;
                default: owner = FRAME_STATS_OTHER; break;
                }
            } else if (r->type != 0) {
                owner = FRAME_STATS_OTHER;
            }
            rec->slots[owner]++;
            rec->slotTotal++;
        }
    }
}

void
frame_stats_beforeFrame(uint64_t frame)
{
    if (!frame_stats.enabled || frame == 0) {
        return;
    }
    uint64_t ended = frame - 1;   /* the frame that just finished */
    if (frame_stats.haveLastEnded && ended == frame_stats.lastEnded) {
        return;   /* resuming part-way through a frame, or just after a seek: nothing has ended */
    }
    frame_stats.lastEnded = ended;
    frame_stats.haveLastEnded = 1;
    frame_stats_record_t *rec = frame_stats_slot(ended);
    if (!rec) {
        return;
    }
    if (frame_stats.haveKeep) {
        frame_stats.haveKeep = 0;
        if (ended == frame_stats.keepFrame && rec->valid && rec->frame == ended) {
            frame_stats_loadTracking(rec);
            frame_stats_resetFrame();
            return;
        }
    }
    memset(rec, 0, sizeof(*rec));
    rec->frame = ended;
    rec->valid = 1;
    rec->customWrites = frame_stats.customWrites;
    rec->copperWrites = frame_stats.copperWrites;
    frame_stats_countDma(rec);
    if (frame_stats.haveDisplaySig) {
        if (frame_stats.havePrevDisplaySig && frame_stats.displaySig != frame_stats.prevDisplaySig) {
            rec->flip = 1;
            if (frame_stats.haveLastFlip && ended > frame_stats.lastFlipFrame) {
                uint64_t took = ended - frame_stats.lastFlipFrame;
                rec->updateFrames = (uint8_t)(took > 255 ? 255 : took);
            }
            frame_stats.lastFlipFrame = ended;
            frame_stats.haveLastFlip = 1;
        }
        frame_stats.prevDisplaySig = frame_stats.displaySig;
        frame_stats.havePrevDisplaySig = 1;
    }
    rec->haveSig = (uint8_t)frame_stats.havePrevDisplaySig;
    rec->sig = frame_stats.prevDisplaySig;
    rec->copList = frame_stats.copList;
    rec->cpuBpl = frame_stats.cpuBpl;
    rec->haveFlip = (uint8_t)frame_stats.haveLastFlip;
    rec->lastFlipFrame = frame_stats.lastFlipFrame;
    frame_stats_resetFrame();
}

const frame_stats_record_t *
frame_stats_get(uint64_t frame)
{
    frame_stats_record_t *rec = frame_stats_slot(frame);
    if (!rec || !rec->valid || rec->frame != frame) {
        return NULL;
    }
    return rec;
}

int
frame_stats_range(uint64_t *oldest, uint64_t *newest)
{
    int found = 0;
    uint64_t lo = 0, hi = 0;
    if (!frame_stats.ring) {
        return 0;
    }
    for (size_t i = 0; i < FRAME_STATS_CAPACITY; ++i) {
        const frame_stats_record_t *r = &frame_stats.ring[i];
        if (!r->valid) {
            continue;
        }
        if (!found || r->frame < lo) {
            lo = r->frame;
        }
        if (!found || r->frame > hi) {
            hi = r->frame;
        }
        found = 1;
    }
    if (found) {
        if (oldest) {
            *oldest = lo;
        }
        if (newest) {
            *newest = hi;
        }
    }
    return found;
}

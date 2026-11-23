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

#define FRAME_STATS_DEFAULT_CAPACITY 32768u   /* about 11 minutes of PAL frames, about 3 MB */
#define FRAME_STATS_MAX_CAPACITY (4u * 1024u * 1024u)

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
#define FRAME_STATS_BPL1DAT 0x110

/* A new picture from double buffering moves where the display fetches bitplane 1 by a whole buffer;
 * scrolling moves it by much less. */
#define FRAME_STATS_BUFFER_JUMP 4096u
/* A game that swapped bitplane buffers this recently is judged by them; else by the copper hash
 * (copper-chunky engines never move the bitplanes). */
#define FRAME_STATS_BPL_MEMORY 100u

static struct {
    int enabled;
    int paused;               /* on, but not recording (the records stay) */
    int dmaForced;            /* we switched the DMA recorder on */
    int dmaPrevMode;
    frame_stats_record_t *ring;
    size_t capacity;          /* records in the ring (0: the default) */
    /* the recorded range, kept up to date as records are written */
    uint64_t lo, hi;
    int haveRange;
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
    uint32_t prevBpl;         /* bitplane-1 start of the last frame that showed bitplanes */
    int havePrevBpl;
    uint64_t lastBplFlip;     /* last frame whose bitplane-1 start jumped a buffer */
    int haveBplFlip;
    uint64_t lastEnded;
    int haveLastEnded;
    uint64_t keepFrame;   /* recorded before a seek: see frame_stats_seeked */
    int haveKeep;
} frame_stats;

size_t
frame_stats_getCapacity(void)
{
    return frame_stats.capacity ? frame_stats.capacity : FRAME_STATS_DEFAULT_CAPACITY;
}

size_t
frame_stats_recordBytes(void)
{
    return sizeof(frame_stats_record_t);
}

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
        memset(frame_stats.ring, 0, frame_stats_getCapacity() * sizeof(frame_stats_record_t));
    }
    frame_stats.haveRange = 0;
    frame_stats.lastDmaFrameNumber = -1;
    frame_stats.havePrevDisplaySig = 0;
    frame_stats.haveLastFlip = 0;
    frame_stats.havePrevBpl = 0;
    frame_stats.haveBplFlip = 0;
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
    frame_stats.havePrevBpl = rec ? rec->havePrevBpl : 0;
    frame_stats.prevBpl = rec ? rec->prevBpl : 0;
    frame_stats.haveBplFlip = rec ? rec->haveBplFlip : 0;
    frame_stats.lastBplFlip = rec ? rec->lastBplFlip : 0;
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

/* Hook into the core (DMA recorder, register log, time travel) or let go; the records stay. */
static void
frame_stats_attach(int on)
{
    int *debugDma = NULL;
    if (on) {
        if (libretro_host_amiga_getDmaAddr(&debugDma) && debugDma && *debugDma == 0) {
            frame_stats.dmaPrevMode = *debugDma;
            *debugDma = (int)E9K_DEBUG_AMI_DMA_DEBUG_MODE_COLLECT_ONLY;
            frame_stats.dmaForced = 1;
        }
        /* the custom register write log tells when the game shows a new frame */
        (void)amiga_logger_want(AMIGA_LOGGER_STATS, 1);
        time_travel_setObserver(&frame_stats_observer);
    } else {
        if (frame_stats.dmaForced && libretro_host_amiga_getDmaAddr(&debugDma) && debugDma &&
            *debugDma == (int)E9K_DEBUG_AMI_DMA_DEBUG_MODE_COLLECT_ONLY) {
            *debugDma = frame_stats.dmaPrevMode;
        }
        frame_stats.dmaForced = 0;
        (void)amiga_logger_want(AMIGA_LOGGER_STATS, 0);
        time_travel_setObserver(NULL);
    }
}

void
frame_stats_setEnabled(int enabled)
{
    if (enabled && !frame_stats.enabled) {
        if (!frame_stats.ring) {
            frame_stats.ring = (frame_stats_record_t *)calloc(frame_stats_getCapacity(), sizeof(frame_stats_record_t));
            if (!frame_stats.ring) {
                return;
            }
        }
        frame_stats_clear();
        frame_stats_attach(1);
        frame_stats.enabled = 1;
        frame_stats.paused = 0;
    } else if (!enabled && frame_stats.enabled) {
        if (!frame_stats.paused) {
            frame_stats_attach(0);
        }
        frame_stats.enabled = 0;
        frame_stats.paused = 0;
    }
}

void
frame_stats_setRecording(int recording)
{
    if (!frame_stats.enabled) {
        if (!recording) {
            return;
        }
        frame_stats_setEnabled(1);
    } else if (recording && frame_stats.paused) {
        frame_stats_clear();
        frame_stats_attach(1);
        frame_stats.paused = 0;
    } else if (!recording && !frame_stats.paused) {
        frame_stats_attach(0);
        frame_stats.paused = 1;
        return;
    } else {
        return;
    }
    /* a fresh recording: the history (and its inputs) start here too */
    time_travel_clearHistory();
}

int
frame_stats_isRecording(void)
{
    return frame_stats.enabled && !frame_stats.paused;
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
    if (!frame_stats.enabled || frame_stats.paused || !entries) {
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
    return frame_stats.ring ? &frame_stats.ring[frame % frame_stats_getCapacity()] : NULL;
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
            if (owner == FRAME_STATS_BITPLANE && r->reg == FRAME_STATS_BPL1DAT) {
                if (!rec->haveBpl) {
                    rec->bplFirst = r->addr;
                    rec->haveBpl = 1;
                }
                rec->bplLast = r->addr;
            }
        }
    }
}

/* Keep lo/hi current without scanning the ring: a record for `frame` was written, replacing one
 * for `evictedFrame` if `evicted`. */
static void
frame_stats_noteWritten(uint64_t frame, int evicted, uint64_t evictedFrame)
{
    if (!frame_stats.haveRange) {
        frame_stats.lo = frame_stats.hi = frame;
        frame_stats.haveRange = 1;
        return;
    }
    if (frame > frame_stats.hi) {
        frame_stats.hi = frame;
    }
    if (frame < frame_stats.lo) {
        frame_stats.lo = frame;
    }
    if (evicted && evictedFrame == frame_stats.lo) {
        uint64_t f = evictedFrame + 1;
        while (f < frame_stats.hi && !frame_stats_get(f)) {
            f++;
        }
        frame_stats.lo = f;
    }
}

void
frame_stats_beforeFrame(uint64_t frame)
{
    if (!frame_stats.enabled || frame_stats.paused || frame == 0) {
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
    int evicted = rec->valid && rec->frame != ended;
    uint64_t evictedFrame = rec->frame;
    memset(rec, 0, sizeof(*rec));
    rec->frame = ended;
    rec->valid = 1;
    frame_stats_noteWritten(ended, evicted, evictedFrame);
    rec->customWrites = frame_stats.customWrites;
    rec->copperWrites = frame_stats.copperWrites;
    frame_stats_countDma(rec);
    /* a new game frame: the displayed bitplane buffer changed, or (for games that never swap
     * bitplanes) what the copper set up for the display changed */
    int hashFlip = frame_stats.haveDisplaySig && frame_stats.havePrevDisplaySig &&
                   frame_stats.displaySig != frame_stats.prevDisplaySig;
    if (frame_stats.haveDisplaySig) {
        frame_stats.prevDisplaySig = frame_stats.displaySig;
        frame_stats.havePrevDisplaySig = 1;
    }
    int bplFlip = 0;
    if (rec->haveBpl) {
        if (frame_stats.havePrevBpl) {
            uint32_t d = rec->bplFirst > frame_stats.prevBpl ? rec->bplFirst - frame_stats.prevBpl
                                                             : frame_stats.prevBpl - rec->bplFirst;
            if (d >= FRAME_STATS_BUFFER_JUMP) {
                bplFlip = 1;
                frame_stats.lastBplFlip = ended;
                frame_stats.haveBplFlip = 1;
            }
        }
        frame_stats.prevBpl = rec->bplFirst;
        frame_stats.havePrevBpl = 1;
    }
    rec->byBitplanes = (uint8_t)(frame_stats.haveBplFlip && ended - frame_stats.lastBplFlip <= FRAME_STATS_BPL_MEMORY);
    if (rec->byBitplanes ? bplFlip : hashFlip) {
        rec->flip = 1;
        if (frame_stats.haveLastFlip && ended > frame_stats.lastFlipFrame) {
            uint64_t took = ended - frame_stats.lastFlipFrame;
            rec->updateFrames = (uint8_t)(took > 255 ? 255 : took);
        }
        frame_stats.lastFlipFrame = ended;
        frame_stats.haveLastFlip = 1;
    }
    rec->havePrevBpl = (uint8_t)frame_stats.havePrevBpl;
    rec->prevBpl = frame_stats.prevBpl;
    rec->haveBplFlip = (uint8_t)frame_stats.haveBplFlip;
    rec->lastBplFlip = frame_stats.lastBplFlip;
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
    if (!frame_stats.ring || !frame_stats.haveRange) {
        return 0;
    }
    if (oldest) {
        *oldest = frame_stats.lo;
    }
    if (newest) {
        *newest = frame_stats.hi;
    }
    return 1;
}

int
frame_stats_setCapacity(size_t frames)
{
    if (frames < 256) {
        frames = 256;
    }
    if (frames > FRAME_STATS_MAX_CAPACITY) {
        frames = FRAME_STATS_MAX_CAPACITY;
    }
    if (frames == frame_stats_getCapacity() && frame_stats.ring) {
        return 1;
    }
    if (frame_stats.ring) {
        frame_stats_record_t *ring = (frame_stats_record_t *)calloc(frames, sizeof(frame_stats_record_t));
        if (!ring) {
            return 0;
        }
        free(frame_stats.ring);
        frame_stats.ring = ring;
    }
    frame_stats.capacity = frames;
    frame_stats_clear();
    return 1;
}

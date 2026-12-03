/*
 * Blit list (see frame_stats_blits.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "frame_stats_blits.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "amiga_logger.h"
#include "amiga_timing.h"
#include "e9k-lib.h"
#include "frame_stats.h"
#include "frame_stats_episodes.h"
#include "frame_stats_profile.h"
#include "debugger.h"
#include "machine.h"
#include "libretro_host.h"
#include "module.h"
#include "state_buffer.h"

/* Frames replayed before the listed ones: the DMA recorder and the register shadow settle, and a blit
 * still running when the listed frames start is known. */
#define FRAME_STATS_BLITS_WARMUP 2u
/* The register log keeps at most this many blit starts a frame (a frame has room for a few thousand). */
#define FRAME_STATS_BLITS_MAX_STARTS 8192u
#define FRAME_STATS_BLITS_MAX_LIST 65536u

/* WinUAE DMA record type of a blitter cycle */
#define FRAME_STATS_BLITS_REC_BLITTER 5

/* Blitter registers (custom register offsets) */
#define FRAME_STATS_BLITS_FIRST 0x040
#define FRAME_STATS_BLITS_LAST 0x066
#define FRAME_STATS_BLITS_BLTCON0 0x040
#define FRAME_STATS_BLITS_BLTCON1 0x042
#define FRAME_STATS_BLITS_BLTAFWM 0x044
#define FRAME_STATS_BLITS_BLTALWM 0x046
#define FRAME_STATS_BLITS_BLTCPTH 0x048
#define FRAME_STATS_BLITS_BLTBPTH 0x04C
#define FRAME_STATS_BLITS_BLTAPTH 0x050
#define FRAME_STATS_BLITS_BLTDPTH 0x054
#define FRAME_STATS_BLITS_BLTSIZE 0x058
#define FRAME_STATS_BLITS_BLTCON0L 0x05A
#define FRAME_STATS_BLITS_BLTSIZV 0x05C
#define FRAME_STATS_BLITS_BLTSIZH 0x05E
#define FRAME_STATS_BLITS_BLTCMOD 0x060
#define FRAME_STATS_BLITS_BLTBMOD 0x062
#define FRAME_STATS_BLITS_BLTAMOD 0x064
#define FRAME_STATS_BLITS_BLTDMOD 0x066
#define FRAME_STATS_BLITS_COP1LCH 0x080
#define FRAME_STATS_BLITS_COP1LCL 0x082
#define FRAME_STATS_BLITS_BPL1PTH 0x0E0
#define FRAME_STATS_BLITS_BPL1PTL 0x0E2
#define FRAME_STATS_BLITS_INTREQ 0x09C
#define FRAME_STATS_BLITS_MAX_MARKS 65536u
#define FRAME_STATS_BLITS_MAX_REGS 64

#define FRAME_STATS_BLITS_REG(off) (((off) - FRAME_STATS_BLITS_FIRST) >> 1)

static struct {
    int active;
    uint64_t from, to;
    uint16_t reg[FRAME_STATS_BLITS_REG(FRAME_STATS_BLITS_LAST) + 1];   /* blitter registers as last written */

    /* blits started in the frame in progress (the log arrives at the frame's end, the DMA records after it) */
    frame_stats_blit_t *starts;
    size_t startCount;
    int startOverflow;
    uint16_t frameSwapLine;

    frame_stats_blit_t *list;
    size_t count, cap;
    long current;                 /* the blit the blitter is working on (index in list), -1 none */
    uint32_t slotsAfterLast;      /* lines seen since the current blit's last DMA cycle */
    int32_t lastDmaFrameNumber;
    uint32_t dmaSlots, carriedSlots, dmaFrames;
    uint16_t swapLine[FRAME_STATS_BLITS_MAX_FRAMES];
    int dmaForced, dmaPrevMode;
    int listFull;

    /* phase markers: from the log (positions exact) for the frame in progress, and the capture's list */
    frame_stats_mark_t *frameMarks;
    size_t frameMarkCount;
    frame_stats_mark_t *marks;
    size_t markCount, markCap;
    int marksFull;
    uint32_t pcMarkers[FRAME_STATS_MAX_PC_MARKERS];
    int pcMarkerCount;
    uint8_t pcAdded[FRAME_STATS_MAX_PC_MARKERS];   /* breakpoints this capture set (the user's stay) */
    uint64_t frameStartClocks;    /* the cycle counter (colour clocks) when the frame in progress began */
    uint64_t clockSum;            /* frame lengths, to measure colour clocks a line */
    uint32_t clockFrames;
} frame_stats_blits;

/* ------------------------------------------------------------------------ */
/* what a blit is                                                           */

uint32_t
frame_stats_blitWords(const frame_stats_blit_t *b)
{
    return (uint32_t)b->width * (uint32_t)b->height;
}

void
frame_stats_blitChannels(const frame_stats_blit_t *b, char *out, size_t cap)
{
    if (!out || cap < 8) {
        return;
    }
    int n = 0;
    out[n++] = (b->con0 & 0x0800u) ? 'A' : '-';
    out[n++] = (b->con0 & 0x0400u) ? 'B' : '-';
    out[n++] = (b->con0 & 0x0200u) ? 'C' : '-';
    out[n++] = (b->con0 & 0x0100u) ? 'D' : '-';
    if (b->con1 & 1u) {
        out[n++] = 'L';
    } else if (b->con1 & 0x0018u) {
        out[n++] = 'F';
    }
    out[n] = '\0';
}

void
frame_stats_blitWho(uint32_t pc, int copper, char *out, size_t cap)
{
    if (copper) {
        snprintf(out, cap, "copper $%06X", (unsigned)(pc & 0x00FFFFFFu));
        return;
    }
    char desc[160];
    if (module_describeAddrEx(pc & 0x00FFFFFFu, desc, (int)sizeof(desc), NULL)) {
        snprintf(out, cap, "%s", desc);
    } else {
        snprintf(out, cap, "$%06X", (unsigned)(pc & 0x00FFFFFFu));
    }
}

/* ------------------------------------------------------------------------ */
/* capture                                                                  */

static uint32_t
frame_stats_blits_ptr(int hiReg)
{
    return (((uint32_t)frame_stats_blits.reg[FRAME_STATS_BLITS_REG(hiReg)] << 16) |
            frame_stats_blits.reg[FRAME_STATS_BLITS_REG(hiReg + 2)]) & 0x00FFFFFEu;
}

static void
frame_stats_blits_snapshot(frame_stats_blit_t *b, const e9k_debug_ami_custom_log_entry_t *e, uint32_t width,
                           uint32_t height)
{
    memset(b, 0, sizeof(*b));
    b->copper = e->sourceIsCopper ? 1 : 0;
    b->pc = e->sourceAddr & (b->copper ? 0x00FFFFFEu : 0x00FFFFFFu);
    b->line = e->vpos;
    b->hpos = e->hpos;
    b->width = (uint16_t)width;
    b->height = (uint16_t)(height > 0xFFFFu ? 0xFFFFu : height);
    b->con0 = frame_stats_blits.reg[FRAME_STATS_BLITS_REG(FRAME_STATS_BLITS_BLTCON0)];
    b->con1 = frame_stats_blits.reg[FRAME_STATS_BLITS_REG(FRAME_STATS_BLITS_BLTCON1)];
    b->afwm = frame_stats_blits.reg[FRAME_STATS_BLITS_REG(FRAME_STATS_BLITS_BLTAFWM)];
    b->alwm = frame_stats_blits.reg[FRAME_STATS_BLITS_REG(FRAME_STATS_BLITS_BLTALWM)];
    b->pt[0] = frame_stats_blits_ptr(FRAME_STATS_BLITS_BLTAPTH);
    b->pt[1] = frame_stats_blits_ptr(FRAME_STATS_BLITS_BLTBPTH);
    b->pt[2] = frame_stats_blits_ptr(FRAME_STATS_BLITS_BLTCPTH);
    b->pt[3] = frame_stats_blits_ptr(FRAME_STATS_BLITS_BLTDPTH);
    b->mod[0] = (int16_t)(frame_stats_blits.reg[FRAME_STATS_BLITS_REG(FRAME_STATS_BLITS_BLTAMOD)] & 0xFFFEu);
    b->mod[1] = (int16_t)(frame_stats_blits.reg[FRAME_STATS_BLITS_REG(FRAME_STATS_BLITS_BLTBMOD)] & 0xFFFEu);
    b->mod[2] = (int16_t)(frame_stats_blits.reg[FRAME_STATS_BLITS_REG(FRAME_STATS_BLITS_BLTCMOD)] & 0xFFFEu);
    b->mod[3] = (int16_t)(frame_stats_blits.reg[FRAME_STATS_BLITS_REG(FRAME_STATS_BLITS_BLTDMOD)] & 0xFFFEu);
}

static void
frame_stats_blits_addStart(const e9k_debug_ami_custom_log_entry_t *e, uint32_t width, uint32_t height)
{
    if (frame_stats_blits.startCount >= FRAME_STATS_BLITS_MAX_STARTS) {
        frame_stats_blits.startOverflow = 1;
        return;
    }
    frame_stats_blits_snapshot(&frame_stats_blits.starts[frame_stats_blits.startCount++], e, width, height);
}

void
frame_stats_blits_onCustomLogFrame(const void *entries, size_t count)
{
    if (!frame_stats_blits.active || !entries) {
        return;
    }
    const e9k_debug_ami_custom_log_entry_t *e = (const e9k_debug_ami_custom_log_entry_t *)entries;
    for (size_t i = 0; i < count; ++i) {
        uint16_t reg = e[i].reg;
        if (reg >= FRAME_STATS_BLITS_FIRST && reg <= FRAME_STATS_BLITS_LAST) {
            if (reg == FRAME_STATS_BLITS_BLTSIZE) {
                uint32_t h = (uint32_t)(e[i].value >> 6), w = (uint32_t)(e[i].value & 63u);
                frame_stats_blits_addStart(&e[i], w ? w : 64u, h ? h : 1024u);
            } else if (reg == FRAME_STATS_BLITS_BLTSIZH) {
                uint32_t w = (uint32_t)(e[i].value & 0x7FFu);
                uint32_t h = frame_stats_blits.reg[FRAME_STATS_BLITS_REG(FRAME_STATS_BLITS_BLTSIZV)] & 0x7FFFu;
                frame_stats_blits_addStart(&e[i], w ? w : 2048u, h ? h : 32768u);
            } else if (reg == FRAME_STATS_BLITS_BLTCON0L) {
                uint16_t *con0 = &frame_stats_blits.reg[FRAME_STATS_BLITS_REG(FRAME_STATS_BLITS_BLTCON0)];
                *con0 = (uint16_t)((*con0 & 0xFF00u) | (e[i].value & 0x00FFu));
            } else {
                frame_stats_blits.reg[FRAME_STATS_BLITS_REG(reg)] = e[i].value;
            }
        } else if (!e[i].sourceIsCopper && (reg == FRAME_STATS_BLITS_COP1LCH || reg == FRAME_STATS_BLITS_COP1LCL ||
                                            reg == FRAME_STATS_BLITS_BPL1PTH || reg == FRAME_STATS_BLITS_BPL1PTL)) {
            frame_stats_blits.frameSwapLine = e[i].vpos;
        } else if (!e[i].sourceIsCopper && (reg == FRAME_STATS_MARK_REG ||
                                            (reg == FRAME_STATS_BLITS_INTREQ && !(e[i].value & 0x8000u) && (e[i].value & 0x3FFFu)))) {
            if (frame_stats_blits.frameMarkCount < FRAME_STATS_BLITS_MAX_STARTS) {
                frame_stats_mark_t *m = &frame_stats_blits.frameMarks[frame_stats_blits.frameMarkCount++];
                memset(m, 0, sizeof(*m));
                m->kind = reg == FRAME_STATS_MARK_REG ? FRAME_STATS_MARK_WRITE : FRAME_STATS_MARK_INT;
                m->id = reg == FRAME_STATS_MARK_REG ? e[i].value : (uint16_t)(e[i].value & 0x3FFFu);
                m->line = e[i].vpos;
                m->hpos = e[i].hpos;
                m->exact = 1;
                m->pc = e[i].sourceAddr & 0x00FFFFFFu;
            }
        }
    }
}

static void
frame_stats_blits_addMark(const frame_stats_mark_t *m)
{
    if (frame_stats_blits.markCount >= frame_stats_blits.markCap) {
        if (frame_stats_blits.markCap >= FRAME_STATS_BLITS_MAX_MARKS) {
            frame_stats_blits.marksFull = 1;
            return;
        }
        size_t cap = frame_stats_blits.markCap ? frame_stats_blits.markCap * 2 : 256;
        frame_stats_mark_t *grown = (frame_stats_mark_t *)realloc(frame_stats_blits.marks, cap * sizeof(*grown));
        if (!grown) {
            frame_stats_blits.marksFull = 1;
            return;
        }
        frame_stats_blits.marks = grown;
        frame_stats_blits.markCap = cap;
    }
    frame_stats_blits.marks[frame_stats_blits.markCount++] = *m;
}

void
frame_stats_blits_setPcMarkers(const uint32_t *pcs, int count)
{
    if (count < 0) {
        count = 0;
    }
    if (count > FRAME_STATS_MAX_PC_MARKERS) {
        count = FRAME_STATS_MAX_PC_MARKERS;
    }
    for (int i = 0; i < count; ++i) {
        frame_stats_blits.pcMarkers[i] = pcs[i] & 0x00FFFFFFu;
    }
    frame_stats_blits.pcMarkerCount = count;
}

static int
frame_stats_blits_readPc(uint32_t *outPc)
{
    e9k_debug_processor_reg_t regs[FRAME_STATS_BLITS_MAX_REGS];
    size_t count = 0;
    if (!libretro_host_debugReadProcessorRegs(0, regs, FRAME_STATS_BLITS_MAX_REGS, &count)) {
        return 0;
    }
    for (size_t i = 0; i < count; ++i) {
        if ((regs[i].name[0] == 'P' || regs[i].name[0] == 'p') && (regs[i].name[1] == 'C' || regs[i].name[1] == 'c') &&
            regs[i].name[2] == '\0') {
            *outPc = (uint32_t)regs[i].value & 0x00FFFFFFu;
            return 1;
        }
    }
    return 0;
}

static int
frame_stats_blits_slotUsed(const e9k_debug_ami_dma_debug_raw_record_t *r)
{
    return !r->end && (r->type != 0 || r->reg != 0xffffu || r->evt != 0);
}

static int
frame_stats_blits_rowTouched(const e9k_debug_ami_dma_debug_raw_record_t *row, int stride)
{
    int n = stride < 24 ? stride : 24;   /* every line starts with refresh slots */
    for (int x = 0; x < n; ++x) {
        if (frame_stats_blits_slotUsed(&row[x])) {
            return 1;
        }
    }
    return 0;
}

/* Where the beam is now (paused part-way through a frame): the last slot the DMA recorder has filled in
 * the frame it is recording. Returns 0 when it cannot tell. */
int
frame_stats_beamNow(uint16_t *outLine, uint16_t *outHpos)
{
    const e9k_debug_ami_dma_debug_frame_view_t *view =
        libretro_host_amiga_getDmaDebugFrameView(E9K_DEBUG_AMI_DMA_DEBUG_FRAME_ACTIVE);
    if (!view || !view->records || view->info.recordCount == 0) {
        return 0;
    }
    int stride = view->info.hposCount > 0 ? view->info.hposCount : 288;
    long rows = (long)(view->info.recordCount / (size_t)stride);
    int rasterLines = 0;
    if (libretro_host_amiga_getRasterLineCount(&rasterLines) && rasterLines > 0 && rasterLines + 2 < rows) {
        rows = rasterLines + 2;
    }
    if (rows <= 0 || !frame_stats_blits_rowTouched(view->records, stride)) {
        return 0;
    }
    long lo = 0, hi = rows - 1;
    while (lo < hi) {
        long mid = (lo + hi + 1) / 2;
        if (frame_stats_blits_rowTouched(&view->records[(size_t)mid * (size_t)stride], stride)) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    const e9k_debug_ami_dma_debug_raw_record_t *row = &view->records[(size_t)lo * (size_t)stride];
    int hpos = 0;
    for (int x = 0; x < stride; ++x) {
        if (row[x].end) {
            break;
        }
        if (frame_stats_blits_slotUsed(&row[x])) {
            hpos = row[x].hpos;
        }
    }
    *outLine = (uint16_t)lo;
    *outHpos = (uint16_t)(hpos < 0 ? 0 : hpos);
    return 1;
}

/* A breakpoint stopped the replay: one of the marker PCs is noted and the replay goes on. */
static int
frame_stats_blits_onBreak(void *user)
{
    (void)user;
    uint32_t pc = 0;
    if (!frame_stats_blits.active || !frame_stats_blits_readPc(&pc)) {
        return 0;
    }
    for (int i = 0; i < frame_stats_blits.pcMarkerCount; ++i) {
        if (frame_stats_blits.pcMarkers[i] != pc) {
            continue;
        }
        uint64_t frame = debugger.frameCounter;   /* the frame being run */
        if (frame >= frame_stats_blits.from && frame <= frame_stats_blits.to) {
            frame_stats_mark_t m;
            memset(&m, 0, sizeof(m));
            m.frame = frame;
            m.kind = FRAME_STATS_MARK_PC;
            m.id = (uint16_t)i;
            m.pc = pc;
            uint64_t now = libretro_host_debugReadCycleCount();
            uint64_t since = now >= frame_stats_blits.frameStartClocks ? now - frame_stats_blits.frameStartClocks : 0;
            m.sinceFrameStart = since > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)since;
            m.exact = (uint8_t)frame_stats_beamNow(&m.line, &m.hpos);   /* else from the cycle counter, below */
            frame_stats_blits_addMark(&m);
        }
        return 1;
    }
    return 0;
}

static long
frame_stats_blits_append(const frame_stats_blit_t *b)
{
    if (frame_stats_blits.count >= frame_stats_blits.cap) {
        if (frame_stats_blits.cap >= FRAME_STATS_BLITS_MAX_LIST) {
            frame_stats_blits.listFull = 1;
            return -1;
        }
        size_t cap = frame_stats_blits.cap ? frame_stats_blits.cap * 2 : 256;
        frame_stats_blit_t *grown = (frame_stats_blit_t *)realloc(frame_stats_blits.list, cap * sizeof(*grown));
        if (!grown) {
            frame_stats_blits.listFull = 1;
            return -1;
        }
        frame_stats_blits.list = grown;
        frame_stats_blits.cap = cap;
    }
    frame_stats_blits.list[frame_stats_blits.count] = *b;
    return (long)frame_stats_blits.count++;
}

/* A new blit takes over the blitter: the one before it is done. */
static void
frame_stats_blits_begin(const frame_stats_blit_t *b, uint64_t frame)
{
    if (frame_stats_blits.current >= 0) {
        frame_stats_blits.list[frame_stats_blits.current].finished = 1;
    }
    frame_stats_blit_t copy = *b;
    copy.frame = frame;
    frame_stats_blits.current = frame_stats_blits_append(&copy);
    frame_stats_blits.slotsAfterLast = 0;
}

/* The listed frames start: what the warm-up frames started is dropped, except a blit still running. */
static void
frame_stats_blits_enterRange(void)
{
    frame_stats_blit_t keep;
    int haveKeep = 0;
    if (frame_stats_blits.current >= 0 && !frame_stats_blits.list[frame_stats_blits.current].finished) {
        keep = frame_stats_blits.list[frame_stats_blits.current];
        haveKeep = 1;
    }
    frame_stats_blits.count = 0;
    frame_stats_blits.current = -1;
    if (haveKeep) {
        keep.carried = 1;
        keep.dmaSlots = 0;
        frame_stats_blits.current = frame_stats_blits_append(&keep);
    }
}

static void
frame_stats_blits_frameEnded(void *user, uint64_t ended)
{
    (void)user;
    if (!frame_stats_blits.active) {
        return;
    }
    if (ended == frame_stats_blits.from) {
        frame_stats_blits_enterRange();
    }
    int inRange = ended >= frame_stats_blits.from && ended <= frame_stats_blits.to;
    if (inRange) {
        frame_stats_blits.swapLine[ended - frame_stats_blits.from] = frame_stats_blits.frameSwapLine;
    }
    size_t next = 0;   /* the next blit start of this frame, in raster order like the log */
    const e9k_debug_ami_dma_debug_frame_view_t *view =
        libretro_host_amiga_getDmaDebugFrameView(E9K_DEBUG_AMI_DMA_DEBUG_FRAME_LATEST_COMPLETE);
    if (view && view->records && view->info.recordCount > 0 && view->info.frameNumber >= 0 &&
        view->info.frameNumber != frame_stats_blits.lastDmaFrameNumber) {
        frame_stats_blits.lastDmaFrameNumber = view->info.frameNumber;
        if (inRange) {
            frame_stats_blits.dmaFrames++;
        }
        int stride = view->info.hposCount > 0 ? view->info.hposCount : 288;
        size_t rows = view->info.recordCount / (size_t)stride;
        int rasterLines = 0;
        if (view->info.vposCount > 0 && (size_t)view->info.vposCount < rows) {
            rows = (size_t)view->info.vposCount;
        }
        if (libretro_host_amiga_getRasterLineCount(&rasterLines) && rasterLines > 0 && (size_t)rasterLines < rows) {
            rows = (size_t)rasterLines;
        }
        for (size_t row = 0; row < rows; ++row) {
            const e9k_debug_ami_dma_debug_raw_record_t *line = &view->records[row * (size_t)stride];
            int sawBlitter = 0;
            for (int x = 0; x < stride; ++x) {
                const e9k_debug_ami_dma_debug_raw_record_t *r = &line[x];
                if (r->end) {
                    break;
                }
                if (r->reg == 0xffffu || r->type != FRAME_STATS_BLITS_REC_BLITTER) {
                    continue;
                }
                /* blits started before this cycle */
                while (next < frame_stats_blits.startCount &&
                       (frame_stats_blits.starts[next].line < row ||
                        (frame_stats_blits.starts[next].line == row &&
                         frame_stats_blits.starts[next].hpos <= (uint16_t)r->hpos))) {
                    frame_stats_blits_begin(&frame_stats_blits.starts[next++], ended);
                }
                sawBlitter = 1;
                if (inRange) {
                    frame_stats_blits.dmaSlots++;
                }
                if (frame_stats_blits.current >= 0) {
                    frame_stats_blit_t *b = &frame_stats_blits.list[frame_stats_blits.current];
                    if (inRange) {
                        b->dmaSlots++;
                        if (b->carried) {
                            frame_stats_blits.carriedSlots++;
                        }
                    }
                    b->endFrame = ended;
                    b->endLine = (uint16_t)row;
                    b->endHpos = (uint16_t)r->hpos;
                }
            }
            if (!sawBlitter) {
                frame_stats_blits.slotsAfterLast++;
            } else {
                frame_stats_blits.slotsAfterLast = 0;
            }
        }
    }
    /* blits started after the last blitter cycle (or with no DMA records) */
    while (next < frame_stats_blits.startCount) {
        frame_stats_blits_begin(&frame_stats_blits.starts[next++], ended);
    }
    frame_stats_blits.startCount = 0;
    for (size_t i = 0; inRange && i < frame_stats_blits.frameMarkCount; ++i) {
        frame_stats_blits.frameMarks[i].frame = ended;
        frame_stats_blits_addMark(&frame_stats_blits.frameMarks[i]);
    }
    frame_stats_blits.frameMarkCount = 0;
    uint64_t now = libretro_host_debugReadCycleCount();
    if (now > frame_stats_blits.frameStartClocks) {
        uint64_t len = now - frame_stats_blits.frameStartClocks;
        if (len > 20000u && len < 200000u) {   /* a whole frame (not a part after a seek) */
            frame_stats_blits.clockSum += len;
            frame_stats_blits.clockFrames++;
        }
    }
    frame_stats_blits.frameStartClocks = now;
    frame_stats_blits.frameSwapLine = FRAME_STATS_BLITS_NO_LINE;
}

static int
frame_stats_blits_start(void *user, char *err, size_t errCap)
{
    (void)user;
    (void)err;
    (void)errCap;
    /* the register shadow starts from what the core last saw written; the warm-up frames correct it */
    const e9k_debug_ami_custom_reg_state_t *regs = libretro_host_amiga_getCustomRegs();
    if (regs) {
        for (int off = FRAME_STATS_BLITS_FIRST; off <= FRAME_STATS_BLITS_LAST; off += 2) {
            frame_stats_blits.reg[FRAME_STATS_BLITS_REG(off)] = regs[off >> 1].value;
        }
    }
    int *debugDma = NULL;
    if (libretro_host_amiga_getDmaAddr(&debugDma) && debugDma && *debugDma == 0) {
        frame_stats_blits.dmaPrevMode = *debugDma;
        *debugDma = (int)E9K_DEBUG_AMI_DMA_DEBUG_MODE_COLLECT_ONLY;
        frame_stats_blits.dmaForced = 1;
    }
    (void)amiga_logger_want(AMIGA_LOGGER_BLITS, 1);
    for (int i = 0; i < frame_stats_blits.pcMarkerCount; ++i) {
        uint32_t pc = frame_stats_blits.pcMarkers[i];
        frame_stats_blits.pcAdded[i] = 0;
        if (!machine_findBreakpointByAddr(&debugger.machine, pc) && libretro_host_debugAddBreakpoint(pc)) {
            frame_stats_blits.pcAdded[i] = 1;
        }
    }
    frame_stats_blits.frameStartClocks = libretro_host_debugReadCycleCount();
    frame_stats_blits.clockSum = 0;
    frame_stats_blits.clockFrames = 0;
    frame_stats_blits.frameMarkCount = 0;
    frame_stats_blits.startCount = 0;
    frame_stats_blits.frameSwapLine = FRAME_STATS_BLITS_NO_LINE;
    frame_stats_blits.lastDmaFrameNumber = -1;
    frame_stats_blits.active = 1;
    return 1;
}

static void
frame_stats_blits_finish(void *user)
{
    (void)user;
    frame_stats_blits.active = 0;
    (void)amiga_logger_want(AMIGA_LOGGER_BLITS, 0);
    for (int i = 0; i < frame_stats_blits.pcMarkerCount; ++i) {
        if (frame_stats_blits.pcAdded[i]) {
            (void)libretro_host_debugRemoveBreakpoint(frame_stats_blits.pcMarkers[i]);
            frame_stats_blits.pcAdded[i] = 0;
        }
    }
    int *debugDma = NULL;
    if (frame_stats_blits.dmaForced && libretro_host_amiga_getDmaAddr(&debugDma) && debugDma &&
        *debugDma == (int)E9K_DEBUG_AMI_DMA_DEBUG_MODE_COLLECT_ONLY) {
        *debugDma = frame_stats_blits.dmaPrevMode;
    }
    frame_stats_blits.dmaForced = 0;
    /* the last blit is done if the blitter went quiet before the end */
    if (frame_stats_blits.current >= 0 && frame_stats_blits.slotsAfterLast >= 2 &&
        frame_stats_blits.list[frame_stats_blits.current].dmaSlots > 0) {
        frame_stats_blits.list[frame_stats_blits.current].finished = 1;
    }
}

/* How many buffer swaps were written before the blit started: blits between the same two swaps belong to
 * the same picture. */
static uint32_t
frame_stats_blits_segment(const frame_stats_blit_list_t *list, const frame_stats_blit_t *b)
{
    uint32_t n = 0;
    for (uint64_t f = list->from; f <= list->to && f - list->from < FRAME_STATS_BLITS_MAX_FRAMES; ++f) {
        uint16_t line = list->swapLine[f - list->from];
        if (line == FRAME_STATS_BLITS_NO_LINE) {
            continue;
        }
        if (f < b->frame || (f == b->frame && line <= b->line)) {
            n++;
        }
    }
    return n;
}

static void
frame_stats_blits_markRepeats(frame_stats_blit_list_t *list)
{
    uint32_t *segment = list->count ? (uint32_t *)calloc(list->count, sizeof(*segment)) : NULL;
    if (!segment) {
        return;
    }
    for (size_t i = 0; i < list->count; ++i) {
        segment[i] = frame_stats_blits_segment(list, &list->blits[i]);
    }
    for (size_t i = 1; i < list->count; ++i) {
        frame_stats_blit_t *b = &list->blits[i];
        if (!(b->con0 & 0x0100u) || (b->con1 & 1u)) {
            continue;   /* no D channel, or line mode */
        }
        for (size_t j = i; j-- > 0;) {
            const frame_stats_blit_t *a = &list->blits[j];
            if (segment[j] != segment[i]) {
                break;   /* drawn for an earlier picture */
            }
            if (a->pt[3] == b->pt[3] && a->width == b->width && a->height == b->height && a->con0 == b->con0 &&
                a->con1 == b->con1) {
                b->repeatOf = (uint32_t)j + 1;
                break;
            }
        }
    }
    free(segment);
}

static int
frame_stats_blits_compareMarks(const void *a, const void *b)
{
    const frame_stats_mark_t *x = (const frame_stats_mark_t *)a;
    const frame_stats_mark_t *y = (const frame_stats_mark_t *)b;
    if (x->frame != y->frame) {
        return x->frame < y->frame ? -1 : 1;
    }
    if (x->line != y->line) {
        return x->line < y->line ? -1 : 1;
    }
    if (x->hpos != y->hpos) {
        return x->hpos < y->hpos ? -1 : 1;
    }
    return 0;
}

/* PC markers get their raster position from the cycle counter; then every marker in time order. */
static void
frame_stats_blits_finishMarks(frame_stats_blit_list_t *out)
{
    amiga_timing_t timing;
    amiga_timing_get(&timing);
    int lines = timing.linesPerFrame;
    out->linesPerFrame = lines;
    out->chipsetClock = timing.chipsetClock;
    out->clocksPerLine = frame_stats_blits.clockFrames
                             ? (double)frame_stats_blits.clockSum / (double)frame_stats_blits.clockFrames / (double)lines
                             : timing.clocksPerLine;
    if (out->clocksPerLine < 100.0 || out->clocksPerLine > 400.0) {
        out->clocksPerLine = timing.clocksPerLine;
    }
    for (size_t i = 0; i < frame_stats_blits.markCount; ++i) {
        frame_stats_mark_t *m = &frame_stats_blits.marks[i];
        if (m->kind != FRAME_STATS_MARK_PC || m->exact) {
            continue;
        }
        double line = (double)m->sinceFrameStart / out->clocksPerLine;
        uint32_t whole = (uint32_t)line;
        m->line = (uint16_t)(whole > 0xFFFFu ? 0xFFFFu : whole);
        m->hpos = (uint16_t)((line - (double)whole) * out->clocksPerLine);
    }
    if (frame_stats_blits.markCount > 1) {
        qsort(frame_stats_blits.marks, frame_stats_blits.markCount, sizeof(frame_stats_mark_t), frame_stats_blits_compareMarks);
    }
    out->marks = frame_stats_blits.marks;
    out->markCount = frame_stats_blits.markCount;
    frame_stats_blits.marks = NULL;
    frame_stats_blits.markCount = frame_stats_blits.markCap = 0;
}

int
frame_stats_captureBlits(uint64_t from, uint64_t to, frame_stats_blit_list_t *out, char *err, size_t errCap)
{
    memset(out, 0, sizeof(*out));
    if (err && errCap) {
        err[0] = '\0';
    }
    if (to < from || to - from >= FRAME_STATS_BLITS_MAX_FRAMES) {
        if (err && errCap) {
            snprintf(err, errCap, "give at most %u frames", (unsigned)FRAME_STATS_BLITS_MAX_FRAMES);
        }
        return 0;
    }
    if (!libretro_host_amiga_getCustomRegs()) {
        if (err && errCap) {
            snprintf(err, errCap, "blit lists need the Amiga core");
        }
        return 0;
    }
    state_buffer_info_t info;
    state_buffer_getInfo(&info);
    uint64_t seekTo = from;
    if (info.count >= 2) {
        uint64_t warm = from > info.oldestFrameNo + FRAME_STATS_BLITS_WARMUP ? from - FRAME_STATS_BLITS_WARMUP
                                                                             : info.oldestFrameNo;
        if (warm < from) {
            seekTo = warm;
        }
    }
    frame_stats_blits.starts = (frame_stats_blit_t *)calloc(FRAME_STATS_BLITS_MAX_STARTS, sizeof(frame_stats_blit_t));
    frame_stats_blits.frameMarks = (frame_stats_mark_t *)calloc(FRAME_STATS_BLITS_MAX_STARTS, sizeof(frame_stats_mark_t));
    if (!frame_stats_blits.starts || !frame_stats_blits.frameMarks) {
        free(frame_stats_blits.starts);
        free(frame_stats_blits.frameMarks);
        frame_stats_blits.starts = NULL;
        frame_stats_blits.frameMarks = NULL;
        if (err && errCap) {
            snprintf(err, errCap, "out of memory");
        }
        return 0;
    }
    frame_stats_blits.from = from;
    frame_stats_blits.to = to;
    frame_stats_blits.list = NULL;
    frame_stats_blits.count = frame_stats_blits.cap = 0;
    frame_stats_blits.current = -1;
    frame_stats_blits.slotsAfterLast = 0;
    frame_stats_blits.dmaSlots = frame_stats_blits.carriedSlots = frame_stats_blits.dmaFrames = 0;
    frame_stats_blits.startOverflow = frame_stats_blits.listFull = 0;
    frame_stats_blits.marks = NULL;
    frame_stats_blits.markCount = frame_stats_blits.markCap = 0;
    frame_stats_blits.marksFull = 0;
    for (int i = 0; i < FRAME_STATS_BLITS_MAX_FRAMES; ++i) {
        frame_stats_blits.swapLine[i] = FRAME_STATS_BLITS_NO_LINE;
    }
    frame_stats_replay_hooks_t hooks = { frame_stats_blits_start, frame_stats_blits_frameEnded, frame_stats_blits_finish,
                                         NULL, frame_stats_blits_onBreak };
    int ok = frame_stats_replayFrames(seekTo, to, &hooks, NULL, err, errCap);
    frame_stats_blits.active = 0;
    free(frame_stats_blits.starts);
    frame_stats_blits.starts = NULL;
    free(frame_stats_blits.frameMarks);
    frame_stats_blits.frameMarks = NULL;
    if (!ok) {
        free(frame_stats_blits.list);
        frame_stats_blits.list = NULL;
        free(frame_stats_blits.marks);
        frame_stats_blits.marks = NULL;
        return 0;
    }
    out->from = from;
    out->to = to;
    out->blits = frame_stats_blits.list;
    out->count = frame_stats_blits.count;
    out->dmaSlots = frame_stats_blits.dmaSlots;
    out->carriedSlots = frame_stats_blits.carriedSlots;
    out->dmaFrames = frame_stats_blits.dmaFrames;
    memcpy(out->swapLine, frame_stats_blits.swapLine, sizeof(out->swapLine));
    frame_stats_blits_finishMarks(out);
    frame_stats_blits.list = NULL;
    frame_stats_blits.count = frame_stats_blits.cap = 0;
    if (out->count > 0 && out->blits[0].carried && out->blits[0].dmaSlots == 0 && out->dmaFrames > 0) {
        /* it finished before the listed frames' first blitter cycle */
        memmove(&out->blits[0], &out->blits[1], (out->count - 1) * sizeof(out->blits[0]));
        out->count--;
    }
    frame_stats_blits_markRepeats(out);
    if (out->dmaSlots == 0 && out->count > 0) {
        /* no blitter cycles recorded (blits done at once, not cycle-exact): one bus cycle per word per channel,
         * which is what the DMA recorder counts when it does record them */
        out->estimated = 1;
        for (size_t i = 0; i < out->count; ++i) {
            frame_stats_blit_t *b = &out->blits[i];
            uint32_t channels = ((b->con0 >> 8) & 1u) + ((b->con0 >> 9) & 1u) + ((b->con0 >> 10) & 1u) + ((b->con0 >> 11) & 1u);
            b->dmaSlots = frame_stats_blitWords(b) * channels;
            out->dmaSlots += b->dmaSlots;
        }
    }
    if (err && errCap && !err[0]) {
        if (out->estimated) {
            snprintf(err, errCap, "DMA cycles estimated (words x channels): the blitter is not cycle-exact here; set "
                                  "CPU compatibility to cycle-exact to measure them");
        } else if (out->dmaFrames == 0) {
            snprintf(err, errCap, "the DMA recorder gave no data: DMA cycles are missing");
        } else if (frame_stats_blits.startOverflow || frame_stats_blits.listFull || frame_stats_blits.marksFull) {
            snprintf(err, errCap, "too many blits: the list is cut short");
        }
    }
    return 1;
}

void
frame_stats_blitListFree(frame_stats_blit_list_t *list)
{
    if (list) {
        free(list->blits);
        list->blits = NULL;
        list->count = 0;
        free(list->marks);
        list->marks = NULL;
        list->markCount = 0;
    }
}

/* ------------------------------------------------------------------------ */
/* game frames and groups                                                   */

int
frame_stats_gameFrameRange(uint64_t frame, uint64_t *outFrom, uint64_t *outTo)
{
    uint64_t lo = 0, hi = 0;
    if (!frame_stats_range(&lo, &hi) || frame < lo || frame > hi) {
        return 0;
    }
    uint64_t shown = frame;
    const frame_stats_record_t *r = frame_stats_get(shown);
    while (shown < hi && (!r || !r->flip)) {
        r = frame_stats_get(++shown);
    }
    if (!r || !r->flip) {
        return 0;
    }
    uint64_t span = r->updateFrames ? r->updateFrames : 1u;
    if (span > FRAME_STATS_BLITS_MAX_FRAMES - 1) {
        span = FRAME_STATS_BLITS_MAX_FRAMES - 1;
    }
    uint64_t start = shown >= span ? shown - span : 0;   /* one frame before the previous picture's end */
    *outFrom = start < lo ? lo : start;
    *outTo = shown;
    return 1;
}

static int
frame_stats_blits_compareGroups(const void *a, const void *b)
{
    const frame_stats_blit_group_t *x = (const frame_stats_blit_group_t *)a;
    const frame_stats_blit_group_t *y = (const frame_stats_blit_group_t *)b;
    if (x->dmaSlots != y->dmaSlots) {
        return x->dmaSlots < y->dmaSlots ? 1 : -1;
    }
    if (x->words != y->words) {
        return x->words < y->words ? 1 : -1;
    }
    return x->count < y->count ? 1 : (x->count > y->count ? -1 : 0);
}

int
frame_stats_blitGroups(const frame_stats_blit_list_t *list, frame_stats_blit_group_t *out, int max)
{
    if (!list || !out || max <= 0 || list->count == 0) {
        return 0;
    }
    frame_stats_blit_group_t *groups = (frame_stats_blit_group_t *)calloc(list->count, sizeof(*groups));
    if (!groups) {
        return 0;
    }
    size_t n = 0;
    for (size_t i = 0; i < list->count; ++i) {
        const frame_stats_blit_t *b = &list->blits[i];
        size_t g = 0;
        while (g < n && (groups[g].pc != b->pc || groups[g].copper != b->copper)) {
            g++;
        }
        if (g == n) {
            groups[g].pc = b->pc;
            groups[g].copper = b->copper;
            groups[g].minW = groups[g].maxW = b->width;
            groups[g].minH = groups[g].maxH = b->height;
            n++;
        }
        frame_stats_blit_group_t *grp = &groups[g];
        grp->count++;
        grp->words += frame_stats_blitWords(b);
        grp->dmaSlots += b->dmaSlots;
        grp->repeats += b->repeatOf ? 1u : 0u;
        if (b->width < grp->minW) {
            grp->minW = b->width;
        }
        if (b->width > grp->maxW) {
            grp->maxW = b->width;
        }
        if (b->height < grp->minH) {
            grp->minH = b->height;
        }
        if (b->height > grp->maxH) {
            grp->maxH = b->height;
        }
    }
    if (n > 1) {
        qsort(groups, n, sizeof(*groups), frame_stats_blits_compareGroups);
    }
    int count = (int)(n < (size_t)max ? n : (size_t)max);
    memcpy(out, groups, (size_t)count * sizeof(*out));
    free(groups);
    return count;
}

/* ------------------------------------------------------------------------ */
/* which frames                                                             */

double
frame_stats_blitMicros(uint32_t cycles)
{
    amiga_timing_t timing;
    amiga_timing_get(&timing);   /* PAL or NTSC colour clock, as the core runs it */
    return amiga_timing_msForClocks(&timing, (double)cycles) * 1000.0;
}

static int
frame_stats_blits_fail(char *err, size_t errCap, const char *why)
{
    if (err && errCap) {
        snprintf(err, errCap, "%s", why);
    }
    return 0;
}

int
frame_stats_blitsResolve(const char *arg, uint64_t *outFrom, uint64_t *outTo, int *outEpisode, char *err, size_t errCap)
{
    *outEpisode = 0;
    if (!arg || !*arg) {
        return frame_stats_blits_fail(err, errCap, "give a frame, <from>-<to> or #<episode>");
    }
    char *end = NULL;
    if (arg[0] == '#') {
        long n = strtol(arg + 1, &end, 10);
        uint64_t lo = 0, hi = 0;
        frame_stats_episode_t ep;
        if (!end || *end || n < 1) {
            return frame_stats_blits_fail(err, errCap, "#<episode> takes an episode number");
        }
        if (!frame_stats_range(&lo, &hi)) {
            return frame_stats_blits_fail(err, errCap, "no statistics recorded (\"stats on\", then run)");
        }
        if (!frame_stats_getEpisode(lo, hi, (int)n, &ep)) {
            char msg[64];
            snprintf(msg, sizeof(msg), "no episode #%ld", n);
            return frame_stats_blits_fail(err, errCap, msg);
        }
        if (!frame_stats_gameFrameRange(ep.worstFrame, outFrom, outTo)) {
            return frame_stats_blits_fail(err, errCap, "the episode's slowest frame has no statistics");
        }
        *outEpisode = (int)n;
        return 1;
    }
    unsigned long long a = strtoull(arg, &end, 10);
    if (end == arg) {
        return frame_stats_blits_fail(err, errCap, "give a frame, <from>-<to> or #<episode>");
    }
    if (*end == '-') {
        const char *second = end + 1;
        unsigned long long b = strtoull(second, &end, 10);
        if (end == second || *end || b < a) {
            return frame_stats_blits_fail(err, errCap, "<from>-<to> takes two frame numbers");
        }
        *outFrom = a;
        *outTo = b;
        return 1;
    }
    if (*end) {
        return frame_stats_blits_fail(err, errCap, "give a frame, <from>-<to> or #<episode>");
    }
    if (!frame_stats_gameFrameRange(a, outFrom, outTo)) {
        *outFrom = *outTo = a;   /* no statistics there: just that video frame */
    }
    return 1;
}

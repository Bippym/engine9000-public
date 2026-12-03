/*
 * Phase waterfall (see frame_stats_phases.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "frame_stats_phases.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "amiga_timing.h"
#include "libretro_host.h"
#include "state_buffer.h"

#define FRAME_STATS_PHASES_MAX_NAMES 64
#define FRAME_STATS_PHASES_MAX 512

static struct {
    uint32_t pc[FRAME_STATS_MAX_PC_MARKERS];
    char pcName[FRAME_STATS_MAX_PC_MARKERS][48];
    int pcCount;
    uint16_t writeId[FRAME_STATS_PHASES_MAX_NAMES];
    char writeName[FRAME_STATS_PHASES_MAX_NAMES][48];
    int writeCount;
} frame_stats_phases;

/* ------------------------------------------------------------------------ */
/* markers                                                                  */

static void
frame_stats_phases_sync(void)
{
    frame_stats_blits_setPcMarkers(frame_stats_phases.pc, frame_stats_phases.pcCount);
}

int
frame_stats_phases_addPc(uint32_t pc, const char *name)
{
    pc &= 0x00FFFFFFu;
    int i = 0;
    while (i < frame_stats_phases.pcCount && frame_stats_phases.pc[i] != pc) {
        i++;
    }
    if (i == frame_stats_phases.pcCount) {
        if (i >= FRAME_STATS_MAX_PC_MARKERS) {
            return -1;
        }
        frame_stats_phases.pc[i] = pc;
        frame_stats_phases.pcCount++;
    }
    snprintf(frame_stats_phases.pcName[i], sizeof(frame_stats_phases.pcName[i]), "%s", name ? name : "");
    frame_stats_phases_sync();
    return i;
}

int
frame_stats_phases_removePc(const char *name, uint32_t pc, int byPc)
{
    for (int i = 0; i < frame_stats_phases.pcCount; ++i) {
        int match = byPc ? frame_stats_phases.pc[i] == (pc & 0x00FFFFFFu)
                         : (name && name[0] && strcmp(frame_stats_phases.pcName[i], name) == 0);
        if (!match) {
            continue;
        }
        for (int k = i + 1; k < frame_stats_phases.pcCount; ++k) {
            frame_stats_phases.pc[k - 1] = frame_stats_phases.pc[k];
            memcpy(frame_stats_phases.pcName[k - 1], frame_stats_phases.pcName[k], sizeof(frame_stats_phases.pcName[k]));
        }
        frame_stats_phases.pcCount--;
        frame_stats_phases_sync();
        return 1;
    }
    return 0;
}

void
frame_stats_phases_clear(void)
{
    frame_stats_phases.pcCount = 0;
    frame_stats_phases.writeCount = 0;
    frame_stats_phases_sync();
}

int
frame_stats_phases_pcCount(void)
{
    return frame_stats_phases.pcCount;
}

int
frame_stats_phases_pcAt(int index, uint32_t *outPc, const char **outName)
{
    if (index < 0 || index >= frame_stats_phases.pcCount) {
        return 0;
    }
    if (outPc) {
        *outPc = frame_stats_phases.pc[index];
    }
    if (outName) {
        *outName = frame_stats_phases.pcName[index];
    }
    return 1;
}

void
frame_stats_phases_nameWrite(uint16_t id, const char *name)
{
    int i = 0;
    while (i < frame_stats_phases.writeCount && frame_stats_phases.writeId[i] != id) {
        i++;
    }
    if (!name || !name[0]) {
        if (i < frame_stats_phases.writeCount) {
            for (int k = i + 1; k < frame_stats_phases.writeCount; ++k) {
                frame_stats_phases.writeId[k - 1] = frame_stats_phases.writeId[k];
                memcpy(frame_stats_phases.writeName[k - 1], frame_stats_phases.writeName[k],
                       sizeof(frame_stats_phases.writeName[k]));
            }
            frame_stats_phases.writeCount--;
        }
        return;
    }
    if (i == frame_stats_phases.writeCount) {
        if (i >= FRAME_STATS_PHASES_MAX_NAMES) {
            return;
        }
        frame_stats_phases.writeId[i] = id;
        frame_stats_phases.writeCount++;
    }
    snprintf(frame_stats_phases.writeName[i], sizeof(frame_stats_phases.writeName[i]), "%s", name);
}

int
frame_stats_phases_writeNameCount(void)
{
    return frame_stats_phases.writeCount;
}

int
frame_stats_phases_writeNameAt(int index, uint16_t *outId, const char **outName)
{
    if (index < 0 || index >= frame_stats_phases.writeCount) {
        return 0;
    }
    if (outId) {
        *outId = frame_stats_phases.writeId[index];
    }
    if (outName) {
        *outName = frame_stats_phases.writeName[index];
    }
    return 1;
}

void
frame_stats_phases_markName(const frame_stats_mark_t *m, char *out, size_t cap)
{
    if (m->kind == FRAME_STATS_MARK_WRITE) {
        for (int i = 0; i < frame_stats_phases.writeCount; ++i) {
            if (frame_stats_phases.writeId[i] == m->id) {
                snprintf(out, cap, "%s", frame_stats_phases.writeName[i]);
                return;
            }
        }
        snprintf(out, cap, "marker $%04X", (unsigned)m->id);
        return;
    }
    if (m->kind == FRAME_STATS_MARK_PC) {
        for (int i = 0; i < frame_stats_phases.pcCount; ++i) {
            if (frame_stats_phases.pc[i] == m->pc && frame_stats_phases.pcName[i][0]) {
                snprintf(out, cap, "%s", frame_stats_phases.pcName[i]);
                return;
            }
        }
        frame_stats_blitWho(m->pc, 0, out, cap);
        return;
    }
    snprintf(out, cap, "interrupts $%04X", (unsigned)m->id);
}

/* ------------------------------------------------------------------------ */
/* the waterfall                                                            */

static int
frame_stats_phases_isBoundary(const frame_stats_mark_t *m)
{
    return m->kind == FRAME_STATS_MARK_WRITE || m->kind == FRAME_STATS_MARK_PC;
}

/* Two marks are the same marker (a pass starts at each). */
static int
frame_stats_phases_same(const frame_stats_mark_t *a, const frame_stats_mark_t *b)
{
    if (a->kind != b->kind) {
        return 0;
    }
    return a->kind == FRAME_STATS_MARK_PC ? a->pc == b->pc : a->id == b->id;
}

static double
frame_stats_phases_pos(const frame_stats_blit_list_t *list, uint64_t frame, uint16_t line, uint16_t hpos)
{
    return (double)(frame - list->from) * (double)list->linesPerFrame + (double)line +
           (double)hpos / (list->clocksPerLine > 0.0 ? list->clocksPerLine : 227.5);
}

static int
frame_stats_phases_fail(char *err, size_t errCap, const char *why)
{
    if (err && errCap) {
        snprintf(err, errCap, "%s", why);
    }
    return 0;
}

/* The mark a pass starts at: one matching `start`, else the first PC marker added, else the lowest
 * marker id, among markers seen at least twice (else seen once). Returns its index, -1 when none. */
static long
frame_stats_phases_loopMark(const frame_stats_blit_list_t *list, const char *start)
{
    long best = -1;
    int bestRank = 0x7FFFFFFF, bestTwice = 0;
    for (size_t i = 0; i < list->markCount; ++i) {
        const frame_stats_mark_t *m = &list->marks[i];
        if (!frame_stats_phases_isBoundary(m)) {
            continue;
        }
        int twice = 0;
        for (size_t k = i + 1; k < list->markCount && !twice; ++k) {
            twice = frame_stats_phases_same(m, &list->marks[k]);
        }
        int rank;
        if (start && start[0]) {
            char name[64];
            frame_stats_phases_markName(m, name, sizeof(name));
            char *end = NULL;
            unsigned long asNumber = strtoul(start[0] == '$' ? start + 1 : start, &end, start[0] == '$' ? 16 : 0);
            int numberMatch = end && !*end && m->kind == FRAME_STATS_MARK_WRITE && m->id == (uint16_t)asNumber;
            if (strcmp(name, start) != 0 && !numberMatch) {
                continue;
            }
            rank = 0;
        } else if (m->kind == FRAME_STATS_MARK_PC) {
            rank = (int)m->id;   /* the order the PC markers were added */
        } else {
            rank = 0x10000 + (int)m->id;
        }
        if (best < 0 || (twice && !bestTwice) || (twice == bestTwice && rank < bestRank)) {
            best = (long)i;
            bestRank = rank;
            bestTwice = twice;
        }
    }
    return best;
}

int
frame_stats_waterfall(uint64_t from, uint64_t to, const char *start, frame_stats_waterfall_t *out, char *err,
                      size_t errCap)
{
    memset(out, 0, sizeof(*out));
    if (err && errCap) {
        err[0] = '\0';
    }
    char capErr[160] = "";
    if (!frame_stats_captureBlits(from, to, &out->list, capErr, sizeof(capErr))) {
        return frame_stats_phases_fail(err, errCap, capErr);
    }
    frame_stats_blit_list_t *list = &out->list;
    out->from = from;
    out->to = to;
    out->linesPerFrame = list->linesPerFrame;
    for (size_t i = 0; i < list->markCount; ++i) {
        out->markCount += frame_stats_phases_isBoundary(&list->marks[i]);
    }
    if (out->markCount == 0) {
        return frame_stats_phases_fail(err, errCap,
                                       "no phase markers ran in those frames: write an id to $DFF1FE in the game "
                                       "(move.w #1,$dff1fe) or add PCs with \"stats phases add <symbol|address> [name]\"");
    }
    long loop = frame_stats_phases_loopMark(list, start);
    if (loop < 0) {
        char msg[160];
        snprintf(msg, sizeof(msg), "no marker \"%s\" ran in those frames", start ? start : "");
        return frame_stats_phases_fail(err, errCap, msg);
    }
    const frame_stats_mark_t *loopMark = &list->marks[loop];
    frame_stats_phases_markName(loopMark, out->loopName, sizeof(out->loopName));
    double captureEnd = (double)(to - from + 1) * (double)list->linesPerFrame;

    /* the passes: from one loop mark to the next; the longest is shown */
    double passStart = -1.0, passEnd = captureEnd, bestLen = -1.0;
    long bestFirst = -1;
    long prev = -1;
    for (size_t i = 0; i < list->markCount; ++i) {
        const frame_stats_mark_t *m = &list->marks[i];
        if (!frame_stats_phases_same(m, loopMark)) {
            continue;
        }
        if (prev >= 0) {
            const frame_stats_mark_t *p = &list->marks[prev];
            double a = frame_stats_phases_pos(list, p->frame, p->line, p->hpos);
            double b = frame_stats_phases_pos(list, m->frame, m->line, m->hpos);
            out->passes++;
            if (b - a > bestLen) {
                bestLen = b - a;
                passStart = a;
                passEnd = b;
                bestFirst = prev;
            }
        }
        prev = (long)i;
    }
    if (bestFirst < 0) {
        /* no complete pass: from the loop mark to the end of the capture */
        bestFirst = loop;
        passStart = frame_stats_phases_pos(list, loopMark->frame, loopMark->line, loopMark->hpos);
        passEnd = captureEnd;
        if (err && errCap) {
            snprintf(err, errCap, "no complete pass of \"%s\" in those frames: shown to the end of the capture",
                     out->loopName);
        }
    }
    out->passFrame = list->marks[bestFirst].frame;
    out->passStart = passStart;
    out->lines = passEnd - passStart;
    double clock = list->chipsetClock > 0.0 ? list->chipsetClock : AMIGA_TIMING_CLOCK_PAL;
    double lineMs = list->clocksPerLine * 1000.0 / clock;
    out->ms = out->lines * lineMs;
    out->frames = list->linesPerFrame > 0 ? out->lines / (double)list->linesPerFrame : 0.0;

    /* phases: each boundary mark in the pass, to the next one */
    out->phases = (frame_stats_phase_t *)calloc(FRAME_STATS_PHASES_MAX, sizeof(frame_stats_phase_t));
    if (!out->phases) {
        frame_stats_waterfallFree(out);
        return frame_stats_phases_fail(err, errCap, "out of memory");
    }
    double frameBase = (double)(out->passFrame - from) * (double)list->linesPerFrame;   /* lines shown from here */
    for (size_t i = (size_t)bestFirst; i < list->markCount && out->count < FRAME_STATS_PHASES_MAX; ++i) {
        const frame_stats_mark_t *m = &list->marks[i];
        if (!frame_stats_phases_isBoundary(m)) {
            continue;
        }
        double at = frame_stats_phases_pos(list, m->frame, m->line, m->hpos);
        if (at >= passEnd && (size_t)bestFirst != i) {
            break;
        }
        frame_stats_phase_t *ph = &out->phases[out->count++];
        frame_stats_phases_markName(m, ph->name, sizeof(ph->name));
        ph->kind = m->kind;
        ph->id = m->id;
        ph->pc = m->pc;
        ph->exact = m->exact;
        ph->frame = m->frame;
        ph->line = m->line;
        ph->hpos = m->hpos;
        ph->start = at - frameBase;
    }
    for (int p = 0; p < out->count; ++p) {
        frame_stats_phase_t *ph = &out->phases[p];
        ph->end = (p + 1 < out->count ? out->phases[p + 1].start : passEnd - frameBase);
        if (ph->end < ph->start) {
            ph->end = ph->start;
        }
        ph->ms = (ph->end - ph->start) * lineMs;
        double lpf = (double)list->linesPerFrame;
        double a = ph->start + frameBase, b = ph->end + frameBase;
        ph->crossedVbl = lpf > 0.0 && b > a && (long)(a / lpf) != (long)((b - 1e-6) / lpf);
        for (size_t i = 0; i < list->count; ++i) {
            const frame_stats_blit_t *bl = &list->blits[i];
            if (bl->carried) {
                continue;
            }
            double t = frame_stats_phases_pos(list, bl->frame, bl->line, bl->hpos);
            if (t >= a && t < b) {
                ph->blits++;
                ph->blitWords += frame_stats_blitWords(bl);
                ph->blitCycles += bl->dmaSlots;
            }
        }
        for (size_t i = 0; i < list->markCount; ++i) {
            const frame_stats_mark_t *m = &list->marks[i];
            if (m->kind != FRAME_STATS_MARK_INT) {
                continue;
            }
            double t = frame_stats_phases_pos(list, m->frame, m->line, m->hpos);
            if (t >= a && t < b) {
                ph->intAcks[0] += (m->id >> 5) & 1u;
                ph->intAcks[1] += (m->id >> 4) & 1u;
                ph->intAcks[2] += (m->id >> 6) & 1u;
            }
        }
    }
    if (err && errCap && !err[0] && capErr[0]) {
        snprintf(err, errCap, "%s", capErr);
    }
    return 1;
}

void
frame_stats_waterfallFree(frame_stats_waterfall_t *wf)
{
    if (wf) {
        free(wf->phases);
        wf->phases = NULL;
        wf->count = 0;
        frame_stats_blitListFree(&wf->list);
    }
}

int
frame_stats_waterfallResolve(const char *arg, uint64_t *outFrom, uint64_t *outTo, int *outEpisode, char *err,
                             size_t errCap)
{
    if (!frame_stats_blitsResolve(arg, outFrom, outTo, outEpisode, err, errCap)) {
        return 0;
    }
    if (arg && strchr(arg, '-')) {
        return 1;   /* exact frames */
    }
    state_buffer_info_t info;
    state_buffer_getInfo(&info);
    if (*outFrom > info.oldestFrameNo && *outTo - *outFrom + 2 < FRAME_STATS_BLITS_MAX_FRAMES) {
        (*outFrom)--;
    }
    if (*outTo < info.newestFrameNo && *outTo - *outFrom + 2 < FRAME_STATS_BLITS_MAX_FRAMES) {
        (*outTo)++;
    }
    return 1;
}

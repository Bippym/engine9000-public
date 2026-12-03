/*
 * Slowdown episodes and CSV export (see frame_stats_episodes.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "frame_stats_episodes.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "amiga_timing.h"
#include "libretro_host.h"

#define FRAME_STATS_EPISODE_CONTEXT_SECONDS 3.0   /* normal frames compared, each side */

static const char *frame_stats_ownerNames[FRAME_STATS_OWNERS] = {
    "cpu", "copper", "audio", "blitter", "bitplane", "sprite", "disk", "other", "idle"
};

const char *
frame_stats_ownerName(int owner)
{
    return owner >= 0 && owner < FRAME_STATS_OWNERS ? frame_stats_ownerNames[owner] : "?";
}

static double
frame_stats_episodes_videoFps(void)
{
    double fps = libretro_host_getTimingFps();
    return fps >= 1.0 ? fps : 50.0;
}

unsigned
frame_stats_pauseFrames(void)
{
    unsigned f = amiga_timing_framesFor(1.0);
    return f > 255u ? 255u : f;   /* the records keep up to 255 */
}

int
frame_stats_usualUpdate(uint64_t lo, uint64_t hi)
{
    unsigned counts[16] = { 0 };
    for (uint64_t f = lo; f <= hi; ++f) {
        const frame_stats_record_t *rec = frame_stats_get(f);
        if (rec && rec->flip && rec->updateFrames >= 1 && rec->updateFrames < 16) {
            counts[rec->updateFrames]++;
        }
        if (f == UINT64_MAX) {
            break;
        }
    }
    int best = 1;
    for (int i = 1; i < 16; ++i) {
        if (counts[i] > counts[best]) {
            best = i;
        }
    }
    return best;
}

/* Sums over a run of frames. */
typedef struct {
    uint32_t frames, flips, dmaFrames;
    uint64_t slots[FRAME_STATS_OWNERS], total;
    uint64_t writes, copperWrites;
    uint64_t blits, blitWords, intAcks[3];
    uint64_t lineSum;
    uint32_t lineCount;
} frame_stats_sum_t;

static void
frame_stats_episodes_add(frame_stats_sum_t *s, uint64_t from, uint64_t to)
{
    for (uint64_t f = from; f <= to; ++f) {
        const frame_stats_record_t *r = frame_stats_get(f);
        if (r) {
            s->frames++;
            s->flips += r->flip;
            s->writes += r->customWrites;
            s->copperWrites += r->copperWrites;
            s->blits += r->blits;
            s->blitWords += r->blitWords;
            for (int k = 0; k < 3; ++k) {
                s->intAcks[k] += r->intAcks[k];
            }
            if (r->displayLine != FRAME_STATS_NO_LINE) {
                s->lineSum += r->displayLine;
                s->lineCount++;
            }
            if (r->slotTotal) {
                s->dmaFrames++;
                for (int k = 0; k < FRAME_STATS_OWNERS; ++k) {
                    s->slots[k] += r->slots[k];
                }
                s->total += r->slotTotal;
            }
        }
        if (f == to) {
            break;
        }
    }
}

static void
frame_stats_episodes_fill(frame_stats_episode_t *ep, uint64_t prevEnd, int havePrev, uint64_t nextStart,
                          int haveNext, uint64_t lo, uint64_t hi, int usual, double videoFps)
{
    frame_stats_sum_t in = { 0 }, base = { 0 };
    frame_stats_episodes_add(&in, ep->start, ep->end);
    /* the normal frames around it, not reaching into the neighbouring episodes */
    uint64_t ctx = (uint64_t)(FRAME_STATS_EPISODE_CONTEXT_SECONDS * videoFps);
    uint64_t bLo = ep->start > lo + ctx ? ep->start - ctx : lo;
    if (havePrev && bLo <= prevEnd) {
        bLo = prevEnd + 1;
    }
    if (bLo < ep->start) {
        frame_stats_episodes_add(&base, bLo, ep->start - 1);
    }
    uint64_t bHi = ep->end + ctx < hi ? ep->end + ctx : hi;
    if (haveNext && bHi >= nextStart) {
        bHi = nextStart - 1;
    }
    if (bHi > ep->end) {
        frame_stats_episodes_add(&base, ep->end + 1, bHi);
    }
    ep->gameFrames = in.flips;
    uint64_t len = ep->end - ep->start + 1;
    ep->fps = (double)in.flips * videoFps / (double)len;
    ep->baseFrames = base.frames;
    ep->baseFps = base.frames >= (uint32_t)(usual * 4) ? (double)base.flips * videoFps / (double)base.frames
                                                       : videoFps / (double)usual;
    ep->writes = in.frames ? (double)in.writes / (double)in.frames : 0.0;
    ep->copperWrites = in.frames ? (double)in.copperWrites / (double)in.frames : 0.0;
    ep->baseWrites = base.frames ? (double)base.writes / (double)base.frames : 0.0;
    ep->baseCopperWrites = base.frames ? (double)base.copperWrites / (double)base.frames : 0.0;
    double inF = in.frames ? (double)in.frames : 1.0, baseF = base.frames ? (double)base.frames : 1.0;
    ep->blits = (double)in.blits / inF;
    ep->baseBlits = (double)base.blits / baseF;
    ep->blitWords = (double)in.blitWords / inF;
    ep->baseBlitWords = (double)base.blitWords / baseF;
    for (int k = 0; k < 3; ++k) {
        ep->intAcks[k] = (double)in.intAcks[k] / inF;
        ep->baseIntAcks[k] = (double)base.intAcks[k] / baseF;
    }
    ep->displayLine = in.lineCount ? (double)in.lineSum / (double)in.lineCount : -1.0;
    ep->baseDisplayLine = base.lineCount ? (double)base.lineSum / (double)base.lineCount : -1.0;
    ep->haveDma = in.total > 0 && base.total > 0;
    for (int k = 0; k < FRAME_STATS_OWNERS; ++k) {
        ep->share[k] = in.total ? 100.0 * (double)in.slots[k] / (double)in.total : 0.0;
        ep->baseShare[k] = base.total ? 100.0 * (double)base.slots[k] / (double)base.total : 0.0;
    }
    ep->busy = in.total ? 100.0 - ep->share[FRAME_STATS_IDLE] : 0.0;
    ep->baseBusy = base.total ? 100.0 - ep->baseShare[FRAME_STATS_IDLE] : 0.0;
}

int
frame_stats_findEpisodes(uint64_t lo, uint64_t hi, int usual, frame_stats_episode_t *out, int max)
{
    if (hi < lo) {
        return 0;
    }
    if (usual <= 0) {
        usual = frame_stats_usualUpdate(lo, hi);
    }
    double videoFps = frame_stats_episodes_videoFps();
    uint64_t gap = (uint64_t)videoFps;   /* slow game frames closer than a second join up */
    unsigned pauseFrames = frame_stats_pauseFrames();

    /* pass 1: the spans */
    size_t cap = 64, count = 0;
    frame_stats_episode_t *eps = (frame_stats_episode_t *)calloc(cap, sizeof(*eps));
    if (!eps) {
        return 0;
    }
    int open = 0;
    frame_stats_episode_t cur;
    memset(&cur, 0, sizeof(cur));
    for (uint64_t f = lo; f <= hi; ++f) {
        const frame_stats_record_t *r = frame_stats_get(f);
        if (r && r->flip && r->updateFrames > (unsigned)usual && r->updateFrames <= pauseFrames) {
            uint64_t from = f >= lo + r->updateFrames - 1 ? f - r->updateFrames + 1 : lo;
            if (open && from <= cur.end + gap) {
                cur.end = f;
            } else {
                if (open) {
                    if (count == cap) {
                        frame_stats_episode_t *n = (frame_stats_episode_t *)realloc(eps, cap * 2 * sizeof(*eps));
                        if (!n) {
                            break;
                        }
                        eps = n;
                        cap *= 2;
                    }
                    eps[count++] = cur;
                }
                memset(&cur, 0, sizeof(cur));
                cur.start = from;
                cur.end = f;
                open = 1;
            }
            cur.slowGameFrames++;
            cur.lost += r->updateFrames - (unsigned)usual;
            if (r->updateFrames > cur.worst) {
                cur.worst = r->updateFrames;
                cur.worstFrame = f;
            }
        }
        if (f == hi) {
            break;
        }
    }
    if (open) {
        if (count == cap) {
            frame_stats_episode_t *n = (frame_stats_episode_t *)realloc(eps, (cap + 1) * sizeof(*eps));
            if (n) {
                eps = n;
                eps[count++] = cur;
            }
        } else {
            eps[count++] = cur;
        }
    }

    /* pass 2: the comparison, for the ones handed back */
    size_t first = max > 0 && count > (size_t)max ? count - (size_t)max : 0;
    for (size_t i = first; out && max > 0 && i < count; ++i) {
        frame_stats_episode_t *ep = &out[i - first];
        *ep = eps[i];
        frame_stats_episodes_fill(ep, i > 0 ? eps[i - 1].end : 0, i > 0, i + 1 < count ? eps[i + 1].start : 0,
                                  i + 1 < count, lo, hi, usual, videoFps);
    }
    free(eps);
    return (int)count;
}

int
frame_stats_getEpisode(uint64_t lo, uint64_t hi, int number, frame_stats_episode_t *out)
{
    int total = frame_stats_findEpisodes(lo, hi, 0, NULL, 0);
    if (number < 1 || number > total || !out) {
        return 0;
    }
    /* the newest (total - number + 1) start with the one wanted */
    int want = total - number + 1;
    frame_stats_episode_t *eps = (frame_stats_episode_t *)calloc((size_t)want, sizeof(*eps));
    if (!eps) {
        return 0;
    }
    int got = frame_stats_findEpisodes(lo, hi, 0, eps, want);
    if (got != total) {
        free(eps);
        return 0;
    }
    *out = eps[0];
    free(eps);
    return total;
}

typedef struct {
    double weight;
    char text[64];
} frame_stats_change_t;

void
frame_stats_episodeSummary(const frame_stats_episode_t *ep, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return;
    }
    out[0] = '\0';
    if (!ep) {
        return;
    }
    frame_stats_change_t changes[FRAME_STATS_OWNERS + 3];
    int n = 0;
    /* first the verdict: a busier bus starves the CPU; a bus no busier means the CPU had more to do */
    const char *lead = NULL;
    char leadText[64];
    if (ep->haveDma) {
        double dBusy = ep->busy - ep->baseBusy;
        if (dBusy >= 10.0) {
            snprintf(leadText, sizeof(leadText), "bus busier %.0f%%->%.0f%%", ep->baseBusy, ep->busy);
            lead = leadText;
        } else if (dBusy < 3.0) {
            lead = "bus no busier: more CPU work? (profile it)";
        }
        for (int k = 0; k < FRAME_STATS_OWNERS; ++k) {
            if (k == FRAME_STATS_IDLE) {
                continue;   /* the other side of bus busy */
            }
            double d = ep->share[k] - ep->baseShare[k];
            if (fabs(d) < 3.0) {
                continue;   /* noise */
            }
            changes[n].weight = fabs(d);
            snprintf(changes[n].text, sizeof(changes[n].text), "%s %.0f%%->%.0f%%", frame_stats_ownerName(k),
                     ep->baseShare[k], ep->share[k]);
            n++;
        }
    }
    struct { double in, base; const char *name; } writes[2] = {
        { ep->copperWrites, ep->baseCopperWrites, "copper writes" },
        { ep->writes - ep->copperWrites, ep->baseWrites - ep->baseCopperWrites, "CPU register writes" },
    };
    if (ep->blits >= 0.5 || ep->baseBlits >= 0.5) {
        double ratio = ep->baseBlitWords >= 1.0 ? ep->blitWords / ep->baseBlitWords : 99.0;
        if (ratio >= 1.5 || ratio <= 1.0 / 1.5) {
            changes[n].weight = 12.0 * fabs(log(ratio > 0.0 ? ratio : 0.01));
            snprintf(changes[n].text, sizeof(changes[n].text), "blits %.1f->%.1f a frame (%.0f->%.0f words)",
                     ep->baseBlits, ep->blits, ep->baseBlitWords, ep->blitWords);
            n++;
        }
    }
    for (int i = 0; i < 2; ++i) {
        if (writes[i].base < 1.0 && writes[i].in < 1.0) {
            continue;
        }
        double ratio = writes[i].base >= 1.0 ? writes[i].in / writes[i].base : 99.0;
        if (ratio < 1.5 && ratio > 1.0 / 1.5) {
            continue;
        }
        changes[n].weight = 10.0 * fabs(log(ratio > 0.0 ? ratio : 0.01));
        snprintf(changes[n].text, sizeof(changes[n].text), "%s %.0f->%.0f a frame", writes[i].name, writes[i].base,
                 writes[i].in);
        n++;
    }
    /* largest first */
    for (int i = 1; i < n; ++i) {
        frame_stats_change_t c = changes[i];
        int j = i;
        while (j > 0 && changes[j - 1].weight < c.weight) {
            changes[j] = changes[j - 1];
            j--;
        }
        changes[j] = c;
    }
    size_t len = 0;
    if (lead) {
        int w = snprintf(out, cap, "%s", lead);
        len = w > 0 && (size_t)w < cap ? (size_t)w : 0;
    }
    for (int i = 0; i < n && i < 4; ++i) {
        int w = snprintf(out + len, cap - len, "%s%s", len ? "; " : "", changes[i].text);
        if (w < 0 || (size_t)w >= cap - len) {
            break;
        }
        len += (size_t)w;
    }
    if (len == 0) {
        snprintf(out, cap, ep->haveDma ? "no clear change in bus use" : "no DMA data");
    }
}

long
frame_stats_exportCsv(const char *path, uint64_t lo, uint64_t hi)
{
    if (!path || !*path || hi < lo) {
        return -1;
    }
    FILE *fp = fopen(path, "w");
    if (!fp) {
        return -1;
    }
    double videoFps = frame_stats_episodes_videoFps();
    int usual = frame_stats_usualUpdate(lo, hi);
    fprintf(fp, "frame,flip,update_frames,game_fps,slow,busy_pct");
    for (int k = 0; k < FRAME_STATS_OWNERS; ++k) {
        fprintf(fp, ",%s", frame_stats_ownerName(k));
    }
    fprintf(fp, ",dma_total,custom_writes,copper_writes,blits,blit_words,vertb_acks,copper_acks,blitter_acks,"
                "display_line,marker\n");
    int marker = 0, markers = frame_stats_markerCount();
    long rows = 0;
    unsigned curUpdate = 0;   /* the game frame each video frame belongs to: from the next flip */
    uint64_t curUntil = 0;
    for (uint64_t f = lo; f <= hi; ++f) {
        const frame_stats_record_t *r = frame_stats_get(f);
        if (f > curUntil || curUntil == 0) {
            curUpdate = 0;
            for (uint64_t g = f; g <= hi && g < f + 255; ++g) {
                const frame_stats_record_t *gr = frame_stats_get(g);
                if (!gr) {
                    break;
                }
                if (gr->flip) {
                    curUpdate = gr->updateFrames;
                    curUntil = g;
                    break;
                }
            }
        }
        if (r) {
            int slow = curUpdate > (unsigned)usual && curUpdate <= frame_stats_pauseFrames();
            fprintf(fp, "%llu,%d,%u,", (unsigned long long)f, r->flip ? 1 : 0, (unsigned)r->updateFrames);
            if (curUpdate && curUpdate != 255) {
                fprintf(fp, "%.2f", videoFps / (double)curUpdate);
            }
            fprintf(fp, ",%d,", slow);
            if (r->slotTotal) {
                fprintf(fp, "%.1f", 100.0 * (1.0 - (double)r->slots[FRAME_STATS_IDLE] / (double)r->slotTotal));
            }
            for (int k = 0; k < FRAME_STATS_OWNERS; ++k) {
                fprintf(fp, ",%u", r->slots[k]);
            }
            fprintf(fp, ",%u,%u,%u,%u,%u,%u,%u,%u,", r->slotTotal, r->customWrites, r->copperWrites, (unsigned)r->blits,
                    r->blitWords, (unsigned)r->intAcks[0], (unsigned)r->intAcks[1], (unsigned)r->intAcks[2]);
            if (r->displayLine != FRAME_STATS_NO_LINE) {
                fprintf(fp, "%u", (unsigned)r->displayLine);
            }
            fputc(',', fp);
            /* markers on this frame, joined; quotes doubled */
            int firstText = 1;
            while (marker < markers) {
                const frame_stats_marker_t *m = frame_stats_markerAt(marker);
                if (!m || m->frame > f) {
                    break;
                }
                if (m->frame == f) {
                    fputs(firstText ? "\"" : " | ", fp);
                    for (const char *c = m->text; *c; ++c) {
                        if (*c == '"') {
                            fputc('"', fp);
                        }
                        fputc(*c, fp);
                    }
                    firstText = 0;
                }
                marker++;
            }
            if (!firstText) {
                fputc('"', fp);
            }
            fputc('\n', fp);
            rows++;
        }
        if (f == hi) {
            break;
        }
    }
    if (fclose(fp) != 0) {
        return -1;
    }
    return rows;
}

/*
 * Slowdown report (see frame_stats_report.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "frame_stats_report.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <SDL.h>
#include <SDL_image.h>

#include "debugger.h"
#include "frame_stats.h"
#include "frame_stats_episodes.h"
#include "frame_stats_profile.h"
#include "frame_stats_blits.h"
#include "frame_stats_phases.h"
#include "frame_stats_calls.h"
#include "libretro_host.h"
#include "machine.h"
#include "state_buffer.h"
#include "time_travel.h"

#define FRAME_STATS_REPORT_VERSION 1
#define FRAME_STATS_REPORT_TOP_FUNCS 15
#define FRAME_STATS_REPORT_CONTEXT_SECONDS 3.0
#define FRAME_STATS_REPORT_MAX_CONFIG 16384

static const char *frame_stats_report_intNames[3] = { "vertb", "copper", "blitter" };

typedef struct {
    frame_stats_episode_t ep;
    int number;                 /* 1 = oldest */
    int rank;                   /* 1 = most frames lost */
    char shot[64];              /* file name in the shots folder, "" when none */
    int profiled;
    int profileCount;
    unsigned long long profileSamples;
    frame_stats_profile_entry_t profile[FRAME_STATS_REPORT_TOP_FUNCS];
    double profileBase[FRAME_STATS_REPORT_TOP_FUNCS];   /* the same functions' share just before (or after) it */
    int haveProfileBase;
    uint64_t baseFrom, baseTo;
    char profileNote[160];
    int haveBlits;              /* the slowest game frame's blits */
    frame_stats_blit_list_t blits;
    char blitNote[160];
    int haveWaterfall;          /* the slowest game frame's loop pass cut at the phase markers */
    frame_stats_waterfall_t waterfall;
    char waterfallNote[200];
    int haveCalls, haveCallsBase;   /* time per routine in the slowest game frame, and in a normal one */
    frame_stats_calls_t calls, callsBase;
    char callsNote[200];
} frame_stats_report_ep_t;

#define FRAME_STATS_REPORT_BLIT_GROUPS 10
#define FRAME_STATS_REPORT_BLIT_LIST 200

/* ------------------------------------------------------------------------ */
/* small writers                                                            */

static void
frame_stats_report_json(FILE *fp, const char *s)
{
    fputc('"', fp);
    for (const unsigned char *c = (const unsigned char *)(s ? s : ""); *c; ++c) {
        if (*c == '"' || *c == '\\') {
            fputc('\\', fp);
            fputc(*c, fp);
        } else if (*c == '\n') {
            fputs("\\n", fp);
        } else if (*c == '\r') {
            fputs("\\r", fp);
        } else if (*c == '\t') {
            fputs("\\t", fp);
        } else if (*c < 0x20) {
            fprintf(fp, "\\u%04x", *c);
        } else {
            fputc(*c, fp);
        }
    }
    fputc('"', fp);
}

static void
frame_stats_report_html(FILE *fp, const char *s)
{
    for (const char *c = s ? s : ""; *c; ++c) {
        switch (*c) {
        case '<': fputs("&lt;", fp); break;
        case '>': fputs("&gt;", fp); break;
        case '&': fputs("&amp;", fp); break;
        case '"': fputs("&quot;", fp); break;
        default: fputc(*c, fp); break;
        }
    }
}

static void
frame_stats_report_base64File(FILE *out, const char *path)
{
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    FILE *in = fopen(path, "rb");
    if (!in) {
        return;
    }
    unsigned char b[3];
    size_t n;
    while ((n = fread(b, 1, 3, in)) > 0) {
        uint32_t v = (uint32_t)b[0] << 16 | (n > 1 ? (uint32_t)b[1] << 8 : 0) | (n > 2 ? b[2] : 0);
        fputc(tbl[(v >> 18) & 63], out);
        fputc(tbl[(v >> 12) & 63], out);
        fputc(n > 1 ? tbl[(v >> 6) & 63] : '=', out);
        fputc(n > 2 ? tbl[v & 63] : '=', out);
    }
    fclose(in);
}

static double
frame_stats_report_videoFps(void)
{
    double fps = libretro_host_getTimingFps();
    return fps >= 1.0 ? fps : 50.0;
}

static int
frame_stats_report_compareLost(const void *a, const void *b)
{
    const frame_stats_report_ep_t *x = *(frame_stats_report_ep_t *const *)a;
    const frame_stats_report_ep_t *y = *(frame_stats_report_ep_t *const *)b;
    if (x->ep.lost != y->ep.lost) {
        return x->ep.lost < y->ep.lost ? 1 : -1;
    }
    return x->number - y->number;
}

static int
frame_stats_report_saveShot(const char *path)
{
    const uint8_t *data = NULL;
    int w = 0, h = 0;
    size_t pitch = 0;
    if (!libretro_host_getFrame(&data, &w, &h, &pitch)) {
        return 0;
    }
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormatFrom((void *)data, w, h, 32, (int)pitch, SDL_PIXELFORMAT_XRGB8888);
    if (!surface) {
        return 0;
    }
    int rc = IMG_SavePNG(surface, path);
    SDL_FreeSurface(surface);
    return rc == 0;
}

/* ------------------------------------------------------------------------ */
/* the chart: game fps and bus busy over frames lo..hi as an SVG            */

static void
frame_stats_report_svg(FILE *fp, uint64_t lo, uint64_t hi, int width, int height, double videoFps, int usual,
                       const frame_stats_report_ep_t *eps, int count, int highlight)
{
    if (hi < lo) {
        return;
    }
    uint64_t span = hi - lo + 1;
    int cols = width;
    double *fps = (double *)calloc((size_t)cols, sizeof(double));
    double *busy = (double *)calloc((size_t)cols, sizeof(double));
    int *n = (int *)calloc((size_t)cols, sizeof(int));
    int *nb = (int *)calloc((size_t)cols, sizeof(int));
    if (!fps || !busy || !n || !nb) {
        free(fps); free(busy); free(n); free(nb);
        return;
    }
    /* each video frame carries the rate of the game frame it belongs to (the next flip) */
    unsigned curUpdate = 0;
    uint64_t curUntil = 0;
    int haveCur = 0;
    for (uint64_t f = lo; f <= hi; ++f) {
        const frame_stats_record_t *r = frame_stats_get(f);
        if (!haveCur || f > curUntil) {
            haveCur = 1;
            curUpdate = 0;
            curUntil = f;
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
        int c = (int)((double)(f - lo) * (double)cols / (double)span);
        if (c >= cols) {
            c = cols - 1;
        }
        if (curUpdate && curUpdate != 255) {
            fps[c] += videoFps / (double)curUpdate;
            n[c]++;
        }
        if (r && r->slotTotal) {
            busy[c] += 100.0 * (1.0 - (double)r->slots[FRAME_STATS_IDLE] / (double)r->slotTotal);
            nb[c]++;
        }
        if (f == hi) {
            break;
        }
    }
    int pad = 30;
    int plotH = height - 18;
    fprintf(fp, "<svg class=\"chart\" viewBox=\"0 0 %d %d\" width=\"100%%\" preserveAspectRatio=\"none\">\n", width + pad * 2, height);
    fprintf(fp, "<rect x=\"%d\" y=\"0\" width=\"%d\" height=\"%d\" class=\"bg\"/>\n", pad, width, plotH);
    /* episodes */
    for (int i = 0; i < count; ++i) {
        const frame_stats_episode_t *ep = &eps[i].ep;
        if (ep->end < lo || ep->start > hi) {
            continue;
        }
        double x0 = pad + (double)((ep->start < lo ? lo : ep->start) - lo) * cols / (double)span;
        double x1 = pad + (double)((ep->end > hi ? hi : ep->end) - lo + 1) * cols / (double)span;
        fprintf(fp, "<rect x=\"%.1f\" y=\"0\" width=\"%.1f\" height=\"%d\" class=\"%s\"><title>#%d: %u frames lost</title></rect>\n",
                x0, x1 - x0 < 1.0 ? 1.0 : x1 - x0, plotH, eps[i].number == highlight ? "sel" : "slow", eps[i].number,
                ep->lost);
    }
    /* grid */
    for (int k = 0; k <= 4; ++k) {
        int y = plotH - plotH * k / 4;
        fprintf(fp, "<line x1=\"%d\" y1=\"%d\" x2=\"%d\" y2=\"%d\" class=\"grid\"/>", pad, y, pad + width, y);
        fprintf(fp, "<text x=\"%d\" y=\"%d\" class=\"axl\">%d%%</text>", pad - 3, y + 4, k * 25);
        fprintf(fp, "<text x=\"%d\" y=\"%d\" class=\"axr\">%.0f</text>\n", pad + width + 3, y + 4, videoFps * k / 4.0);
    }
    /* bus busy: filled */
    fprintf(fp, "<polyline class=\"busy\" points=\"");
    for (int c = 0; c < cols; ++c) {
        if (nb[c]) {
            fprintf(fp, "%d,%.1f ", pad + c, plotH - busy[c] / nb[c] / 100.0 * plotH);
        }
    }
    fprintf(fp, "\"/>\n<polyline class=\"fps\" points=\"");
    for (int c = 0; c < cols; ++c) {
        if (n[c]) {
            fprintf(fp, "%d,%.1f ", pad + c, plotH - (fps[c] / n[c]) / videoFps * plotH);
        }
    }
    fprintf(fp, "\"/>\n");
    (void)usual;
    fprintf(fp, "<text x=\"%d\" y=\"%d\" class=\"axb\">frame %llu</text>", pad, height - 3, (unsigned long long)lo);
    fprintf(fp, "<text x=\"%d\" y=\"%d\" class=\"axb end\">frame %llu</text>\n</svg>\n", pad + width, height - 3,
            (unsigned long long)hi);
    free(fps); free(busy); free(n); free(nb);
}

/* ------------------------------------------------------------------------ */

static const frame_stats_marker_t *
frame_stats_report_markerBefore(const frame_stats_episode_t *ep)
{
    const frame_stats_marker_t *last = NULL;
    int count = frame_stats_markerCount();
    for (int m = 0; m < count; ++m) {
        const frame_stats_marker_t *mk = frame_stats_markerAt(m);
        if (!mk || mk->frame >= ep->start) {
            break;
        }
        last = mk;
    }
    return last;
}

static void
frame_stats_report_jsonPair(FILE *fp, const char *name, double base, double in)
{
    fprintf(fp, ",\"%s\":[%.2f,%.2f]", name, base, in);
}

#define FRAME_STATS_REPORT_TOP_CALLS 20

static void
frame_stats_report_callsJson(FILE *fp, const frame_stats_calls_t *c, const frame_stats_calls_t *base, int haveBase)
{
    fprintf(fp, ",\"calls\":{\"from\":%llu,\"to\":%llu,\"ms\":%.3f,\"routines\":%d", (unsigned long long)c->from,
            (unsigned long long)c->to, (double)c->total / c->clocksPerLine * c->lineMs, c->fnCount);
    if (haveBase) {
        fprintf(fp, ",\"normal_frames\":[%llu,%llu],\"normal_ms\":%.3f", (unsigned long long)base->from,
                (unsigned long long)base->to, (double)base->total / base->clocksPerLine * base->lineMs);
    }
    fputs(",\"functions\":[", fp);
    int *order = (int *)malloc((size_t)(c->fnCount ? c->fnCount : 1) * sizeof(int));
    int n = order ? frame_stats_callsByInclusive(c, order, c->fnCount) : 0, shown = 0;
    for (int i = 0; i < n && shown < FRAME_STATS_REPORT_TOP_CALLS; ++i) {
        const frame_stats_call_fn_t *fn = &c->fns[order[i]];
        if (fn->inclusive == 0 && fn->calls == 0) {
            continue;
        }
        fprintf(fp, "%s{\"name\":", shown ? "," : "");
        frame_stats_report_json(fp, fn->name);
        fprintf(fp, ",\"incl_ms\":%.3f,\"self_ms\":%.3f,\"calls\":%u", (double)fn->inclusive / c->clocksPerLine * c->lineMs,
                (double)fn->self / c->clocksPerLine * c->lineMs, fn->calls);
        if (haveBase) {
            fprintf(fp, ",\"normal_ms\":%.3f",
                    (double)frame_stats_callsInclusiveOf(base, fn->name, NULL) / base->clocksPerLine * base->lineMs);
        }
        fputc('}', fp);
        shown++;
    }
    free(order);
    fputs("]}", fp);
}

static void
frame_stats_report_callsHtml(FILE *fp, const frame_stats_calls_t *c, const frame_stats_calls_t *base, int haveBase)
{
    double ms = (double)c->total / c->clocksPerLine * c->lineMs;
    fprintf(fp, "<div class=\"muted\">time per routine in the slowest game frame (video frames %llu-%llu, %.2f ms)",
            (unsigned long long)c->from, (unsigned long long)c->to, ms);
    if (haveBase) {
        fprintf(fp, " against a normal one (frames %llu-%llu, %.2f ms)", (unsigned long long)base->from,
                (unsigned long long)base->to, (double)base->total / base->clocksPerLine * base->lineMs);
    }
    fputs("</div>\n<table><tr><th>routine</th><th>incl ms</th><th>self ms</th><th>calls</th>", fp);
    fputs(haveBase ? "<th>normal ms</th><th>change</th></tr>\n" : "<th>% of the frame</th></tr>\n", fp);
    int *order = (int *)malloc((size_t)(c->fnCount ? c->fnCount : 1) * sizeof(int));
    int n = order ? frame_stats_callsByInclusive(c, order, c->fnCount) : 0, shown = 0;
    for (int i = 0; i < n && shown < FRAME_STATS_REPORT_TOP_CALLS; ++i) {
        const frame_stats_call_fn_t *fn = &c->fns[order[i]];
        if (fn->inclusive == 0 && fn->calls == 0) {
            continue;
        }
        double inc = (double)fn->inclusive / c->clocksPerLine * c->lineMs;
        fputs("<tr><td>", fp);
        frame_stats_report_html(fp, fn->name);
        fprintf(fp, "</td><td>%.2f</td><td>%.2f</td><td>%u</td>", inc, (double)fn->self / c->clocksPerLine * c->lineMs, fn->calls);
        if (haveBase) {
            double b = (double)frame_stats_callsInclusiveOf(base, fn->name, NULL) / base->clocksPerLine * base->lineMs;
            double d = inc - b;
            fprintf(fp, "<td>%.2f</td><td%s>%+.2f</td></tr>\n", b, d >= 1.0 ? " class=\"up\"" : (d <= -1.0 ? " class=\"down\"" : ""), d);
        } else {
            fprintf(fp, "<td>%.1f</td></tr>\n", c->total ? 100.0 * (double)fn->inclusive / (double)c->total : 0.0);
        }
        shown++;
    }
    free(order);
    fputs("</table><div class=\"muted\">incl: with what it called; self: on its own; interrupts are their own rows</div>\n", fp);
}

static void
frame_stats_report_waterfallJson(FILE *fp, const frame_stats_waterfall_t *wf)
{
    fprintf(fp, ",\"waterfall\":{\"from\":%llu,\"to\":%llu,\"loop\":", (unsigned long long)wf->from, (unsigned long long)wf->to);
    frame_stats_report_json(fp, wf->loopName);
    fprintf(fp, ",\"passes\":%d,\"pass_frame\":%llu,\"lines\":%.1f,\"ms\":%.3f,\"video_frames\":%.3f,\"lines_over_one_frame\":%.1f,"
                "\"phases\":[",
            wf->passes, (unsigned long long)wf->passFrame, wf->lines, wf->ms, wf->frames,
            wf->lines - (double)wf->linesPerFrame);
    for (int p = 0; p < wf->count; ++p) {
        const frame_stats_phase_t *ph = &wf->phases[p];
        fprintf(fp, "%s{\"name\":", p ? "," : "");
        frame_stats_report_json(fp, ph->name);
        fprintf(fp, ",\"start\":%.1f,\"end\":%.1f,\"ms\":%.3f,\"blits\":%u,\"blit_words\":%u,\"blit_dma_cycles\":%u,"
                    "\"ints\":[%u,%u,%u],\"crossed_vbl\":%s}",
                ph->start, ph->end, ph->ms, ph->blits, ph->blitWords, ph->blitCycles, ph->intAcks[0], ph->intAcks[1],
                ph->intAcks[2], ph->crossedVbl ? "true" : "false");
    }
    fputs("]}", fp);
}

static void
frame_stats_report_waterfallHtml(FILE *fp, const frame_stats_waterfall_t *wf)
{
    double over = wf->lines - (double)wf->linesPerFrame;
    fputs("<div class=\"muted\">phases of the longest pass of ", fp);
    frame_stats_report_html(fp, wf->loopName);
    fprintf(fp, " (frame %llu): %.0f lines, %.2f ms = %.2f video frames", (unsigned long long)wf->passFrame, wf->lines, wf->ms,
            wf->frames);
    if (over > 0.0) {
        fprintf(fp, ", <b>%.0f lines past one frame</b>", over);
    }
    fputs("</div>\n", fp);
    /* the axis: from line 0 of the pass's first frame to its end, frame boundaries marked */
    double axis = wf->phases && wf->count ? wf->phases[wf->count - 1].end : wf->lines;
    if (axis < (double)wf->linesPerFrame) {
        axis = (double)wf->linesPerFrame;
    }
    fputs("<table><tr><th>phase</th><th>lines</th><th>ms</th><th>blits</th><th>words</th><th>blit DMA</th><th>ints</th>"
          "<th style=\"width:260px\">on the raster</th></tr>\n", fp);
    for (int p = 0; p < wf->count; ++p) {
        const frame_stats_phase_t *ph = &wf->phases[p];
        fputs("<tr><td>", fp);
        frame_stats_report_html(fp, ph->name);
        fprintf(fp, "</td><td>%.0f-%.0f</td><td>%.2f</td><td>%u</td><td>%u</td><td>%u</td><td>%u/%u/%u</td><td>", ph->start,
                ph->end, ph->ms, ph->blits, ph->blitWords, ph->blitCycles, ph->intAcks[0], ph->intAcks[1], ph->intAcks[2]);
        fputs("<svg width=\"260\" height=\"12\" style=\"display:block\">", fp);
        for (int f = 1; (double)(f * wf->linesPerFrame) < axis; ++f) {
            double x = 260.0 * (double)(f * wf->linesPerFrame) / axis;
            fprintf(fp, "<line x1=\"%.1f\" x2=\"%.1f\" y1=\"0\" y2=\"12\" stroke=\"#ff3c3c\" stroke-opacity=\".7\"/>", x, x);
        }
        double x0 = 260.0 * ph->start / axis, w = 260.0 * (ph->end - ph->start) / axis;
        fprintf(fp, "<rect x=\"%.1f\" y=\"2\" width=\"%.1f\" height=\"8\" fill=\"%s\"/></svg></td></tr>\n", x0, w < 1.0 ? 1.0 : w,
                ph->crossedVbl ? "#ffd75a" : "#7cc4ff");
    }
    fputs("</table><div class=\"muted\">lines count from line 0 of the pass's first frame; red: a new frame begins; yellow: "
          "the phase crossed it; ints: vertical blank/copper/blitter interrupts acknowledged</div>\n", fp);
}

static void
frame_stats_report_blitTotals(const frame_stats_blit_list_t *list, uint32_t *words, uint32_t *repeats)
{
    *words = 0;
    *repeats = 0;
    for (size_t i = 0; i < list->count; ++i) {
        *words += frame_stats_blitWords(&list->blits[i]);
        *repeats += list->blits[i].repeatOf ? 1u : 0u;
    }
}

static void
frame_stats_report_blitsJson(FILE *fp, const frame_stats_blit_list_t *list)
{
    uint32_t words = 0, repeats = 0;
    frame_stats_report_blitTotals(list, &words, &repeats);
    fprintf(fp, ",\"blits\":{\"from\":%llu,\"to\":%llu,\"count\":%zu,\"words\":%u,\"dma_cycles\":%u,\"dma_ms\":%.3f,"
                "\"repeats\":%u,\"estimated\":%s,\"groups\":[",
            (unsigned long long)list->from, (unsigned long long)list->to, list->count, words, list->dmaSlots,
            frame_stats_blitMicros(list->dmaSlots) / 1000.0, repeats, list->estimated ? "true" : "false");
    frame_stats_blit_group_t groups[FRAME_STATS_REPORT_BLIT_GROUPS];
    int ng = frame_stats_blitGroups(list, groups, FRAME_STATS_REPORT_BLIT_GROUPS);
    for (int g = 0; g < ng; ++g) {
        char who[128];
        frame_stats_blitWho(groups[g].pc, groups[g].copper, who, sizeof(who));
        fprintf(fp, "%s{\"who\":", g ? "," : "");
        frame_stats_report_json(fp, who);
        fprintf(fp, ",\"pc\":\"0x%06X\",\"copper\":%s,\"count\":%u,\"words\":%u,\"dma_cycles\":%u,\"repeats\":%u}",
                (unsigned)groups[g].pc, groups[g].copper ? "true" : "false", groups[g].count, groups[g].words,
                groups[g].dmaSlots, groups[g].repeats);
    }
    fputs("],\"list\":[", fp);
    size_t shown = list->count < FRAME_STATS_REPORT_BLIT_LIST ? list->count : FRAME_STATS_REPORT_BLIT_LIST;
    for (size_t i = 0; i < shown; ++i) {
        const frame_stats_blit_t *b = &list->blits[i];
        char ch[8], who[128];
        frame_stats_blitChannels(b, ch, sizeof(ch));
        frame_stats_blitWho(b->pc, b->copper, who, sizeof(who));
        fprintf(fp, "%s{\"frame\":%llu,\"line\":%u,\"who\":", i ? "," : "", (unsigned long long)b->frame, (unsigned)b->line);
        frame_stats_report_json(fp, who);
        fprintf(fp, ",\"pc\":\"0x%06X\",\"width\":%u,\"height\":%u,\"channels\":\"%s\",\"minterm\":\"%02X\",\"bltcon1\":\"%04X\","
                    "\"d\":\"0x%06X\",\"dma_cycles\":%u",
                (unsigned)b->pc, (unsigned)b->width, (unsigned)b->height, ch, (unsigned)(b->con0 & 0xFFu), (unsigned)b->con1,
                (unsigned)b->pt[3], b->dmaSlots);
        if (b->repeatOf) {
            fprintf(fp, ",\"repeat_of\":%u", (unsigned)b->repeatOf);
        }
        fputc('}', fp);
    }
    fputs("]}", fp);
}

static void
frame_stats_report_blitsHtml(FILE *fp, const frame_stats_blit_list_t *list)
{
    uint32_t words = 0, repeats = 0;
    frame_stats_report_blitTotals(list, &words, &repeats);
    fprintf(fp, "<div class=\"muted\">blits in the slowest game frame (video frames %llu-%llu): %zu blits, %u words, "
                "%u blitter DMA cycles%s (%.2f ms)%s</div>\n",
            (unsigned long long)list->from, (unsigned long long)list->to, list->count, words, list->dmaSlots,
            list->estimated ? " estimated (words x channels: the blitter is not cycle-exact in this configuration)" : "",
            frame_stats_blitMicros(list->dmaSlots) / 1000.0, repeats ? "" : ", no repeats");
    if (repeats) {
        fprintf(fp, "<div class=\"lead\">%u blit%s repeated an earlier one for the same picture (same D, size and BLTCON)</div>\n",
                repeats, repeats == 1 ? "" : "s");
    }
    frame_stats_blit_group_t groups[FRAME_STATS_REPORT_BLIT_GROUPS];
    int ng = frame_stats_blitGroups(list, groups, FRAME_STATS_REPORT_BLIT_GROUPS);
    if (ng > 0) {
        fputs("<table><tr><th>blits started by</th><th>blits</th><th>WxH words</th><th>words</th><th>DMA cycles</th><th>ms</th>"
              "<th>repeats</th></tr>\n", fp);
        for (int g = 0; g < ng; ++g) {
            char who[128], size[48];
            frame_stats_blitWho(groups[g].pc, groups[g].copper, who, sizeof(who));
            if (groups[g].minW == groups[g].maxW && groups[g].minH == groups[g].maxH) {
                snprintf(size, sizeof(size), "%ux%u", groups[g].minW, groups[g].minH);
            } else {
                snprintf(size, sizeof(size), "%u-%u x %u-%u", groups[g].minW, groups[g].maxW, groups[g].minH, groups[g].maxH);
            }
            fputs("<tr><td>", fp);
            frame_stats_report_html(fp, who);
            fprintf(fp, "</td><td>%u</td><td>%s</td><td>%u</td><td>%u</td><td>%.2f</td><td%s>%u</td></tr>\n", groups[g].count,
                    size, groups[g].words, groups[g].dmaSlots, frame_stats_blitMicros(groups[g].dmaSlots) / 1000.0,
                    groups[g].repeats ? " class=\"up\"" : "", groups[g].repeats);
        }
        fputs("</table>\n", fp);
    }
    if (list->count == 0) {
        return;
    }
    size_t shown = list->count < FRAME_STATS_REPORT_BLIT_LIST ? list->count : FRAME_STATS_REPORT_BLIT_LIST;
    fprintf(fp, "<details><summary class=\"muted\">every blit, in order (%zu)</summary><table><tr><th>#</th><th>frame</th>"
                "<th>line</th><th>WxH</th><th>ch</th><th>mt</th><th>D</th><th>DMA cycles</th><th>started by</th><th></th></tr>\n",
            list->count);
    for (size_t i = 0; i < shown; ++i) {
        const frame_stats_blit_t *b = &list->blits[i];
        char ch[8], who[128], note[48] = "";
        frame_stats_blitChannels(b, ch, sizeof(ch));
        frame_stats_blitWho(b->pc, b->copper, who, sizeof(who));
        if (b->carried) {
            snprintf(note, sizeof(note), "started earlier");
        } else if (b->repeatOf) {
            snprintf(note, sizeof(note), "repeats #%u", (unsigned)b->repeatOf);
        }
        fprintf(fp, "<tr><td>%zu</td><td>%llu</td><td>%u</td><td>%ux%u</td><td>%s</td><td>%02X</td><td>$%06X</td><td>%u</td><td>",
                i + 1, (unsigned long long)b->frame, (unsigned)b->line, (unsigned)b->width, (unsigned)b->height, ch,
                (unsigned)(b->con0 & 0xFFu), (unsigned)b->pt[3], b->dmaSlots);
        frame_stats_report_html(fp, who);
        fprintf(fp, "</td><td%s>%s</td></tr>\n", b->repeatOf ? " class=\"up\"" : "", note);
    }
    fputs("</table>", fp);
    if (shown < list->count) {
        fprintf(fp, "<div class=\"muted\">the first %zu (stats blits %llu-%llu all lists every one)</div>", shown,
                (unsigned long long)list->from, (unsigned long long)list->to);
    }
    fputs("</details>\n", fp);
}

static int
frame_stats_report_writeJson(const char *path, frame_stats_report_ep_t *eps, int count, uint64_t lo, uint64_t hi,
                             int usual, double videoFps, const char *shotsDir)
{
    FILE *fp = fopen(path, "w");
    if (!fp) {
        return 0;
    }
    /* the whole recording */
    uint64_t frames = 0, flips = 0, slow = 0, lost = 0, slowedFrames = 0;
    uint64_t slots[FRAME_STATS_OWNERS] = { 0 }, total = 0, blits = 0, blitWords = 0;
    for (uint64_t f = lo; f <= hi; ++f) {
        const frame_stats_record_t *r = frame_stats_get(f);
        if (r) {
            frames++;
            flips += r->flip;
            if (r->flip && r->updateFrames > (unsigned)usual && r->updateFrames <= frame_stats_pauseFrames()) {
                slow++;
            }
            for (int k = 0; k < FRAME_STATS_OWNERS; ++k) {
                slots[k] += r->slots[k];
            }
            total += r->slotTotal;
            blits += r->blits;
            blitWords += r->blitWords;
        }
        if (f == hi) {
            break;
        }
    }
    for (int i = 0; i < count; ++i) {
        lost += eps[i].ep.lost;
        slowedFrames += eps[i].ep.end - eps[i].ep.start + 1;
    }
    char when[32];
    time_t now = time(NULL);
    strftime(when, sizeof(when), "%Y-%m-%dT%H:%M:%S", localtime(&now));
    fprintf(fp, "{\n\"tool\":\"e9k-debugger\",\"report_version\":%d,\"created\":", FRAME_STATS_REPORT_VERSION);
    frame_stats_report_json(fp, when);
    fprintf(fp, ",\"build\":");
    frame_stats_report_json(fp, __DATE__ " " __TIME__);
    fprintf(fp, ",\n\"config\":");
    frame_stats_report_json(fp, debugger.libretro.romPath);
    /* the config's text: machine, Kickstart, memory, disks */
    FILE *cf = debugger.libretro.romPath[0] ? fopen(debugger.libretro.romPath, "rb") : NULL;
    if (cf) {
        char *text = (char *)calloc(1, FRAME_STATS_REPORT_MAX_CONFIG + 1);
        if (text) {
            size_t n = fread(text, 1, FRAME_STATS_REPORT_MAX_CONFIG, cf);
            int printable = 1;
            for (size_t i = 0; i < n; ++i) {
                if (text[i] == 0) {
                    printable = 0;
                    break;
                }
            }
            if (printable && n > 0) {
                fprintf(fp, ",\n\"config_text\":");
                frame_stats_report_json(fp, text);
            }
            free(text);
        }
        fclose(cf);
    }
    double seconds = (double)frames / videoFps;
    fprintf(fp, ",\n\"video_fps\":%.3f,\"first_frame\":%llu,\"last_frame\":%llu,\"recorded_frames\":%llu,\"seconds\":%.1f,",
            videoFps, (unsigned long long)lo, (unsigned long long)hi, (unsigned long long)frames, seconds);
    fprintf(fp, "\"game_frames\":%llu,\"game_fps\":%.2f,\"usual_update\":%d,\"usual_fps\":%.2f,\"slow_game_frames\":%llu,",
            (unsigned long long)flips, frames ? (double)flips * videoFps / (double)frames : 0.0, usual, videoFps / usual,
            (unsigned long long)slow);
    fprintf(fp, "\"episode_count\":%d,\"frames_lost\":%llu,\"time_slowed_pct\":%.1f,", count, (unsigned long long)lost,
            frames ? 100.0 * (double)slowedFrames / (double)frames : 0.0);
    fprintf(fp, "\"blits_per_frame\":%.2f,\"blit_words_per_frame\":%.0f", frames ? (double)blits / frames : 0.0,
            frames ? (double)blitWords / frames : 0.0);
    if (total) {
        fprintf(fp, ",\"dma_percent\":{");
        for (int k = 0; k < FRAME_STATS_OWNERS; ++k) {
            fprintf(fp, "%s\"%s\":%.2f", k ? "," : "", frame_stats_ownerName(k), 100.0 * (double)slots[k] / (double)total);
        }
        fprintf(fp, "}");
    }
    fprintf(fp, ",\n\"markers\":[");
    int mc = frame_stats_markerCount();
    for (int m = 0; m < mc; ++m) {
        const frame_stats_marker_t *mk = frame_stats_markerAt(m);
        fprintf(fp, "%s{\"frame\":%llu,\"text\":", m ? "," : "", (unsigned long long)mk->frame);
        frame_stats_report_json(fp, mk->text);
        fprintf(fp, "}");
    }
    fprintf(fp, "],\n\"episodes\":[\n");
    for (int i = 0; i < count; ++i) {
        const frame_stats_report_ep_t *e = &eps[i];
        const frame_stats_episode_t *ep = &e->ep;
        char summary[256];
        frame_stats_episodeSummary(ep, summary, sizeof(summary));
        fprintf(fp, "%s{\"number\":%d,\"rank\":%d,\"start\":%llu,\"end\":%llu,\"seconds\":%.2f,\"game_frames\":%u,"
                    "\"slow_game_frames\":%u,\"worst\":%u,\"worst_frame\":%llu,\"lost\":%u,\"fps\":%.2f,\"base_fps\":%.2f,"
                    "\"base_frames\":%u,\"summary\":",
                i ? ",\n" : "", e->number, e->rank, (unsigned long long)ep->start, (unsigned long long)ep->end,
                (double)(ep->end - ep->start + 1) / videoFps, ep->gameFrames, ep->slowGameFrames, ep->worst,
                (unsigned long long)ep->worstFrame, ep->lost, ep->fps, ep->baseFps, ep->baseFrames);
        frame_stats_report_json(fp, summary);
        if (ep->haveDma) {
            frame_stats_report_jsonPair(fp, "busy", ep->baseBusy, ep->busy);
            fprintf(fp, ",\"dma_percent\":{");
            for (int k = 0; k < FRAME_STATS_OWNERS; ++k) {
                fprintf(fp, "%s\"%s\":[%.2f,%.2f]", k ? "," : "", frame_stats_ownerName(k), ep->baseShare[k], ep->share[k]);
            }
            fprintf(fp, "}");
        }
        frame_stats_report_jsonPair(fp, "writes", ep->baseWrites, ep->writes);
        frame_stats_report_jsonPair(fp, "copper_writes", ep->baseCopperWrites, ep->copperWrites);
        frame_stats_report_jsonPair(fp, "blits", ep->baseBlits, ep->blits);
        frame_stats_report_jsonPair(fp, "blit_words", ep->baseBlitWords, ep->blitWords);
        fprintf(fp, ",\"interrupt_acks\":{");
        for (int k = 0; k < 3; ++k) {
            fprintf(fp, "%s\"%s\":[%.2f,%.2f]", k ? "," : "", frame_stats_report_intNames[k], ep->baseIntAcks[k],
                    ep->intAcks[k]);
        }
        fprintf(fp, "}");
        fprintf(fp, ",\"display_line\":[");
        if (ep->baseDisplayLine >= 0.0) {
            fprintf(fp, "%.1f", ep->baseDisplayLine);
        } else {
            fputs("null", fp);
        }
        fputc(',', fp);
        if (ep->displayLine >= 0.0) {
            fprintf(fp, "%.1f", ep->displayLine);
        } else {
            fputs("null", fp);
        }
        fputc(']', fp);
        fprintf(fp, ",\"markers\":[");
        int first = 1;
        for (int m = 0; m < mc; ++m) {
            const frame_stats_marker_t *mk = frame_stats_markerAt(m);
            if (!mk || mk->frame > ep->end) {
                break;
            }
            if (mk->frame >= ep->start) {
                fprintf(fp, "%s{\"frame\":%llu,\"text\":", first ? "" : ",", (unsigned long long)mk->frame);
                frame_stats_report_json(fp, mk->text);
                fputc('}', fp);
                first = 0;
            }
        }
        fputc(']', fp);
        const frame_stats_marker_t *before = frame_stats_report_markerBefore(ep);
        if (before) {
            fprintf(fp, ",\"marker_before\":{\"frame\":%llu,\"text\":", (unsigned long long)before->frame);
            frame_stats_report_json(fp, before->text);
            fputc('}', fp);
        }
        if (e->shot[0]) {
            char rel[PATH_MAX];
            snprintf(rel, sizeof(rel), "%s/%s", shotsDir, e->shot);
            fprintf(fp, ",\"screenshot\":");
            frame_stats_report_json(fp, rel);
        }
        if (e->profiled) {
            fprintf(fp, ",\"profile_samples\":%llu,\"profile\":[", e->profileSamples);
            for (int k = 0; k < e->profileCount; ++k) {
                fprintf(fp, "%s{\"name\":", k ? "," : "");
                frame_stats_report_json(fp, e->profile[k].name);
                fprintf(fp, ",\"pct\":%.2f,\"samples\":%llu,\"cycles\":%llu", e->profile[k].pct, e->profile[k].samples,
                        e->profile[k].cycles);
                if (e->haveProfileBase) {
                    fprintf(fp, ",\"base_pct\":%.2f", e->profileBase[k]);
                }
                fputc('}', fp);
            }
            fputc(']', fp);
            if (e->haveProfileBase) {
                fprintf(fp, ",\"profile_base_frames\":[%llu,%llu]", (unsigned long long)e->baseFrom,
                        (unsigned long long)e->baseTo);
            }
        }
        if (e->profileNote[0]) {
            fprintf(fp, ",\"profile_note\":");
            frame_stats_report_json(fp, e->profileNote);
        }
        if (e->haveBlits) {
            frame_stats_report_blitsJson(fp, &e->blits);
        }
        if (e->blitNote[0]) {
            fprintf(fp, ",\"blits_note\":");
            frame_stats_report_json(fp, e->blitNote);
        }
        if (e->haveWaterfall) {
            frame_stats_report_waterfallJson(fp, &e->waterfall);
        }
        if (e->haveCalls) {
            frame_stats_report_callsJson(fp, &e->calls, &e->callsBase, e->haveCallsBase);
        }
        fputc('}', fp);
    }
    fprintf(fp, "\n]\n}\n");
    return fclose(fp) == 0;
}

static void
frame_stats_report_row(FILE *fp, const char *name, double base, double in, const char *fmt, int higherIsWorse)
{
    char b[32], i[32];
    snprintf(b, sizeof(b), fmt, base);
    snprintf(i, sizeof(i), fmt, in);
    const char *cls = "";
    double d = in - base;
    double rel = base > 0.01 ? d / base : (in > 0.01 ? 1.0 : 0.0);
    if (rel > 0.15 || rel < -0.15) {
        cls = ((d > 0) == (higherIsWorse != 0)) ? " class=\"up\"" : " class=\"down\"";
    }
    fprintf(fp, "<tr><td>%s</td><td>%s</td><td%s>%s</td></tr>\n", name, b, cls, i);
}

static int
frame_stats_report_writeHtml(const char *path, frame_stats_report_ep_t **ranked, frame_stats_report_ep_t *eps, int count,
                             uint64_t lo, uint64_t hi, int usual, double videoFps, const char *shotsPath)
{
    FILE *fp = fopen(path, "w");
    if (!fp) {
        return 0;
    }
    uint64_t frames = 0, flips = 0, lost = 0, slowed = 0;
    for (uint64_t f = lo; f <= hi; ++f) {
        const frame_stats_record_t *r = frame_stats_get(f);
        if (r) {
            frames++;
            flips += r->flip;
        }
        if (f == hi) {
            break;
        }
    }
    for (int i = 0; i < count; ++i) {
        lost += eps[i].ep.lost;
        slowed += eps[i].ep.end - eps[i].ep.start + 1;
    }
    const char *cfg = debugger.libretro.romPath;
    const char *cfgName = cfg;
    for (const char *c = cfg; *c; ++c) {
        if (*c == '/' || *c == '\\') {
            cfgName = c + 1;
        }
    }
    char when[32];
    time_t now = time(NULL);
    strftime(when, sizeof(when), "%Y-%m-%d %H:%M", localtime(&now));
    fputs("<!doctype html>\n<html><head><meta charset=\"utf-8\"><title>Slowdown report", fp);
    if (*cfgName) {
        fputs(": ", fp);
        frame_stats_report_html(fp, cfgName);
    }
    fputs("</title>\n<style>\n"
          ":root{color-scheme:dark}body{font:14px/1.45 system-ui,Segoe UI,sans-serif;background:#16161a;color:#ddd;margin:24px auto;max-width:1200px;padding:0 16px}\n"
          "h1{font-size:22px;margin:0 0 4px}h2{font-size:17px;margin:28px 0 6px;border-top:1px solid #333;padding-top:18px}\n"
          ".muted{color:#888}.sum{display:flex;flex-wrap:wrap;gap:10px;margin:14px 0}\n"
          ".tile{background:#222228;border-radius:6px;padding:10px 14px;min-width:120px}.tile b{display:block;font-size:20px;color:#fff}\n"
          "table{border-collapse:collapse;margin:6px 0}td,th{padding:3px 10px;border-bottom:1px solid #2c2c33;text-align:right}td:first-child,th:first-child{text-align:left}\n"
          "th{color:#999;font-weight:normal}.up{color:#ff7a6a;font-weight:bold}.down{color:#7ad48a}\n"
          ".ep{display:grid;grid-template-columns:minmax(0,1fr) 380px;gap:18px;align-items:start}.ep img{width:100%;image-rendering:pixelated;border:1px solid #333}\n"
          ".lead{font-size:15px;color:#ffd75a;margin:4px 0 8px}svg.chart{background:#1c1c22;display:block;margin:6px 0}\n"
          "svg .bg{fill:#1c1c22}svg .grid{stroke:#fff;stroke-opacity:.08}svg .busy{fill:none;stroke:#ff78b4;stroke-width:1.2}\n"
          "svg .fps{fill:none;stroke:#f5f5f5;stroke-width:1.6}svg .slow{fill:#ff3c3c;fill-opacity:.18}svg .sel{fill:#ffe13c;fill-opacity:.28;stroke:#ffe13c}\n"
          "svg text{fill:#999;font-size:10px}svg .axl{text-anchor:end}svg .end{text-anchor:end}\n"
          "pre{background:#1c1c22;padding:10px;overflow:auto;font-size:12px}a{color:#7cc4ff}\n"
          "</style></head><body>\n", fp);
    fputs("<h1>Slowdown report</h1><div class=\"muted\">", fp);
    frame_stats_report_html(fp, cfg[0] ? cfg : "(no config)");
    fprintf(fp, " &middot; %s &middot; e9k-debugger built %s</div>\n", when, __DATE__);
    fprintf(fp, "<div class=\"sum\">"
                "<div class=\"tile\"><b>%.1f s</b>recorded (frames %llu-%llu)</div>"
                "<div class=\"tile\"><b>%.1f fps</b>game frame rate (usual %.1f)</div>"
                "<div class=\"tile\"><b>%d</b>slowdown episodes</div>"
                "<div class=\"tile\"><b>%llu</b>video frames lost</div>"
                "<div class=\"tile\"><b>%.1f%%</b>of the time slowed down</div></div>\n",
            (double)frames / videoFps, (unsigned long long)lo, (unsigned long long)hi,
            frames ? (double)flips * videoFps / (double)frames : 0.0, videoFps / usual, count, (unsigned long long)lost,
            frames ? 100.0 * (double)slowed / (double)frames : 0.0);
    fputs("<div class=\"muted\">White: game frame rate (right axis). Pink: bus busy (left axis). Red: slowdown episodes "
          "(hover for the number).</div>\n", fp);
    frame_stats_report_svg(fp, lo, hi, 1100, 170, videoFps, usual, eps, count, 0);
    if (count == 0) {
        fputs("<p>No slowdown: every game frame took the usual time.</p>\n", fp);
    } else {
        fputs("<h2>Episodes, most frames lost first</h2><table><tr><th>rank</th><th>#</th><th>frame</th><th>length</th>"
              "<th>fps (around)</th><th>lost</th><th style=\"text-align:left\">what changed</th></tr>\n", fp);
        for (int r = 0; r < count; ++r) {
            const frame_stats_report_ep_t *e = ranked[r];
            char summary[256];
            frame_stats_episodeSummary(&e->ep, summary, sizeof(summary));
            fprintf(fp, "<tr><td>%d</td><td><a href=\"#ep%d\">#%d</a></td><td>%llu</td><td>%.1f s</td><td>%.1f (%.1f)</td>"
                        "<td>%u</td><td style=\"text-align:left\">",
                    e->rank, e->number, e->number, (unsigned long long)e->ep.start,
                    (double)(e->ep.end - e->ep.start + 1) / videoFps, e->ep.fps, e->ep.baseFps, e->ep.lost);
            frame_stats_report_html(fp, summary);
            fputs("</td></tr>\n", fp);
        }
        fputs("</table>\n", fp);
    }
    uint64_t ctx = (uint64_t)(FRAME_STATS_REPORT_CONTEXT_SECONDS * videoFps);
    for (int r = 0; r < count; ++r) {
        const frame_stats_report_ep_t *e = ranked[r];
        const frame_stats_episode_t *ep = &e->ep;
        char summary[256];
        frame_stats_episodeSummary(ep, summary, sizeof(summary));
        fprintf(fp, "<h2 id=\"ep%d\">#%d &middot; rank %d &middot; frames %llu-%llu (%.1f s), %u frames lost</h2>\n", e->number,
                e->number, e->rank, (unsigned long long)ep->start, (unsigned long long)ep->end,
                (double)(ep->end - ep->start + 1) / videoFps, ep->lost);
        fputs("<div class=\"lead\">", fp);
        frame_stats_report_html(fp, summary);
        fputs("</div>\n", fp);
        uint64_t wlo = ep->start > lo + ctx ? ep->start - ctx : lo;
        uint64_t whi = ep->end + ctx < hi ? ep->end + ctx : hi;
        frame_stats_report_svg(fp, wlo, whi, 760, 120, videoFps, usual, eps, count, e->number);
        fputs("<div class=\"ep\"><div><table><tr><th></th><th>around</th><th>during</th></tr>\n", fp);
        frame_stats_report_row(fp, "game fps", ep->baseFps, ep->fps, "%.1f", 0);
        fprintf(fp, "<tr><td>slowest game frame</td><td></td><td>%u video frames (frame %llu)</td></tr>\n", ep->worst,
                (unsigned long long)ep->worstFrame);
        if (ep->haveDma) {
            frame_stats_report_row(fp, "bus busy %", ep->baseBusy, ep->busy, "%.1f", 1);
            for (int k = 0; k < FRAME_STATS_OWNERS; ++k) {
                if (k == FRAME_STATS_IDLE || (ep->share[k] < 0.05 && ep->baseShare[k] < 0.05)) {
                    continue;
                }
                char name[48];
                snprintf(name, sizeof(name), "&nbsp;&nbsp;%s %%", frame_stats_ownerName(k));
                frame_stats_report_row(fp, name, ep->baseShare[k], ep->share[k], "%.1f", 1);
            }
        }
        frame_stats_report_row(fp, "blits a frame", ep->baseBlits, ep->blits, "%.1f", 1);
        frame_stats_report_row(fp, "blit words a frame", ep->baseBlitWords, ep->blitWords, "%.0f", 1);
        frame_stats_report_row(fp, "copper writes a frame", ep->baseCopperWrites, ep->copperWrites, "%.0f", 1);
        frame_stats_report_row(fp, "CPU register writes a frame", ep->baseWrites - ep->baseCopperWrites,
                               ep->writes - ep->copperWrites, "%.0f", 1);
        for (int k = 0; k < 3; ++k) {
            char name[48];
            snprintf(name, sizeof(name), "%s interrupts a frame", frame_stats_report_intNames[k]);
            frame_stats_report_row(fp, name, ep->baseIntAcks[k], ep->intAcks[k], "%.2f", 1);
        }
        if (ep->displayLine >= 0.0 || ep->baseDisplayLine >= 0.0) {
            fprintf(fp, "<tr><td>buffer swap at line</td><td>%.0f</td><td>%.0f</td></tr>\n",
                    ep->baseDisplayLine >= 0.0 ? ep->baseDisplayLine : 0.0, ep->displayLine >= 0.0 ? ep->displayLine : 0.0);
        }
        fputs("</table>\n", fp);
        /* markers */
        int mc = frame_stats_markerCount(), shown = 0;
        const frame_stats_marker_t *before = frame_stats_report_markerBefore(ep);
        if (before) {
            fputs("<div class=\"muted\">before it: ", fp);
            frame_stats_report_html(fp, before->text);
            fprintf(fp, " (frame %llu)</div>\n", (unsigned long long)before->frame);
        }
        for (int m = 0; m < mc && shown < 12; ++m) {
            const frame_stats_marker_t *mk = frame_stats_markerAt(m);
            if (!mk || mk->frame > ep->end) {
                break;
            }
            if (mk->frame >= ep->start) {
                fprintf(fp, "<div class=\"muted\">frame %llu: ", (unsigned long long)mk->frame);
                frame_stats_report_html(fp, mk->text);
                fputs("</div>\n", fp);
                shown++;
            }
        }
        if (e->profiled) {
            if (e->haveProfileBase) {
                fprintf(fp, "<table><tr><th>where the CPU spent its time</th><th>around %%</th><th>during %%</th><th>change</th></tr>\n");
            } else {
                fprintf(fp, "<table><tr><th>where the CPU spent its time</th><th>%%</th></tr>\n");
            }
            for (int k = 0; k < e->profileCount; ++k) {
                fputs("<tr><td>", fp);
                frame_stats_report_html(fp, e->profile[k].name);
                if (e->haveProfileBase) {
                    double d = e->profile[k].pct - e->profileBase[k];
                    fprintf(fp, "</td><td>%.1f</td><td>%.1f</td><td%s>%+.1f</td></tr>\n", e->profileBase[k], e->profile[k].pct,
                            d >= 2.0 ? " class=\"up\"" : (d <= -2.0 ? " class=\"down\"" : ""), d);
                } else {
                    fprintf(fp, "</td><td>%.1f</td></tr>\n", e->profile[k].pct);
                }
            }
            fprintf(fp, "</table><div class=\"muted\">%llu samples</div>\n", e->profileSamples);
        }
        if (e->profileNote[0]) {
            fputs("<div class=\"muted\">profile: ", fp);
            frame_stats_report_html(fp, e->profileNote);
            fputs("</div>\n", fp);
        }
        if (e->haveWaterfall) {
            frame_stats_report_waterfallHtml(fp, &e->waterfall);
        }
        if (e->haveCalls) {
            frame_stats_report_callsHtml(fp, &e->calls, &e->callsBase, e->haveCallsBase);
        } else if (e->callsNote[0]) {
            fputs("<div class=\"muted\">routines: ", fp);
            frame_stats_report_html(fp, e->callsNote);
            fputs("</div>\n", fp);
        }
        if (e->waterfallNote[0]) {
            fputs("<div class=\"muted\">phases: ", fp);
            frame_stats_report_html(fp, e->waterfallNote);
            fputs("</div>\n", fp);
        }
        if (e->haveBlits) {
            frame_stats_report_blitsHtml(fp, &e->blits);
        }
        if (e->blitNote[0]) {
            fputs("<div class=\"muted\">blits: ", fp);
            frame_stats_report_html(fp, e->blitNote);
            fputs("</div>\n", fp);
        }
        fputs("</div><div>", fp);
        if (e->shot[0]) {
            char shotPath[PATH_MAX];
            snprintf(shotPath, sizeof(shotPath), "%s/%s", shotsPath, e->shot);
            fprintf(fp, "<img alt=\"frame %llu\" src=\"data:image/png;base64,", (unsigned long long)ep->worstFrame);
            frame_stats_report_base64File(fp, shotPath);
            fprintf(fp, "\"><div class=\"muted\">the slowest game frame's end (frame %llu)</div>",
                    (unsigned long long)ep->worstFrame);
        }
        fputs("</div></div>\n", fp);
    }
    /* the config */
    FILE *cf = cfg[0] ? fopen(cfg, "rb") : NULL;
    if (cf) {
        char *text = (char *)calloc(1, FRAME_STATS_REPORT_MAX_CONFIG + 1);
        if (text) {
            size_t n = fread(text, 1, FRAME_STATS_REPORT_MAX_CONFIG, cf);
            if (n > 0 && memchr(text, 0, n) == NULL) {
                fputs("<h2>Configuration</h2><pre>", fp);
                frame_stats_report_html(fp, text);
                fputs("</pre>\n", fp);
            }
            free(text);
        }
        fclose(cf);
    }
    fputs("</body></html>\n", fp);
    return fclose(fp) == 0;
}

static int
frame_stats_report_fail(char *err, size_t errCap, const char *why)
{
    if (err && errCap) {
        snprintf(err, errCap, "%s", why);
    }
    return 0;
}

int
frame_stats_writeReport(const char *path, const frame_stats_report_options_t *options, char *outBase, size_t outCap,
                        char *err, size_t errCap)
{
    if (err && errCap) {
        err[0] = '\0';
    }
    if (!path || !*path) {
        return frame_stats_report_fail(err, errCap, "no file name");
    }
    uint64_t lo = 0, hi = 0;
    if (!frame_stats_range(&lo, &hi)) {
        return frame_stats_report_fail(err, errCap, "nothing recorded");
    }
    char base[PATH_MAX];
    snprintf(base, sizeof(base), "%s", path);
    size_t len = strlen(base);
    if (len > 5 && (SDL_strcasecmp(base + len - 5, ".html") == 0 || SDL_strcasecmp(base + len - 5, ".json") == 0)) {
        base[len - 5] = '\0';
    }
    if (outBase && outCap) {
        snprintf(outBase, outCap, "%s", base);
    }
    double videoFps = frame_stats_report_videoFps();
    int usual = frame_stats_usualUpdate(lo, hi);
    int total = frame_stats_findEpisodes(lo, hi, usual, NULL, 0);
    frame_stats_episode_t *found = total ? (frame_stats_episode_t *)calloc((size_t)total, sizeof(*found)) : NULL;
    frame_stats_report_ep_t *eps = total ? (frame_stats_report_ep_t *)calloc((size_t)total, sizeof(*eps)) : NULL;
    frame_stats_report_ep_t **ranked = total ? (frame_stats_report_ep_t **)calloc((size_t)total, sizeof(*ranked)) : NULL;
    if (total && (!found || !eps || !ranked)) {
        free(found); free(eps); free(ranked);
        return frame_stats_report_fail(err, errCap, "out of memory");
    }
    if (total) {
        (void)frame_stats_findEpisodes(lo, hi, usual, found, total);
    }
    for (int i = 0; i < total; ++i) {
        eps[i].ep = found[i];
        eps[i].number = i + 1;
        ranked[i] = &eps[i];
    }
    free(found);
    if (total > 1) {
        qsort(ranked, (size_t)total, sizeof(*ranked), frame_stats_report_compareLost);
    }
    for (int r = 0; r < total; ++r) {
        ranked[r]->rank = r + 1;
    }

    /* pictures and profiles: seek around in the history, then come back */
    char shotsPath[PATH_MAX], shotsName[PATH_MAX];
    snprintf(shotsPath, sizeof(shotsPath), "%s_shots", base);
    const char *slash = shotsPath;
    for (const char *c = shotsPath; *c; ++c) {
        if (*c == '/' || *c == '\\') {
            slash = c + 1;
        }
    }
    snprintf(shotsName, sizeof(shotsName), "%s", slash);
    int wantShots = options ? options->shots : 0;
    int wantProfile = options ? options->profile : 0;
    int wantBlits = options ? options->blits : 0;
    int wantCalls = options ? options->calls : 0;
    if (total && (wantShots > 0 || wantProfile > 0 || wantBlits > 0 || wantCalls > 0)) {
        state_buffer_info_t info;
        state_buffer_getInfo(&info);
        if (info.rollingPaused || info.count < 2) {
            snprintf(err, errCap, "no history: written without pictures or profiles");
        } else {
            int paused = 0;
            if (libretro_host_debugIsPaused(&paused) && !paused) {
                (void)libretro_host_debugPause();
            }
            machine_setRunning(&debugger.machine, 0);
            uint64_t back = debugger.frameCounter;
            if (wantShots > 0) {
                (void)debugger_platform_makeDir(shotsPath);
            }
            for (int r = 0; r < total; ++r) {
                frame_stats_report_ep_t *e = ranked[r];
                int inHistory = e->ep.start >= info.oldestFrameNo && e->ep.end <= info.newestFrameNo;
                if (r < wantShots && inHistory) {
                    uint64_t restored = 0;
                    if (!time_travel_seek(e->ep.worstFrame, &restored)) {
                        char file[PATH_MAX];
                        snprintf(e->shot, sizeof(e->shot), "ep%d.png", e->number);
                        snprintf(file, sizeof(file), "%s/%s", shotsPath, e->shot);
                        if (!frame_stats_report_saveShot(file)) {
                            e->shot[0] = '\0';
                        }
                    }
                }
                if (r < wantBlits && inHistory && libretro_host_amiga_getCustomRegs()) {
                    uint64_t bFrom = 0, bTo = 0;
                    if (frame_stats_gameFrameRange(e->ep.worstFrame, &bFrom, &bTo) && bFrom >= info.oldestFrameNo) {
                        e->haveBlits = frame_stats_captureBlits(bFrom, bTo, &e->blits, e->blitNote, sizeof(e->blitNote));
                        /* the phase waterfall, when the game marks its phases (or PC markers are set) */
                        int marked = frame_stats_phases_pcCount() > 0;
                        for (size_t m = 0; e->haveBlits && !marked && m < e->blits.markCount; ++m) {
                            marked = e->blits.marks[m].kind == FRAME_STATS_MARK_WRITE;
                        }
                        if (marked) {
                            uint64_t wFrom = bFrom > info.oldestFrameNo ? bFrom - 1 : bFrom;
                            uint64_t wTo = bTo < info.newestFrameNo && bTo - wFrom + 1 < FRAME_STATS_BLITS_MAX_FRAMES ? bTo + 1 : bTo;
                            e->haveWaterfall = frame_stats_waterfall(wFrom, wTo, NULL, &e->waterfall, e->waterfallNote,
                                                                     sizeof(e->waterfallNote));
                        }
                    }
                }
                if (r < wantCalls && inHistory && frame_stats_callsAvailable()) {
                    char spec[32];
                    uint64_t cFrom = 0, cTo = 0;
                    int ep = 0;
                    snprintf(spec, sizeof(spec), "#%d", e->number);
                    if (frame_stats_callsResolve(spec, 0, &cFrom, &cTo, &ep, e->callsNote, sizeof(e->callsNote))) {
                        e->haveCalls = frame_stats_captureCalls(cFrom, cTo, &e->calls, e->callsNote, sizeof(e->callsNote));
                    }
                    char bErr[200];
                    if (e->haveCalls && frame_stats_callsResolve(spec, 1, &cFrom, &cTo, &ep, bErr, sizeof(bErr)) &&
                        cFrom >= info.oldestFrameNo) {
                        e->haveCallsBase = frame_stats_captureCalls(cFrom, cTo, &e->callsBase, bErr, sizeof(bErr));
                    }
                }
                if (r < wantProfile) {
                    if (!inHistory) {
                        snprintf(e->profileNote, sizeof(e->profileNote), "not in the time-travel history any more");
                        continue;
                    }
                    int n = frame_stats_profileFrames(e->ep.start, e->ep.end, e->profile, FRAME_STATS_REPORT_TOP_FUNCS,
                                                      &e->profileSamples, e->profileNote, sizeof(e->profileNote));
                    if (n >= 0) {
                        e->profiled = 1;
                        e->profileCount = n;
                        /* the normal frames before it (else after it), to show what grew */
                        uint64_t ctx = (uint64_t)(FRAME_STATS_REPORT_CONTEXT_SECONDS * videoFps);
                        int haveBase = 0;
                        if (e->ep.start > info.oldestFrameNo + 25) {
                            e->baseTo = e->ep.start - 1;
                            e->baseFrom = e->ep.start > info.oldestFrameNo + ctx ? e->ep.start - ctx : info.oldestFrameNo;
                            haveBase = 1;
                        } else if (e->ep.end + 25 < info.newestFrameNo) {
                            e->baseFrom = e->ep.end + 1;
                            e->baseTo = e->ep.end + ctx < info.newestFrameNo ? e->ep.end + ctx : info.newestFrameNo;
                            haveBase = 1;
                        }
                        static frame_stats_profile_entry_t base[200];
                        char baseErr[160];
                        int bn = haveBase ? frame_stats_profileFrames(e->baseFrom, e->baseTo, base, 200, NULL, baseErr,
                                                                      sizeof(baseErr))
                                          : -1;
                        if (bn >= 0) {
                            e->haveProfileBase = 1;
                            for (int k = 0; k < n; ++k) {
                                e->profileBase[k] = 0.0;
                                for (int b = 0; b < bn; ++b) {
                                    if (strcmp(base[b].name, e->profile[k].name) == 0) {
                                        e->profileBase[k] = base[b].pct;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            }
            uint64_t restored = 0;
            (void)time_travel_seek(back, &restored);
        }
    }

    char jsonPath[PATH_MAX], htmlPath[PATH_MAX];
    snprintf(jsonPath, sizeof(jsonPath), "%s.json", base);
    snprintf(htmlPath, sizeof(htmlPath), "%s.html", base);
    int ok = frame_stats_report_writeJson(jsonPath, eps, total, lo, hi, usual, videoFps, shotsName) &&
             frame_stats_report_writeHtml(htmlPath, ranked, eps, total, lo, hi, usual, videoFps, shotsPath);
    for (int i = 0; i < total; ++i) {
        frame_stats_blitListFree(&eps[i].blits);
        frame_stats_waterfallFree(&eps[i].waterfall);
        frame_stats_callsFree(&eps[i].calls);
        frame_stats_callsFree(&eps[i].callsBase);
    }
    free(eps);
    free(ranked);
    if (!ok) {
        if (err && errCap) {
            snprintf(err, errCap, "could not write %s", htmlPath);
        }
        return 0;
    }
    return 1;
}

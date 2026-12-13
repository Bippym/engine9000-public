/*
 * "stats" console command (frame statistics).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "console_cmd_internal.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "debug.h"
#include "debugger.h"
#include "frame_stats.h"
#include "frame_stats_blits.h"
#include "frame_stats_phases.h"
#include "frame_stats_calls.h"
#include "amiga_timing.h"
#include "frame_stats_calls_ui.h"
#include "console_cmd.h"
#include "frame_stats_episodes.h"
#include "frame_stats_profile.h"
#include "frame_stats_report.h"
#include "frame_stats_profile_ui.h"
#include "e9ui.h"
#include "frame_stats_ui.h"
#include "libretro_host.h"

static double
console_cmd_stats_fps(void)
{
    double fps = libretro_host_getTimingFps();
    return fps >= 1.0 ? fps : 50.0;
}

static void
console_cmd_stats_printKeep(void)
{
    size_t frames = frame_stats_getCapacity();
    debug_printf("stats: keeping %zu frames (%.0f s), %.1f MB", frames, (double)frames / console_cmd_stats_fps(),
                 (double)(frames * frame_stats_recordBytes()) / (1024.0 * 1024.0));
}

static void
console_cmd_stats_printSpan(void)
{
    double span = frame_stats_ui_getSpan();
    if (span <= 0.0) {
        debug_printf("stats: chart shows everything recorded");
    } else {
        debug_printf("stats: chart shows %.1f s", span);
    }
}

/* Episode `number` (1 = oldest), or 0. */
static int
console_cmd_stats_episode(int number, frame_stats_episode_t *out, int *outTotal)
{
    uint64_t lo = 0, hi = 0;
    if (!frame_stats_range(&lo, &hi)) {
        return 0;
    }
    int total = frame_stats_findEpisodes(lo, hi, 0, NULL, 0);
    if (outTotal) {
        *outTotal = total;
    }
    if (number < 1 || number > total) {
        return 0;
    }
    return frame_stats_getEpisode(lo, hi, number, out) != 0;
}

static void
console_cmd_stats_printEpisodes(int want)
{
    uint64_t lo = 0, hi = 0;
    if (!frame_stats_range(&lo, &hi)) {
        debug_printf("stats: nothing recorded");
        return;
    }
    frame_stats_episode_t eps[50];
    if (want < 1 || want > 50) {
        want = 10;
    }
    int usual = frame_stats_usualUpdate(lo, hi);
    int total = frame_stats_findEpisodes(lo, hi, usual, eps, want);
    double fps = console_cmd_stats_fps();
    debug_printf("stats: %d slowdown episode%s in frames %llu-%llu (usual: a game frame every %d video frame%s, %.1f fps)",
                 total, total == 1 ? "" : "s", (unsigned long long)lo, (unsigned long long)hi, usual,
                 usual == 1 ? "" : "s", fps / (double)usual);
    int shown = total < want ? total : want;
    for (int i = 0; i < shown; ++i) {
        const frame_stats_episode_t *ep = &eps[i];
        char summary[256];
        frame_stats_episodeSummary(ep, summary, sizeof(summary));
        debug_printf("  #%d  frames %llu-%llu (%.1f s)  %.1f fps (around %.1f)  lost %u  worst %u  %s",
                     total - shown + i + 1, (unsigned long long)ep->start, (unsigned long long)ep->end,
                     (double)(ep->end - ep->start + 1) / fps, ep->fps, ep->baseFps, ep->lost, ep->worst, summary);
    }
    if (total > shown) {
        debug_printf("  (the newest %d; \"stats episodes <n>\" lists more, \"stats profile <#>\" profiles one)", shown);
    } else if (total) {
        debug_printf("  (\"stats profile <#>\" replays one with the profiler on)");
    }
}

static int
console_cmd_stats_profile(int number)
{
    if (e9ui && e9ui->ctx.renderer) {
        /* the profiler window: during against around, click to source */
        return frame_stats_profile_ui_openEpisode(number);
    }
    frame_stats_episode_t ep;
    int total = 0;
    if (!console_cmd_stats_episode(number, &ep, &total)) {
        debug_error("stats: no episode #%d (there are %d)", number, total);
        return 0;
    }
    frame_stats_profile_entry_t top[12];
    unsigned long long samples = 0;
    char err[160];
    int n = frame_stats_profileFrames(ep.start, ep.end, top, 12, &samples, err, sizeof(err));
    if (n < 0) {
        debug_error("stats: profile: %s", err);
        return 0;
    }
    debug_printf("stats: episode #%d, frames %llu-%llu: %llu samples%s%s", number, (unsigned long long)ep.start,
                 (unsigned long long)ep.end, samples, err[0] ? ", " : "", err);
    for (int i = 0; i < n; ++i) {
        debug_printf("  %5.1f%%  %s", top[i].pct, top[i].name);
    }
    return 1;
}

/* stats blits <frame|from-to|#episode> [all] */
static int
console_cmd_stats_blits(int argc, char **argv)
{
    uint64_t from = 0, to = 0;
    int episode = 0, all = 0;
    const char *spec = NULL;
    char err[160];
    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "all") == 0) {
            all = 1;
        } else {
            spec = argv[i];
        }
    }
    if (!frame_stats_blitsResolve(spec, &from, &to, &episode, err, sizeof(err))) {
        debug_error("stats: blits: %s (usage: stats blits <frame>|<from>-<to>|#<episode> [all])", err);
        return 0;
    }
    frame_stats_blit_list_t list;
    if (!frame_stats_captureBlits(from, to, &list, err, sizeof(err))) {
        debug_error("stats: blits: %s", err);
        return 0;
    }
    uint32_t words = 0, repeats = 0;
    for (size_t i = 0; i < list.count; ++i) {
        words += frame_stats_blitWords(&list.blits[i]);
        repeats += list.blits[i].repeatOf ? 1u : 0u;
    }
    char where[64] = "";
    if (episode) {
        snprintf(where, sizeof(where), " (episode #%d's slowest game frame)", episode);
    }
    debug_printf("stats: blits in frames %llu-%llu%s: %zu blits, %u words, %u blitter DMA cycles (%.2f ms), %u repeat%s%s%s",
                 (unsigned long long)from, (unsigned long long)to, where, list.count, words, list.dmaSlots,
                 frame_stats_blitMicros(list.dmaSlots) / 1000.0, repeats, repeats == 1 ? "" : "s", err[0] ? " - " : "",
                 err);
    /* new pictures (frame statistics), and the CPU's copper-list / bitplane-pointer writes unless every frame has one */
    int swapFrames = 0, frames = 0;
    for (uint64_t f = from; f <= to && f - from < FRAME_STATS_BLITS_MAX_FRAMES; ++f) {
        frames++;
        swapFrames += list.swapLine[f - from] != FRAME_STATS_BLITS_NO_LINE;
    }
    for (uint64_t f = from; f <= to && f - from < FRAME_STATS_BLITS_MAX_FRAMES; ++f) {
        const frame_stats_record_t *r = frame_stats_get(f);
        uint16_t line = list.swapLine[f - from];
        char swap[64] = "";
        if (line != FRAME_STATS_BLITS_NO_LINE && swapFrames < frames) {
            snprintf(swap, sizeof(swap), "buffer swap written at line %u", (unsigned)line);
        }
        if (r && r->flip) {
            debug_printf("  frame %llu: new picture shown (that game frame took %u video frame%s)%s%s", (unsigned long long)f,
                         (unsigned)r->updateFrames, r->updateFrames == 1 ? "" : "s", swap[0] ? "; " : "", swap);
        } else if (swap[0]) {
            debug_printf("  frame %llu: %s", (unsigned long long)f, swap);
        }
    }
    if (swapFrames == frames && frames > 1) {
        debug_printf("  (the CPU writes a copper list or bitplane pointer every frame, at line %u)", (unsigned)list.swapLine[0]);
    }
    frame_stats_blit_group_t groups[12];
    int ng = frame_stats_blitGroups(&list, groups, 12);
    if (ng > 0) {
        debug_printf("  by who started them:   cycles      ms  blits   words  sizes (WxH words)");
        for (int g = 0; g < ng; ++g) {
            char who[128];
            frame_stats_blitWho(groups[g].pc, groups[g].copper, who, sizeof(who));
            char size[48];
            if (groups[g].minW == groups[g].maxW && groups[g].minH == groups[g].maxH) {
                snprintf(size, sizeof(size), "%ux%u", groups[g].minW, groups[g].minH);
            } else {
                snprintf(size, sizeof(size), "%u-%ux%u-%u", groups[g].minW, groups[g].maxW, groups[g].minH, groups[g].maxH);
            }
            char rep[32] = "";
            if (groups[g].repeats) {
                snprintf(rep, sizeof(rep), "  %u repeat%s", groups[g].repeats, groups[g].repeats == 1 ? "" : "s");
            }
            debug_printf("  %-22.22s %7u %7.2f %6u %7u  %s%s", who, groups[g].dmaSlots,
                         frame_stats_blitMicros(groups[g].dmaSlots) / 1000.0, groups[g].count, groups[g].words, size, rep);
        }
    }
    size_t show = all ? list.count : (list.count < 40 ? list.count : 40);
    if (show) {
        debug_printf("  #   frame line:hpos-end    WxH     ch    mt    D        cycles  who");
    }
    for (size_t i = 0; i < show; ++i) {
        const frame_stats_blit_t *b = &list.blits[i];
        char ch[8], who[128], end[24], note[48] = "";
        frame_stats_blitChannels(b, ch, sizeof(ch));
        frame_stats_blitWho(b->pc, b->copper, who, sizeof(who));
        if (b->dmaSlots == 0) {
            snprintf(end, sizeof(end), "?");
        } else if (b->endFrame != b->frame) {
            snprintf(end, sizeof(end), "%u (+%llu)", (unsigned)b->endLine, (unsigned long long)(b->endFrame - b->frame));
        } else {
            snprintf(end, sizeof(end), "%u", (unsigned)b->endLine);
        }
        if (b->carried) {
            snprintf(note, sizeof(note), "  (started before frame %llu)", (unsigned long long)from);
        } else if (b->repeatOf) {
            snprintf(note, sizeof(note), "  (repeats #%u)", (unsigned)b->repeatOf);
        }
        if (!b->finished) {
            size_t len = strlen(note);
            snprintf(note + len, sizeof(note) - len, "  (still running)");
        }
        debug_printf("  %-3zu %-5llu %3u:%-3u-%-8s %4ux%-4u %-5s %02X  $%06X %7u  %s%s", i + 1, (unsigned long long)b->frame,
                     (unsigned)b->line, (unsigned)b->hpos, end, (unsigned)b->width, (unsigned)b->height, ch,
                     (unsigned)(b->con0 & 0xFFu), (unsigned)b->pt[3], b->dmaSlots, who, note);
    }
    if (show < list.count) {
        debug_printf("  (the first %zu of %zu; \"stats blits %s all\" lists every one)", show, list.count, spec);
    }
    frame_stats_blitListFree(&list);
    return 1;
}

static void
console_cmd_stats_printPhases(void)
{
    int n = frame_stats_phases_pcCount(), w = frame_stats_phases_writeNameCount();
    debug_printf("stats: phase markers: writes to $DFF1FE (move.w #id,$dff1fe) always count; %d PC marker%s%s", n,
                 n == 1 ? "" : "s", n ? ":" : " (\"stats phases add <symbol|address> [name]\")");
    for (int i = 0; i < n; ++i) {
        uint32_t pc = 0;
        const char *name = NULL;
        char who[128];
        frame_stats_phases_pcAt(i, &pc, &name);
        frame_stats_blitWho(pc, 0, who, sizeof(who));
        debug_printf("  %d  $%06X  %s%s%s", i + 1, (unsigned)pc, who, name && name[0] ? "  as " : "", name ? name : "");
    }
    for (int i = 0; i < w; ++i) {
        uint16_t id = 0;
        const char *name = NULL;
        frame_stats_phases_writeNameAt(i, &id, &name);
        debug_printf("  id $%04X  %s", (unsigned)id, name);
    }
}

/* stats phases [add <loc> [name]|del <name|loc>|name <id> [text]|clear] */
static int
console_cmd_stats_phases(int argc, char **argv)
{
    if (argc >= 4 && strcmp(argv[2], "add") == 0) {
        uint32_t pc = 0;
        if (!console_cmd_break_resolveLocation("stats phases", argv[3], &pc)) {
            return 0;
        }
        if (frame_stats_phases_addPc(pc, argc >= 5 ? argv[4] : NULL) < 0) {
            debug_error("stats: phases: at most %d PC markers", FRAME_STATS_MAX_PC_MARKERS);
            return 0;
        }
    } else if (argc >= 4 && strcmp(argv[2], "del") == 0) {
        uint32_t pc = 0;
        if (!frame_stats_phases_removePc(argv[3], 0, 0) &&
            !(console_cmd_break_resolveLocation("stats phases", argv[3], &pc) && frame_stats_phases_removePc(NULL, pc, 1))) {
            debug_error("stats: phases: no PC marker %s", argv[3]);
            return 0;
        }
    } else if (argc >= 4 && strcmp(argv[2], "name") == 0) {
        char *end = NULL;
        const char *num = argv[3][0] == '$' ? argv[3] + 1 : argv[3];
        unsigned long id = strtoul(num, &end, argv[3][0] == '$' ? 16 : 0);
        if (!end || *end || id > 0xFFFFu) {
            debug_error("stats: phases: name takes an id (1, $10, 0x10) and a name");
            return 0;
        }
        frame_stats_phases_nameWrite((uint16_t)id, argc >= 5 ? argv[4] : "");
    } else if (argc >= 3 && strcmp(argv[2], "clear") == 0) {
        frame_stats_phases_clear();
    } else if (argc >= 3) {
        debug_error("stats: usage: stats phases [add <symbol|address> [name]|del <name|address>|name <id> [text]|clear]");
        return 0;
    }
    console_cmd_stats_printPhases();
    return 1;
}

/* stats waterfall <frame|from-to|#episode> [start=<marker>] */
static int
console_cmd_stats_waterfall(int argc, char **argv)
{
    uint64_t from = 0, to = 0;
    int episode = 0;
    const char *spec = NULL, *start = NULL;
    char err[200];
    for (int i = 2; i < argc; ++i) {
        if (strncmp(argv[i], "start=", 6) == 0) {
            start = argv[i] + 6;
        } else {
            spec = argv[i];
        }
    }
    if (!frame_stats_waterfallResolve(spec, &from, &to, &episode, err, sizeof(err))) {
        debug_error("stats: waterfall: %s (usage: stats waterfall <frame>|<from>-<to>|#<episode> [start=<marker>])", err);
        return 0;
    }
    frame_stats_waterfall_t wf;
    if (!frame_stats_waterfall(from, to, start, &wf, err, sizeof(err))) {
        debug_error("stats: waterfall: %s", err);
        return 0;
    }
    char where[64] = "";
    if (episode) {
        snprintf(where, sizeof(where), " (episode #%d's slowest game frame)", episode);
    }
    double over = wf.lines - (double)wf.linesPerFrame;
    char overText[64] = "";
    if (over > 0.0) {
        snprintf(overText, sizeof(overText), ", %.0f lines past one frame", over);
    }
    debug_printf("stats: waterfall of frames %llu-%llu%s: the longest pass of %s (frame %llu) took %.0f lines, %.2f ms = %.2f "
                 "video frames%s (%d pass%s seen)%s%s",
                 (unsigned long long)from, (unsigned long long)to, where, wf.loopName, (unsigned long long)wf.passFrame,
                 wf.lines, wf.ms, wf.frames, overText, wf.passes, wf.passes == 1 ? "" : "es", err[0] ? " - " : "", err);
    debug_printf("  phase                          lines         ms   blits   words  blit DMA  interrupts");
    for (int p = 0; p < wf.count; ++p) {
        const frame_stats_phase_t *ph = &wf.phases[p];
        char lines[32], ints[48] = "";
        snprintf(lines, sizeof(lines), "%.0f-%.0f%s", ph->start, ph->end, ph->exact ? "" : "~");
        static const char *intNames[3] = { "vertb", "copper", "blit" };
        for (int k = 0; k < 3; ++k) {
            if (ph->intAcks[k]) {
                size_t len = strlen(ints);
                snprintf(ints + len, sizeof(ints) - len, "%s%s x%u", len ? " " : "", intNames[k], ph->intAcks[k]);
            }
        }
        debug_printf("  %-28.28s %-11s %6.2f  %6u  %6u  %8u  %s%s", ph->name, lines, ph->ms, ph->blits, ph->blitWords,
                     ph->blitCycles, ints, ph->crossedVbl ? "  <-- crossed VBL" : "");
    }
    debug_printf("  (lines count from line 0 of frame %llu and carry on past %d; ~ = placed from the cycle counter, a "
                 "few lines out)",
                 (unsigned long long)wf.passFrame, wf.linesPerFrame - 1);
    frame_stats_waterfallFree(&wf);
    return 1;
}

static void
console_cmd_stats_printCallNode(const frame_stats_calls_t *c, int node, int maxDepth, double minPct, int *lines, int maxLines)
{
    for (int n = node; n >= 0 && *lines < maxLines; n = c->nodes[n].nextSibling) {
        const frame_stats_call_node_t *nd = &c->nodes[n];
        double pct = c->total ? 100.0 * (double)nd->inclusive / (double)c->total : 0.0;
        if (pct < minPct) {
            continue;
        }
        char indent[64];
        int d = nd->depth < 20 ? nd->depth : 20;
        memset(indent, ' ', (size_t)d * 2);
        indent[d * 2] = '\0';
        char calls[24] = "";
        if (nd->calls > 1) {
            snprintf(calls, sizeof(calls), " x%u", nd->calls);
        }
        debug_printf("  %5.1f%% %7.2f ms %6.1f self  %s%s%s", pct, (double)nd->inclusive / c->clocksPerLine * c->lineMs,
                     c->total ? 100.0 * (double)nd->self / (double)c->total : 0.0, indent, c->fns[nd->fn].name, calls);
        (*lines)++;
        if (nd->depth + 1 < maxDepth) {
            console_cmd_stats_printCallNode(c, nd->firstChild, maxDepth, minPct, lines, maxLines);
        }
    }
}

/* stats calls <frame|from-to|#episode> [diff] [depth=N] [min=PCT] [flat] */
static int
console_cmd_stats_calls(int argc, char **argv)
{
    const char *spec = NULL;
    int diff = 0, flat = 0, depth = 8;
    double minPct = 0.5;
    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "diff") == 0) {
            diff = 1;
        } else if (strcmp(argv[i], "flat") == 0) {
            flat = 1;
        } else if (strncmp(argv[i], "depth=", 6) == 0) {
            depth = atoi(argv[i] + 6);
        } else if (strncmp(argv[i], "min=", 4) == 0) {
            minPct = atof(argv[i] + 4);
        } else {
            spec = argv[i];
        }
    }
    uint64_t from = 0, to = 0;
    int episode = 0;
    char err[200];
    if (!frame_stats_callsResolve(spec, 0, &from, &to, &episode, err, sizeof(err))) {
        debug_error("stats: calls: %s (usage: stats calls <frame>|<from>-<to>|#<episode> [diff] [flat] [depth=N] [min=PCT])", err);
        return 0;
    }
    frame_stats_calls_t c;
    if (!frame_stats_captureCalls(from, to, &c, err, sizeof(err))) {
        debug_error("stats: calls: %s", err);
        return 0;
    }
    double totalMs = (double)c.total / c.clocksPerLine * c.lineMs;
    char where[64] = "";
    if (episode) {
        snprintf(where, sizeof(where), " (episode #%d's slowest game frame)", episode);
    }
    debug_printf("stats: calls in frames %llu-%llu%s: %.2f ms, %d routines, %u events%s%s", (unsigned long long)from,
                 (unsigned long long)to, where, totalMs, c.fnCount, c.events, err[0] ? " - " : "", err);
    frame_stats_calls_t base;
    int haveBase = 0;
    if (diff) {
        uint64_t bFrom = 0, bTo = 0;
        int unused = 0;
        char bErr[200];
        if (frame_stats_callsResolve(spec, 1, &bFrom, &bTo, &unused, bErr, sizeof(bErr)) &&
            frame_stats_captureCalls(bFrom, bTo, &base, bErr, sizeof(bErr))) {
            haveBase = 1;
            debug_printf("  against a normal game frame, frames %llu-%llu: %.2f ms", (unsigned long long)bFrom,
                         (unsigned long long)bTo, (double)base.total / base.clocksPerLine * base.lineMs);
        } else {
            debug_error("stats: calls: no normal frame to compare with: %s", bErr);
        }
    }
    if (flat || haveBase) {
        int *order = (int *)malloc((size_t)(c.fnCount ? c.fnCount : 1) * sizeof(int));
        int n = order ? frame_stats_callsByInclusive(&c, order, 40) : 0;
        debug_printf(haveBase ? "  routine                                incl ms  self ms   calls   normal ms  change"
                              : "  routine                                incl ms  self ms   calls   %% of frame");
        for (int i = 0; i < n; ++i) {
            const frame_stats_call_fn_t *fn = &c.fns[order[i]];
            if (fn->inclusive == 0 && fn->calls == 0) {
                continue;   /* only seen outside the frames */
            }
            double inc = (double)fn->inclusive / c.clocksPerLine * c.lineMs;
            double self = (double)fn->self / c.clocksPerLine * c.lineMs;
            if (haveBase) {
                uint32_t bCalls = 0;
                double b = (double)frame_stats_callsInclusiveOf(&base, fn->name, &bCalls) / base.clocksPerLine * base.lineMs;
                debug_printf("  %-36.36s %8.2f %8.2f %7u %10.2f %+7.2f", fn->name, inc, self, fn->calls, b, inc - b);
            } else {
                debug_printf("  %-36.36s %8.2f %8.2f %7u %8.1f%%", fn->name, inc, self, fn->calls,
                             c.total ? 100.0 * (double)fn->inclusive / (double)c.total : 0.0);
            }
        }
        free(order);
    } else {
        debug_printf("  incl%%   incl ms  self%%  call tree (min %.1f%%, depth %d)", minPct, depth);
        int lines = 0, first = -1;
        for (int i = 0; i < c.nodeCount && first < 0; ++i) {
            if (c.nodes[i].parent < 0) {
                first = i;
            }
        }
        console_cmd_stats_printCallNode(&c, first, depth, minPct, &lines, 200);
    }
    if (haveBase) {
        frame_stats_callsFree(&base);
    }
    frame_stats_callsFree(&c);
    if (e9ui && e9ui->ctx.renderer) {
        (void)frame_stats_calls_ui_open(from, to, episode);   /* the flame chart and tree */
    }
    return 1;
}

/* stats [on|off|clear|window|pause|record|glass [on|off|10-90]|span [seconds|all]|keep [seconds]|episodes [n]|profile <#>|export <file>|
 *        markers [prefix|all]|blits <frame|from-to|#episode> [all]|phases ...|waterfall ...]: per-frame statistics, slowdown episodes and the chart window */
int
console_cmd_stats_command(int argc, char **argv)
{
    if (argc >= 2) {
        if (strcmp(argv[1], "on") == 0) {
            frame_stats_setEnabled(1);
            (void)frame_stats_ui_open();
        } else if (strcmp(argv[1], "off") == 0) {
            frame_stats_setEnabled(0);
            frame_stats_ui_close();
        } else if (strcmp(argv[1], "clear") == 0) {
            frame_stats_clear();
        } else if (strcmp(argv[1], "window") == 0) {
            if (frame_stats_ui_isOpen()) {
                frame_stats_ui_close();
            } else if (!frame_stats_ui_open()) {
                debug_error("stats: no window (headless?)");
            }
        } else if (strcmp(argv[1], "pause") == 0 || strcmp(argv[1], "record") == 0) {
            frame_stats_ui_setPaused(strcmp(argv[1], "pause") == 0);
            debug_printf("stats: %s", frame_stats_isRecording()
                                          ? "recording (statistics and history start here)"
                                          : "recording paused (what was recorded stays; \"stats record\" starts afresh)");
            return 1;
        } else if (strcmp(argv[1], "glass") == 0) {
            int pct = 0;
            int on = frame_stats_ui_getGlass(&pct);
            if (argc >= 3) {
                if (strcmp(argv[2], "on") == 0) {
                    on = 1;
                } else if (strcmp(argv[2], "off") == 0) {
                    on = 0;
                } else {
                    char *end = NULL;
                    long v = strtol(argv[2], &end, 10);
                    if (!end || *end || v < 10 || v > 90) {
                        debug_error("stats: glass takes on, off or a percentage 10-90");
                        return 0;
                    }
                    on = 1;
                    pct = (int)v;
                }
                frame_stats_ui_setGlass(on, pct);
            }
            on = frame_stats_ui_getGlass(&pct);
            debug_printf("stats: glass %s (%d%% of the picture shows through while the window is over it and the mouse is not)",
                         on ? "on" : "off", pct);
            return 1;
        } else if (strcmp(argv[1], "loop") == 0) {
            uint64_t now = debugger.frameCounter, a = 0, b = 0;
            int playing = 0;
            int have = frame_stats_ui_getLoop(&a, &b, &playing);
            if (argc >= 3) {
                const char *w = argv[2];
                if (strcmp(w, "play") == 0 || strcmp(w, "stop") == 0) {
                    if (!frame_stats_ui_playLoop(strcmp(w, "play") == 0)) {
                        return 0;
                    }
                } else if (strcmp(w, "off") == 0 || strcmp(w, "clear") == 0) {
                    frame_stats_ui_clearLoop();
                } else if (strcmp(w, "start") == 0) {
                    frame_stats_ui_setLoop(now, have && b > now ? b : now);
                } else if (strcmp(w, "end") == 0) {
                    frame_stats_ui_setLoop(have && a < now ? a : now, now);
                } else {
                    char *end = NULL;
                    unsigned long long from = strtoull(w, &end, 10);
                    unsigned long long to = 0;
                    int ok = end && end != w;
                    if (ok && *end == '-') {
                        char *e2 = NULL;
                        to = strtoull(end + 1, &e2, 10);
                        ok = e2 && e2 != end + 1 && !*e2;
                    } else if (ok && !*end && argc >= 4) {
                        char *e2 = NULL;
                        to = strtoull(argv[3], &e2, 10);
                        ok = e2 && e2 != argv[3] && !*e2;
                    } else {
                        ok = 0;
                    }
                    if (!ok) {
                        debug_error("stats: usage: stats loop [<from> <to>|<from>-<to>|start|end|play|stop|off]");
                        return 0;
                    }
                    frame_stats_ui_setLoop((uint64_t)from, (uint64_t)to);
                }
                have = frame_stats_ui_getLoop(&a, &b, &playing);
            }
            if (have) {
                debug_printf("stats: loop %llu-%llu (%llu frames)%s", (unsigned long long)a, (unsigned long long)b,
                             (unsigned long long)(b - a + 1), playing ? ", playing" : "");
            } else {
                debug_printf("stats: no loop range (Shift+drag in the chart, I/O keys, or stats loop <from> <to>)");
            }
            return 1;
        } else if (strcmp(argv[1], "span") == 0) {
            if (argc >= 3) {
                char *end = NULL;
                double seconds = strcmp(argv[2], "all") == 0 ? 0.0 : strtod(argv[2], &end);
                if (strcmp(argv[2], "all") != 0 && (!end || *end || seconds <= 0.0)) {
                    debug_error("stats: span takes seconds or \"all\"");
                    return 0;
                }
                frame_stats_ui_setSpan(seconds);
            }
            console_cmd_stats_printSpan();
            return 1;
        } else if (strcmp(argv[1], "keep") == 0) {
            if (argc >= 3) {
                char *end = NULL;
                double seconds = strtod(argv[2], &end);
                if (!end || *end || seconds <= 0.0) {
                    debug_error("stats: keep takes seconds");
                    return 0;
                }
                if (!frame_stats_setCapacity((size_t)(seconds * console_cmd_stats_fps() + 0.5))) {
                    debug_error("stats: not enough memory");
                    return 0;
                }
            }
            console_cmd_stats_printKeep();
            return 1;
        } else if (strcmp(argv[1], "episodes") == 0) {
            console_cmd_stats_printEpisodes(argc >= 3 ? atoi(argv[2]) : 10);
            return 1;
        } else if (strcmp(argv[1], "profile") == 0) {
            if (argc < 3 || atoi(argv[2]) < 1) {
                debug_error("stats: usage: stats profile <episode #>");
                return 0;
            }
            return console_cmd_stats_profile(atoi(argv[2]));
        } else if (strcmp(argv[1], "blits") == 0) {
            return console_cmd_stats_blits(argc, argv);
        } else if (strcmp(argv[1], "phases") == 0) {
            return console_cmd_stats_phases(argc, argv);
        } else if (strcmp(argv[1], "waterfall") == 0) {
            return console_cmd_stats_waterfall(argc, argv);
        } else if (strcmp(argv[1], "calls") == 0) {
            return console_cmd_stats_calls(argc, argv);
        } else if (strcmp(argv[1], "export") == 0) {
            uint64_t lo = 0, hi = 0;
            if (argc < 3) {
                debug_error("stats: usage: stats export <file.csv>");
                return 0;
            }
            if (!frame_stats_range(&lo, &hi)) {
                debug_error("stats: nothing recorded");
                return 0;
            }
            long rows = frame_stats_exportCsv(argv[2], lo, hi);
            if (rows < 0) {
                debug_error("stats: could not write %s", argv[2]);
                return 0;
            }
            debug_printf("stats: wrote %ld frames to %s", rows, argv[2]);
            return 1;
        } else if (strcmp(argv[1], "slowdowns") == 0) {
            if (frame_stats_profile_ui_isOpen()) {
                frame_stats_profile_ui_close();
            } else if (!frame_stats_profile_ui_open()) {
                debug_error("stats: no window (headless?)");
            }
            return 1;
        } else if (strcmp(argv[1], "report") == 0) {
            frame_stats_report_options_t opt = { 10, 5, 10, 5 };
            const char *path = NULL;
            for (int i = 2; i < argc; ++i) {
                if (strncmp(argv[i], "shots=", 6) == 0) {
                    opt.shots = atoi(argv[i] + 6);
                } else if (strncmp(argv[i], "profile=", 8) == 0) {
                    opt.profile = atoi(argv[i] + 8);
                } else if (strncmp(argv[i], "blits=", 6) == 0) {
                    opt.blits = atoi(argv[i] + 6);
                } else if (strncmp(argv[i], "calls=", 6) == 0) {
                    opt.calls = atoi(argv[i] + 6);
                } else {
                    path = argv[i];
                }
            }
            if (!path) {
                debug_error("stats: usage: stats report <file> [shots=N] [profile=N] [blits=N] [calls=N]");
                return 0;
            }
            char base[PATH_MAX], err[160];
            if (!frame_stats_writeReport(path, &opt, base, sizeof(base), err, sizeof(err))) {
                debug_error("stats: report: %s", err);
                return 0;
            }
            debug_printf("stats: wrote %s.html and %s.json%s%s", base, base, err[0] ? " - " : "", err);
            return 1;
        } else if (strcmp(argv[1], "markers") == 0) {
            if (argc >= 3) {
                frame_stats_setMarkerPrefix(strcmp(argv[2], "all") == 0 ? "" : argv[2]);
            }
            const char *prefix = frame_stats_getMarkerPrefix();
            int count = frame_stats_markerCount();
            debug_printf("stats: %d marker%s from the game's debug text%s%s%s", count, count == 1 ? "" : "s",
                         prefix[0] ? " (lines starting \"" : " (every line)", prefix, prefix[0] ? "\")" : "");
            for (int i = count > 10 ? count - 10 : 0; i < count; ++i) {
                const frame_stats_marker_t *m = frame_stats_markerAt(i);
                if (m) {
                    debug_printf("  frame %llu  %s", (unsigned long long)m->frame, m->text);
                }
            }
            return 1;
        } else {
            debug_error("stats: usage: stats [on|off|clear|window|pause|record|span [seconds|all]|keep [seconds]|loop [<from> <to>|play|stop|off]|"
                        "episodes [n]|profile <#>|blits <frame|from-to|#ep> [all]|phases [add|del|name|clear]|waterfall <frame|from-to|#ep>|calls <frame|from-to|#ep> [diff|flat]|export <file>|report <file> [shots=N] [profile=N]|markers [prefix|all]]");
            return 0;
        }
    }
    uint64_t lo = 0, hi = 0;
    if (!frame_stats_range(&lo, &hi)) {
        debug_printf("stats: %s, nothing recorded yet%s", frame_stats_isRecording() ? "on" : (frame_stats_isEnabled() ? "paused" : "off"),
                     frame_stats_isEnabled() ? " (the chart window fills in as frames run)" : "");
        return 1;
    }
    uint64_t frames = 0, flips = 0, slow = 0;
    for (uint64_t f = lo; f <= hi; ++f) {
        const frame_stats_record_t *r = frame_stats_get(f);
        if (r) {
            frames++;
            flips += r->flip;
            slow += r->updateFrames >= 2 && r->updateFrames <= frame_stats_pauseFrames();   /* longer is a pause */
        }
    }
    double fps = libretro_host_getTimingFps();
    if (fps < 1.0) {
        fps = 50.0;
    }
    amiga_timing_t timing;
    char video[64] = "";
    if (libretro_host_amiga_getCustomRegs()) {
        amiga_timing_get(&timing);
        amiga_timing_describe(&timing, video, sizeof(video));
    }
    debug_printf("stats: %s%s%s, frames %llu-%llu: %llu game frames (%.1f fps), %llu took 2 video frames up to a second",
                 frame_stats_isRecording() ? "on" : (frame_stats_isEnabled() ? "paused" : "off"), video[0] ? ", " : "", video,
                 (unsigned long long)lo, (unsigned long long)hi,
                 (unsigned long long)flips, frames ? (double)flips * fps / (double)frames : 0.0,
                 (unsigned long long)slow);
    return 1;
}

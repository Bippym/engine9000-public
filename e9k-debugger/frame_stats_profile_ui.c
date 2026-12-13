/*
 * Slowdown window (see frame_stats_profile_ui.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "e9ui_menu.h"
#include "frame_stats_profile_ui.h"
#include "frame_stats_phases.h"
#include "frame_stats_calls.h"
#include "frame_stats_calls_ui.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "alloc.h"
#include "console_cmd.h"
#include "debug.h"
#include "debugger.h"
#include "e9ui.h"
#include "e9ui_scrollbar.h"
#include "e9ui_text_cache.h"
#include "e9ui_window.h"
#include "frame_stats.h"
#include "frame_stats_episodes.h"
#include "frame_stats_profile.h"
#include "frame_stats_ui.h"
#include "libretro_host.h"
#include "profile_heat.h"
#include "source_pane.h"
#include "state_buffer.h"
#include "step_player.h"
#include "time_travel.h"
#include "ui.h"

#define FSPU_MAX_EPISODES 200          /* the newest ones listed */
#define FSPU_CHILDREN 12               /* hottest addresses shown when a function is opened */
#define FSPU_FLAT_CHILDREN 25          /* ...when a profile is one block, its addresses directly */
#define FSPU_MAX_ROWS 512
#define FSPU_BASE_SECONDS 3.0          /* normal frames compared */
#define FSPU_BLOCK_GAP 64u             /* addresses without a symbol this close form one block */
#define FSPU_MIN_PCT 0.05              /* rows under this both during and around are hidden */

typedef struct {
    char name[96];
    unsigned long long cost, baseCost;
    double pct, basePct, delta;
    int hot;            /* its costliest address in in[] */
    int addresses;      /* sampled addresses in it (during) */
    int expanded;
    int id;             /* its index when made (groupId[] refers to it) */
} fspu_group_t;

/* One episode's profile: the replay of its frames and of the normal frames before it. */
typedef struct {
    analyse_profile_sample_entry *in, *base;
    size_t inCount, baseCount;
    unsigned long long total, baseTotal, samples, baseSamples;
    int useCycles, haveBase;
    uint64_t baseFrom, baseTo;
    char note[200];
    fspu_group_t *groups;
    int groupCount;
    int groupedAs;      /* grouping the groups were made with, -1: none yet */
    uint32_t *blockLo, *blockHi;
    int blockCount;
    /* worked out once, so drawing does no lookups */
    int *groupId;       /* per address in in[]: its group's id */
    int *order;         /* in[] indices, costliest first */
    double *inBasePct;  /* per address in in[]: its share around the episode */
    char (*desc)[128];  /* per address: source line or instruction, filled when first shown */
    unsigned char *descDone;
    int haveWaterfall;  /* the slowest game frame's loop pass cut at the phase markers */
    frame_stats_waterfall_t waterfall;
    char waterfallNote[200];
} fspu_prof_t;

typedef struct {
    frame_stats_episode_t ep;
    int number;
    int expanded;
    fspu_prof_t *prof;
} fspu_episode_t;

enum { FSPU_ROW_EPISODE, FSPU_ROW_GROUP, FSPU_ROW_ADDRESS };

typedef struct {
    int kind;
    int ep;             /* index into episodes[] */
    int group;          /* index into the profile's groups (-1: an address of a one-block profile) */
    int entry;          /* FSPU_ROW_ADDRESS: index into in[] */
    SDL_Rect rect;
} fspu_row_t;

enum {
    FSPU_MENU_SOURCE,
    FSPU_MENU_DISASM,
    FSPU_MENU_BREAK,
    FSPU_MENU_BREAK_RUN,
    FSPU_MENU_COPY,
    FSPU_MENU_SEEK,
    FSPU_MENU_AUTOSTEP,
    FSPU_MENU_ITEMS
};
static const char *fspu_menuText[FSPU_MENU_ITEMS] = {
    "Go to source", "Show disassembly", "Set breakpoint here", "Break here and continue", "Copy address",
    "Seek to the episode's start", "Autostep from the episode's start"
};
static const char *fspu_groupText[FRAME_STATS_PROFILE_GROUPS] = { "function", "label", "line", "address" };

enum { FSPU_BTN_EPISODES, FSPU_BTN_GROUP, FSPU_BTN_SORT, FSPU_BTN_CALLS, FSPU_BUTTONS };

static struct {
    e9ui_window_t *host;
    int open;
    fspu_episode_t *episodes;
    int episodeCount, episodeTotal;
    uint64_t lo, hi;
    uint32_t ticks;
    int usual;
    int sortByLost;             /* episodes: most frames lost first (else in time order) */
    int sortByChange;           /* profiles: biggest change first (else most time during) */
    int group;
    int selected;               /* episode number */
    int scrollTo;               /* episode number to bring to the top on the next draw, 0: none */
    int pendingProfile;         /* episode number to profile once "profiling..." has been drawn, 0: none */
    int pendingDrawn;
    fspu_row_t rows[FSPU_MAX_ROWS];
    int rowCount;
    int scroll;
    int visibleRows;
    int totalRows;
    int hoverRow;
    SDL_Rect button[FSPU_BUTTONS];
    SDL_Rect list;
    e9ui_scrollbar_state_t scrollbar;
    int menuOpen, menuX, menuY, menuHover;
    fspu_row_t menuTarget;
    SDL_Rect menuItem[FSPU_MENU_ITEMS];
} fspu = { .sortByChange = 1, .hoverRow = -1, .menuHover = -1 };

/* ------------------------------------------------------------------------ */
/* text                                                                     */

static TTF_Font *
fspu_font(e9ui_context_t *ctx)
{
    return e9ui->theme.text.source ? e9ui->theme.text.source : ctx->font;
}

static int
fspu_textWidth(e9ui_context_t *ctx, const char *text)
{
    int tw = 0, th = 0;
    TTF_Font *font = fspu_font(ctx);
    if (!font || !text || !*text || TTF_SizeUTF8(font, text, &tw, &th) != 0) {
        return 0;
    }
    return tw;
}

static void
fspu_text(e9ui_context_t *ctx, const char *text, int x, int y, SDL_Color color, int alignRight)
{
    if (!text || !*text) {
        return;
    }
    int tw = 0, th = 0;
    SDL_Texture *tex = e9ui_text_cache_getText(ctx->renderer, fspu_font(ctx), text, color, &tw, &th);
    if (!tex) {
        return;
    }
    SDL_Rect dst = { alignRight ? x - tw : x, y, tw, th };
    SDL_RenderCopy(ctx->renderer, tex, NULL, &dst);
}

static int
fspu_textHeight(e9ui_context_t *ctx)
{
    TTF_Font *font = fspu_font(ctx);
    return font ? TTF_FontHeight(font) : 14;
}

static double
fspu_videoFps(void)
{
    double fps = libretro_host_getTimingFps();
    return fps >= 1.0 ? fps : 50.0;
}

/* ------------------------------------------------------------------------ */
/* profiles                                                                 */

static unsigned long long
fspu_cost(const fspu_prof_t *p, const analyse_profile_sample_entry *e)
{
    return p->useCycles ? e->cycles : e->samples;
}

static int
fspu_byBlocks(void)
{
    return fspu.group == FRAME_STATS_PROFILE_GROUP_FUNCTION || fspu.group == FRAME_STATS_PROFILE_GROUP_LABEL;
}

static void
fspu_key(const fspu_prof_t *p, const analyse_profile_sample_entry *e, char *out, size_t cap)
{
    uint32_t pc = e->pc & 0x00ffffffu;
    frame_stats_profileKey(pc, e->location, e->file, e->line, fspu.group, out, cap);
    if (out[0] != '$' || !fspu_byBlocks()) {
        return;
    }
    for (int b = 0; b < p->blockCount; ++b) {
        if (pc >= p->blockLo[b] && pc <= p->blockHi[b]) {
            if (p->blockHi[b] != p->blockLo[b]) {
                snprintf(out, cap, "$%06X-$%06X", (unsigned)p->blockLo[b], (unsigned)p->blockHi[b]);
            }
            return;
        }
    }
}

static int
fspu_compareU32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : (x > y ? 1 : 0);
}

static void
fspu_buildBlocks(fspu_prof_t *p)
{
    free(p->blockLo);
    free(p->blockHi);
    p->blockLo = p->blockHi = NULL;
    p->blockCount = 0;
    size_t cap = p->inCount + p->baseCount;
    if (cap == 0) {
        return;
    }
    uint32_t *pcs = (uint32_t *)malloc(cap * sizeof(*pcs));
    p->blockLo = (uint32_t *)malloc(cap * sizeof(uint32_t));
    p->blockHi = (uint32_t *)malloc(cap * sizeof(uint32_t));
    if (!pcs || !p->blockLo || !p->blockHi) {
        free(pcs);
        return;
    }
    size_t n = 0;
    for (int run = 0; run < 2; ++run) {
        analyse_profile_sample_entry *list = run ? p->base : p->in;
        size_t count = run ? p->baseCount : p->inCount;
        for (size_t i = 0; i < count; ++i) {
            char key[96];
            uint32_t pc = list[i].pc & 0x00ffffffu;
            frame_stats_profileKey(pc, list[i].location, list[i].file, list[i].line, FRAME_STATS_PROFILE_GROUP_LABEL, key,
                                   sizeof(key));
            if (key[0] == '$') {
                pcs[n++] = pc;
            }
        }
    }
    qsort(pcs, n, sizeof(*pcs), fspu_compareU32);
    for (size_t i = 0; i < n; ++i) {
        if (p->blockCount > 0 && pcs[i] <= p->blockHi[p->blockCount - 1] + FSPU_BLOCK_GAP) {
            p->blockHi[p->blockCount - 1] = pcs[i];
        } else {
            p->blockLo[p->blockCount] = p->blockHi[p->blockCount] = pcs[i];
            p->blockCount++;
        }
    }
    free(pcs);
}

static void fspu_describe(const analyse_profile_sample_entry *e, char *out, size_t cap);

static int
fspu_compareGroups(const void *a, const void *b)
{
    const fspu_group_t *x = (const fspu_group_t *)a;
    const fspu_group_t *y = (const fspu_group_t *)b;
    double vx = fspu.sortByChange ? x->delta : x->pct;
    double vy = fspu.sortByChange ? y->delta : y->pct;
    if (vx != vy) {
        return vx < vy ? 1 : -1;
    }
    return strcmp(x->name, y->name);
}

static void
fspu_regroup(fspu_prof_t *p)
{
    free(p->groups);
    p->groups = NULL;
    p->groupCount = 0;
    p->groupedAs = fspu.group;
    size_t cap = p->inCount + p->baseCount;
    if (cap == 0) {
        return;
    }
    p->groups = (fspu_group_t *)calloc(cap, sizeof(*p->groups));
    if (!p->groups) {
        return;
    }
    free(p->groupId);
    p->groupId = p->inCount ? (int *)calloc(p->inCount, sizeof(int)) : NULL;
    fspu_buildBlocks(p);
    for (int run = 0; run < 2; ++run) {
        analyse_profile_sample_entry *list = run ? p->base : p->in;
        size_t n = run ? p->baseCount : p->inCount;
        for (size_t i = 0; i < n; ++i) {
            char key[96];
            fspu_key(p, &list[i], key, sizeof(key));
            int g = 0;
            while (g < p->groupCount && strcmp(p->groups[g].name, key) != 0) {
                g++;
            }
            if (g == p->groupCount) {
                snprintf(p->groups[g].name, sizeof(p->groups[g].name), "%s", key);
                p->groups[g].hot = -1;
                p->groups[g].id = g;
                p->groupCount++;
            }
            if (run) {
                p->groups[g].baseCost += fspu_cost(p, &list[i]);
            } else {
                if (p->groupId) {
                    p->groupId[i] = g;
                }
                p->groups[g].cost += fspu_cost(p, &list[i]);
                p->groups[g].addresses++;
                if (p->groups[g].hot < 0 || fspu_cost(p, &list[i]) > fspu_cost(p, &p->in[p->groups[g].hot])) {
                    p->groups[g].hot = (int)i;
                }
            }
        }
    }
    for (int g = 0; g < p->groupCount; ++g) {
        fspu_group_t *gr = &p->groups[g];
        gr->pct = p->total ? 100.0 * (double)gr->cost / (double)p->total : 0.0;
        gr->basePct = p->baseTotal ? 100.0 * (double)gr->baseCost / (double)p->baseTotal : 0.0;
        gr->delta = p->haveBase ? gr->pct - gr->basePct : gr->pct;
    }
    qsort(p->groups, (size_t)p->groupCount, sizeof(*p->groups), fspu_compareGroups);
}

static int
fspu_groupShown(const fspu_group_t *g)
{
    return g->pct >= FSPU_MIN_PCT || g->basePct >= FSPU_MIN_PCT;
}

static int
fspu_shownGroups(const fspu_prof_t *p)
{
    int n = 0;
    for (int g = 0; g < p->groupCount; ++g) {
        n += fspu_groupShown(&p->groups[g]);
    }
    return n;
}

static const fspu_prof_t *fspu_sortProf;   /* for the comparator */

static int
fspu_compareCost(const void *a, const void *b)
{
    unsigned long long x = fspu_cost(fspu_sortProf, &fspu_sortProf->in[*(const int *)a]);
    unsigned long long y = fspu_cost(fspu_sortProf, &fspu_sortProf->in[*(const int *)b]);
    return x < y ? 1 : (x > y ? -1 : 0);
}

typedef struct {
    uint32_t pc;
    unsigned long long cost;
} fspu_pccost_t;

static int
fspu_comparePcCost(const void *a, const void *b)
{
    uint32_t x = ((const fspu_pccost_t *)a)->pc, y = ((const fspu_pccost_t *)b)->pc;
    return x < y ? -1 : (x > y ? 1 : 0);
}

/* What drawing needs, worked out once: addresses by cost, each one's share around the episode. */
static void
fspu_prepare(fspu_prof_t *p)
{
    if (p->inCount == 0) {
        return;
    }
    p->order = (int *)malloc(p->inCount * sizeof(int));
    p->inBasePct = (double *)calloc(p->inCount, sizeof(double));
    p->desc = (char (*)[128])calloc(p->inCount, sizeof(*p->desc));
    p->descDone = (unsigned char *)calloc(p->inCount, 1);
    if (p->order) {
        for (size_t i = 0; i < p->inCount; ++i) {
            p->order[i] = (int)i;
        }
        fspu_sortProf = p;
        qsort(p->order, p->inCount, sizeof(int), fspu_compareCost);
    }
    if (p->inBasePct && p->baseCount && p->baseTotal) {
        fspu_pccost_t *b = (fspu_pccost_t *)malloc(p->baseCount * sizeof(*b));
        if (b) {
            for (size_t i = 0; i < p->baseCount; ++i) {
                b[i].pc = p->base[i].pc & 0x00ffffffu;
                b[i].cost = fspu_cost(p, &p->base[i]);
            }
            qsort(b, p->baseCount, sizeof(*b), fspu_comparePcCost);
            for (size_t i = 0; i < p->inCount; ++i) {
                fspu_pccost_t key = { p->in[i].pc & 0x00ffffffu, 0 };
                fspu_pccost_t *hit = (fspu_pccost_t *)bsearch(&key, b, p->baseCount, sizeof(*b), fspu_comparePcCost);
                p->inBasePct[i] = hit ? 100.0 * (double)hit->cost / (double)p->baseTotal : 0.0;
            }
            free(b);
        }
    }
}

static double
fspu_basePct(const fspu_prof_t *p, int entry)
{
    return p->inBasePct && entry >= 0 && (size_t)entry < p->inCount ? p->inBasePct[entry] : 0.0;
}

static const char *
fspu_entryDesc(const fspu_prof_t *p, int entry)
{
    static char none[1];
    if (!p->desc || !p->descDone || entry < 0 || (size_t)entry >= p->inCount) {
        return none;
    }
    if (!p->descDone[entry]) {
        fspu_describe(&p->in[entry], p->desc[entry], sizeof(p->desc[entry]));
        p->descDone[entry] = 1;
    }
    return p->desc[entry];
}

/* The costliest addresses of group g (of the whole profile when g < 0), up to max. */
static int
fspu_children(const fspu_prof_t *p, int g, int *out, int max)
{
    int n = 0;
    if (!p->order) {
        return 0;
    }
    for (size_t k = 0; k < p->inCount && n < max; ++k) {
        int i = p->order[k];
        if (g >= 0 && (!p->groupId || p->groupId[i] != p->groups[g].id)) {
            continue;
        }
        out[n++] = i;
    }
    return n;
}

static void
fspu_freeProf(fspu_prof_t *p)
{
    if (!p) {
        return;
    }
    if (profile_heat_owner() == p) {
        profile_heat_clear();
    }
    frame_stats_profileFree(p->in);
    frame_stats_profileFree(p->base);
    free(p->groupId);
    free(p->order);
    free(p->inBasePct);
    free(p->desc);
    free(p->descDone);
    free(p->groups);
    free(p->blockLo);
    free(p->blockHi);
    frame_stats_waterfallFree(&p->waterfall);
    free(p);
}

static unsigned long long
fspu_sum(const analyse_profile_sample_entry *list, size_t n, int cycles)
{
    unsigned long long t = 0;
    for (size_t i = 0; i < n; ++i) {
        t += cycles ? list[i].cycles : list[i].samples;
    }
    return t;
}

/* Replay the episode and the frames before it (else after it) with the profiler on. */
static fspu_prof_t *
fspu_profile(const frame_stats_episode_t *ep)
{
    state_buffer_info_t info;
    state_buffer_getInfo(&info);
    uint64_t ctx = (uint64_t)(FSPU_BASE_SECONDS * fspu_videoFps());
    uint64_t bFrom = 0, bTo = 0;
    int haveBase = 0;
    if (ep->start > info.oldestFrameNo + 25) {
        bTo = ep->start - 1;
        bFrom = ep->start > info.oldestFrameNo + ctx ? ep->start - ctx : info.oldestFrameNo;
        haveBase = 1;
    } else if (ep->end + 25 < info.newestFrameNo) {
        bFrom = ep->end + 1;
        bTo = ep->end + ctx < info.newestFrameNo ? ep->end + ctx : info.newestFrameNo;
        haveBase = 1;
    }
    fspu_prof_t *p = (fspu_prof_t *)calloc(1, sizeof(*p));
    if (!p) {
        return NULL;
    }
    p->groupedAs = -1;
    if (!frame_stats_profileFramesRaw(ep->start, ep->end, &p->in, &p->inCount, p->note, sizeof(p->note))) {
        debug_error("profile: %s", p->note);
        free(p);
        return NULL;
    }
    char baseErr[200];
    if (haveBase && !frame_stats_profileFramesRaw(bFrom, bTo, &p->base, &p->baseCount, baseErr, sizeof(baseErr))) {
        haveBase = 0;
    }
    p->useCycles = fspu_sum(p->in, p->inCount, 1) > 0;
    p->total = fspu_sum(p->in, p->inCount, p->useCycles);
    p->baseTotal = fspu_sum(p->base, p->baseCount, p->useCycles);
    p->samples = fspu_sum(p->in, p->inCount, 0);
    p->baseSamples = fspu_sum(p->base, p->baseCount, 0);
    p->haveBase = haveBase && p->baseTotal > 0;
    p->baseFrom = bFrom;
    p->baseTo = bTo;
    fspu_prepare(p);
    /* the phase waterfall of its slowest game frame (when the game marks its phases, or PC markers are set) */
    char spec[32];
    uint64_t wFrom = 0, wTo = 0;
    int unusedEpisode = 0;
    snprintf(spec, sizeof(spec), "%llu", (unsigned long long)ep->worstFrame);
    if (frame_stats_waterfallResolve(spec, &wFrom, &wTo, &unusedEpisode, p->waterfallNote, sizeof(p->waterfallNote))) {
        p->haveWaterfall = frame_stats_waterfall(wFrom, wTo, NULL, &p->waterfall, p->waterfallNote, sizeof(p->waterfallNote));
    }
    return p;
}

/* ------------------------------------------------------------------------ */
/* episodes                                                                 */

static int
fspu_compareEpisodes(const void *a, const void *b)
{
    const fspu_episode_t *x = (const fspu_episode_t *)a;
    const fspu_episode_t *y = (const fspu_episode_t *)b;
    if (fspu.sortByLost && x->ep.lost != y->ep.lost) {
        return x->ep.lost < y->ep.lost ? 1 : -1;
    }
    return x->number - y->number;
}

static void
fspu_freeEpisodes(void)
{
    for (int i = 0; i < fspu.episodeCount; ++i) {
        fspu_freeProf(fspu.episodes[i].prof);
    }
    free(fspu.episodes);
    fspu.episodes = NULL;
    fspu.episodeCount = 0;
}

/* Found again when the recording moved on, at most twice a second; profiles and open rows carry over. */
static void
fspu_refreshEpisodes(int force)
{
    uint64_t lo = 0, hi = 0;
    if (!frame_stats_range(&lo, &hi)) {
        fspu_freeEpisodes();
        fspu.episodeTotal = 0;
        return;
    }
    uint32_t now = SDL_GetTicks();
    if (!force && fspu.ticks && lo == fspu.lo && (hi == fspu.hi || now - fspu.ticks < 500)) {
        return;
    }
    frame_stats_episode_t *found = (frame_stats_episode_t *)calloc(FSPU_MAX_EPISODES, sizeof(*found));
    if (!found) {
        return;
    }
    int usual = frame_stats_usualUpdate(lo, hi);
    int total = frame_stats_findEpisodes(lo, hi, usual, found, FSPU_MAX_EPISODES);
    int count = total < FSPU_MAX_EPISODES ? total : FSPU_MAX_EPISODES;
    fspu_episode_t *eps = count ? (fspu_episode_t *)calloc((size_t)count, sizeof(*eps)) : NULL;
    for (int i = 0; i < count && eps; ++i) {
        eps[i].ep = found[i];
        eps[i].number = total - count + i + 1;
        /* the same episode as before (same frames): keep its profile and whether it was open */
        for (int k = 0; k < fspu.episodeCount; ++k) {
            fspu_episode_t *old = &fspu.episodes[k];
            if (old->ep.start == found[i].start && old->ep.end == found[i].end) {
                eps[i].expanded = old->expanded;
                eps[i].prof = old->prof;
                old->prof = NULL;
                break;
            }
        }
    }
    fspu_freeEpisodes();
    free(found);
    fspu.episodes = eps;
    fspu.episodeCount = eps ? count : 0;
    fspu.episodeTotal = total;
    fspu.usual = usual;
    fspu.lo = lo;
    fspu.hi = hi;
    fspu.ticks = now ? now : 1;
    if (fspu.episodeCount > 1) {
        qsort(fspu.episodes, (size_t)fspu.episodeCount, sizeof(*fspu.episodes), fspu_compareEpisodes);
    }
}

static int
fspu_findEpisode(int number)
{
    for (int i = 0; i < fspu.episodeCount; ++i) {
        if (fspu.episodes[i].number == number) {
            return i;
        }
    }
    return -1;
}

static void
fspu_toggleEpisode(int i)
{
    fspu_episode_t *e = &fspu.episodes[i];
    if (e->expanded) {
        e->expanded = 0;
        return;
    }
    if (!e->prof) {
        e->prof = fspu_profile(&e->ep);
        if (!e->prof) {
            return;
        }
    }
    e->expanded = 1;
}

/* ------------------------------------------------------------------------ */
/* actions                                                                  */

static const analyse_profile_sample_entry *
fspu_rowEntry(const fspu_row_t *row)
{
    if (row->kind == FSPU_ROW_EPISODE || row->ep < 0 || row->ep >= fspu.episodeCount) {
        return NULL;
    }
    const fspu_prof_t *p = fspu.episodes[row->ep].prof;
    if (!p) {
        return NULL;
    }
    if (row->kind == FSPU_ROW_ADDRESS && row->entry >= 0 && (size_t)row->entry < p->inCount) {
        return &p->in[row->entry];
    }
    if (row->kind == FSPU_ROW_GROUP && row->group >= 0 && row->group < p->groupCount && p->groups[row->group].hot >= 0) {
        return &p->in[p->groups[row->group].hot];
    }
    return NULL;
}

static void
fspu_goToSource(const analyse_profile_sample_entry *e)
{
    if (e) {
        source_pane_markAddress(e->pc & 0x00ffffffu);   /* amber in the disassembly, apart from the PC */
        ui_openSourceLocation(e->file, e->line, e->pc & 0x00ffffffu);
    }
}

static void
fspu_seekStart(int ep)
{
    if (ep < 0 || ep >= fspu.episodeCount) {
        return;
    }
    uint64_t restored = 0;
    const char *err = time_travel_seek(fspu.episodes[ep].ep.start, &restored);
    if (err) {
        debug_error("profile: %s", err);
    }
}

static void
fspu_runMenu(int item)
{
    const fspu_row_t *row = &fspu.menuTarget;
    const analyse_profile_sample_entry *e = fspu_rowEntry(row);
    uint32_t pc = e ? (e->pc & 0x00ffffffu) : 0;
    char line[64];
    switch (item) {
    case FSPU_MENU_SOURCE:
        fspu_goToSource(e);
        break;
    case FSPU_MENU_DISASM:
        if (e) {
            source_pane_markAddress(pc);
            ui_centerSourceOnAddress(pc);
        }
        break;
    case FSPU_MENU_BREAK:
    case FSPU_MENU_BREAK_RUN:
        if (e) {
            snprintf(line, sizeof(line), "break 0x%06X", (unsigned)pc);
            console_cmd_sendLine(line);
            if (item == FSPU_MENU_BREAK_RUN) {
                console_cmd_sendLine("continue");
            }
        }
        break;
    case FSPU_MENU_COPY:
        if (e) {
            snprintf(line, sizeof(line), "$%06X", (unsigned)pc);
            SDL_SetClipboardText(line);
            debug_printf("profile: copied %s", line);
        }
        break;
    case FSPU_MENU_SEEK:
        fspu_seekStart(row->ep);
        break;
    case FSPU_MENU_AUTOSTEP:
        fspu_seekStart(row->ep);
        step_player_start(10.0, step_player_haveSource() ? STEP_PLAYER_LINE : STEP_PLAYER_INSTR);
        break;
    default:
        break;
    }
}

/* One line for an address: its source line, else its instruction. */
static void
fspu_describe(const analyse_profile_sample_entry *e, char *out, size_t cap)
{
    uint32_t pc = e->pc & 0x00ffffffu;
    if (e->file[0] && e->line > 0) {
        const char *base = e->file;
        for (const char *c = e->file; *c; ++c) {
            if (*c == '/' || *c == '\\') {
                base = c + 1;
            }
        }
        snprintf(out, cap, "%s:%d  %s", base, e->line, e->source);
        return;
    }
    /* the quick disassembler gives "00078114 082d 0006 0002    btst.b ...": keep the instruction */
    char text[256];
    size_t len = 0;
    if (libretro_host_debugDisassembleQuick(pc, text, sizeof(text), &len) && text[0]) {
        text[sizeof(text) - 1] = '\0';
        const char *s = text;
        while (*s && !isspace((unsigned char)*s)) {
            s++;   /* the address */
        }
        for (;;) {
            while (*s == ' ') {
                s++;
            }
            int hex = 0;
            while (isxdigit((unsigned char)s[hex])) {
                hex++;
            }
            if (hex == 4 && (s[4] == ' ' || s[4] == '\0')) {
                s += 4;   /* an instruction word */
                continue;
            }
            break;
        }
        snprintf(out, cap, "%s", s);
        size_t n = strlen(out);
        while (n > 0 && isspace((unsigned char)out[n - 1])) {
            out[--n] = '\0';
        }
        return;
    }
    snprintf(out, cap, "%s", e->location);
}

/* ------------------------------------------------------------------------ */
/* rows                                                                     */

/* Walk the rows of episode i (the episode and what is open under it), calling add() for each. */
typedef void (*fspu_add_fn)(int kind, int ep, int group, int entry, void *user);

static void
fspu_walkEpisode(int i, fspu_add_fn add, void *user)
{
    fspu_episode_t *e = &fspu.episodes[i];
    add(FSPU_ROW_EPISODE, i, -1, -1, user);
    if (!e->expanded || !e->prof) {
        return;
    }
    fspu_prof_t *p = e->prof;
    if (p->groupedAs != fspu.group) {
        fspu_regroup(p);
    }
    if (fspu_shownGroups(p) <= 1) {
        /* one block or function: its addresses straight away */
        int kids[FSPU_FLAT_CHILDREN];
        int nk = fspu_children(p, -1, kids, FSPU_FLAT_CHILDREN);
        for (int k = 0; k < nk; ++k) {
            add(FSPU_ROW_ADDRESS, i, -1, kids[k], user);
        }
        return;
    }
    for (int g = 0; g < p->groupCount; ++g) {
        if (!fspu_groupShown(&p->groups[g])) {
            continue;
        }
        add(FSPU_ROW_GROUP, i, g, -1, user);
        if (p->groups[g].expanded && p->groups[g].addresses > 1) {
            int kids[FSPU_CHILDREN];
            int nk = fspu_children(p, g, kids, FSPU_CHILDREN);
            for (int k = 0; k < nk; ++k) {
                add(FSPU_ROW_ADDRESS, i, g, kids[k], user);
            }
        }
    }
}

typedef struct {
    SDL_Rect list;
    int th, visible, flat;
} fspu_build_t;

static void
fspu_addRow(int kind, int ep, int group, int entry, void *user)
{
    fspu_build_t *b = (fspu_build_t *)user;
    if (b->flat >= fspu.scroll && b->flat < fspu.scroll + b->visible && fspu.rowCount < FSPU_MAX_ROWS) {
        fspu_row_t *r = &fspu.rows[fspu.rowCount++];
        r->kind = kind;
        r->ep = ep;
        r->group = group;
        r->entry = entry;
        r->rect = (SDL_Rect){ b->list.x, b->list.y + (b->flat - fspu.scroll) * b->th, b->list.w, b->th };
    }
    b->flat++;
}

static void
fspu_countRow(int kind, int ep, int group, int entry, void *user)
{
    (void)kind;
    (void)ep;
    (void)group;
    (void)entry;
    (*(int *)user)++;
}

static void
fspu_buildRows(SDL_Rect list, int th, int visible)
{
    if (fspu.scrollTo) {
        /* bring that episode to the top */
        int flat = 0;
        for (int i = 0; i < fspu.episodeCount; ++i) {
            if (fspu.episodes[i].number == fspu.scrollTo) {
                fspu.scroll = flat;
                break;
            }
            fspu_walkEpisode(i, fspu_countRow, &flat);
        }
        fspu.scrollTo = 0;
    }
    fspu.rowCount = 0;
    fspu_build_t b = { list, th, visible, 0 };
    for (int i = 0; i < fspu.episodeCount; ++i) {
        fspu_walkEpisode(i, fspu_addRow, &b);
    }
    fspu.totalRows = b.flat;
}

/* ------------------------------------------------------------------------ */
/* drawing                                                                  */

static void
fspu_layout(e9ui_component_t *self, e9ui_context_t *ctx, e9ui_rect_t bounds)
{
    (void)ctx;
    self->bounds = bounds;
}

static int
fspu_button(e9ui_context_t *ctx, int i, const char *label, int x, int y, int th)
{
    int pad = e9ui_scale_px(ctx, 6);
    int w = fspu_textWidth(ctx, label) + pad * 2;
    SDL_Rect b = { x, y - 1, w, th + 2 };
    fspu.button[i] = b;
    SDL_SetRenderDrawColor(ctx->renderer, 45, 45, 52, 255);
    SDL_RenderFillRect(ctx->renderer, &b);
    SDL_SetRenderDrawColor(ctx->renderer, 255, 255, 255, 80);
    SDL_RenderDrawRect(ctx->renderer, &b);
    fspu_text(ctx, label, x + pad, y, (SDL_Color){ 235, 235, 235, 255 }, 0);
    return w;
}

static void
fspu_bar(SDL_Renderer *r, int x, int y, int w, int h, double pct, double basePct, int haveBase)
{
    SDL_Rect bar = { x, y, (int)(w * (pct > 100.0 ? 1.0 : pct / 100.0)), h };
    SDL_SetRenderDrawColor(r, 240, 200, 60, 200);
    SDL_RenderFillRect(r, &bar);
    if (haveBase) {
        int tx = x + (int)(w * (basePct > 100.0 ? 1.0 : basePct / 100.0));
        SDL_SetRenderDrawColor(r, 120, 200, 255, 255);
        SDL_RenderDrawLine(r, tx, y - 2, tx, y + h + 1);
    }
}

static void
fspu_numbers(e9ui_context_t *ctx, int y, int colDuring, int colAround, int colChange, double pct, double basePct,
             int haveBase, SDL_Color text, SDL_Color dim)
{
    char v[32];
    snprintf(v, sizeof(v), "%.1f", pct);
    fspu_text(ctx, v, colDuring, y, text, 1);
    if (haveBase) {
        double d = pct - basePct;
        snprintf(v, sizeof(v), "%.1f", basePct);
        fspu_text(ctx, v, colAround, y, dim, 1);
        snprintf(v, sizeof(v), "%+.1f", d);
        SDL_Color c = d >= 2.0 ? (SDL_Color){ 255, 120, 105, 255 } : (d <= -2.0 ? (SDL_Color){ 120, 210, 135, 255 } : dim);
        fspu_text(ctx, v, colChange, y, c, 1);
    }
}

/* ------------------------------------------------------------------------ */
/* the details of the selected episode                                     */

typedef struct {
    e9ui_context_t *ctx;
    SDL_Rect area;
    int y, th, labelW;
} fspu_panel_t;

static const SDL_Color fspu_label = { 120, 180, 255, 255 };
static const SDL_Color fspu_worse = { 255, 120, 105, 255 };
static const SDL_Color fspu_better = { 120, 210, 135, 255 };
static const SDL_Color fspu_plain = { 225, 225, 225, 255 };
static const SDL_Color fspu_dimmed = { 140, 140, 140, 255 };

/* A label and its value; a value too wide for the pane wraps onto more lines (under the value column). */
static void
fspu_panelLine(fspu_panel_t *pn, const char *label, const char *value, SDL_Color color)
{
    if (pn->y + pn->th > pn->area.y + pn->area.h) {
        return;
    }
    if (label && *label) {
        fspu_text(pn->ctx, label, pn->area.x, pn->y, fspu_label, 0);
    }
    int x = pn->area.x + (label ? pn->labelW : 0);
    int avail = pn->area.x + pn->area.w - x - e9ui_scale_px(pn->ctx, 4);
    if (!value || fspu_textWidth(pn->ctx, value) <= avail || avail < 40) {
        fspu_text(pn->ctx, value, x, pn->y, color, 0);
        pn->y += pn->th;
        return;
    }
    /* word by word */
    const char *s = value;
    while (*s && pn->y + pn->th <= pn->area.y + pn->area.h) {
        while (*s == ' ') {
            s++;
        }
        char line[256];
        size_t best = 0;
        size_t n = 0;
        while (s[n] && n < sizeof(line) - 1) {
            size_t end = n;
            while (s[end] && s[end] != ' ' && end < sizeof(line) - 1) {
                end++;
            }
            memcpy(line, s, end);
            line[end] = '\0';
            if (fspu_textWidth(pn->ctx, line) > avail && best > 0) {
                break;
            }
            best = end;
            n = end;
            while (s[n] == ' ') {
                n++;
            }
            if (fspu_textWidth(pn->ctx, line) > avail) {
                break;   /* one word wider than the pane: let it clip */
            }
        }
        if (best == 0) {
            break;
        }
        memcpy(line, s, best);
        line[best] = '\0';
        fspu_text(pn->ctx, line, x, pn->y, color, 0);
        pn->y += pn->th;
        s += best;
    }
}

static void
fspu_panelGap(fspu_panel_t *pn)
{
    pn->y += pn->th / 2;
}

/* "a -> b" coloured by whether it went the bad way (more is worse unless `moreIsBetter`) */
static void
fspu_panelChange(fspu_panel_t *pn, const char *label, double base, double in, const char *fmt, int moreIsBetter,
                 double noise)
{
    char a[32], b[32], v[96];
    snprintf(a, sizeof(a), fmt, base);
    snprintf(b, sizeof(b), fmt, in);
    snprintf(v, sizeof(v), "%s -> %s", a, b);
    SDL_Color c = fspu_plain;
    if (in - base > noise) {
        c = moreIsBetter ? fspu_better : fspu_worse;
    } else if (base - in > noise) {
        c = moreIsBetter ? fspu_worse : fspu_better;
    }
    fspu_panelLine(pn, label, v, c);
}

static int
fspu_compareDelta(const void *a, const void *b)
{
    const fspu_group_t *x = *(const fspu_group_t *const *)a;
    const fspu_group_t *y = *(const fspu_group_t *const *)b;
    return x->delta < y->delta ? 1 : (x->delta > y->delta ? -1 : 0);
}

/* The phases of the slowest game frame's loop pass: a bar each on a raster-line axis, frame starts in red. */
static void
fspu_drawWaterfall(fspu_panel_t *pn, const frame_stats_waterfall_t *wf)
{
    char v[200];
    double over = wf->lines - (double)wf->linesPerFrame;
    if (over > 0.0) {
        snprintf(v, sizeof(v), "%s pass: %.0f lines, %.1f ms, %.0f past one frame", wf->loopName, wf->lines, wf->ms, over);
    } else {
        snprintf(v, sizeof(v), "%s pass: %.0f lines, %.1f ms", wf->loopName, wf->lines, wf->ms);
    }
    fspu_panelLine(pn, "Phases", v, over > 0.0 ? fspu_worse : fspu_plain);
    double axis = wf->count ? wf->phases[wf->count - 1].end : wf->lines;
    if (axis < (double)wf->linesPerFrame) {
        axis = (double)wf->linesPerFrame;
    }
    SDL_Renderer *r = pn->ctx->renderer;
    int msW = fspu_textWidth(pn->ctx, "00.00 ms ");
    int x0 = pn->area.x + pn->labelW;
    int barW = pn->area.x + pn->area.w - x0 - msW - e9ui_scale_px(pn->ctx, 6);
    int shown = 0;
    for (int p = 0; p < wf->count && shown < 12; ++p) {
        const frame_stats_phase_t *ph = &wf->phases[p];
        if (pn->y + pn->th > pn->area.y + pn->area.h) {
            break;
        }
        char name[64];
        snprintf(name, sizeof(name), "  %s", ph->name);
        for (size_t len = strlen(name); len > 3 && fspu_textWidth(pn->ctx, name) > pn->labelW - e9ui_scale_px(pn->ctx, 6);) {
            name[--len] = '\0';   /* fits the label column */
        }
        fspu_text(pn->ctx, name, pn->area.x, pn->y, ph->crossedVbl ? (SDL_Color){ 255, 215, 90, 255 } : fspu_plain, 0);
        if (barW > 20) {
            int bh = pn->th / 2, by = pn->y + (pn->th - bh) / 2 - e9ui_scale_px(pn->ctx, 2);
            SDL_SetRenderDrawColor(r, 40, 40, 48, 255);
            SDL_Rect track = { x0, by, barW, bh };
            SDL_RenderFillRect(r, &track);
            int a = (int)((double)barW * ph->start / axis), b = (int)((double)barW * ph->end / axis);
            SDL_Rect bar = { x0 + a, by, b - a < 1 ? 1 : b - a, bh };
            if (ph->crossedVbl) {
                SDL_SetRenderDrawColor(r, 255, 215, 90, 255);
            } else {
                SDL_SetRenderDrawColor(r, 124, 196, 255, 255);
            }
            SDL_RenderFillRect(r, &bar);
            SDL_SetRenderDrawColor(r, 255, 60, 60, 255);
            for (int f = 1; (double)(f * wf->linesPerFrame) < axis; ++f) {
                int fx = x0 + (int)((double)barW * (double)(f * wf->linesPerFrame) / axis);
                SDL_RenderDrawLine(r, fx, by - 2, fx, by + bh + 1);
            }
            snprintf(v, sizeof(v), "%.2f ms", ph->ms);
            fspu_text(pn->ctx, v, pn->area.x + pn->area.w - e9ui_scale_px(pn->ctx, 4), pn->y, fspu_plain, 1);
        }
        pn->y += pn->th;
        shown++;
    }
    if (wf->count > shown) {
        snprintf(v, sizeof(v), "  (%d more: stats waterfall %llu lists them all)", wf->count - shown,
                 (unsigned long long)wf->passFrame);
        fspu_panelLine(pn, NULL, v, fspu_dimmed);
    }
}

static void
fspu_drawPanel(e9ui_context_t *ctx, SDL_Rect area)
{
    int i = fspu_findEpisode(fspu.selected);
    int th = fspu_textHeight(ctx) + e9ui_scale_px(ctx, 5);
    fspu_panel_t pn = { ctx, area, area.y, th, fspu_textWidth(ctx, "CPU reg writes a frame   ") };
    SDL_RenderSetClipRect(ctx->renderer, &area);
    if (i < 0) {
        fspu_panelLine(&pn, NULL, "Click an episode for its details;", fspu_dimmed);
        fspu_panelLine(&pn, NULL, "its arrow profiles it.", fspu_dimmed);
        SDL_RenderSetClipRect(ctx->renderer, NULL);
        return;
    }
    const fspu_episode_t *e = &fspu.episodes[i];
    const frame_stats_episode_t *ep = &e->ep;
    double fps = fspu_videoFps();
    char v[200];
    snprintf(v, sizeof(v), "Episode #%d", e->number);
    fspu_text(ctx, v, area.x, pn.y, (SDL_Color){ 255, 225, 90, 255 }, 0);
    pn.y += th + th / 3;

    snprintf(v, sizeof(v), "%.1f  (normal %.1f)", ep->fps, ep->baseFps);
    fspu_panelLine(&pn, "FPS", v, ep->fps < ep->baseFps - 1.0 ? fspu_worse : fspu_plain);
    snprintf(v, sizeof(v), "%u video frames", ep->lost);
    fspu_panelLine(&pn, "Frames lost", v, ep->lost ? fspu_worse : fspu_plain);
    snprintf(v, sizeof(v), "%.1f s  (frames %llu-%llu)", (double)(ep->end - ep->start + 1) / fps,
             (unsigned long long)ep->start, (unsigned long long)ep->end);
    fspu_panelLine(&pn, "Length", v, fspu_plain);
    snprintf(v, sizeof(v), "%u of %u game frames", ep->slowGameFrames, ep->gameFrames);
    fspu_panelLine(&pn, "Slow frames", v, fspu_plain);
    snprintf(v, sizeof(v), "%u video frames  (frame %llu)", ep->worst, (unsigned long long)ep->worstFrame);
    fspu_panelLine(&pn, "Slowest", v, fspu_worse);
    fspu_panelGap(&pn);

    if (ep->haveDma) {
        double dBusy = ep->busy - ep->baseBusy;
        snprintf(v, sizeof(v), "%s %.0f%% -> %.0f%%", dBusy >= 10.0 ? "busier" : (dBusy < 3.0 ? "no busier" : "a little busier"),
                 ep->baseBusy, ep->busy);
        fspu_panelLine(&pn, "Bus", v, dBusy >= 10.0 ? fspu_worse : fspu_plain);
        /* each owner that moved */
        static const char *names[FRAME_STATS_OWNERS] = { "CPU", "Copper", "Audio", "Blitter", "Bitplanes", "Sprites", "Disk",
                                                         "Other", "Idle" };
        for (int k = 0; k < FRAME_STATS_OWNERS; ++k) {
            if (k == FRAME_STATS_IDLE || (ep->share[k] < 0.5 && ep->baseShare[k] < 0.5)) {
                continue;
            }
            char lbl[48];
            snprintf(lbl, sizeof(lbl), "  %s", names[k]);
            fspu_panelChange(&pn, lbl, ep->baseShare[k], ep->share[k], "%.0f%%", 0, 2.0);
        }
        fspu_panelGap(&pn);
    } else {
        fspu_panelLine(&pn, "Bus", "no DMA data", fspu_dimmed);
    }

    if (ep->blits >= 0.05 || ep->baseBlits >= 0.05) {
        fspu_panelChange(&pn, "Blits a frame", ep->baseBlits, ep->blits, "%.1f", 0, 0.1);
        fspu_panelChange(&pn, "Blit words a frame", ep->baseBlitWords, ep->blitWords, "%.0f", 0, ep->baseBlitWords * 0.1 + 1.0);
    }
    fspu_panelChange(&pn, "Copper writes a frame", ep->baseCopperWrites, ep->copperWrites, "%.0f", 0,
                     ep->baseCopperWrites * 0.15 + 1.0);
    fspu_panelChange(&pn, "CPU reg writes a frame", ep->baseWrites - ep->baseCopperWrites, ep->writes - ep->copperWrites, "%.0f",
                     0, (ep->baseWrites - ep->baseCopperWrites) * 0.15 + 1.0);
    static const char *ints[3] = { "VBlank IRQs a frame", "Copper IRQs a frame", "Blitter IRQs a frame" };
    for (int k = 0; k < 3; ++k) {
        if (ep->intAcks[k] >= 0.05 || ep->baseIntAcks[k] >= 0.05) {
            fspu_panelChange(&pn, ints[k], ep->baseIntAcks[k], ep->intAcks[k], "%.1f", 0, 0.2);
        }
    }
    if (ep->displayLine >= 0.0 && ep->baseDisplayLine >= 0.0) {
        fspu_panelChange(&pn, "Buffer swap at line", ep->baseDisplayLine, ep->displayLine, "%.0f", 0, 20.0);
        if (ep->displayLine - ep->baseDisplayLine > 40.0) {
            fspu_panelLine(&pn, NULL, "  swaps late: the frame's work ends after the display has", fspu_dimmed);
            fspu_panelLine(&pn, NULL, "  started, so the next vertical blank is missed", fspu_dimmed);
        }
    }
    fspu_panelGap(&pn);

    char summary[256];
    frame_stats_episodeSummary(ep, summary, sizeof(summary));
    const char *verdict = ep->haveDma && ep->busy - ep->baseBusy >= 10.0
                              ? "DMA is starving the CPU: look at what grew on the bus"
                              : (ep->haveDma ? "the bus is no busier: the CPU had more to do (profile it)" : summary);
    fspu_panelLine(&pn, "Likely cause", verdict, (SDL_Color){ 255, 225, 90, 255 });

    /* markers */
    const frame_stats_marker_t *before = NULL;
    int mc = frame_stats_markerCount(), shown = 0;
    for (int m = 0; m < mc; ++m) {
        const frame_stats_marker_t *mk = frame_stats_markerAt(m);
        if (!mk || mk->frame > ep->end) {
            break;
        }
        if (mk->frame < ep->start) {
            before = mk;
        } else if (shown < 4) {
            snprintf(v, sizeof(v), "%s  (frame %llu)", mk->text, (unsigned long long)mk->frame);
            fspu_panelLine(&pn, shown ? "" : "Markers", v, fspu_plain);
            shown++;
        }
    }
    if (before) {
        snprintf(v, sizeof(v), "%s  (frame %llu)", before->text, (unsigned long long)before->frame);
        fspu_panelLine(&pn, "Before it", v, fspu_dimmed);
    }
    fspu_panelGap(&pn);

    /* the profile: what grew most */
    const fspu_prof_t *p = e->prof;
    if (p && p->haveWaterfall) {
        fspu_drawWaterfall(&pn, &p->waterfall);
        fspu_panelGap(&pn);
    } else if (p && p->waterfallNote[0] && frame_stats_phases_pcCount() > 0) {
        fspu_panelLine(&pn, "Phases", p->waterfallNote, fspu_dimmed);
        fspu_panelGap(&pn);
    }
    if (!p) {
        fspu_panelLine(&pn, "CPU time", "open the episode (its arrow) to profile it", fspu_dimmed);
    } else {
        if (p->haveBase) {
            snprintf(v, sizeof(v), "%llu samples; around: frames %llu-%llu", p->samples, (unsigned long long)p->baseFrom,
                     (unsigned long long)p->baseTo);
        } else {
            snprintf(v, sizeof(v), "%llu samples; nothing to compare with", p->samples);
        }
        fspu_panelLine(&pn, "CPU time", v, fspu_plain);
        if (p->note[0]) {
            fspu_panelLine(&pn, "", p->note, fspu_dimmed);
        }
        const fspu_group_t *top[6];
        int nt = 0;
        const fspu_group_t **all = p->groupCount ? (const fspu_group_t **)malloc((size_t)p->groupCount * sizeof(*all)) : NULL;
        if (all) {
            for (int g = 0; g < p->groupCount; ++g) {
                all[g] = &p->groups[g];
            }
            qsort(all, (size_t)p->groupCount, sizeof(*all), fspu_compareDelta);
            for (int g = 0; g < p->groupCount && nt < 6; ++g) {
                if (fspu_groupShown(all[g])) {
                    top[nt++] = all[g];
                }
            }
            free(all);
        }
        for (int k = 0; k < nt; ++k) {
            /* names can be long (blocks, labels): name and figures on one line */
            if (p->haveBase) {
                snprintf(v, sizeof(v), "  %s  %.1f%% -> %.1f%%  (%+.1f)", top[k]->name, top[k]->basePct, top[k]->pct,
                         top[k]->delta);
                fspu_panelLine(&pn, NULL, v, top[k]->delta >= 2.0 ? fspu_worse : (top[k]->delta <= -2.0 ? fspu_better : fspu_plain));
            } else {
                snprintf(v, sizeof(v), "  %s  %.1f%%", top[k]->name, top[k]->pct);
                fspu_panelLine(&pn, NULL, v, fspu_plain);
            }
        }
    }
    SDL_RenderSetClipRect(ctx->renderer, NULL);
}

static void
fspu_render(e9ui_component_t *self, e9ui_context_t *ctx)
{
    SDL_Renderer *r = ctx->renderer;
    SDL_Rect area = { self->bounds.x, self->bounds.y, self->bounds.w, self->bounds.h };
    SDL_BlendMode prevBlend;
    SDL_GetRenderDrawBlendMode(r, &prevBlend);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, 22, 22, 26, 255);
    SDL_RenderFillRect(r, &area);
    fspu_refreshEpisodes(0);
    if (fspu.pendingProfile && fspu.pendingDrawn) {
        int pi = fspu_findEpisode(fspu.pendingProfile);
        fspu.pendingProfile = 0;
        if (pi >= 0 && !fspu.episodes[pi].expanded) {
            fspu_toggleEpisode(pi);
        }
    } else if (fspu.pendingProfile) {
        fspu.pendingDrawn = 1;
    }
    /* the source and disassembly views show the selected episode's profile as heat */
    int sel = fspu_findEpisode(fspu.selected);
    if (sel >= 0 && fspu.episodes[sel].prof && profile_heat_owner() != fspu.episodes[sel].prof) {
        const fspu_prof_t *hp = fspu.episodes[sel].prof;
        profile_heat_set(hp, hp->in, hp->inCount, hp->useCycles);
    }
    int th = fspu_textHeight(ctx);
    int pad = e9ui_scale_px(ctx, 8);
    SDL_Color text = { 225, 225, 225, 255 }, dim = { 140, 140, 140, 255 }, yellow = { 255, 225, 90, 255 };
    double fps = fspu_videoFps();
    int usual = fspu.usual > 0 ? fspu.usual : 1;
    int y = area.y + pad;
    char head[200];
    if (!frame_stats_isEnabled() && fspu.episodeTotal == 0) {
        snprintf(head, sizeof(head), "not recording: press Record in the Stats chart, play, then come back");
    } else if (fspu.episodeTotal == 0) {
        snprintf(head, sizeof(head), "no slowdown yet: every game frame took the usual %d video frame%s (%.1f fps)", usual,
                 usual == 1 ? "" : "s", fps / usual);
    } else {
        snprintf(head, sizeof(head), "%d slowdown episode%s (usual %.1f fps)", fspu.episodeTotal,
                 fspu.episodeTotal == 1 ? "" : "s", fps / usual);
    }
    fspu_text(ctx, head, area.x + pad, y, yellow, 0);
    y += th + pad / 2;
    char label[64];
    int x = area.x + pad;
    snprintf(label, sizeof(label), "Episodes: %s", fspu.sortByLost ? "worst first" : "in order");
    x += fspu_button(ctx, FSPU_BTN_EPISODES, label, x, y, th) + pad / 2;
    snprintf(label, sizeof(label), "Group: %s", fspu_groupText[fspu.group]);
    x += fspu_button(ctx, FSPU_BTN_GROUP, label, x, y, th) + pad / 2;
    snprintf(label, sizeof(label), "Sort: %s", fspu.sortByChange ? "change" : "time during");
    x += fspu_button(ctx, FSPU_BTN_SORT, label, x, y, th) + pad / 2;
    if (fspu_findEpisode(fspu.selected) >= 0 && frame_stats_callsAvailable()) {
        (void)fspu_button(ctx, FSPU_BTN_CALLS, "Calls: slowest frame", x, y, th);
    } else {
        fspu.button[FSPU_BTN_CALLS] = (SDL_Rect){ 0, 0, 0, 0 };
    }
    fspu_text(ctx, "arrow: profile  click: details  right-click: options", area.x + area.w - pad, y, dim, 1);
    y += th + pad;

    /* the list on the left, the selected episode's details on the right */
    int panelW = area.w * 38 / 100;
    if (panelW < e9ui_scale_px(ctx, 300)) {
        panelW = e9ui_scale_px(ctx, 300);
    }
    if (panelW > e9ui_scale_px(ctx, 560)) {
        panelW = e9ui_scale_px(ctx, 560);
    }
    int listRight = area.x + area.w - panelW - pad * 2;
    SDL_Rect panelBox = { listRight + pad, y - th - pad / 2, area.x + area.w - listRight - pad * 2, 0 };
    panelBox.h = area.y + area.h - panelBox.y - pad / 2;
    SDL_Rect panel = { panelBox.x + pad, y, panelBox.w - pad * 2, area.y + area.h - y - pad };
    int colChange = listRight - e9ui_scale_px(ctx, 14);
    int colAround = colChange - e9ui_scale_px(ctx, 75);
    int colDuring = colAround - e9ui_scale_px(ctx, 75);
    int barW = e9ui_scale_px(ctx, 100);
    int colBar = colDuring - e9ui_scale_px(ctx, 55) - barW;
    int arrowW = e9ui_scale_px(ctx, 16);
    fspu_text(ctx, "during %", colDuring, y, dim, 1);
    fspu_text(ctx, "around %", colAround, y, dim, 1);
    fspu_text(ctx, "change", colChange, y, dim, 1);
    y += th;
    SDL_Rect list = { area.x + 1, y, listRight - area.x - 1, area.y + area.h - y - pad };
    fspu.list = list;
    SDL_SetRenderDrawColor(r, 255, 255, 255, 40);
    SDL_RenderDrawLine(r, list.x, list.y - 1, list.x + list.w, list.y - 1);
    int rowH = th + e9ui_scale_px(ctx, 4);
    int visible = list.h / rowH > 0 ? list.h / rowH : 1;
    fspu.visibleRows = visible;
    fspu_buildRows(list, rowH, visible);
    if (fspu.scroll > 0 && fspu.scroll > fspu.totalRows - visible) {
        fspu.scroll = fspu.totalRows - visible > 0 ? fspu.totalRows - visible : 0;
        fspu_buildRows(list, rowH, visible);
    }

    SDL_RenderSetClipRect(r, &list);
    for (int i = 0; i < fspu.rowCount; ++i) {
        const fspu_row_t *row = &fspu.rows[i];
        int ry = row->rect.y + (row->rect.h - th) / 2;   /* text centred in the taller row */
        const fspu_episode_t *e = &fspu.episodes[row->ep];
        const fspu_prof_t *p = e->prof;
        if (row->kind == FSPU_ROW_EPISODE && e->number == fspu.selected) {
            SDL_SetRenderDrawColor(r, 40, 90, 120, 255);
            SDL_RenderFillRect(r, &row->rect);
        } else if (i == fspu.hoverRow) {
            SDL_SetRenderDrawColor(r, 50, 50, 62, 255);
            SDL_RenderFillRect(r, &row->rect);
        }
        SDL_Rect textClip = { area.x, ry, colBar - pad - area.x, th };
        if (row->kind == FSPU_ROW_EPISODE) {
            fspu_text(ctx, e->expanded ? "v" : ">", area.x + pad, ry, dim, 0);
            char line[160];
            snprintf(line, sizeof(line), "#%d  frame %llu  %.1f s  %.0f fps  lost %u%s", e->number,
                     (unsigned long long)e->ep.start, (double)(e->ep.end - e->ep.start + 1) / fps, e->ep.fps, e->ep.lost,
                     fspu.pendingProfile == e->number ? "   profiling..." : "");
            fspu_text(ctx, line, area.x + pad + arrowW, ry, text, 0);
            continue;
        }
        if (!p) {
            continue;
        }
        if (row->kind == FSPU_ROW_GROUP) {
            const fspu_group_t *gr = &p->groups[row->group];
            int x0 = area.x + pad + arrowW * 2;
            if (gr->addresses > 1) {
                fspu_text(ctx, gr->expanded ? "v" : ">", area.x + pad + arrowW, ry, dim, 0);
            }
            SDL_RenderSetClipRect(r, &textClip);
            fspu_text(ctx, gr->name, x0, ry, text, 0);
            char extra[300];
            if (gr->addresses == 1 && gr->hot >= 0) {
                snprintf(extra, sizeof(extra), "%s", fspu_entryDesc(p, gr->hot));
            } else {
                snprintf(extra, sizeof(extra), "%d addresses", gr->addresses);
            }
            fspu_text(ctx, extra, x0 + fspu_textWidth(ctx, gr->name) + pad * 2, ry, dim, 0);
            SDL_RenderSetClipRect(r, &list);
            fspu_bar(r, colBar, ry + th / 4, barW, th / 2, gr->pct, gr->basePct, p->haveBase);
            fspu_numbers(ctx, ry, colDuring, colAround, colChange, gr->pct, gr->basePct, p->haveBase, text, dim);
        } else {
            const analyse_profile_sample_entry *en = &p->in[row->entry];
            uint32_t pc = en->pc & 0x00ffffffu;
            int top = row->group < 0;   /* an address of a one-block profile: a row of its own */
            int x0 = area.x + pad + arrowW * (top ? 2 : 3);
            char addr[16], ins[300];
            snprintf(addr, sizeof(addr), "$%06X", (unsigned)pc);
            snprintf(ins, sizeof(ins), "%s", fspu_entryDesc(p, row->entry));
            SDL_RenderSetClipRect(r, &textClip);
            fspu_text(ctx, addr, x0, ry, top ? text : dim, 0);
            fspu_text(ctx, ins, x0 + fspu_textWidth(ctx, "$000000") + pad * 2, ry, dim, 0);
            SDL_RenderSetClipRect(r, &list);
            double pct = p->total ? 100.0 * (double)fspu_cost(p, en) / (double)p->total : 0.0;
            double bp = fspu_basePct(p, row->entry);
            if (top) {
                fspu_bar(r, colBar, ry + th / 4, barW, th / 2, pct, bp, p->haveBase);
            }
            fspu_numbers(ctx, ry, colDuring, colAround, colChange, pct, bp, p->haveBase, top ? text : dim, dim);
        }
    }
    e9ui_scrollbar_render(&fspu.scrollbar, ctx, (e9ui_rect_t){ list.x, list.y, list.w, list.h }, 1, visible, 1,
                          fspu.totalRows, 0, fspu.scroll);
    SDL_RenderSetClipRect(r, NULL);
    /* the details pane: its own background and a border, so the two panes read apart */
    SDL_SetRenderDrawColor(r, 32, 32, 40, 255);
    SDL_RenderFillRect(r, &panelBox);
    SDL_SetRenderDrawColor(r, 90, 90, 110, 255);
    SDL_RenderDrawRect(r, &panelBox);
    SDL_RenderDrawLine(r, panelBox.x + 1, panelBox.y, panelBox.x + 1, panelBox.y + panelBox.h - 1);
    fspu_drawPanel(ctx, panel);

    /* the menu, on top */
    for (int i = 0; i < FSPU_MENU_ITEMS; ++i) {
        fspu.menuItem[i] = (SDL_Rect){ 0, 0, 0, 0 };
    }
    if (fspu.menuOpen) {
        int first = fspu.menuTarget.kind == FSPU_ROW_EPISODE ? FSPU_MENU_SEEK : 0;
        int w = 0;
        for (int i = first; i < FSPU_MENU_ITEMS; ++i) {
            int tw = fspu_textWidth(ctx, fspu_menuText[i]);
            w = tw > w ? tw : w;
        }
        w += pad * 2;
        int h = th * (FSPU_MENU_ITEMS - first) + pad;
        int mx = fspu.menuX, my = fspu.menuY;
        if (mx + w > area.x + area.w) {
            mx = area.x + area.w - w;
        }
        if (my + h > area.y + area.h) {
            my = area.y + area.h - h;
        }
        SDL_Rect box = { mx, my, w, h };
        SDL_SetRenderDrawColor(r, 38, 38, 46, 250);
        SDL_RenderFillRect(r, &box);
        SDL_SetRenderDrawColor(r, 255, 255, 255, 110);
        SDL_RenderDrawRect(r, &box);
        for (int i = first; i < FSPU_MENU_ITEMS; ++i) {
            SDL_Rect it = { mx + 1, my + pad / 2 + (i - first) * th, w - 2, th };
            fspu.menuItem[i] = it;
            if (i == fspu.menuHover) {
                SDL_SetRenderDrawColor(r, 40, 110, 150, 255);
                SDL_RenderFillRect(r, &it);
            }
            fspu_text(ctx, fspu_menuText[i], mx + pad, it.y, text, 0);
        }
    }
    SDL_SetRenderDrawBlendMode(r, prevBlend);
}

/* ------------------------------------------------------------------------ */
/* input                                                                    */

static void
fspu_resortAll(void)
{
    for (int i = 0; i < fspu.episodeCount; ++i) {
        fspu_prof_t *p = fspu.episodes[i].prof;
        if (p && p->groupCount > 1) {
            qsort(p->groups, (size_t)p->groupCount, sizeof(*p->groups), fspu_compareGroups);
        }
    }
}

static int
fspu_handleEvent(e9ui_component_t *self, e9ui_context_t *ctx, const e9ui_event_t *ev)
{
    (void)self;
    if (!fspu.menuOpen && fspu.list.w > 0) {
        int sx = 0, sy = fspu.scroll;
        if (e9ui_scrollbar_handleEvent(&fspu.scrollbar, ctx, ev, (e9ui_rect_t){ fspu.list.x, fspu.list.y, fspu.list.w, fspu.list.h },
                                       1, fspu.visibleRows > 0 ? fspu.visibleRows : 1, 1, fspu.totalRows, &sx, &sy,
                                       &fspu.scrollbar)) {
            fspu.scroll = sy;
            return 1;
        }
    }
    if (ev->type == SDL_MOUSEWHEEL) {
        fspu.scroll += ev->wheel.y * 3;   /* e9ui: positive is down the list */
        e9ui_scrollbar_clamp(1, fspu.visibleRows > 0 ? fspu.visibleRows : 1, 1, fspu.totalRows, NULL, &fspu.scroll);
        return 1;
    }
    int x, y;
    if (ev->type == SDL_MOUSEMOTION) {
        x = ev->motion.x;
        y = ev->motion.y;
    } else if (ev->type == SDL_MOUSEBUTTONDOWN) {
        x = ev->button.x;
        y = ev->button.y;
    } else {
        return 0;
    }
    SDL_Point pt = { x, y };
    fspu.hoverRow = -1;
    fspu.menuHover = -1;
    if (fspu.menuOpen) {
        for (int i = 0; i < FSPU_MENU_ITEMS; ++i) {
            if (fspu.menuItem[i].w > 0 && SDL_PointInRect(&pt, &fspu.menuItem[i])) {
                fspu.menuHover = i;
            }
        }
        if (ev->type == SDL_MOUSEBUTTONDOWN) {
            int item = fspu.menuHover;
            fspu.menuOpen = 0;
            if (item >= 0) {
                fspu_runMenu(item);
            }
        }
        return 1;
    }
    for (int i = 0; i < fspu.rowCount; ++i) {
        if (SDL_PointInRect(&pt, &fspu.rows[i].rect)) {
            fspu.hoverRow = i;
        }
    }
    if (ev->type != SDL_MOUSEBUTTONDOWN) {
        return fspu.hoverRow >= 0;
    }
    if (ev->button.button == SDL_BUTTON_LEFT) {
        if (SDL_PointInRect(&pt, &fspu.button[FSPU_BTN_EPISODES])) {
            fspu.sortByLost = !fspu.sortByLost;
            if (fspu.episodeCount > 1) {
                qsort(fspu.episodes, (size_t)fspu.episodeCount, sizeof(*fspu.episodes), fspu_compareEpisodes);
            }
            return 1;
        }
        if (SDL_PointInRect(&pt, &fspu.button[FSPU_BTN_GROUP])) {
            fspu.group = (fspu.group + 1) % FRAME_STATS_PROFILE_GROUPS;   /* regrouped as they are drawn */
            return 1;
        }
        if (SDL_PointInRect(&pt, &fspu.button[FSPU_BTN_SORT])) {
            fspu.sortByChange = !fspu.sortByChange;
            fspu_resortAll();
            return 1;
        }
        if (fspu.button[FSPU_BTN_CALLS].w > 0 && SDL_PointInRect(&pt, &fspu.button[FSPU_BTN_CALLS])) {
            /* the selected episode's slowest game frame, routine by routine */
            char spec[32], err[200];
            uint64_t from = 0, to = 0;
            int ep = 0;
            snprintf(spec, sizeof(spec), "#%d", fspu.selected);
            if (frame_stats_callsResolve(spec, 0, &from, &to, &ep, err, sizeof(err))) {
                (void)frame_stats_calls_ui_open(from, to, ep);
            } else {
                debug_error("calls: %s", err);
            }
            return 1;
        }
    }
    if (fspu.hoverRow < 0) {
        return 0;
    }
    fspu_row_t row = fspu.rows[fspu.hoverRow];
    if (ev->button.button == SDL_BUTTON_RIGHT) {
        e9ui_menu_claimRightClick();   /* a row: its own menu */
        fspu.menuOpen = 1;
        fspu.menuX = x;
        fspu.menuY = y;
        fspu.menuTarget = row;
        return 1;
    }
    if (ev->button.button != SDL_BUTTON_LEFT) {
        return 1;
    }
    int pad = e9ui_scale_px(ctx, 8);
    int arrowW = e9ui_scale_px(ctx, 16);
    fspu_episode_t *e = &fspu.episodes[row.ep];
    if (row.kind == FSPU_ROW_EPISODE) {
        fspu.selected = e->number;
        frame_stats_ui_selectEpisode(e->number, 0);   /* the chart shows it (right-click seeks there) */
        if (x < row.rect.x + pad + arrowW + pad / 2) {
            if (e->expanded || e->prof) {
                fspu_toggleEpisode(row.ep);
            } else {
                /* replaying it takes a few seconds: say so first, profile on the next draw */
                fspu.pendingProfile = e->number;
                fspu.pendingDrawn = 0;
            }
        }
        return 1;
    }
    fspu.selected = e->number;
    if (row.kind == FSPU_ROW_GROUP && e->prof) {
        fspu_group_t *gr = &e->prof->groups[row.group];
        if (gr->addresses > 1 && x < row.rect.x + pad + arrowW * 2 + pad / 2) {
            gr->expanded = !gr->expanded;
            return 1;
        }
    }
    fspu_goToSource(fspu_rowEntry(&row));
    return 1;
}

static void
fspu_dtor(e9ui_component_t *self, e9ui_context_t *ctx)
{
    (void)self;
    (void)ctx;
}

static void
fspu_closeRequested(e9ui_window_t *window, void *user)
{
    (void)window;
    (void)user;
    frame_stats_profile_ui_close();
}

int
frame_stats_profile_ui_open(void)
{
    if (fspu.open) {
        return 1;
    }
    if (!e9ui || !e9ui->ctx.renderer) {
        return 0;   /* headless */
    }
    fspu.host = e9ui_windowCreate(e9ui_window_backend_overlay);
    if (!fspu.host) {
        return 0;
    }
    e9ui_component_t *body = (e9ui_component_t *)alloc_calloc(1, sizeof(*body));
    if (!body) {
        e9ui_windowDestroy(fspu.host);
        fspu.host = NULL;
        return 0;
    }
    body->name = "frame_stats_profile_ui_body";
    body->layout = fspu_layout;
    body->render = fspu_render;
    body->handleEvent = fspu_handleEvent;
    body->dtor = fspu_dtor;
    int winW = e9ui->ctx.winW > 0 ? e9ui->ctx.winW : 1280;
    int winH = e9ui->ctx.winH > 0 ? e9ui->ctx.winH : 800;
    e9ui_rect_t rect = { winW / 5, winH / 6, winW * 3 / 5, winH * 3 / 5 };
    e9ui_windowSetMinSize(fspu.host, e9ui_scale_px(&e9ui->ctx, 480), e9ui_scale_px(&e9ui->ctx, 240));
    if (!e9ui_windowOpen(fspu.host, "MORE DETAIL", rect, body, fspu_closeRequested, NULL, &e9ui->ctx)) {
        e9ui_windowDestroy(fspu.host);
        fspu.host = NULL;
        return 0;
    }
    fspu.open = 1;
    fspu_refreshEpisodes(1);
    return 1;
}

void
frame_stats_profile_ui_close(void)
{
    if (!fspu.open) {
        return;
    }
    fspu.open = 0;
    fspu.menuOpen = 0;
    fspu.hoverRow = -1;
    if (fspu.host) {
        e9ui_windowDestroy(fspu.host);
        fspu.host = NULL;
    }
}

int
frame_stats_profile_ui_isOpen(void)
{
    return fspu.open;
}

int
frame_stats_profile_ui_openEpisode(int number)
{
    (void)frame_stats_profile_ui_open();
    fspu_refreshEpisodes(1);
    int i = fspu_findEpisode(number);
    if (i < 0) {
        debug_error("profile: no episode #%d (there are %d)", number, fspu.episodeTotal);
        return 0;
    }
    fspu.selected = number;
    fspu.scrollTo = number;
    if (fspu.episodes[i].prof) {
        fspu.episodes[i].expanded = 1;
    } else if (fspu.open) {
        fspu.pendingProfile = number;   /* "profiling..." is drawn first, then it is replayed */
        fspu.pendingDrawn = 0;
    } else {
        fspu_toggleEpisode(i);          /* no window (headless): profile now */
    }
    return 1;
}

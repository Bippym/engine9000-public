/*
 * Profile heat (see profile_heat.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "profile_heat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>
#include <SDL_ttf.h>

#include "e9ui_text_cache.h"

typedef struct {
    uint32_t pc;
    double pct;
} profile_heat_pc_t;

typedef struct {
    char base[64];      /* file name without its folders */
    int line;
    double pct;
} profile_heat_line_t;

static struct {
    const void *owner;
    profile_heat_pc_t *pcs;
    size_t pcCount;
    profile_heat_line_t *lines;
    size_t lineCount;
} profile_heat;

static const char *
profile_heat_base(const char *path)
{
    const char *b = path;
    for (const char *c = path; c && *c; ++c) {
        if (*c == '/' || *c == '\\') {
            b = c + 1;
        }
    }
    return b ? b : "";
}

static int
profile_heat_comparePc(const void *a, const void *b)
{
    uint32_t x = ((const profile_heat_pc_t *)a)->pc, y = ((const profile_heat_pc_t *)b)->pc;
    return x < y ? -1 : (x > y ? 1 : 0);
}

void
profile_heat_clear(void)
{
    free(profile_heat.pcs);
    free(profile_heat.lines);
    memset(&profile_heat, 0, sizeof(profile_heat));
}

const void *
profile_heat_owner(void)
{
    return profile_heat.owner;
}

void
profile_heat_set(const void *owner, const analyse_profile_sample_entry *entries, size_t count, int useCycles)
{
    profile_heat_clear();
    profile_heat.owner = owner;
    if (!entries || count == 0) {
        return;
    }
    unsigned long long total = 0;
    for (size_t i = 0; i < count; ++i) {
        total += useCycles ? entries[i].cycles : entries[i].samples;
    }
    if (!total) {
        return;
    }
    profile_heat.pcs = (profile_heat_pc_t *)calloc(count, sizeof(*profile_heat.pcs));
    profile_heat.lines = (profile_heat_line_t *)calloc(count, sizeof(*profile_heat.lines));
    if (!profile_heat.pcs || !profile_heat.lines) {
        profile_heat_clear();
        return;
    }
    for (size_t i = 0; i < count; ++i) {
        double pct = 100.0 * (double)(useCycles ? entries[i].cycles : entries[i].samples) / (double)total;
        profile_heat.pcs[profile_heat.pcCount].pc = entries[i].pc & 0x00ffffffu;
        profile_heat.pcs[profile_heat.pcCount].pct = pct;
        profile_heat.pcCount++;
        if (entries[i].file[0] && entries[i].line > 0) {
            const char *base = profile_heat_base(entries[i].file);
            size_t k = 0;
            while (k < profile_heat.lineCount &&
                   !(profile_heat.lines[k].line == entries[i].line && strcmp(profile_heat.lines[k].base, base) == 0)) {
                k++;
            }
            if (k == profile_heat.lineCount) {
                snprintf(profile_heat.lines[k].base, sizeof(profile_heat.lines[k].base), "%s", base);
                profile_heat.lines[k].line = entries[i].line;
                profile_heat.lineCount++;
            }
            profile_heat.lines[k].pct += pct;
        }
    }
    qsort(profile_heat.pcs, profile_heat.pcCount, sizeof(*profile_heat.pcs), profile_heat_comparePc);
}

double
profile_heat_pc(uint32_t pc)
{
    pc &= 0x00ffffffu;
    size_t lo = 0, hi = profile_heat.pcCount;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (profile_heat.pcs[mid].pc < pc) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo < profile_heat.pcCount && profile_heat.pcs[lo].pc == pc ? profile_heat.pcs[lo].pct : 0.0;
}

double
profile_heat_line(const char *file, int line)
{
    if (!file || !*file || line <= 0 || profile_heat.lineCount == 0) {
        return 0.0;
    }
    const char *base = profile_heat_base(file);
    for (size_t k = 0; k < profile_heat.lineCount; ++k) {
        if (profile_heat.lines[k].line == line && strcmp(profile_heat.lines[k].base, base) == 0) {
            return profile_heat.lines[k].pct;
        }
    }
    return 0.0;
}

void
profile_heat_drawRow(SDL_Renderer *renderer, TTF_Font *font, int x, int y, int w, int h, double pct)
{
    if (pct < 0.05 || !renderer) {
        return;
    }
    SDL_BlendMode prev;
    SDL_GetRenderDrawBlendMode(renderer, &prev);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    /* shade by share: a hot line glows red; a bar along the left edge shows the size */
    int alpha = 25 + (int)(pct * 2.2);
    if (alpha > 150) {
        alpha = 150;
    }
    SDL_SetRenderDrawColor(renderer, 255, 70, 40, (Uint8)alpha);
    SDL_Rect row = { x, y, w, h };
    SDL_RenderFillRect(renderer, &row);
    SDL_SetRenderDrawBlendMode(renderer, prev);
    if (font) {
        char text[16];
        snprintf(text, sizeof(text), "%.1f%%", pct);
        int tw = 0, th = 0;
        SDL_Texture *tex = e9ui_text_cache_getText(renderer, font, text, (SDL_Color){ 255, 200, 120, 255 }, &tw, &th);
        if (tex) {
            SDL_Rect dst = { x + w - tw - 6, y + (h - th) / 2, tw, th };
            SDL_RenderCopy(renderer, tex, NULL, &dst);
        }
    }
}

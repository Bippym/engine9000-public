/*
 * Relocatable symbol modules - see module.h.
 *
 * Copyright © 2026 Mark Green
 * GNU General Public License version 2; see COPYING for license details.
 */

#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "module.h"
#include "debug.h"
#include "debugger.h"
#include "libretro_host.h"
#include "target.h"

#define MODULE_NAME_LEN   64
#define MODULE_PATH_LEN   1024
#define MODULE_ANCHOR_LEN 32
#define MODULE_MIN_MATCH  0.90
#define MODULE_CHUNK      0x10000u

enum {
    MODULE_HUNK_CODE = 0,
    MODULE_HUNK_DATA = 1,
    MODULE_HUNK_BSS  = 2
};

typedef struct {
    uint32_t pos;       /* offset in this hunk of the patched field */
    uint16_t target;    /* hunk the field points into */
    uint8_t width;      /* 4 for RELOC32; 2/1 for the rare short pc-relative kinds */
} module_reloc_t;

typedef struct {
    int type;
    uint32_t size;      /* bytes in memory */
    uint8_t *data;      /* file contents (code/data), size bytes, NULL for bss */
    uint32_t dataLen;   /* bytes of data present in the file (<= size) */
    module_reloc_t *relocs;
    int relocCount;
    int hasBase;
    uint32_t base;
} module_hunk_t;

typedef struct {
    char *name;
    uint32_t offset;
    int hunk;
    int kind;           /* SYMBOL_TEXT_MAP_SYMBOL_KIND_* values: 0 unknown, 1 function, 2 variable */
} module_sym_t;

typedef struct {
    int used;
    char name[MODULE_NAME_LEN];
    char path[MODULE_PATH_LEN];
    module_hunk_t *hunks;
    int hunkCount;
    module_sym_t *syms;
    int symCount;
    int symCap;
    double match;
    /* a named address range (module range): one hunk with no file bytes, placed by an expression */
    int isRange;
    char rangeExpr[128];        /* "$200000", "sym", "sym+$10" or "[sym]" (the longword stored there) */
    uint32_t rangeOffset;       /* the range's first byte is this offset (shown as name+$offset) */
    /* found and kept found automatically (module watch, range modules) */
    int watched;
    char mapPath[MODULE_PATH_LEN];
    uint64_t lastCheck;
    int checkedOnce;
} module_t;

static module_t module_table[MODULE_MAX_MODULES];
static int module_quiet;        /* locating from a poll: say only what changed */

#define MODULE_WATCH_FRAMES 100u   /* how often watched modules are looked for, or checked still there */
#define MODULE_MAX_REQUESTS 16
static char module_requests[MODULE_MAX_REQUESTS][MODULE_PATH_LEN * 2];   /* --module before the core runs */
static int module_requestCount;

/* ------------------------------------------------------------------------ */
/* Helpers                                                                  */
/* ------------------------------------------------------------------------ */

/* Console output, except while a poll looks for watched modules (it reports only what changed). */
static void
module_say(const char *fmt, ...)
{
    if (module_quiet) {
        return;
    }
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    debug_printf("%s", buf);
}

static void
module_warn(const char *fmt, ...)
{
    if (module_quiet) {
        return;
    }
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    debug_error("%s", buf);
}

static int module_placeRange(module_t *m);

static uint32_t
module_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void
module_freeOne(module_t *m)
{
    for (int i = 0; i < m->hunkCount; ++i) {
        free(m->hunks[i].data);
        free(m->hunks[i].relocs);
    }
    free(m->hunks);
    for (int i = 0; i < m->symCount; ++i) {
        free(m->syms[i].name);
    }
    free(m->syms);
    memset(m, 0, sizeof(*m));
}

static module_t *
module_find(const char *name)
{
    for (int i = 0; i < MODULE_MAX_MODULES; ++i) {
        if (module_table[i].used && strcmp(module_table[i].name, name) == 0) {
            return &module_table[i];
        }
    }
    return NULL;
}

static int
module_addSym(module_t *m, const char *name, uint32_t offset, int hunk, int kind)
{
    if (!name || !*name || hunk < 0 || hunk >= m->hunkCount) {
        return 0;
    }
    for (int i = 0; i < m->symCount; ++i) {
        if (strcmp(m->syms[i].name, name) == 0) {
            m->syms[i].offset = offset;
            m->syms[i].hunk = hunk;
            m->syms[i].kind = kind;
            return 1;
        }
    }
    if (m->symCount == m->symCap) {
        int cap = m->symCap ? m->symCap * 2 : 256;
        module_sym_t *next = (module_sym_t *)realloc(m->syms, sizeof(*next) * (size_t)cap);
        if (!next) {
            return 0;
        }
        m->syms = next;
        m->symCap = cap;
    }
    size_t len = strlen(name);
    char *copy = (char *)malloc(len + 1);
    if (!copy) {
        return 0;
    }
    memcpy(copy, name, len + 1);
    m->syms[m->symCount].name = copy;
    m->syms[m->symCount].offset = offset;
    m->syms[m->symCount].hunk = hunk;
    m->syms[m->symCount].kind = kind;
    m->symCount++;
    return 1;
}

static int
module_readFile(const char *path, uint8_t **outData, size_t *outLen)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return 0;
    }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 0) {
        fclose(f);
        return 0;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)len);
    size_t got = buf ? fread(buf, 1, (size_t)len, f) : 0;
    fclose(f);
    if (!buf || got != (size_t)len) {
        free(buf);
        return 0;
    }
    *outData = buf;
    *outLen = (size_t)len;
    return 1;
}

static int
module_isAmiga(void)
{
    return target && target->coreIndex == TARGET_AMIGA;
}

/* ------------------------------------------------------------------------ */
/* AmigaDOS hunk parsing                                                    */
/* ------------------------------------------------------------------------ */

#define HUNK_NAME         0x3E8
#define HUNK_CODE         0x3E9
#define HUNK_DATA         0x3EA
#define HUNK_BSS          0x3EB
#define HUNK_RELOC32      0x3EC
#define HUNK_RELOC16      0x3ED
#define HUNK_RELOC8       0x3EE
#define HUNK_SYMBOL       0x3F0
#define HUNK_DEBUG        0x3F1
#define HUNK_END          0x3F2
#define HUNK_HEADER       0x3F3
#define HUNK_DREL32       0x3F7
#define HUNK_RELOC32SHORT 0x3FC

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
    int ok;
} module_reader_t;

static uint32_t
module_rd32(module_reader_t *r)
{
    if (r->pos + 4 > r->len) {
        r->ok = 0;
        return 0;
    }
    uint32_t v = module_be32(r->data + r->pos);
    r->pos += 4;
    return v;
}

static uint32_t
module_rd16(module_reader_t *r)
{
    if (r->pos + 2 > r->len) {
        r->ok = 0;
        return 0;
    }
    uint32_t v = ((uint32_t)r->data[r->pos] << 8) | r->data[r->pos + 1];
    r->pos += 2;
    return v;
}

static int
module_addReloc(module_hunk_t *h, uint32_t pos, uint16_t target, uint8_t width)
{
    if (pos + width > h->size) {
        return 1;   /* ignore out-of-range entries rather than failing the load */
    }
    module_reloc_t *next = (module_reloc_t *)realloc(h->relocs, sizeof(*next) * (size_t)(h->relocCount + 1));
    if (!next) {
        return 0;
    }
    h->relocs = next;
    h->relocs[h->relocCount].pos = pos;
    h->relocs[h->relocCount].target = target;
    h->relocs[h->relocCount].width = width;
    h->relocCount++;
    return 1;
}

static int
module_parseHunk(module_t *m, const uint8_t *data, size_t len, char *err, int errCap)
{
    module_reader_t r = { data, len, 0, 1 };
    if (module_rd32(&r) != HUNK_HEADER) {
        snprintf(err, (size_t)errCap, "not a hunk executable");
        return 0;
    }
    /* Resident library names: a list of strings ending with a zero length. */
    for (;;) {
        uint32_t n = module_rd32(&r);
        if (!r.ok || n == 0) {
            break;
        }
        r.pos += (size_t)n * 4;
    }
    uint32_t tableSize = module_rd32(&r);
    uint32_t first = module_rd32(&r);
    uint32_t last = module_rd32(&r);
    (void)tableSize;
    if (!r.ok || last < first || last - first > 4096) {
        snprintf(err, (size_t)errCap, "bad hunk header");
        return 0;
    }
    int count = (int)(last - first + 1);
    m->hunks = (module_hunk_t *)calloc((size_t)count, sizeof(module_hunk_t));
    if (!m->hunks) {
        snprintf(err, (size_t)errCap, "out of memory");
        return 0;
    }
    m->hunkCount = count;
    for (int i = 0; i < count; ++i) {
        uint32_t sz = module_rd32(&r);
        if ((sz >> 30) == 3) {
            (void)module_rd32(&r);  /* extended memory attributes */
        }
        m->hunks[i].size = (sz & 0x3FFFFFFFu) * 4;
        m->hunks[i].type = MODULE_HUNK_BSS;
    }

    int cur = 0;
    while (r.ok && r.pos + 4 <= len && cur < count) {
        uint32_t type = module_rd32(&r) & 0x3FFFFFFFu;
        module_hunk_t *h = &m->hunks[cur];
        switch (type) {
        case HUNK_CODE:
        case HUNK_DATA: {
            uint32_t n = module_rd32(&r) * 4;
            if (r.pos + n > len) {
                r.ok = 0;
                break;
            }
            h->type = type == HUNK_CODE ? MODULE_HUNK_CODE : MODULE_HUNK_DATA;
            if (n > h->size) {
                h->size = n;
            }
            h->data = (uint8_t *)calloc(1, h->size ? h->size : 4);
            if (!h->data) {
                r.ok = 0;
                break;
            }
            memcpy(h->data, data + r.pos, n);
            h->dataLen = n;
            r.pos += n;
            break;
        }
        case HUNK_BSS: {
            uint32_t n = module_rd32(&r) * 4;
            h->type = MODULE_HUNK_BSS;
            if (n > h->size) {
                h->size = n;
            }
            break;
        }
        case HUNK_RELOC32:
        case HUNK_RELOC16:
        case HUNK_RELOC8: {
            uint8_t width = type == HUNK_RELOC32 ? 4 : (type == HUNK_RELOC16 ? 2 : 1);
            for (;;) {
                uint32_t n = module_rd32(&r);
                if (!r.ok || n == 0) {
                    break;
                }
                uint32_t target = module_rd32(&r);
                for (uint32_t k = 0; k < n && r.ok; ++k) {
                    uint32_t pos = module_rd32(&r);
                    if (!module_addReloc(h, pos, (uint16_t)target, width)) {
                        r.ok = 0;
                    }
                }
            }
            break;
        }
        case HUNK_RELOC32SHORT:
        case HUNK_DREL32: {
            for (;;) {
                uint32_t n = module_rd16(&r);
                if (!r.ok || n == 0) {
                    break;
                }
                uint32_t target = module_rd16(&r);
                for (uint32_t k = 0; k < n && r.ok; ++k) {
                    uint32_t pos = module_rd16(&r);
                    if (!module_addReloc(h, pos, (uint16_t)target, 4)) {
                        r.ok = 0;
                    }
                }
            }
            if (r.pos & 2) {
                r.pos += 2;     /* pad to a longword */
            }
            break;
        }
        case HUNK_SYMBOL: {
            for (;;) {
                uint32_t n = module_rd32(&r);
                if (!r.ok || n == 0) {
                    break;
                }
                size_t nameBytes = (size_t)(n & 0x00FFFFFFu) * 4;
                if (r.pos + nameBytes + 4 > len) {
                    r.ok = 0;
                    break;
                }
                char name[256];
                size_t copy = nameBytes < sizeof(name) - 1 ? nameBytes : sizeof(name) - 1;
                memcpy(name, data + r.pos, copy);
                name[copy] = '\0';
                r.pos += nameBytes;
                uint32_t value = module_rd32(&r);
                int kind = h->type == MODULE_HUNK_CODE ? 1 : 2;
                module_addSym(m, name, value, cur, kind);
            }
            break;
        }
        case HUNK_DEBUG:
        case HUNK_NAME: {
            uint32_t n = module_rd32(&r) * 4;
            r.pos += n;
            break;
        }
        case HUNK_END:
            cur++;
            break;
        default:
            snprintf(err, (size_t)errCap, "unsupported hunk type $%X", (unsigned)type);
            return 0;
        }
    }
    if (!r.ok) {
        snprintf(err, (size_t)errCap, "truncated or corrupt hunk file");
        return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Loading                                                                  */
/* ------------------------------------------------------------------------ */

int
module_load(const char *name, const char *path)
{
    if (!name || !*name || strlen(name) >= MODULE_NAME_LEN || !path || !*path) {
        debug_error("module: usage: module load <name> <file>");
        return 0;
    }
    uint8_t *data = NULL;
    size_t len = 0;
    if (!module_readFile(path, &data, &len)) {
        debug_error("module: cannot read %s", path);
        return 0;
    }
    module_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    char err[128] = "";
    int ok;
    if (len >= 4 && module_be32(data) == HUNK_HEADER) {
        ok = module_parseHunk(&tmp, data, len, err, (int)sizeof(err));
    } else {
        /* Raw binary: one code hunk, no relocations. */
        tmp.hunks = (module_hunk_t *)calloc(1, sizeof(module_hunk_t));
        ok = tmp.hunks != NULL;
        if (ok) {
            tmp.hunkCount = 1;
            tmp.hunks[0].type = MODULE_HUNK_CODE;
            tmp.hunks[0].size = (uint32_t)len;
            tmp.hunks[0].dataLen = (uint32_t)len;
            tmp.hunks[0].data = data;
            data = NULL;
        } else {
            snprintf(err, sizeof(err), "out of memory");
        }
    }
    free(data);
    if (!ok) {
        module_freeOne(&tmp);
        debug_error("module: %s: %s", path, err);
        return 0;
    }

    module_t *slot = module_find(name);
    if (slot) {
        module_freeOne(slot);
    } else {
        for (int i = 0; i < MODULE_MAX_MODULES && !slot; ++i) {
            if (!module_table[i].used) {
                slot = &module_table[i];
            }
        }
    }
    if (!slot) {
        module_freeOne(&tmp);
        debug_error("module: too many modules (max %d)", MODULE_MAX_MODULES);
        return 0;
    }
    *slot = tmp;
    slot->used = 1;
    snprintf(slot->name, sizeof(slot->name), "%s", name);
    snprintf(slot->path, sizeof(slot->path), "%s", path);
    uint32_t total = 0;
    for (int i = 0; i < slot->hunkCount; ++i) {
        total += slot->hunks[i].size;
    }
    debug_printf("module: loaded %s: %d hunk(s), %u bytes, %d symbol(s)",
                 name, slot->hunkCount, (unsigned)total, slot->symCount);
    return 1;
}

static int
module_parseKind(const char *s)
{
    if (!s) {
        return -1;
    }
    if (strcmp(s, "function") == 0 || strcmp(s, "code") == 0) {
        return 1;
    }
    if (strcmp(s, "variable") == 0 || strcmp(s, "data") == 0) {
        return 2;
    }
    if (strcmp(s, "unknown") == 0) {
        return 0;
    }
    return -1;
}

/* A map file as plain text: UTF-16 (as PowerShell redirection writes it) becomes ASCII. */
static char *
module_readText(const char *path)
{
    uint8_t *data = NULL;
    size_t len = 0;
    if (!module_readFile(path, &data, &len)) {
        return NULL;
    }
    char *text = (char *)malloc(len + 1);
    if (!text) {
        free(data);
        return NULL;
    }
    size_t n = 0;
    if (len >= 2 && ((data[0] == 0xFF && data[1] == 0xFE) || (data[0] == 0xFE && data[1] == 0xFF))) {
        int little = data[0] == 0xFF;
        for (size_t i = 2; i + 1 < len; i += 2) {
            unsigned c = little ? (unsigned)data[i] | ((unsigned)data[i + 1] << 8) : ((unsigned)data[i] << 8) | data[i + 1];
            text[n++] = c < 128 ? (char)c : '?';
        }
    } else {
        memcpy(text, data, len);
        n = len;
    }
    text[n] = '\0';
    free(data);
    return text;
}

/* Add a symbol from a map: range modules count offsets from the range's own offset. */
static int
module_addMapSym(module_t *m, const char *name, unsigned long off, int hunk, int kind)
{
    if (m->isRange) {
        if (off < m->rangeOffset || off - m->rangeOffset >= m->hunks[0].size) {
            return 0;
        }
        off -= m->rangeOffset;
    }
    if (kind == 0) {
        kind = m->hunks[hunk].type == MODULE_HUNK_CODE ? 1 : 2;
    }
    return module_addSym(m, name, (uint32_t)off, hunk, kind);
}

/* vlink -M: "Section mapping" lists the sections (one hunk each, in order), then "Symbols of <section>:" blocks
 * of "  0x0000001c name: global reloc, size 0". Returns symbols added, -1 when it is not such a map. */
static int
module_loadVlinkMap(module_t *m, char *text, int *bad)
{
    if (!strstr(text, "Symbols of ")) {
        return -1;
    }
    char sections[64][32];
    int sectionCount = 0, hunk = -1, added = 0, inMapping = 0;
    for (char *line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        char *p = line;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (strncmp(p, "Section mapping", 15) == 0) {
            inMapping = 1;
            continue;
        }
        if (strncmp(p, "Symbols of ", 11) == 0) {
            inMapping = 0;
            char sec[32];
            snprintf(sec, sizeof(sec), "%s", p + 11);
            char *colon = strrchr(sec, ':');
            if (colon) {
                *colon = '\0';
            }
            hunk = -1;
            for (int i = 0; i < sectionCount; ++i) {
                if (strcmp(sections[i], sec) == 0) {
                    hunk = i;
                    break;
                }
            }
            continue;
        }
        if (strncmp(p, "Linker symbols", 14) == 0) {
            hunk = -1;
            continue;
        }
        if (inMapping) {
            /* "00000000 code  (size 90d8)": a section; the file lines under it start with an address range */
            unsigned long addr = 0;
            char sec[32];
            if (line[0] == ' ' && line[1] == ' ' && line[2] != ' ' && sscanf(p, "%lx %31s (size", &addr, sec) == 2 &&
                strstr(p, "(size") && sectionCount < 64) {
                snprintf(sections[sectionCount++], sizeof(sections[0]), "%s", sec);
            }
            continue;
        }
        if (hunk < 0 || strncmp(p, "0x", 2) != 0) {
            continue;
        }
        char *end = NULL;
        unsigned long off = strtoul(p + 2, &end, 16);
        if (!end || *end != ' ') {
            continue;
        }
        char name[256];
        if (sscanf(end, " %255s", name) != 1) {
            continue;
        }
        size_t len = strlen(name);
        if (len && name[len - 1] == ':') {
            name[len - 1] = '\0';
        }
        if (hunk >= m->hunkCount) {
            (*bad)++;
            continue;
        }
        if (module_addMapSym(m, name, off, hunk, 0)) {
            added++;
        }
    }
    return added;
}

int
module_loadMap(const char *name, const char *path)
{
    module_t *m = name ? module_find(name) : NULL;
    if (!m) {
        debug_error("module: no module named '%s' (load it first)", name ? name : "");
        return -1;
    }
    char *text = module_readText(path);
    if (!text) {
        debug_error("module: cannot open map %s", path);
        return -1;
    }
    int bad = 0;
    char *copy = (char *)malloc(strlen(text) + 1);
    int added = copy ? (strcpy(copy, text), module_loadVlinkMap(m, copy, &bad)) : -1;
    free(copy);
    const char *format = "vlink";
    if (added < 0) {
        /* simple maps: "OFFSET NAME [function|variable|unknown] [hunk=N]" (or NAME OFFSET) */
        format = NULL;
        added = 0;
        for (char *line = strtok(text, "\r\n"); line; line = strtok(NULL, "\r\n")) {
            char *p = line;
            while (*p && isspace((unsigned char)*p)) {
                p++;
            }
            if (!*p || *p == '#' || *p == ';') {
                continue;
            }
            char *tok[4] = { 0 };
            int nt = 0;
            char *save = p;
            while (nt < 4) {
                while (*save && isspace((unsigned char)*save)) {
                    save++;
                }
                if (!*save) {
                    break;
                }
                tok[nt++] = save;
                while (*save && !isspace((unsigned char)*save)) {
                    save++;
                }
                if (*save) {
                    *save++ = '\0';
                }
            }
            if (nt < 2) {
                bad++;
                continue;
            }
            const char *offText = tok[0];
            int base = 0;
            if (offText[0] == '$') {
                offText++;
                base = 16;
            }
            char *end = NULL;
            unsigned long off = strtoul(offText, &end, base ? base : 0);
            if (!end || *end) {
                /* Also accept "NAME OFFSET" order. */
                const char *o2 = tok[1];
                int b2 = 0;
                if (o2[0] == '$') {
                    o2++;
                    b2 = 16;
                }
                off = strtoul(o2, &end, b2 ? b2 : 0);
                if (!end || *end) {
                    bad++;
                    continue;
                }
                char *t = tok[0];
                tok[0] = tok[1];
                tok[1] = t;
            }
            int kind = 0, hunk = 0;
            for (int k = 2; k < nt; ++k) {
                if (strncmp(tok[k], "hunk=", 5) == 0) {
                    hunk = atoi(tok[k] + 5);
                } else {
                    int kk = module_parseKind(tok[k]);
                    if (kk >= 0) {
                        kind = kk;
                    }
                }
            }
            if (hunk < 0 || hunk >= m->hunkCount) {
                bad++;
                continue;
            }
            if (module_addMapSym(m, tok[1], off, hunk, kind)) {
                added++;
            }
        }
    }
    free(text);
    snprintf(m->mapPath, sizeof(m->mapPath), "%s", path);
    module_say("module: %s: %d symbol(s) from %s%s%s", name, added, path, format ? " (vlink map)" : "",
               bad ? " (some lines skipped)" : "");
    return added;
}

/* ------------------------------------------------------------------------ */
/* Locating                                                                 */
/* ------------------------------------------------------------------------ */

typedef struct {
    uint32_t start;
    uint32_t end;
} module_range_t;

static int
module_defaultRanges(module_range_t *out, int cap)
{
    int n = 0;
    if (module_isAmiga()) {
        /* Chip RAM, Zorro II fast RAM, slow ("ranger") RAM. CIA, custom chips and ROM are skipped. */
        static const module_range_t amiga[] = {
            { 0x000000, 0x200000 }, { 0x200000, 0xA00000 }, { 0xC00000, 0xD80000 }
        };
        for (size_t i = 0; i < sizeof(amiga) / sizeof(amiga[0]) && n < cap; ++i) {
            out[n++] = amiga[i];
        }
    } else if (target && target->coreIndex == TARGET_MEGADRIVE) {
        /* Cartridge ROM and work RAM; the Z80, I/O and VDP ranges in between are skipped. */
        static const module_range_t mega[] = { { 0x000000, 0x400000 }, { 0xFF0000, 0x1000000 } };
        for (size_t i = 0; i < sizeof(mega) / sizeof(mega[0]) && n < cap; ++i) {
            out[n++] = mega[i];
        }
    } else if (target && target->coreIndex == TARGET_NEOGEO) {
        /* P ROM, work RAM and the banked P ROM window; I/O, video and BIOS ranges are skipped. */
        static const module_range_t geo[] = {
            { 0x000000, 0x100000 }, { 0x100000, 0x110000 }, { 0x200000, 0x300000 }
        };
        for (size_t i = 0; i < sizeof(geo) / sizeof(geo[0]) && n < cap; ++i) {
            out[n++] = geo[i];
        }
    } else {
        out[n++] = (module_range_t){ 0x000000, 0x1000000 };
    }
    return n;
}

static uint8_t *
module_readRange(uint32_t start, uint32_t end)
{
    uint32_t len = end - start;
    uint8_t *buf = (uint8_t *)malloc(len);
    if (!buf) {
        return NULL;
    }
    for (uint32_t off = 0; off < len; off += MODULE_CHUNK) {
        uint32_t n = len - off < MODULE_CHUNK ? len - off : MODULE_CHUNK;
        if (!libretro_host_debugReadMemory(start + off, buf + off, n)) {
            memset(buf + off, 0, n);
        }
    }
    return buf;
}

/* mask[i] = 1 where the hunk's bytes are patched at load time (relocations). */
static uint8_t *
module_buildMask(const module_hunk_t *h)
{
    uint8_t *mask = (uint8_t *)calloc(1, h->dataLen ? h->dataLen : 1);
    if (!mask) {
        return NULL;
    }
    for (int i = 0; i < h->relocCount; ++i) {
        for (uint32_t k = 0; k < h->relocs[i].width; ++k) {
            uint32_t p = h->relocs[i].pos + k;
            if (p < h->dataLen) {
                mask[p] = 1;
            }
        }
    }
    return mask;
}

/* Fraction of unmasked bytes of h that match memory at base. */
static double
module_score(const module_hunk_t *h, const uint8_t *mask, uint32_t base,
             const uint8_t *buf, uint32_t bufStart, uint32_t bufEnd)
{
    uint32_t compared = 0, matched = 0;
    uint8_t *tmp = NULL;
    const uint8_t *mem;
    if (base >= bufStart && base + h->dataLen <= bufEnd) {
        mem = buf + (base - bufStart);
    } else {
        tmp = module_readRange(base, base + h->dataLen);
        if (!tmp) {
            return 0.0;
        }
        mem = tmp;
    }
    for (uint32_t i = 0; i < h->dataLen; ++i) {
        if (mask[i]) {
            continue;
        }
        compared++;
        if (mem[i] == h->data[i]) {
            matched++;
        }
    }
    free(tmp);
    return compared ? (double)matched / (double)compared : 0.0;
}

/* Pick up to 4 anchor windows that contain no relocated bytes and are not all one value. */
static int
module_pickAnchors(const module_hunk_t *h, const uint8_t *mask, uint32_t *outOffsets, uint32_t *outLen)
{
    uint32_t alen = h->dataLen < MODULE_ANCHOR_LEN ? (h->dataLen & ~1u) : MODULE_ANCHOR_LEN;
    *outLen = alen;
    if (alen < 8) {
        return 0;
    }
    int n = 0;
    for (int q = 0; q < 4; ++q) {
        uint32_t start = (uint32_t)(((uint64_t)h->dataLen * (uint64_t)q) / 4u) & ~1u;
        for (uint32_t off = start; off + alen <= h->dataLen && off < start + 4096; off += 2) {
            int clean = 1, varied = 0;
            for (uint32_t k = 0; k < alen; ++k) {
                if (mask[off + k]) {
                    clean = 0;
                    break;
                }
                if (h->data[off + k] != h->data[off]) {
                    varied = 1;
                }
            }
            if (clean && varied) {
                int dup = 0;
                for (int j = 0; j < n; ++j) {
                    if (outOffsets[j] == off) {
                        dup = 1;
                    }
                }
                if (!dup) {
                    outOffsets[n++] = off;
                }
                break;
            }
        }
    }
    return n;
}

#define MODULE_MAX_CANDIDATES 16

typedef struct {
    uint32_t base;
    double score;
} module_candidate_t;

/* Places the last module_findHunk() call matched, for reporting. */
static module_candidate_t module_candidates[MODULE_MAX_CANDIDATES];
static int module_candidateCount;

static int
module_readPc(uint32_t *out)
{
    e9k_debug_processor_reg_t regs[64];
    size_t count = 0;
    if (!libretro_host_debugReadProcessorRegs(0, regs, 64, &count)) {
        return 0;
    }
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(regs[i].name, "PC") == 0 || strcmp(regs[i].name, "pc") == 0) {
            *out = (uint32_t)regs[i].value & 0x00FFFFFFu;
            return 1;
        }
    }
    return 0;
}

/* Find the best base for hunk h. Returns 1 and sets *outBase and *outScore if a match >= threshold. */
static int
module_findHunk(const module_hunk_t *h, const module_range_t *ranges, int rangeCount,
                uint32_t *outBase, double *outScore, int *outMatches)
{
    if (!h->data || h->dataLen < 8) {
        return 0;
    }
    uint8_t *mask = module_buildMask(h);
    if (!mask) {
        return 0;
    }
    uint32_t anchors[4];
    uint32_t alen = 0;
    int anchorCount = module_pickAnchors(h, mask, anchors, &alen);
    double best = 0.0;
    uint32_t bestBase = 0;
    int matches = 0;
    uint32_t tried[64];
    int triedCount = 0;
    module_candidateCount = 0;

    for (int ri = 0; ri < rangeCount && anchorCount > 0; ++ri) {
        uint32_t rs = ranges[ri].start, re = ranges[ri].end;
        if (re <= rs || re - rs < alen) {
            continue;
        }
        uint8_t *buf = module_readRange(rs, re);
        if (!buf) {
            continue;
        }
        uint32_t blen = re - rs;
        for (int ai = 0; ai < anchorCount; ++ai) {
            const uint8_t *pat = h->data + anchors[ai];
            for (uint32_t i = 0; i + alen <= blen; i += 2) {
                if (buf[i] != pat[0] || memcmp(buf + i, pat, alen) != 0) {
                    continue;
                }
                uint32_t hit = rs + i;
                if (hit < anchors[ai]) {
                    continue;
                }
                uint32_t base = hit - anchors[ai];
                int seen = 0;
                for (int t = 0; t < triedCount; ++t) {
                    if (tried[t] == base) {
                        seen = 1;
                    }
                }
                if (seen) {
                    continue;
                }
                if (triedCount < (int)(sizeof(tried) / sizeof(tried[0]))) {
                    tried[triedCount++] = base;
                }
                double s = module_score(h, mask, base, buf, rs, re);
                if (s >= MODULE_MIN_MATCH) {
                    matches++;
                    if (module_candidateCount < MODULE_MAX_CANDIDATES) {
                        module_candidates[module_candidateCount].base = base;
                        module_candidates[module_candidateCount].score = s;
                        module_candidateCount++;
                    }
                    if (s > best) {
                        best = s;
                    }
                }
            }
        }
        free(buf);
    }
    free(mask);
    if (best < MODULE_MIN_MATCH) {
        return 0;
    }
    /* Among the near-best matches, prefer the one the CPU is executing in, then the lowest
     * address. "Near" is generous on purpose: a live copy scores a little lower than an
     * untouched one (e.g. a loader's image of it) because its variables have changed. */
    uint32_t pc = 0;
    int havePc = module_readPc(&pc);
    int chosen = -1;
    for (int i = 0; i < module_candidateCount; ++i) {
        const module_candidate_t *c = &module_candidates[i];
        if (c->score < best - 0.02) {
            continue;
        }
        int hasPc = havePc && pc >= c->base && pc < c->base + h->size;
        if (chosen < 0) {
            chosen = i;
            continue;
        }
        const module_candidate_t *b = &module_candidates[chosen];
        int bHasPc = havePc && pc >= b->base && pc < b->base + h->size;
        if ((hasPc && !bHasPc) || (hasPc == bHasPc && c->base < b->base)) {
            chosen = i;
        }
    }
    bestBase = module_candidates[chosen].base;
    *outBase = bestBase;
    *outScore = module_candidates[chosen].score;
    *outMatches = matches;
    return 1;
}

/* Use the located hunk's relocated longwords to work out where the hunks they point to are. */
static void
module_deriveBases(module_t *m, int from)
{
    module_hunk_t *h = &m->hunks[from];
    for (int i = 0; i < h->relocCount; ++i) {
        const module_reloc_t *rl = &h->relocs[i];
        if (rl->width != 4 || rl->target >= m->hunkCount || m->hunks[rl->target].hasBase) {
            continue;
        }
        uint8_t mem[4];
        if (!libretro_host_debugReadMemory(h->base + rl->pos, mem, 4)) {
            continue;
        }
        uint32_t value = module_be32(mem);
        uint32_t fileValue = module_be32(h->data + rl->pos);
        uint32_t base = value - fileValue;
        /* Confirm with a second relocation into the same hunk, when there is one. */
        int confirmed = 1;
        for (int j = i + 1; j < h->relocCount; ++j) {
            if (h->relocs[j].width == 4 && h->relocs[j].target == rl->target) {
                uint8_t mem2[4];
                if (libretro_host_debugReadMemory(h->base + h->relocs[j].pos, mem2, 4)) {
                    confirmed = (module_be32(mem2) - module_be32(h->data + h->relocs[j].pos)) == base;
                }
                break;
            }
        }
        if (confirmed) {
            m->hunks[rl->target].hasBase = 1;
            m->hunks[rl->target].base = base & 0x00FFFFFFu;
        }
    }
}

int
module_locate(const char *name, uint32_t start, uint32_t end)
{
    module_t *m = module_find(name);
    if (!m) {
        module_warn("module: no module named '%s'", name);
        return 0;
    }
    if (m->isRange) {
        return module_placeRange(m);
    }
    module_range_t ranges[8];
    int rangeCount;
    if (start || end) {
        if (end <= start) {
            module_warn("module: bad range");
            return 0;
        }
        ranges[0].start = start;
        ranges[0].end = end;
        rangeCount = 1;
    } else {
        rangeCount = module_defaultRanges(ranges, 8);
    }
    for (int i = 0; i < m->hunkCount; ++i) {
        m->hunks[i].hasBase = 0;
    }
    m->match = 0.0;

    int located = 0;
    for (int pass = 0; pass < m->hunkCount; ++pass) {
        /* Find any hunk with data not yet placed (normally just the first), then follow relocations. */
        int idx = -1;
        for (int i = 0; i < m->hunkCount; ++i) {
            if (!m->hunks[i].hasBase && m->hunks[i].data && m->hunks[i].dataLen >= 8) {
                idx = i;
                break;
            }
        }
        if (idx < 0) {
            break;
        }
        uint32_t base = 0;
        double score = 0.0;
        int matches = 0;
        if (module_findHunk(&m->hunks[idx], ranges, rangeCount, &base, &score, &matches)) {
            m->hunks[idx].hasBase = 1;
            m->hunks[idx].base = base;
            if (!located || score < m->match) {
                m->match = score;
            }
            located = 1;
            if (matches > 1) {
                char list[256] = "";
                for (int c = 0; c < module_candidateCount; ++c) {
                    char one[32];
                    snprintf(one, sizeof(one), "%s$%06X (%.1f%%)", c ? ", " : "",
                             (unsigned)module_candidates[c].base, module_candidates[c].score * 100.0);
                    if (strlen(list) + strlen(one) < sizeof(list)) {
                        strcat(list, one);
                    }
                }
                module_say("module: %s hunk %d matches %d places: %s. Using $%06X; pick another with: module base %s <addr> %d",
                             name, idx, matches, list, (unsigned)base, name, idx);
            }
            for (int i = 0; i < m->hunkCount; ++i) {
                if (m->hunks[i].hasBase) {
                    module_deriveBases(m, i);
                }
            }
        } else {
            /* Mark it as tried so the loop moves on. */
            m->hunks[idx].hasBase = 0;
            if (idx == 0 || !located) {
                module_warn("module: %s hunk %d not found in memory (not loaded yet, or packed?)", name, idx);
                return 0;
            }
            break;
        }
    }
    for (int i = 0; i < m->hunkCount; ++i) {
        if (m->hunks[i].hasBase) {
            module_say("module: %s hunk %d (%s, %u bytes) at $%06X", name, i,
                         m->hunks[i].type == MODULE_HUNK_CODE ? "code" : (m->hunks[i].type == MODULE_HUNK_DATA ? "data" : "bss"),
                         (unsigned)m->hunks[i].size, (unsigned)m->hunks[i].base);
        } else {
            module_say("module: %s hunk %d not placed (set it with: module base %s %d <addr>)", name, i, name, i);
        }
    }
    module_say("module: %s located, %.1f%% of bytes match", name, m->match * 100.0);
    return 1;
}

int
module_setBase(const char *name, int hunk, uint32_t base)
{
    module_t *m = module_find(name);
    if (!m) {
        debug_error("module: no module named '%s'", name);
        return 0;
    }
    if (hunk < 0 || hunk >= m->hunkCount) {
        debug_error("module: %s has hunks 0..%d", name, m->hunkCount - 1);
        return 0;
    }
    m->hunks[hunk].hasBase = 1;
    m->hunks[hunk].base = base & 0x00FFFFFFu;
    if (m->hunks[hunk].data) {
        module_deriveBases(m, hunk);
    }
    debug_printf("module: %s hunk %d base set to $%06X", name, hunk, (unsigned)m->hunks[hunk].base);
    return 1;
}

int
module_unload(const char *name)
{
    module_t *m = module_find(name);
    if (!m) {
        debug_error("module: no module named '%s'", name);
        return 0;
    }
    module_freeOne(m);
    debug_printf("module: unloaded %s", name);
    return 1;
}

void
module_unloadAll(void)
{
    for (int i = 0; i < MODULE_MAX_MODULES; ++i) {
        if (module_table[i].used) {
            module_freeOne(&module_table[i]);
        }
    }
}

void
module_list(void)
{
    int any = 0;
    for (int i = 0; i < MODULE_MAX_MODULES; ++i) {
        module_t *m = &module_table[i];
        if (!m->used) {
            continue;
        }
        any = 1;
        if (m->isRange) {
            debug_printf("%s: range at %s, %u bytes from offset $%X (%d symbols)%s", m->name, m->rangeExpr,
                         (unsigned)m->hunks[0].size, (unsigned)m->rangeOffset, m->symCount,
                         m->hunks[0].hasBase ? "" : ", not placed yet");
            if (m->hunks[0].hasBase) {
                debug_printf("  $%06X-$%06X", (unsigned)m->hunks[0].base, (unsigned)(m->hunks[0].base + m->hunks[0].size - 1));
            }
            continue;
        }
        debug_printf("%s: %s (%d symbols)%s", m->name, m->path, m->symCount, m->watched ? ", watched" : "");
        for (int h = 0; h < m->hunkCount; ++h) {
            const char *type = m->hunks[h].type == MODULE_HUNK_CODE ? "code" : (m->hunks[h].type == MODULE_HUNK_DATA ? "data" : "bss");
            if (m->hunks[h].hasBase) {
                debug_printf("  hunk %d %-4s %7u bytes at $%06X-$%06X", h, type, (unsigned)m->hunks[h].size,
                             (unsigned)m->hunks[h].base, (unsigned)(m->hunks[h].base + m->hunks[h].size - 1));
            } else {
                debug_printf("  hunk %d %-4s %7u bytes (not located)", h, type, (unsigned)m->hunks[h].size);
            }
        }
    }
    if (!any) {
        debug_printf("module: none loaded (module load <name> <hunk-or-binary-file>)");
    }
}

/* ------------------------------------------------------------------------ */
/* Lookups                                                                  */
/* ------------------------------------------------------------------------ */

static int
module_symAddr(const module_t *m, const module_sym_t *s, uint32_t *out)
{
    if (s->hunk < 0 || s->hunk >= m->hunkCount || !m->hunks[s->hunk].hasBase) {
        return 0;
    }
    *out = (m->hunks[s->hunk].base + s->offset) & 0x00FFFFFFu;
    return 1;
}

int
module_resolve(const char *text, uint32_t *outAddr)
{
    if (!text || !*text) {
        return 0;
    }
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", text);
    /* Optional +offset / -offset. */
    long delta = 0;
    char *op = NULL;
    for (char *p = buf + 1; *p; ++p) {
        if (*p == '+' || *p == '-') {
            op = p;
        }
    }
    if (op) {
        const char *num = op + 1;
        int base = 0;
        if (*num == '$') {
            num++;
            base = 16;
        }
        char *end = NULL;
        long v = strtol(num, &end, base ? base : 0);
        if (end && !*end && end != num) {
            delta = *op == '-' ? -v : v;
            *op = '\0';
        }
    }
    const char *modName = NULL;
    char *symName = buf;
    char *colon = strchr(buf, ':');
    if (colon) {
        *colon = '\0';
        modName = buf;
        symName = colon + 1;
    }
    for (int i = 0; i < MODULE_MAX_MODULES; ++i) {
        const module_t *m = &module_table[i];
        if (!m->used || (modName && strcmp(m->name, modName) != 0)) {
            continue;
        }
        for (int s = 0; s < m->symCount; ++s) {
            if (strcmp(m->syms[s].name, symName) == 0) {
                uint32_t addr;
                if (module_symAddr(m, &m->syms[s], &addr)) {
                    *outAddr = (uint32_t)((int64_t)addr + delta) & 0x00FFFFFFu;
                    return 1;
                }
            }
        }
        /* "module:+offset" style: a bare module name with an offset means hunk 0 + offset. */
        if (modName && symName[0] == '\0' && m->hunkCount > 0 && m->hunks[0].hasBase) {
            *outAddr = (uint32_t)((int64_t)m->hunks[0].base + delta) & 0x00FFFFFFu;
            return 1;
        }
    }
    return 0;
}

int
module_describeAddr(uint32_t addr, char *out, int cap)
{
    return module_describeAddrEx(addr, out, cap, NULL);
}

/* An address inside a placed range module: its nearest symbol, else "name+$offset". */
static int
module_describeRange(uint32_t addr, char *out, int cap, size_t skipLen, const char *skipPrefix)
{
    for (int i = 0; i < MODULE_MAX_MODULES; ++i) {
        const module_t *m = &module_table[i];
        if (!m->used || !m->isRange || !m->hunks[0].hasBase || addr < m->hunks[0].base ||
            addr >= m->hunks[0].base + m->hunks[0].size) {
            continue;
        }
        const module_sym_t *best = NULL;
        uint32_t bestAddr = 0;
        for (int k = 0; k < m->symCount; ++k) {
            uint32_t a;
            if ((skipLen && strncmp(m->syms[k].name, skipPrefix, skipLen) == 0) || !module_symAddr(m, &m->syms[k], &a) ||
                a > addr) {
                continue;
            }
            if (!best || a > bestAddr) {
                best = &m->syms[k];
                bestAddr = a;
            }
        }
        if (best && addr == bestAddr) {
            snprintf(out, (size_t)cap, "%s", best->name);
        } else if (best) {
            snprintf(out, (size_t)cap, "%s+$%X", best->name, (unsigned)(addr - bestAddr));
        } else {
            snprintf(out, (size_t)cap, "%s+$%X", m->name, (unsigned)(addr - m->hunks[0].base + m->rangeOffset));
        }
        return 1;
    }
    return 0;
}

int
module_describeAddrEx(uint32_t addr, char *out, int cap, const char *skipPrefix)
{
    size_t skipLen = skipPrefix ? strlen(skipPrefix) : 0;
    addr &= 0x00FFFFFFu;
    if (module_describeRange(addr, out, cap, skipLen, skipPrefix)) {
        return 1;   /* a named range is more specific than the program around it */
    }
    const module_sym_t *best = NULL;
    uint32_t bestAddr = 0;
    const module_t *bestMod = NULL;
    for (int i = 0; i < MODULE_MAX_MODULES; ++i) {
        const module_t *m = &module_table[i];
        if (!m->used || m->isRange) {
            continue;
        }
        for (int s = 0; s < m->symCount; ++s) {
            const module_sym_t *sym = &m->syms[s];
            uint32_t a;
            if (skipLen && strncmp(sym->name, skipPrefix, skipLen) == 0) {
                continue;
            }
            if (!module_symAddr(m, sym, &a) || a > addr) {
                continue;
            }
            const module_hunk_t *h = &m->hunks[sym->hunk];
            if (addr >= h->base + h->size) {
                continue;
            }
            if (!best || a > bestAddr) {
                best = sym;
                bestAddr = a;
                bestMod = m;
            }
        }
    }
    if (!best) {
        /* Inside a located hunk but before any symbol: "module+offset". */
        for (int i = 0; i < MODULE_MAX_MODULES; ++i) {
            const module_t *m = &module_table[i];
            if (!m->used) {
                continue;
            }
            for (int h = 0; h < m->hunkCount; ++h) {
                const module_hunk_t *hk = &m->hunks[h];
                if (hk->hasBase && addr >= hk->base && addr < hk->base + hk->size) {
                    if (h == 0) {
                        snprintf(out, (size_t)cap, "%s+$%X", m->name, (unsigned)(addr - hk->base));
                    } else {
                        snprintf(out, (size_t)cap, "%s.hunk%d+$%X", m->name, h, (unsigned)(addr - hk->base));
                    }
                    return 1;
                }
            }
        }
        return 0;
    }
    (void)bestMod;
    if (addr == bestAddr) {
        snprintf(out, (size_t)cap, "%s", best->name);
    } else {
        snprintf(out, (size_t)cap, "%s+$%X", best->name, (unsigned)(addr - bestAddr));
    }
    return 1;
}

int
module_count(void)
{
    int n = 0;
    for (int i = 0; i < MODULE_MAX_MODULES; ++i) {
        n += module_table[i].used ? 1 : 0;
    }
    return n;
}

int
module_getInfo(int index, module_info_t *out)
{
    int seen = 0;
    for (int i = 0; i < MODULE_MAX_MODULES; ++i) {
        const module_t *m = &module_table[i];
        if (!m->used) {
            continue;
        }
        if (seen++ != index) {
            continue;
        }
        out->name = m->name;
        out->path = m->path;
        out->hunkCount = m->hunkCount;
        out->symbolCount = m->symCount;
        int located = m->hunkCount > 0;
        for (int h = 0; h < m->hunkCount; ++h) {
            if (m->hunks[h].data && !m->hunks[h].hasBase) {
                located = 0;
            }
        }
        out->located = located;
        out->match = m->match;
        return 1;
    }
    return 0;
}

int
module_getHunkInfo(int index, int hunk, module_hunk_info_t *out)
{
    int seen = 0;
    for (int i = 0; i < MODULE_MAX_MODULES; ++i) {
        const module_t *m = &module_table[i];
        if (!m->used) {
            continue;
        }
        if (seen++ != index) {
            continue;
        }
        if (hunk < 0 || hunk >= m->hunkCount) {
            return 0;
        }
        out->type = m->hunks[hunk].type;
        out->size = m->hunks[hunk].size;
        out->hasBase = m->hunks[hunk].hasBase;
        out->base = m->hunks[hunk].base;
        return 1;
    }
    return 0;
}

void
module_forEachSymbol(const char *filter, int (*cb)(const char *module, const char *name, uint32_t addr, int kind, void *user), void *user)
{
    for (int i = 0; i < MODULE_MAX_MODULES; ++i) {
        const module_t *m = &module_table[i];
        if (!m->used) {
            continue;
        }
        for (int s = 0; s < m->symCount; ++s) {
            const module_sym_t *sym = &m->syms[s];
            if (filter && *filter && !strstr(sym->name, filter)) {
                continue;
            }
            uint32_t addr;
            if (!module_symAddr(m, sym, &addr)) {
                continue;
            }
            if (!cb(m->name, sym->name, addr, sym->kind, user)) {
                return;
            }
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Ranges and watching                                                      */
/* ------------------------------------------------------------------------ */

static int
module_parseNumber(const char *text, uint32_t *out)
{
    if (!text || !*text) {
        return 0;
    }
    int base = 16;
    if (text[0] == '$') {
        text++;
    } else if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        text += 2;
    } else if (text[0] == '#') {
        text++;
        base = 10;
    }
    char *end = NULL;
    unsigned long v = strtoul(text, &end, base);
    if (!end || *end || end == text) {
        return 0;
    }
    *out = (uint32_t)v;
    return 1;
}

/* "$200000", "sym", "sym+$10", or "[expr]": the longword stored at expr. */
static int
module_evalAddr(const char *expr, uint32_t *out)
{
    if (!expr || !*expr) {
        return 0;
    }
    size_t len = strlen(expr);
    if (expr[0] == '[' && len > 2 && expr[len - 1] == ']') {
        char inner[128];
        snprintf(inner, sizeof(inner), "%.*s", (int)(len - 2), expr + 1);
        uint32_t at = 0;
        uint8_t b[4];
        if (!module_evalAddr(inner, &at) || !libretro_host_debugReadMemory(at, b, 4)) {
            return 0;
        }
        *out = module_be32(b) & 0x00FFFFFFu;
        return 1;
    }
    if (module_resolve(expr, out)) {
        return 1;
    }
    return module_parseNumber(expr, out);
}

static int
module_placeRange(module_t *m)
{
    uint32_t base = 0;
    if (!module_evalAddr(m->rangeExpr, &base) || base == 0) {
        m->hunks[0].hasBase = 0;
        module_warn("module: %s: cannot work out %s yet", m->name, m->rangeExpr);
        return 0;
    }
    int moved = !m->hunks[0].hasBase || m->hunks[0].base != base;
    m->hunks[0].hasBase = 1;
    m->hunks[0].base = base & 0x00FFFFFFu;
    m->match = 1.0;
    if (moved || !module_quiet) {
        debug_printf("module: %s at $%06X-$%06X (offsets from $%X)", m->name, (unsigned)m->hunks[0].base,
                     (unsigned)(m->hunks[0].base + m->hunks[0].size - 1), (unsigned)m->rangeOffset);
    }
    return 1;
}

int
module_defineRange(const char *name, const char *startExpr, uint32_t len, uint32_t offset)
{
    if (!name || !*name || strlen(name) >= MODULE_NAME_LEN || !startExpr || !*startExpr || len == 0 ||
        strlen(startExpr) >= sizeof(module_table[0].rangeExpr)) {
        debug_error("module: usage: module range <name> <start|sym|[sym]> <length> [offset] [mapfile]");
        return 0;
    }
    module_t *slot = module_find(name);
    if (slot) {
        module_freeOne(slot);
    } else {
        for (int i = 0; i < MODULE_MAX_MODULES && !slot; ++i) {
            if (!module_table[i].used) {
                slot = &module_table[i];
            }
        }
    }
    if (!slot) {
        debug_error("module: too many modules (max %d)", MODULE_MAX_MODULES);
        return 0;
    }
    memset(slot, 0, sizeof(*slot));
    slot->hunks = (module_hunk_t *)calloc(1, sizeof(module_hunk_t));
    if (!slot->hunks) {
        debug_error("module: out of memory");
        return 0;
    }
    slot->used = 1;
    slot->isRange = 1;
    slot->watched = 1;
    slot->hunkCount = 1;
    slot->hunks[0].type = MODULE_HUNK_CODE;
    slot->hunks[0].size = len;
    slot->rangeOffset = offset;
    snprintf(slot->name, sizeof(slot->name), "%s", name);
    snprintf(slot->path, sizeof(slot->path), "(range)");
    snprintf(slot->rangeExpr, sizeof(slot->rangeExpr), "%s", startExpr);
    if (debugger.libretro.enabled) {
        (void)module_placeRange(slot);
    }
    return 1;
}

int
module_watch(const char *name, const char *path, const char *mapPath)
{
    if (!module_load(name, path)) {
        return 0;
    }
    if (mapPath && *mapPath && module_loadMap(name, mapPath) < 0) {
        return 0;
    }
    module_t *m = module_find(name);
    m->watched = 1;
    m->lastCheck = debugger.frameCounter;
    m->checkedOnce = 0;
    int found = 0;
    if (debugger.libretro.enabled) {
        module_quiet = 1;
        found = module_locate(name, 0, 0);
        module_quiet = 0;
    }
    if (found) {
        debug_printf("module: %s found at $%06X (watched: found again if it moves)", name, (unsigned)m->hunks[0].base);
    } else {
        debug_printf("module: watching for %s: it is looked for every %u frames until it is in memory", name,
                     (unsigned)MODULE_WATCH_FRAMES);
    }
    return 1;
}

int
module_watchRequest(const char *spec)
{
    /* name=file[,map] */
    const char *eq = spec ? strchr(spec, '=') : NULL;
    if (!eq || eq == spec || !eq[1] || module_requestCount >= MODULE_MAX_REQUESTS ||
        strlen(spec) >= sizeof(module_requests[0])) {
        return 0;
    }
    snprintf(module_requests[module_requestCount++], sizeof(module_requests[0]), "%s", spec);
    return 1;
}

/* Is a placed module's code still where it was? A sample of its first hunk with file bytes is compared. */
static int
module_stillThere(const module_t *m)
{
    for (int i = 0; i < m->hunkCount; ++i) {
        const module_hunk_t *h = &m->hunks[i];
        if (!h->data || h->dataLen < 8 || !h->hasBase) {
            continue;
        }
        uint32_t n = h->dataLen < 2048 ? h->dataLen : 2048;
        uint8_t *mem = (uint8_t *)malloc(n);
        uint8_t *mask = module_buildMask(h);
        if (!mem || !mask || !libretro_host_debugReadMemory(h->base, mem, n)) {
            free(mem);
            free(mask);
            return 1;   /* cannot tell: keep it */
        }
        uint32_t compared = 0, matched = 0;
        for (uint32_t k = 0; k < n; ++k) {
            if (!mask[k]) {
                compared++;
                matched += mem[k] == h->data[k];
            }
        }
        free(mem);
        free(mask);
        return compared == 0 || (double)matched / (double)compared >= MODULE_MIN_MATCH;
    }
    return 1;
}

static void
module_check(module_t *m)
{
    m->lastCheck = debugger.frameCounter;
    module_quiet = 1;
    if (m->isRange) {
        (void)module_placeRange(m);
    } else {
        int placed = m->hunkCount > 0 && m->hunks[0].hasBase;
        uint32_t was = placed ? m->hunks[0].base : 0;
        if (!placed || !module_stillThere(m)) {
            if (module_locate(m->name, 0, 0)) {
                if (!placed || m->hunks[0].base != was) {
                    debug_printf("module: %s found at $%06X (%.1f%% of bytes match)", m->name, (unsigned)m->hunks[0].base,
                                 m->match * 100.0);
                }
            } else if (placed) {
                debug_printf("module: %s is no longer at $%06X: looking for it again", m->name, (unsigned)was);
            }
        }
    }
    module_quiet = 0;
    m->checkedOnce = 1;
}

void
module_poll(void)
{
    if (!debugger.libretro.enabled) {
        return;
    }
    if (module_requestCount) {
        for (int i = 0; i < module_requestCount; ++i) {
            char spec[sizeof(module_requests[0])];
            snprintf(spec, sizeof(spec), "%s", module_requests[i]);
            char *eq = strchr(spec, '=');
            *eq = '\0';
            char *file = eq + 1, *map = NULL;
            char *comma = strrchr(file, ',');
            if (comma) {
                *comma = '\0';
                map = comma + 1;
            }
            (void)module_watch(spec, file, map);
        }
        module_requestCount = 0;
    }
    for (int i = 0; i < MODULE_MAX_MODULES; ++i) {
        module_t *m = &module_table[i];
        if (m->used && m->watched &&
            (!m->checkedOnce || debugger.frameCounter < m->lastCheck ||
             debugger.frameCounter - m->lastCheck >= MODULE_WATCH_FRAMES)) {
            module_check(m);
        }
    }
}

void
module_refresh(void)
{
    if (!debugger.libretro.enabled) {
        return;
    }
    for (int i = 0; i < MODULE_MAX_MODULES; ++i) {
        module_t *m = &module_table[i];
        if (m->used && m->watched) {
            module_check(m);
        }
    }
}

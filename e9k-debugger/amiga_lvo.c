/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * See COPYING for license details
 */

#include <ctype.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "amiga_lvo.h"

#define AMIGA_LVO_MAX_OPERANDS 3

static int amiga_lvo_enabled = 0;

/* libraries read from .fd files at run time (they win over the built-in table) */
static amiga_lvo_lib_t *amiga_lvo_loaded = NULL;
static int amiga_lvo_loadedCount = 0;
static char amiga_lvo_dir[512] = "";

int
amiga_lvo_isEnabled(void)
{
    return amiga_lvo_enabled;
}

void
amiga_lvo_setEnabled(int enabled)
{
    amiga_lvo_enabled = enabled ? 1 : 0;
}

static int amiga_lvo_inline = 0;

int
amiga_lvo_isInline(void)
{
    return amiga_lvo_inline;
}

void
amiga_lvo_setInline(int enabled)
{
    amiga_lvo_inline = enabled ? 1 : 0;
}

const char *
amiga_lvo_fdDir(void)
{
    return amiga_lvo_dir;
}

static int
amiga_lvo_strcaseeq(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        int ca = tolower((unsigned char)a[i]);
        int cb = tolower((unsigned char)b[i]);
        if (ca != cb) {
            return 0;
        }
        if (!ca) {
            return 1;
        }
    }
    return 1;
}

static const amiga_lvo_lib_t *
amiga_lvo_findIn(const amiga_lvo_lib_t *libs, int count, const char *name, size_t stemLen)
{
    for (int i = 0; i < count; ++i) {
        if (amiga_lvo_strcaseeq(libs[i].node, name, strlen(libs[i].node) + 1)) {
            return &libs[i];
        }
    }
    for (int i = 0; i < count; ++i) {
        if (strlen(libs[i].stem) == stemLen && amiga_lvo_strcaseeq(libs[i].stem, name, stemLen)) {
            return &libs[i];
        }
    }
    return NULL;
}

const amiga_lvo_lib_t *
amiga_lvo_findLib(const char *name)
{
    if (!name || !name[0]) {
        return NULL;
    }
    const char *slash = strrchr(name, '/');
    if (slash) {
        name = slash + 1;
    }
    const char *colon = strrchr(name, ':');
    if (colon) {
        name = colon + 1;
    }
    size_t stemLen = strcspn(name, ".");
    char buf[64];
    if ((stemLen == 4 && amiga_lvo_strcaseeq(name, "ciab", 4)) || (stemLen == 4 && amiga_lvo_strcaseeq(name, "ciaa", 4))) {
        snprintf(buf, sizeof(buf), "cia");
        name = buf;
        stemLen = 3;
    }
    const amiga_lvo_lib_t *lib = amiga_lvo_findIn(amiga_lvo_loaded, amiga_lvo_loadedCount, name, stemLen);
    if (!lib) {
        lib = amiga_lvo_findIn(amiga_lvo_table, amiga_lvo_tableCount, name, stemLen);
    }
    return lib;
}

const amiga_lvo_fn_t *
amiga_lvo_findFn(const amiga_lvo_lib_t *lib, uint16_t offset)
{
    if (!lib) {
        return NULL;
    }
    for (int i = 0; i < lib->count; ++i) {
        if (lib->fns[i].offset == offset) {
            return &lib->fns[i];
        }
    }
    return NULL;
}

/* --- .fd files at run time ------------------------------------------------------------------------------- */

static char *
amiga_lvo_strdup(const char *s, size_t n)
{
    char *d = (char *)malloc(n + 1);
    if (d) {
        memcpy(d, s, n);
        d[n] = '\0';
    }
    return d;
}

static int
amiga_lvo_parseFd(const char *path, const char *stem, amiga_lvo_lib_t *out)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return 0;
    }
    int cap = 64;
    int count = 0;
    amiga_lvo_fn_t *fns = (amiga_lvo_fn_t *)malloc((size_t)cap * sizeof(*fns));
    int offset = 30;
    char line[512];
    while (fns && fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '*' || *p == '\r' || *p == '\n' || !*p) {
            continue;
        }
        if (p[0] == '#' && p[1] == '#') {
            if (strncmp(p, "##bias", 6) == 0) {
                offset = atoi(p + 6);
            } else if (strncmp(p, "##end", 5) == 0) {
                break;
            }
            continue;
        }
        char *lp = strchr(p, '(');
        char *rp = lp ? strchr(lp, ')') : NULL;
        char *lp2 = rp ? strchr(rp, '(') : NULL;
        char *rp2 = lp2 ? strchr(lp2, ')') : NULL;
        if (!rp2 || lp == p) {
            continue;
        }
        if (count == cap) {
            cap *= 2;
            amiga_lvo_fn_t *n = (amiga_lvo_fn_t *)realloc(fns, (size_t)cap * sizeof(*fns));
            if (!n) {
                break;
            }
            fns = n;
        }
        amiga_lvo_fn_t *fn = &fns[count++];
        fn->offset = (uint16_t)offset;
        fn->name = amiga_lvo_strdup(p, (size_t)(lp - p));
        fn->args = amiga_lvo_strdup(lp + 1, (size_t)(rp - lp - 1));
        char *regs = amiga_lvo_strdup(lp2 + 1, (size_t)(rp2 - lp2 - 1));
        for (char *c = regs; c && *c; ++c) {
            if (*c == ',') {
                *c = '/';
            }
        }
        fn->regs = regs;
        offset += 6;
    }
    fclose(f);
    if (!fns || count == 0) {
        free(fns);
        return 0;
    }
    out->stem = amiga_lvo_strdup(stem, strlen(stem));
    /* the name its base has in memory: the built-in table knows the devices, resources and classes */
    const amiga_lvo_lib_t *known = amiga_lvo_findIn(amiga_lvo_table, amiga_lvo_tableCount, stem, strlen(stem));
    char node[96];
    snprintf(node, sizeof(node), "%s.library", stem);
    out->node = known ? known->node : amiga_lvo_strdup(node, strlen(node));
    out->fns = fns;
    out->count = count;
    return 1;
}

int
amiga_lvo_loadFdDir(const char *dir)
{
    if (!dir || !dir[0]) {
        return 0;
    }
    DIR *d = opendir(dir);
    if (!d) {
        return 0;
    }
    int added = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name);
        if (n < 4 || !amiga_lvo_strcaseeq(e->d_name + n - 3, ".fd", 4)) {
            continue;
        }
        char stem[96];
        snprintf(stem, sizeof(stem), "%.*s", (int)(n - 3), e->d_name);
        size_t sl = strlen(stem);
        if (sl > 4 && amiga_lvo_strcaseeq(stem + sl - 4, "_lib", 5)) {
            stem[sl - 4] = '\0';
        }
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        amiga_lvo_lib_t lib;
        if (!amiga_lvo_parseFd(path, stem, &lib)) {
            continue;
        }
        amiga_lvo_lib_t *grown = (amiga_lvo_lib_t *)realloc(amiga_lvo_loaded,
                                                            (size_t)(amiga_lvo_loadedCount + 1) * sizeof(*grown));
        if (!grown) {
            break;
        }
        amiga_lvo_loaded = grown;
        amiga_lvo_loaded[amiga_lvo_loadedCount++] = lib;
        added++;
    }
    closedir(d);
    if (added) {
        snprintf(amiga_lvo_dir, sizeof(amiga_lvo_dir), "%s", dir);
    }
    return added;
}

/* --- reading the machine --------------------------------------------------------------------------------- */

static uint32_t
amiga_lvo_be32(const uint8_t *b)
{
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

/* the library whose base is at ptr: its node's type and name */
static const amiga_lvo_lib_t *
amiga_lvo_libAt(const amiga_lvo_mem_t *mem, uint32_t ptr)
{
    uint8_t node[14];
    if (!mem || !mem->read || ptr < 0x400u || (ptr & 1u) || ptr >= 0x01000000u) {
        return NULL;
    }
    if (!mem->read(ptr, node, sizeof(node), mem->user)) {
        return NULL;
    }
    uint8_t type = node[8];
    if (type != 9 && type != 3 && type != 8) { /* NT_LIBRARY, NT_DEVICE, NT_RESOURCE */
        return NULL;
    }
    uint32_t namePtr = amiga_lvo_be32(node + 10);
    char name[64];
    if (!namePtr || namePtr >= 0x01000000u || !mem->read(namePtr, name, sizeof(name) - 1, mem->user)) {
        return NULL;
    }
    name[sizeof(name) - 1] = '\0';
    return amiga_lvo_findLib(name);
}

static const amiga_lvo_lib_t *
amiga_lvo_libNamedAt(const amiga_lvo_mem_t *mem, uint32_t addr)
{
    char name[64];
    if (!mem || !mem->read || !mem->read(addr, name, sizeof(name) - 1, mem->user)) {
        return NULL;
    }
    name[sizeof(name) - 1] = '\0';
    size_t n = 0;
    while (n < sizeof(name) - 1 && name[n] && isprint((unsigned char)name[n])) {
        n++;
    }
    name[n] = '\0';
    if (n < 4 || !strchr(name, '.')) {
        return NULL;
    }
    return amiga_lvo_findLib(name);
}

static int
amiga_lvo_ptrAt(const amiga_lvo_mem_t *mem, uint32_t addr, uint32_t *out)
{
    uint8_t b[4];
    if (!mem || !mem->read || (addr & 1u) || !mem->read(addr, b, 4, mem->user)) {
        return 0;
    }
    *out = amiga_lvo_be32(b);
    return 1;
}

/* --- parsing ---------------------------------------------------------------------------------------------- */

typedef struct amiga_lvo_operand {
    int isImm;
    uint32_t imm;
    int isAreg;
    int isDreg;
    int isD0;
    int reg;            /* register number for isAreg / isDreg */
    int baseReg;        /* (An,$d) / d(An) / (An): n, else -1 */
    int32_t disp;
    int hasAddr;        /* absolute address or the core's effective address */
    uint32_t addr;
    int pcRel;          /* (pc,...): its effective address does not depend on the registers */
} amiga_lvo_operand_t;

static int
amiga_lvo_parseHex(const char *s, uint32_t *out, const char **end)
{
    if (!isxdigit((unsigned char)*s)) {
        return 0;
    }
    uint32_t v = 0;
    while (isxdigit((unsigned char)*s)) {
        int c = tolower((unsigned char)*s);
        v = (v << 4) | (uint32_t)(isdigit(c) ? c - '0' : c - 'a' + 10);
        s++;
    }
    *out = v;
    if (end) {
        *end = s;
    }
    return 1;
}

static int
amiga_lvo_aregAt(const char *s, int *len)
{
    if ((s[0] == 'a' || s[0] == 'A') && s[1] >= '0' && s[1] <= '7') {
        *len = 2;
        return s[1] - '0';
    }
    if ((s[0] == 's' || s[0] == 'S') && (s[1] == 'p' || s[1] == 'P')) {
        *len = 2;
        return 7;
    }
    return -1;
}

static int
amiga_lvo_parseNumber(const char *s, int32_t *out, const char **end)
{
    int neg = 0;
    uint32_t v = 0;
    if (*s == '-') {
        neg = 1;
        s++;
    }
    if (*s == '$') {
        if (!amiga_lvo_parseHex(s + 1, &v, end)) {
            return 0;
        }
    } else if (isdigit((unsigned char)*s)) {
        char *e = NULL;
        v = (uint32_t)strtoul(s, &e, 10);
        if (end) {
            *end = e;
        }
    } else {
        return 0;
    }
    *out = neg ? -(int32_t)v : (int32_t)v;
    return 1;
}

static void
amiga_lvo_parseOperand(const char *s, amiga_lvo_operand_t *op)
{
    memset(op, 0, sizeof(*op));
    op->baseReg = -1;
    while (*s == ' ') {
        s++;
    }
    if (*s == '#') {
        int32_t v = 0;
        op->isImm = amiga_lvo_parseNumber(s + 1, &v, NULL);
        op->imm = (uint32_t)v;
        return;
    }
    int rl = 0;
    int r = amiga_lvo_aregAt(s, &rl);
    if (r >= 0 && (s[rl] == '\0' || s[rl] == ' ')) {
        op->isAreg = 1;
        op->reg = r;
        return;
    }
    if ((s[0] == 'd' || s[0] == 'D') && s[1] >= '0' && s[1] <= '7' && (s[2] == '\0' || s[2] == ' ')) {
        op->isDreg = 1;
        op->reg = s[1] - '0';
        op->isD0 = op->reg == 0;
        return;
    }
    const char *eq = strstr(s, "==");
    if (eq) {
        const char *p = eq + 2;
        while (*p == ' ') {
            p++;
        }
        if (*p == '$' && amiga_lvo_parseHex(p + 1, &op->addr, NULL)) {
            op->addr &= 0x00FFFFFFu;
            op->hasAddr = 1;
        }
    }
    if (s[0] == '(' && (s[1] == 'p' || s[1] == 'P') && (s[2] == 'c' || s[2] == 'C')) {
        op->pcRel = 1;
        return;
    }
    /* (An,-$00c6) (An) */
    if (s[0] == '(') {
        r = amiga_lvo_aregAt(s + 1, &rl);
        const char *after = s + 1 + rl;
        if (r >= 0 && *after == ')') {
            op->baseReg = r;
            return;
        }
        int32_t d = 0;
        const char *e = NULL;
        if (r >= 0 && *after == ',' && amiga_lvo_parseNumber(after + 1, &d, &e) && *e == ')') {
            op->baseReg = r;
            op->disp = d;
            return;
        }
    }
    /* -198(a6) -$c6(a6) */
    {
        int32_t d = 0;
        const char *e = NULL;
        if ((s[0] == '-' || isdigit((unsigned char)s[0])) && amiga_lvo_parseNumber(s, &d, &e) && *e == '(') {
            r = amiga_lvo_aregAt(e + 1, &rl);
            if (r >= 0 && e[1 + rl] == ')') {
                op->baseReg = r;
                op->disp = d;
                return;
            }
        }
    }
    /* absolute: $00000004 $0004.w ($4).w */
    if (!op->hasAddr) {
        const char *p = s;
        int paren = 0;
        if (*p == '(') {
            paren = 1;
            p++;
        }
        uint32_t v = 0;
        const char *e = NULL;
        if (*p == '$' && amiga_lvo_parseHex(p + 1, &v, &e)) {
            if (paren && *e == ')') {
                e++;
            }
            if (*e == '.') {
                e += 2;
            }
            if (*e == '\0' || *e == ' ') {
                op->addr = v & 0x00FFFFFFu;
                op->hasAddr = 1;
            }
        }
    }
}

static int
amiga_lvo_split(char *ops, char **out, int max)
{
    int count = 0;
    int depth = 0;
    char *start = ops;
    for (char *p = ops;; ++p) {
        char c = *p;
        if (c == '(' || c == '[') {
            depth++;
        } else if ((c == ')' || c == ']') && depth > 0) {
            depth--;
        }
        if ((c == ',' && depth == 0) || c == '\0') {
            if (count < max) {
                out[count++] = start;
            }
            if (c == '\0') {
                break;
            }
            *p = '\0';
            start = p + 1;
        }
    }
    return count;
}

/* --- arguments --------------------------------------------------------------------------------------------- */

/* an operand as written, without the core's "== $addr" and "[value]" notes */
static void
amiga_lvo_cleanSrc(const char *s, char *out, size_t cap)
{
    while (*s == ' ') {
        s++;
    }
    size_t n = strlen(s);
    const char *eq = strstr(s, " ==");
    if (eq && (size_t)(eq - s) < n) {
        n = (size_t)(eq - s);
    }
    const char *br = strstr(s, " [");
    if (br && (size_t)(br - s) < n) {
        n = (size_t)(br - s);
    }
    while (n > 0 && s[n - 1] == ' ') {
        n--;
    }
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(out, s, n);
    out[n] = '\0';
}

static void
amiga_lvo_number(uint32_t v, char *out, size_t cap)
{
    int32_t sv = (int32_t)v;
    if (v < 10) {
        snprintf(out, cap, "%u", (unsigned)v);
    } else if (sv < 0 && sv > -256) {
        snprintf(out, cap, "%d", (int)sv);
    } else {
        snprintf(out, cap, "$%X", (unsigned)v);
    }
}

typedef struct amiga_lvo_flag {
    uint32_t bit;
    const char *name;
} amiga_lvo_flag_t;

static void
amiga_lvo_flags(uint32_t v, const amiga_lvo_flag_t *flags, int count, const char *zero, char *out, size_t cap)
{
    size_t len = 0;
    out[0] = '\0';
    if (v == 0) {
        snprintf(out, cap, "%s", zero);
        return;
    }
    for (int i = 0; i < count && len + 1 < cap; ++i) {
        if (v & flags[i].bit) {
            len += (size_t)snprintf(out + len, cap - len, "%s%s", len ? "|" : "", flags[i].name);
            v &= ~flags[i].bit;
        }
    }
    if (v && len + 1 < cap) {
        snprintf(out + len, cap - len, "%s$%X", len ? "|" : "", (unsigned)v);
    }
}

static int
amiga_lvo_isStringArg(const char *arg, size_t n)
{
    static const char *words[] = { "name", "str", "text", "title", "path", "fmt", "format" };
    char low[48];
    if (n >= sizeof(low)) {
        n = sizeof(low) - 1;
    }
    for (size_t i = 0; i < n; ++i) {
        low[i] = (char)tolower((unsigned char)arg[i]);
    }
    low[n] = '\0';
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
        if (strstr(low, words[i])) {
            return 1;
        }
    }
    return 0;
}

static int
amiga_lvo_readString(const amiga_lvo_mem_t *mem, uint32_t addr, char *out, size_t cap)
{
    char buf[40];
    if (!mem || !mem->read || addr == 0 || addr >= 0x01000000u || !mem->read(addr, buf, sizeof(buf) - 1, mem->user)) {
        return 0;
    }
    buf[sizeof(buf) - 1] = '\0';
    size_t n = 0;
    while (n < 24 && buf[n] && isprint((unsigned char)buf[n]) && buf[n] != '"') {
        n++;
    }
    if (n == 0 || (buf[n] && n < 24)) {
        return 0; /* not a string that ends */
    }
    snprintf(out, cap, "\"%.*s%s\"", (int)n, buf, buf[n] ? "..." : "");
    return 1;
}

/* A value for an argument: the library's constant names where they are well known, else the number. */
static void
amiga_lvo_decode(const amiga_lvo_note_t *note, const char *arg, size_t an, uint32_t v, char *out, size_t cap)
{
    static const amiga_lvo_flag_t memf[] = {
        { 1u << 0, "MEMF_PUBLIC" }, { 1u << 1, "MEMF_CHIP" }, { 1u << 2, "MEMF_FAST" }, { 1u << 8, "MEMF_LOCAL" },
        { 1u << 9, "MEMF_24BITDMA" }, { 1u << 10, "MEMF_KICK" }, { 1u << 16, "MEMF_CLEAR" },
        { 1u << 17, "MEMF_LARGEST" }, { 1u << 18, "MEMF_REVERSE" }, { 1u << 19, "MEMF_TOTAL" },
        { 1u << 31, "MEMF_NO_EXPUNGE" }
    };
    static const amiga_lvo_flag_t sigs[] = {
        { 1u << 12, "SIGBREAKF_CTRL_C" }, { 1u << 13, "SIGBREAKF_CTRL_D" }, { 1u << 14, "SIGBREAKF_CTRL_E" },
        { 1u << 15, "SIGBREAKF_CTRL_F" }
    };
    const char *fn = note->fn ? note->fn->name : "";
    const char *stem = note->lib ? note->lib->stem : "";
    char a[48];
    snprintf(a, sizeof(a), "%.*s", (int)an, arg);
    if (strcmp(stem, "exec") == 0 && strcmp(a, "requirements") == 0) {
        amiga_lvo_flags(v, memf, (int)(sizeof(memf) / sizeof(memf[0])), "MEMF_ANY", out, cap);
        return;
    }
    if (strcmp(stem, "exec") == 0 && (strcmp(a, "signalSet") == 0 || strcmp(a, "newSignals") == 0)) {
        amiga_lvo_flags(v, sigs, (int)(sizeof(sigs) / sizeof(sigs[0])), "0", out, cap);
        return;
    }
    if (strcmp(stem, "dos") == 0) {
        if (strcmp(fn, "Open") == 0 && strcmp(a, "accessMode") == 0) {
            const char *m = v == 1005 ? "MODE_OLDFILE" : v == 1006 ? "MODE_NEWFILE" : v == 1004 ? "MODE_READWRITE" : NULL;
            if (m) {
                snprintf(out, cap, "%s", m);
                return;
            }
        }
        if (strcmp(fn, "Lock") == 0 && strcmp(a, "type") == 0) {
            const char *m = (int32_t)v == -2 ? "SHARED_LOCK" : (int32_t)v == -1 ? "EXCLUSIVE_LOCK" : NULL;
            if (m) {
                snprintf(out, cap, "%s", m);
                return;
            }
        }
        if (strcmp(fn, "Seek") == 0 && strcmp(a, "offset") == 0) {
            const char *m = (int32_t)v == -1 ? "OFFSET_BEGINNING" : v == 0 ? "OFFSET_CURRENT" : v == 1 ? "OFFSET_END" : NULL;
            if (m) {
                snprintf(out, cap, "%s", m);
                return;
            }
        }
    }
    if (strcmp(a, "version") == 0) {
        snprintf(out, cap, "%u", (unsigned)v);
        return;
    }
    amiga_lvo_number(v, out, cap);
}

static int
amiga_lvo_argRegIndex(const char *r, size_t n)
{
    if (n == 2 && (r[0] == 'd' || r[0] == 'D') && r[1] >= '0' && r[1] <= '7') {
        return r[1] - '0';
    }
    if (n == 2 && (r[0] == 'a' || r[0] == 'A') && r[1] >= '0' && r[1] <= '7') {
        return 8 + (r[1] - '0');
    }
    return -1;
}

/* each argument's value: the register itself at the PC, else what the lines before put there */
static void
amiga_lvo_fillArgs(amiga_lvo_note_t *note, const amiga_lvo_ctx_t *ctx, const amiga_lvo_mem_t *mem,
                   const uint32_t *regsAtPc)
{
    note->argCount = 0;
    if (!note->fn) {
        return;
    }
    const char *a = note->fn->args;
    const char *r = note->fn->regs;
    while (a && *a && note->argCount < AMIGA_LVO_MAX_ARGS) {
        size_t an = strcspn(a, ",");
        size_t rn = r ? strcspn(r, "/") : 0;
        int idx = r ? amiga_lvo_argRegIndex(r, rn) : -1;
        char *out = note->args[note->argCount++];
        size_t cap = sizeof(note->args[0]);
        out[0] = '\0';
        if (idx >= 0) {
            int isStr = amiga_lvo_isStringArg(a, an);
            const amiga_lvo_arg_t *g = ctx ? &ctx->reg[idx] : NULL;
            if (regsAtPc) {
                uint32_t v = regsAtPc[idx];
                if (!(isStr && amiga_lvo_readString(mem, v, out, cap))) {
                    amiga_lvo_decode(note, a, an, v, out, cap);
                }
            } else if (g && g->hasValue && g->isAddr) {
                if (!(isStr && amiga_lvo_readString(mem, g->value, out, cap))) {
                    snprintf(out, cap, "%s", g->src);
                }
            } else if (g && g->hasValue) {
                char d[44];
                amiga_lvo_decode(note, a, an, g->value, d, sizeof(d));
                snprintf(out, cap, "#%s", d);
            } else if (g && g->known) {
                snprintf(out, cap, "%s", g->src);
            }
        }
        a += an;
        if (*a == ',') {
            a++;
        }
        if (r) {
            r += rn;
            if (*r == '/') {
                r++;
            }
        }
    }
}

static void
amiga_lvo_forgetReg(amiga_lvo_ctx_t *ctx, int idx)
{
    memset(&ctx->reg[idx], 0, sizeof(ctx->reg[idx]));
}

static void
amiga_lvo_setRegSrc(amiga_lvo_ctx_t *ctx, int idx, const char *src)
{
    amiga_lvo_arg_t *g = &ctx->reg[idx];
    memset(g, 0, sizeof(*g));
    g->known = 1;
    amiga_lvo_cleanSrc(src, g->src, sizeof(g->src));
}

void
amiga_lvo_ctxReset(amiga_lvo_ctx_t *ctx)
{
    if (ctx) {
        memset(ctx, 0, sizeof(*ctx));
    }
}

int
amiga_lvo_annotate(const char *line, uint32_t pc, amiga_lvo_ctx_t *ctx, const amiga_lvo_mem_t *mem,
                   amiga_lvo_note_t *out)
{
    char mnem[16];
    char buf[256];
    char size = 0;
    amiga_lvo_note_t note;
    memset(&note, 0, sizeof(note));
    if (out) {
        memset(out, 0, sizeof(*out));
    }
    if (!line) {
        return 0;
    }
    while (*line == ' ' || *line == '\t') {
        line++;
    }
    /* raw core text: "00f80320 33fc 0888 ...      move.w ..." */
    int hexDigits = 0;
    while (hexDigits < 8 && isxdigit((unsigned char)line[hexDigits])) {
        hexDigits++;
    }
    if (hexDigits == 8 && line[8] == ' ') {
        const char *gap = strstr(line + 8, "  ");
        if (gap) {
            line = gap;
            while (*line == ' ' || *line == '\t') {
                line++;
            }
        }
    }
    size_t mn = 0;
    while (line[mn] && line[mn] != ' ' && line[mn] != '\t' && mn + 1 < sizeof(mnem)) {
        mnem[mn] = (char)tolower((unsigned char)line[mn]);
        mn++;
    }
    mnem[mn] = '\0';
    if (mn == 0) {
        return 0;
    }
    char *dot = strchr(mnem, '.');
    if (dot) {
        size = dot[1];
        *dot = '\0';
    }
    const char *rest = line + mn;
    while (*rest == ' ' || *rest == '\t') {
        rest++;
    }
    snprintf(buf, sizeof(buf), "%s", rest);
    size_t bl = strlen(buf);
    while (bl > 0 && isspace((unsigned char)buf[bl - 1])) {
        buf[--bl] = '\0';
    }
    char *parts[AMIGA_LVO_MAX_OPERANDS];
    int count = buf[0] ? amiga_lvo_split(buf, parts, AMIGA_LVO_MAX_OPERANDS) : 0;
    amiga_lvo_operand_t ops[AMIGA_LVO_MAX_OPERANDS];
    for (int i = 0; i < count; ++i) {
        amiga_lvo_parseOperand(parts[i], &ops[i]);
    }

    /* the call */
    int isCall = 0;
    if ((strcmp(mnem, "jsr") == 0 || strcmp(mnem, "jmp") == 0) && count == 1 && ops[0].baseReg >= 0 &&
        ops[0].disp < 0 && ops[0].disp > -0x8000 && ((-ops[0].disp) % 6) == 0) {
        int r = ops[0].baseReg;
        const amiga_lvo_lib_t *lib = ctx ? ctx->areg[r] : NULL;
        uint32_t regs[18];
        int atPc = mem && mem->regs && mem->regs(regs, mem->user) &&
                   (regs[17] & 0x00FFFFFFu) == (pc & 0x00FFFFFFu);
        if (!lib && atPc) {
            lib = amiga_lvo_libAt(mem, regs[8 + r]);
        }
        note.areg = r;
        note.offset = (uint16_t)(-ops[0].disp);
        if (!lib && r == 6) {
            lib = amiga_lvo_findLib("exec.library");
            note.guessed = 1;
        }
        if (lib) {
            note.lib = lib;
            note.fn = amiga_lvo_findFn(lib, note.offset);
            isCall = note.fn || !note.guessed;
        }
        if (isCall) {
            amiga_lvo_fillArgs(&note, ctx, mem, atPc ? regs : NULL);
        }
    }

    if (ctx) {
        int flowEnd = strcmp(mnem, "rts") == 0 || strcmp(mnem, "rte") == 0 || strcmp(mnem, "rtr") == 0 ||
                      strcmp(mnem, "bra") == 0 || strcmp(mnem, "jmp") == 0;
        if (isCall && !note.guessed) {
            int opens = note.fn && note.lib == amiga_lvo_findLib("exec.library") &&
                        (strcmp(note.fn->name, "OpenLibrary") == 0 || strcmp(note.fn->name, "OldOpenLibrary") == 0);
            ctx->d0 = opens ? ctx->pending : NULL;
        } else if (strcmp(mnem, "jsr") == 0 || strcmp(mnem, "bsr") == 0) {
            ctx->d0 = NULL;
        }
        int dest = count - 1;
        if (strcmp(mnem, "movem") == 0) {
            if (count == 2 && strchr(parts[1], 'a') && !strchr(parts[1], '(')) {
                memset(ctx->areg, 0, sizeof(ctx->areg));
            }
        } else if (strcmp(mnem, "exg") == 0) {
            memset(ctx->areg, 0, sizeof(ctx->areg));
        } else if (dest >= 1 && ops[dest].isAreg) {
            int r = ops[dest].reg;
            const amiga_lvo_lib_t *lib = NULL;
            int isMove = strcmp(mnem, "move") == 0 || strcmp(mnem, "movea") == 0;
            if (strcmp(mnem, "lea") == 0) {
                if (r == 1 && ops[0].hasAddr && (ops[0].pcRel || ops[0].baseReg < 0)) {
                    ctx->pending = amiga_lvo_libNamedAt(mem, ops[0].addr);
                }
            } else if (isMove && size != 'w' && ops[0].isD0) {
                lib = ctx->d0;
            } else if (isMove && ops[0].isAreg) {
                lib = ctx->areg[ops[0].reg];
            } else if (isMove && size != 'w' && ops[0].hasAddr && ops[0].baseReg < 0 && ops[0].addr == 4) {
                lib = amiga_lvo_findLib("exec.library");
            } else if (isMove && size != 'w' && ops[0].hasAddr) {
                uint32_t ptr = 0;
                if (amiga_lvo_ptrAt(mem, ops[0].addr, &ptr)) {
                    lib = amiga_lvo_libAt(mem, ptr);
                }
            }
            ctx->areg[r] = lib;
        } else if (dest >= 1 && ops[dest].isD0) {
            ctx->d0 = NULL;
        }
        /* what each register was loaded with, for the arguments of the calls after it */
        if (strcmp(mnem, "movem") == 0) {
            if (count == 2 && !strchr(parts[1], '(')) {
                memset(ctx->reg, 0, sizeof(ctx->reg));
            }
        } else if (strcmp(mnem, "exg") == 0) {
            memset(ctx->reg, 0, sizeof(ctx->reg));
        } else if (count >= 1 && (ops[count - 1].isDreg || ops[count - 1].isAreg)) {
            int idx = ops[count - 1].isAreg ? 8 + ops[count - 1].reg : ops[count - 1].reg;
            int isMove = strcmp(mnem, "move") == 0 || strcmp(mnem, "movea") == 0 || strcmp(mnem, "moveq") == 0;
            int reads = strcmp(mnem, "tst") == 0 || strncmp(mnem, "cmp", 3) == 0 || strcmp(mnem, "btst") == 0;
            if (isMove && count == 2) {
                if (ops[0].isImm) {
                    amiga_lvo_setRegSrc(ctx, idx, parts[0]);
                    ctx->reg[idx].hasValue = 1;
                    ctx->reg[idx].value = strcmp(mnem, "moveq") == 0 ? (uint32_t)(int32_t)(int8_t)ops[0].imm : ops[0].imm;
                } else if (ops[0].isDreg || ops[0].isAreg) {
                    int from = ops[0].isAreg ? 8 + ops[0].reg : ops[0].reg;
                    if (ctx->reg[from].known) {
                        ctx->reg[idx] = ctx->reg[from];
                    } else {
                        amiga_lvo_setRegSrc(ctx, idx, parts[0]);
                    }
                } else {
                    amiga_lvo_setRegSrc(ctx, idx, parts[0]);
                }
            } else if (strcmp(mnem, "lea") == 0 && count == 2) {
                amiga_lvo_setRegSrc(ctx, idx, parts[0]);
                if (ops[0].hasAddr && (ops[0].pcRel || ops[0].baseReg < 0)) {
                    ctx->reg[idx].hasValue = 1;
                    ctx->reg[idx].isAddr = 1;
                    ctx->reg[idx].value = ops[0].addr;
                }
            } else if (strcmp(mnem, "clr") == 0 && count == 1) {
                amiga_lvo_setRegSrc(ctx, idx, "#0");
                ctx->reg[idx].hasValue = 1;
                ctx->reg[idx].value = 0;
            } else if (!reads) {
                amiga_lvo_forgetReg(ctx, idx);
            }
        }
        if (isCall || strcmp(mnem, "jsr") == 0 || strcmp(mnem, "bsr") == 0) {
            /* a call may change the scratch registers */
            amiga_lvo_forgetReg(ctx, 0);
            amiga_lvo_forgetReg(ctx, 1);
            amiga_lvo_forgetReg(ctx, 8);
            amiga_lvo_forgetReg(ctx, 9);
        }
        if (flowEnd) {
            memset(ctx->areg, 0, sizeof(ctx->areg));
            memset(ctx->reg, 0, sizeof(ctx->reg));
        }
    }
    if (isCall && out) {
        *out = note;
    }
    return isCall;
}

static size_t
amiga_lvo_formatList(const amiga_lvo_note_t *note, char *out, size_t cap, size_t len)
{
    const char *a = note->fn->args;
    const char *r = note->fn->regs;
    int i = 0;
    while (a && *a && len + 1 < cap) {
        size_t an = strcspn(a, ",");
        size_t rn = r ? strcspn(r, "/") : 0;
        const char *val = i < note->argCount ? note->args[i] : "";
        if (val[0]) {
            len += (size_t)snprintf(out + len, cap - len, "%s%.*s=%s", i ? ", " : "", (int)an, a, val);
        } else {
            len += (size_t)snprintf(out + len, cap - len, "%s%.*s%s%.*s", i ? ", " : "", (int)an, a,
                                    rn ? "/" : "", (int)rn, r ? r : "");
        }
        if (len >= cap) {
            len = cap - 1;
        }
        i++;
        a += an;
        if (*a == ',') {
            a++;
        }
        if (r) {
            r += rn;
            if (*r == '/') {
                r++;
            }
        }
    }
    return len;
}

size_t
amiga_lvo_format(const amiga_lvo_note_t *note, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (!note || !note->lib) {
        return 0;
    }
    if (!note->fn) {
        snprintf(out, cap, "%s%s -$%X", note->lib->stem, note->guessed ? "?" : "", (unsigned)note->offset);
        return strlen(out);
    }
    size_t len = (size_t)snprintf(out, cap, "%s%s %s(", note->lib->stem, note->guessed ? "?" : "", note->fn->name);
    if (len >= cap) {
        return cap - 1;
    }
    len = amiga_lvo_formatList(note, out, cap, len);
    if (len + 1 < cap) {
        snprintf(out + len, cap - len, ")");
    }
    return strlen(out);
}

size_t
amiga_lvo_formatArgs(const amiga_lvo_note_t *note, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (!note || !note->lib) {
        return 0;
    }
    if (!note->fn) {
        return amiga_lvo_format(note, out, cap);
    }
    size_t len = (size_t)snprintf(out, cap, "%s%s%s", note->lib->stem, note->guessed ? "?" : "",
                                  note->fn->args && note->fn->args[0] ? ": " : "");
    if (len >= cap) {
        return cap - 1;
    }
    amiga_lvo_formatList(note, out, cap, len);
    return strlen(out);
}

int
amiga_lvo_rewrite(const char *line, const amiga_lvo_note_t *note, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return 0;
    }
    snprintf(out, cap, "%s", line ? line : "");
    if (!line || !note || !note->fn) {
        return 0;
    }
    char want[16];
    /* (a6,-$00c6) */
    snprintf(want, sizeof(want), "(a%d,-$", note->areg);
    const char *p = strstr(line, want);
    const char *after = NULL;
    const char *nameAt = NULL;
    if (p) {
        nameAt = p + 4;
        after = strchr(nameAt, ')');
    } else {
        /* -$c6(a6) -198(a6) */
        snprintf(want, sizeof(want), "(a%d)", note->areg);
        const char *q = strstr(line, want);
        if (q) {
            const char *b = q;
            while (b > line && (isxdigit((unsigned char)b[-1]) || b[-1] == '$')) {
                b--;
            }
            if (b > line && b[-1] == '-') {
                nameAt = b - 1;
                after = q;
            }
        }
    }
    if (!nameAt || !after) {
        return 0;
    }
    const char *tail = after;
    const char *eq = strstr(after, " ==");
    if (eq) {
        /* drop " == $00026e76" */
        const char *e = eq + 3;
        while (*e == ' ') {
            e++;
        }
        if (*e == '$') {
            e++;
            while (isxdigit((unsigned char)*e)) {
                e++;
            }
            size_t keep = (size_t)(eq - after);
            snprintf(out, cap, "%.*s%s%.*s%s", (int)(nameAt - line), line, note->fn->name, (int)keep, after, e);
            return 1;
        }
    }
    snprintf(out, cap, "%.*s%s%s", (int)(nameAt - line), line, note->fn->name, tail);
    return 1;
}

size_t
amiga_lvo_tooltip(const amiga_lvo_note_t *note, const uint32_t *regs, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (!note || !note->lib) {
        return 0;
    }
    size_t len = (size_t)snprintf(out, cap, "%s %s (offset -%u, -$%X; base in a%d)%s", note->lib->node,
                                  note->fn ? note->fn->name : "?", (unsigned)note->offset, (unsigned)note->offset,
                                  note->areg, note->guessed ? "\nlibrary not known: exec's offsets" : "");
    if (!note->fn) {
        return strlen(out);
    }
    const char *a = note->fn->args;
    const char *r = note->fn->regs;
    int argIndex = 0;
    while (a && *a && len + 1 < cap) {
        size_t an = strcspn(a, ",");
        size_t rn = r ? strcspn(r, "/") : 0;
        int idx = r ? amiga_lvo_argRegIndex(r, rn) : -1;
        const char *val = argIndex < note->argCount ? note->args[argIndex] : "";
        argIndex++;
        if (regs && idx >= 0) {
            len += (size_t)snprintf(out + len, cap - len, "\n  %.*s: %.*s = $%08X%s%s", (int)an, a, (int)rn, r,
                                    (unsigned)regs[idx], val[0] ? "  " : "", val);
        } else {
            len += (size_t)snprintf(out + len, cap - len, "\n  %.*s: %.*s%s%s", (int)an, a, (int)rn, r ? r : "",
                                    val[0] ? " = " : "", val);
        }
        if (len >= cap) {
            len = cap - 1;
        }
        a += an;
        if (*a == ',') {
            a++;
        }
        if (r) {
            r += rn;
            if (*r == '/') {
                r++;
            }
        }
    }
    return strlen(out);
}

uint32_t
amiga_lvo_libColor(const amiga_lvo_lib_t *lib)
{
    static const uint32_t palette[] = {
        0x7FC8F8u, 0xF2A65Au, 0x9BD770u, 0xE58FD8u, 0xF5D76Eu, 0x8FA8F5u, 0x6ED3C2u, 0xF08A8Au
    };
    if (!lib) {
        return 0xC8C8D0u;
    }
    if (strcmp(lib->stem, "exec") == 0) {
        return 0xF5D76Eu;
    }
    uint32_t h = 2166136261u;
    for (const char *c = lib->stem; *c; ++c) {
        h = (h ^ (uint8_t)*c) * 16777619u;
    }
    return palette[h % (sizeof(palette) / sizeof(palette[0]))];
}

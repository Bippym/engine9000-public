/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * See COPYING for license details
 */

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "amiga_hw_names.h"
#include "amiga_custom_regs.h"

#define AMIGA_HW_NAMES_MAX_OPERANDS 3
#define AMIGA_HW_NAMES_PAL_CLOCK 3546895u
#define AMIGA_HW_NAMES_CIAA_COLOR 0x7FB7E0u
#define AMIGA_HW_NAMES_CIAB_COLOR 0xE0A86Au

static int amiga_hw_names_enabled = 0;

typedef struct amiga_hw_names_operand {
    int isImm;
    uint32_t imm;
    int hasAddr;
    uint32_t addr;
    int isAreg;
    int areg;          /* 0-7 when isAreg */
    int baseReg;       /* (An,$d), (An), (An)+, -(An): n, else -1 */
    int32_t disp;
} amiga_hw_names_operand_t;

static const char *const amiga_hw_names_ciaRegs[16] = {
    "PRA", "PRB", "DDRA", "DDRB", "TALO", "TAHI", "TBLO", "TBHI",
    "TODLO", "TODMID", "TODHI", "UNUSED", "SDR", "ICR", "CRA", "CRB"
};

static const char *const amiga_hw_names_ciaDescriptions[16] = {
    "Peripheral data register A",
    "Peripheral data register B",
    "Data direction register A (1 = output)",
    "Data direction register B (1 = output)",
    "Timer A low byte",
    "Timer A high byte",
    "Timer B low byte",
    "Timer B high byte",
    "Event counter (TOD) bits 7-0",
    "Event counter (TOD) bits 15-8",
    "Event counter (TOD) bits 23-16",
    "Unused",
    "Serial data register",
    "Interrupt control register (write: bit 7 set/clear mask)",
    "Control register A",
    "Control register B"
};

static const char *const amiga_hw_names_ciaaPra[8] = {
    "OVL", "/LED", "/CHNG", "/WPRO", "/TK0", "/RDY", "/FIR0", "/FIR1"
};
static const char *const amiga_hw_names_ciabPra[8] = {
    "BUSY", "POUT", "SEL", "/DSR", "/CTS", "/CD", "/RTS", "/DTR"
};
static const char *const amiga_hw_names_ciabPrb[8] = {
    "/STEP", "DIR", "/SIDE", "/SEL0", "/SEL1", "/SEL2", "/SEL3", "/MTR"
};
static const char *const amiga_hw_names_ciaIcr[8] = {
    "TA", "TB", "ALRM", "SP", "FLG", NULL, NULL, NULL
};
static const char *const amiga_hw_names_ciaCra[8] = {
    "START", "PBON", "OUTMODE", "RUNMODE", "LOAD", "INMODE", "SPMODE", "TODIN"
};
static const char *const amiga_hw_names_ciaCrb[8] = {
    "START", "PBON", "OUTMODE", "RUNMODE", "LOAD", "INMODE0", "INMODE1", "ALARM"
};

static const char *const amiga_hw_names_dmaconBits[16] = {
    "AUD0EN", "AUD1EN", "AUD2EN", "AUD3EN", "DSKEN", "SPREN", "BLTEN", "COPEN",
    "BPLEN", "DMAEN", "BLTPRI", NULL, NULL, "BZERO", "BBUSY", NULL
};
static const char *const amiga_hw_names_intBits[16] = {
    "TBE", "DSKBLK", "SOFT", "PORTS", "COPER", "VERTB", "BLIT", "AUD0",
    "AUD1", "AUD2", "AUD3", "RBF", "DSKSYN", "EXTER", "INTEN", NULL
};
static const char *const amiga_hw_names_adkconBits[16] = {
    "USE0V1", "USE1V2", "USE2V3", "USE3VN", "USE0P1", "USE1P2", "USE2P3", "USE3PN",
    "FAST", "MSBSYNC", "WORDSYNC", "UARTBRK", "MFMPREC", "PRECOMP0", "PRECOMP1", NULL
};

int
amiga_hw_names_isEnabled(void)
{
    return amiga_hw_names_enabled;
}

void
amiga_hw_names_setEnabled(int enabled)
{
    amiga_hw_names_enabled = enabled ? 1 : 0;
}

static void
amiga_hw_names_appendf(char *out, size_t cap, const char *fmt, ...)
{
    size_t len = strlen(out);
    if (len + 1 >= cap) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out + len, cap - len, fmt, ap);
    va_end(ap);
}

static int
amiga_hw_names_isCustom(uint32_t addr)
{
    return (addr & 0x00FFF000u) == 0x00DFF000u && (addr & 0xFFFu) < 0x200u;
}

static int
amiga_hw_names_isCiaA(uint32_t addr)
{
    return (addr & 0x00FFF000u) == 0x00BFE000u && (addr & 1u) && (addr & 0xFFu) == 0x01u;
}

static int
amiga_hw_names_isCiaB(uint32_t addr)
{
    return (addr & 0x00FFF000u) == 0x00BFD000u && (addr & 0xFFu) == 0x00u;
}

static int
amiga_hw_names_isHw(uint32_t addr)
{
    return amiga_hw_names_isCustom(addr) || amiga_hw_names_isCiaA(addr) || amiga_hw_names_isCiaB(addr);
}

const char *
amiga_hw_names_colorName(uint16_t rgb12)
{
    static char name[32];
    int r = (rgb12 >> 8) & 15;
    int g = (rgb12 >> 4) & 15;
    int b = rgb12 & 15;
    int max = r > g ? (r > b ? r : b) : (g > b ? g : b);
    int min = r < g ? (r < b ? r : b) : (g < b ? g : b);
    int chroma = max - min;

    if (chroma <= 1) {
        if (max <= 1) {
            return "black";
        }
        if (min >= 14) {
            return "white";
        }
        if (max <= 5) {
            return "dark grey";
        }
        if (min >= 11) {
            return "light grey";
        }
        return "grey";
    }

    int hue;
    if (max == r) {
        hue = (60 * (g - b)) / chroma;
    } else if (max == g) {
        hue = 120 + (60 * (b - r)) / chroma;
    } else {
        hue = 240 + (60 * (r - g)) / chroma;
    }
    if (hue < 0) {
        hue += 360;
    }

    const char *base;
    if (hue < 15 || hue >= 340) {
        base = "red";
    } else if (hue < 40) {
        base = "orange";
    } else if (hue < 70) {
        base = "yellow";
    } else if (hue < 160) {
        base = "green";
    } else if (hue < 200) {
        base = "cyan";
    } else if (hue < 255) {
        base = "blue";
    } else if (hue < 290) {
        base = "purple";
    } else {
        base = "magenta";
    }

    if (max <= 7) {
        if (strcmp(base, "orange") == 0) {
            return "brown";
        }
        snprintf(name, sizeof(name), "dark %s", base);
        return name;
    }
    if (min >= 8) {
        if (strcmp(base, "red") == 0 || strcmp(base, "magenta") == 0) {
            return "pink";
        }
        snprintf(name, sizeof(name), "light %s", base);
        return name;
    }
    return base;
}

static uint32_t
amiga_hw_names_rgb12ToRgb(uint16_t rgb12)
{
    uint32_t r = (uint32_t)((rgb12 >> 8) & 15) * 17u;
    uint32_t g = (uint32_t)((rgb12 >> 4) & 15) * 17u;
    uint32_t b = (uint32_t)(rgb12 & 15) * 17u;
    return (r << 16) | (g << 8) | b;
}

static void
amiga_hw_names_bitList(char *out, size_t cap, uint32_t value, int bits, const char *const *names)
{
    int any = 0;
    for (int bit = bits - 1; bit >= 0; --bit) {
        if (!(value & (1u << bit)) || !names[bit]) {
            continue;
        }
        amiga_hw_names_appendf(out, cap, "%s%s", any ? " " : "", names[bit]);
        any = 1;
    }
    if (!any) {
        amiga_hw_names_appendf(out, cap, "nothing");
    }
}

/* DMACON, INTENA, INTREQ, ADKCON: bit 15 says set or clear. */
static void
amiga_hw_names_setClear(char *out, size_t cap, uint16_t value, const char *const *names)
{
    amiga_hw_names_appendf(out, cap, ": %s ", (value & 0x8000u) ? "set" : "clear");
    if ((value & 0x7FFFu) == 0x7FFFu) {
        amiga_hw_names_appendf(out, cap, "all");
        return;
    }
    amiga_hw_names_bitList(out, cap, value & 0x7FFFu, 15, names);
}

static int
amiga_hw_names_nameStarts(const char *name, const char *prefix)
{
    return strncmp(name, prefix, strlen(prefix)) == 0;
}

/* The short decode of a 16-bit write to a custom register, appended to out ("= ..." or ": ..."). */
static void
amiga_hw_names_decodeCustom(uint16_t offset, uint16_t value, char *out, size_t cap,
                            amiga_hw_note_t *note)
{
    const char *name = amiga_custom_regs_nameForOffset(offset);

    if (offset >= 0x180 && offset <= 0x1BE) {
        uint16_t rgb = value & 0x0FFFu;
        amiga_hw_names_appendf(out, cap, "= %s ($%03X)", amiga_hw_names_colorName(rgb), (unsigned)rgb);
        if (note && note->swatchCount < AMIGA_HW_NAMES_MAX_SWATCHES) {
            note->swatch[note->swatchCount++] = amiga_hw_names_rgb12ToRgb(rgb);
        }
        return;
    }
    switch (offset) {
    case 0x096:
        amiga_hw_names_setClear(out, cap, value, amiga_hw_names_dmaconBits);
        return;
    case 0x09A:
    case 0x09C:
        amiga_hw_names_setClear(out, cap, value, amiga_hw_names_intBits);
        return;
    case 0x09E:
        amiga_hw_names_setClear(out, cap, value, amiga_hw_names_adkconBits);
        return;
    case 0x100: {
        unsigned planes = (unsigned)((value >> 12) & 7u) + ((value & 0x10u) ? 8u : 0u);
        const char *res = (value & 0x0040u) ? "superhires" : ((value & 0x8000u) ? "hires" : "lores");
        amiga_hw_names_appendf(out, cap, "= %u plane%s %s", planes, planes == 1 ? "" : "s", res);
        if (value & 0x0800u) {
            amiga_hw_names_appendf(out, cap, " HAM");
        }
        if (value & 0x0400u) {
            amiga_hw_names_appendf(out, cap, " DPF");
        }
        if (value & 0x0004u) {
            amiga_hw_names_appendf(out, cap, " LACE");
        }
        return;
    }
    case 0x102:
        amiga_hw_names_appendf(out, cap, "= scroll odd %u, even %u", (unsigned)(value & 15u),
                               (unsigned)((value >> 4) & 15u));
        return;
    case 0x040: {
        char use[8] = "";
        if (value & 0x0800u) strcat(use, "A");
        if (value & 0x0400u) strcat(use, "B");
        if (value & 0x0200u) strcat(use, "C");
        if (value & 0x0100u) strcat(use, "D");
        amiga_hw_names_appendf(out, cap, "= minterm $%02X, use %s, A shift %u", (unsigned)(value & 0xFFu),
                               use[0] ? use : "none", (unsigned)(value >> 12));
        return;
    }
    case 0x042:
        if (value & 1u) {
            amiga_hw_names_appendf(out, cap, "= line mode");
            return;
        }
        amiga_hw_names_appendf(out, cap, "= B shift %u", (unsigned)(value >> 12));
        if (value & 0x02u) amiga_hw_names_appendf(out, cap, " DESC");
        if (value & 0x04u) amiga_hw_names_appendf(out, cap, " FCI");
        if (value & 0x08u) amiga_hw_names_appendf(out, cap, " IFE");
        if (value & 0x10u) amiga_hw_names_appendf(out, cap, " EFE");
        return;
    case 0x058: {
        unsigned h = (unsigned)(value >> 6);
        unsigned w = (unsigned)(value & 63u);
        amiga_hw_names_appendf(out, cap, "= %u words x %u lines (starts the blit)", w ? w : 64u, h ? h : 1024u);
        return;
    }
    case 0x05E: {
        unsigned w = (unsigned)(value & 0x7FFu);
        amiga_hw_names_appendf(out, cap, "= %u words (starts the blit)", w ? w : 2048u);
        return;
    }
    case 0x05C: {
        unsigned h = (unsigned)(value & 0x7FFFu);
        amiga_hw_names_appendf(out, cap, "= %u lines", h ? h : 32768u);
        return;
    }
    case 0x088:
    case 0x08A:
        amiga_hw_names_appendf(out, cap, ": start copper list %d", offset == 0x088 ? 1 : 2);
        return;
    case 0x02E:
        amiga_hw_names_appendf(out, cap, "= copper danger %s", (value & 2u) ? "on" : "off");
        return;
    case 0x08E:
        amiga_hw_names_appendf(out, cap, "= y $%02X x $%02X", (unsigned)(value >> 8), (unsigned)(value & 0xFFu));
        return;
    case 0x090: {
        unsigned y = (unsigned)(value >> 8) | ((value & 0x8000u) ? 0u : 0x100u);
        unsigned x = (unsigned)(value & 0xFFu) | 0x100u;
        amiga_hw_names_appendf(out, cap, "= y $%03X x $%03X", y, x);
        return;
    }
    case 0x024:
        amiga_hw_names_appendf(out, cap, "= %u words %s, DMA %s", (unsigned)(value & 0x3FFFu),
                               (value & 0x4000u) ? "write" : "read", (value & 0x8000u) ? "on" : "off");
        return;
    default:
        break;
    }
    if (strstr(name, "MOD")) {
        amiga_hw_names_appendf(out, cap, "= %d", (int)(int16_t)value);
        return;
    }
    if (amiga_hw_names_nameStarts(name, "AUD")) {
        if (strstr(name, "VOL")) {
            amiga_hw_names_appendf(out, cap, "= %u", (unsigned)(value & 0x7Fu));
            return;
        }
        if (strstr(name, "PER") && value) {
            amiga_hw_names_appendf(out, cap, "= %u (%u Hz PAL)", (unsigned)value,
                                   AMIGA_HW_NAMES_PAL_CLOCK / (unsigned)value);
            return;
        }
        if (strstr(name, "LEN")) {
            amiga_hw_names_appendf(out, cap, "= %u words", (unsigned)value);
            return;
        }
    }
    amiga_hw_names_appendf(out, cap, "= $%04X", (unsigned)value);
}

static int
amiga_hw_names_isPointerHigh(const char *name)
{
    size_t len = strlen(name);
    if (len < 4) {
        return 0;
    }
    return strcmp(name + len - 3, "PTH") == 0 || strcmp(name + len - 3, "LCH") == 0;
}

static int
amiga_hw_names_parseHex(const char *s, uint32_t *out, const char **end)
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
amiga_hw_names_parseNumber(const char *s, uint32_t *out)
{
    int neg = 0;
    if (*s == '-') {
        neg = 1;
        s++;
    }
    if (*s == '$') {
        if (!amiga_hw_names_parseHex(s + 1, out, NULL)) {
            return 0;
        }
    } else if (isdigit((unsigned char)*s)) {
        *out = (uint32_t)strtoul(s, NULL, 10);
    } else {
        return 0;
    }
    if (neg) {
        *out = (uint32_t)(-(int32_t)*out);
    }
    return 1;
}

/* "a4" / "sp" at s: the register number, else -1; *len gets its length */
static int
amiga_hw_names_aregAt(const char *s, int *len)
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

static void
amiga_hw_names_parseOperand(const char *s, amiga_hw_names_operand_t *op)
{
    memset(op, 0, sizeof(*op));
    op->baseReg = -1;
    while (*s == ' ') {
        s++;
    }
    if (*s == '#') {
        op->isImm = amiga_hw_names_parseNumber(s + 1, &op->imm);
        return;
    }
    int rl = 0;
    int r = amiga_hw_names_aregAt(s, &rl);
    if (r >= 0 && (s[rl] == '\0' || s[rl] == ' ')) {
        op->isAreg = 1;
        op->areg = r;
        return;
    }
    /* (An,$d) (An,-$d) (An) (An)+ -(An): the base register, for registers known to hold a hardware base */
    {
        const char *q = s;
        if (q[0] == '-' && q[1] == '(') {
            q++;
        }
        if (*q == '(') {
            r = amiga_hw_names_aregAt(q + 1, &rl);
            const char *after = q + 1 + rl;
            if (r >= 0 && *after == ')') {
                op->baseReg = r;
                op->disp = 0;
            } else if (r >= 0 && *after == ',') {
                uint32_t d = 0;
                const char *dp = after + 1;
                const char *dend = NULL;
                int neg = 0;
                if (*dp == '-') {
                    neg = 1;
                    dp++;
                }
                if (*dp == '$' && amiga_hw_names_parseHex(dp + 1, &d, &dend) && *dend == ')') {
                    op->baseReg = r;
                    op->disp = neg ? -(int32_t)d : (int32_t)(int16_t)d;
                }
            }
        }
    }
    const char *eq = strstr(s, "==");
    if (eq) {
        const char *p = eq + 2;
        while (*p == ' ') {
            p++;
        }
        if (*p == '$' && amiga_hw_names_parseHex(p + 1, &op->addr, NULL)) {
            op->addr &= 0x00FFFFFFu;
            op->hasAddr = 1;
        }
        return;
    }
    /* absolute: $00dff180, $dff180.l, ($dff180).w */
    const char *p = s;
    int paren = 0;
    if (*p == '(') {
        paren = 1;
        p++;
    }
    if (*p != '$') {
        return;
    }
    const char *end = NULL;
    uint32_t v = 0;
    if (!amiga_hw_names_parseHex(p + 1, &v, &end)) {
        return;
    }
    if (paren) {
        if (*end != ')') {
            return;
        }
        end++;
    }
    if (*end == '.') {
        end += 2;
    }
    if (*end != '\0' && *end != ' ') {
        return;
    }
    op->addr = v & 0x00FFFFFFu;
    op->hasAddr = 1;
}

static int
amiga_hw_names_splitOperands(char *ops, char **out, int max)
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

static void
amiga_hw_names_setTarget(amiga_hw_note_t *note, uint32_t addr)
{
    note->addr = addr;
    if (amiga_hw_names_isCustom(addr)) {
        note->custom = 1;
        note->offset = (uint16_t)(addr & 0x1FEu);
        snprintf(note->name, sizeof(note->name), "%s", amiga_custom_regs_nameForOffset(note->offset));
        note->nameColor = amiga_custom_regs_colorForOffset(note->offset);
    } else {
        int b = amiga_hw_names_isCiaB(addr);
        note->custom = 0;
        note->offset = (uint16_t)((addr >> 8) & 0xFu);
        snprintf(note->name, sizeof(note->name), "%s %s", b ? "CIAB" : "CIAA",
                 amiga_hw_names_ciaRegs[note->offset]);
        note->nameColor = b ? AMIGA_HW_NAMES_CIAB_COLOR : AMIGA_HW_NAMES_CIAA_COLOR;
    }
}

static const char *const *
amiga_hw_names_ciaBitNames(const amiga_hw_note_t *note)
{
    int b = amiga_hw_names_isCiaB(note->addr);
    switch (note->offset) {
    case 0x0:
        return b ? amiga_hw_names_ciabPra : amiga_hw_names_ciaaPra;
    case 0x1:
        return b ? amiga_hw_names_ciabPrb : NULL;
    case 0xD:
        return amiga_hw_names_ciaIcr;
    case 0xE:
        return amiga_hw_names_ciaCra;
    case 0xF:
        return amiga_hw_names_ciaCrb;
    default:
        return NULL;
    }
}

static void
amiga_hw_names_decodeCia(amiga_hw_note_t *note, uint8_t value)
{
    const char *const *names = amiga_hw_names_ciaBitNames(note);
    if (note->offset == 0xD) {
        amiga_hw_names_appendf(note->text, sizeof(note->text), ": %s ", (value & 0x80u) ? "enable" : "disable");
        if ((value & 0x1Fu) == 0x1Fu) {
            amiga_hw_names_appendf(note->text, sizeof(note->text), "all");
        } else {
            amiga_hw_names_bitList(note->text, sizeof(note->text), value & 0x1Fu, 5, names);
        }
        return;
    }
    if (names && (note->offset == 0xE || note->offset == 0xF)) {
        amiga_hw_names_appendf(note->text, sizeof(note->text), "= ");
        amiga_hw_names_bitList(note->text, sizeof(note->text), value, 8, names);
        return;
    }
    amiga_hw_names_appendf(note->text, sizeof(note->text), "= $%02X", (unsigned)value);
}

static void
amiga_hw_names_ciaBitOp(amiga_hw_note_t *note, const char *verb, unsigned bit)
{
    const char *const *names = amiga_hw_names_ciaBitNames(note);
    const char *bitName = (names && bit < 8) ? names[bit] : NULL;
    if (!bitName) {
        amiga_hw_names_appendf(note->text, sizeof(note->text), ": %s bit %u", verb, bit);
        return;
    }
    amiga_hw_names_appendf(note->text, sizeof(note->text), ": %s %s", verb, bitName);
    if (!amiga_hw_names_isCiaB(note->addr) && note->offset == 0) {
        if (bit == 1 && strcmp(verb, "set") == 0) {
            amiga_hw_names_appendf(note->text, sizeof(note->text), " (LED dim, filter off)");
        } else if (bit == 1 && strcmp(verb, "clear") == 0) {
            amiga_hw_names_appendf(note->text, sizeof(note->text), " (LED bright, filter on)");
        } else if (bit == 6) {
            amiga_hw_names_appendf(note->text, sizeof(note->text), " (port 0 fire / left mouse button)");
        } else if (bit == 7) {
            amiga_hw_names_appendf(note->text, sizeof(note->text), " (port 1 fire)");
        }
    }
}

static void
amiga_hw_names_baseNote(amiga_hw_note_t *note, uint32_t addr)
{
    amiga_hw_names_setTarget(note, addr);
    if (addr == 0x00DFF000u) {
        snprintf(note->name, sizeof(note->name), "CUSTOM");
        snprintf(note->text, sizeof(note->text), "chip base");
    } else if (amiga_hw_names_isCiaA(addr) && (addr & 0xF00u) == 0) {
        snprintf(note->name, sizeof(note->name), "CIAA");
        snprintf(note->text, sizeof(note->text), "base (PRA)");
    } else if (amiga_hw_names_isCiaB(addr) && (addr & 0xF00u) == 0) {
        snprintf(note->name, sizeof(note->name), "CIAB");
        snprintf(note->text, sizeof(note->text), "base (PRA)");
    } else {
        snprintf(note->text, sizeof(note->text), "address");
    }
}

static int
amiga_hw_names_isFlowEnd(const char *mnem)
{
    return strcmp(mnem, "rts") == 0 || strcmp(mnem, "rte") == 0 || strcmp(mnem, "rtr") == 0 ||
           strcmp(mnem, "bra") == 0 || strcmp(mnem, "jmp") == 0;
}

void
amiga_hw_names_ctxReset(amiga_hw_names_ctx_t *ctx)
{
    if (ctx) {
        memset(ctx, 0, sizeof(*ctx));
    }
}

static int amiga_hw_names_annotateImpl(const char *line, amiga_hw_names_ctx_t *ctx, amiga_hw_note_t *out);

int
amiga_hw_names_annotate(const char *line, amiga_hw_note_t *out)
{
    return amiga_hw_names_annotateImpl(line, NULL, out);
}

int
amiga_hw_names_annotateCtx(const char *line, amiga_hw_names_ctx_t *ctx, amiga_hw_note_t *out)
{
    return amiga_hw_names_annotateImpl(line, ctx, out);
}

static int
amiga_hw_names_annotateImpl(const char *line, amiga_hw_names_ctx_t *ctx, amiga_hw_note_t *out)
{
    char buf[256];
    char mnem[16];
    char size = 0;

    if (!line || !out) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    while (*line == ' ' || *line == '\t') {
        line++;
    }
    /* raw core text: "00f80320 33fc 0888 00df f180      move.w ..." (address, opcode words, then the instruction) */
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
    while (bl > 0 && (buf[bl - 1] == ' ' || buf[bl - 1] == '\t' || buf[bl - 1] == '\r' || buf[bl - 1] == '\n')) {
        buf[--bl] = '\0';
    }
    if (!buf[0]) {
        return 0;
    }

    if (ctx && amiga_hw_names_isFlowEnd(mnem)) {
        memset(ctx->known, 0, sizeof(ctx->known));
    }
    char *parts[AMIGA_HW_NAMES_MAX_OPERANDS];
    int count = amiga_hw_names_splitOperands(buf, parts, AMIGA_HW_NAMES_MAX_OPERANDS);
    amiga_hw_names_operand_t ops[AMIGA_HW_NAMES_MAX_OPERANDS];
    for (int i = 0; i < count; ++i) {
        amiga_hw_names_parseOperand(parts[i], &ops[i]);
    }
    if (ctx) {
        /* a register set from an earlier line wins over the effective address, which uses today's registers */
        for (int i = 0; i < count; ++i) {
            int r = ops[i].baseReg;
            if (r >= 0 && ctx->known[r]) {
                ops[i].addr = (ctx->base[r] + (uint32_t)ops[i].disp) & 0x00FFFFFFu;
                ops[i].hasAddr = 1;
            }
        }
        /* what this line does to the address registers */
        int dest = count - 1;
        if (strcmp(mnem, "movem") == 0) {
            if (count == 2 && strchr(parts[1], 'a') && !strchr(parts[1], '(')) {
                memset(ctx->known, 0, sizeof(ctx->known));
            }
        } else if (dest >= 0 && ops[dest].isAreg) {
            int r = ops[dest].areg;
            uint32_t v = 0;
            int set = 0;
            if (strcmp(mnem, "lea") == 0 && count == 2 && ops[0].hasAddr && ops[0].baseReg < 0) {
                v = ops[0].addr;
                set = 1;
            } else if ((strcmp(mnem, "move") == 0 || strcmp(mnem, "movea") == 0) && count == 2 && ops[0].isImm) {
                v = ops[0].imm & 0x00FFFFFFu;
                set = 1;
            } else if (strcmp(mnem, "lea") == 0 && count == 2 && ops[0].baseReg >= 0 && ctx->known[ops[0].baseReg]) {
                v = (ctx->base[ops[0].baseReg] + (uint32_t)ops[0].disp) & 0x00FFFFFFu;
                set = 1;
            }
            if (set && ((v & 0x00FFF000u) == 0x00DFF000u || (v & 0x00FFE000u) == 0x00BFC000u)) {
                ctx->known[r] = 1;
                ctx->base[r] = v;
            } else {
                ctx->known[r] = 0;
            }
        }
        for (int i = 0; i < count; ++i) {
            /* (An)+ and -(An) move An */
            if (ops[i].baseReg >= 0 && (strstr(parts[i], ")+") || parts[i][0] == '-')) {
                ctx->known[ops[i].baseReg] = 0;
            }
        }
        if (strcmp(mnem, "exg") == 0) {
            memset(ctx->known, 0, sizeof(ctx->known));
        }
    }

    int target = -1;
    for (int i = count - 1; i >= 0; --i) {
        if (ops[i].hasAddr && amiga_hw_names_isHw(ops[i].addr)) {
            target = i;
            break;
        }
    }
    if (target < 0) {
        /* move.l #$dff000,a6 */
        if (count == 2 && ops[0].isImm && ops[1].isAreg && amiga_hw_names_isHw(ops[0].imm & 0x00FFFFFFu) &&
            (ops[0].imm & 0xFF000000u) == 0) {
            amiga_hw_names_baseNote(out, ops[0].imm & 0x00FFFFFFu);
            return 1;
        }
        return 0;
    }

    uint32_t addr = ops[target].addr;
    if (strcmp(mnem, "lea") == 0 || strcmp(mnem, "pea") == 0) {
        amiga_hw_names_baseNote(out, addr);
        return 1;
    }
    amiga_hw_names_setTarget(out, addr);

    int isMove = strcmp(mnem, "move") == 0;
    int haveImm = (target == 1 && count == 2 && ops[0].isImm);
    int isClr = strcmp(mnem, "clr") == 0 && target == 0;
    int bitOp = (strcmp(mnem, "bset") == 0) ? 1 :
                (strcmp(mnem, "bclr") == 0) ? 2 :
                (strcmp(mnem, "bchg") == 0) ? 3 :
                (strcmp(mnem, "btst") == 0) ? 4 : 0;

    if (!out->custom) {
        if (bitOp && haveImm) {
            static const char *const verbs[] = { "", "set", "clear", "toggle", "test" };
            amiga_hw_names_ciaBitOp(out, verbs[bitOp], (unsigned)(ops[0].imm & 7u));
        } else if ((isMove && haveImm) || isClr) {
            uint8_t v = isClr ? 0 : (uint8_t)ops[0].imm;
            out->hasValue = 1;
            out->value = v;
            amiga_hw_names_decodeCia(out, v);
        }
        return 1;
    }

    if ((isMove && haveImm) || isClr) {
        if (size == 'l') {
            uint32_t v = isClr ? 0 : ops[0].imm;
            uint16_t hi = (uint16_t)(v >> 16);
            uint16_t lo = (uint16_t)v;
            out->hasValue = 1;
            out->value = hi;
            if (amiga_hw_names_isPointerHigh(out->name)) {
                out->name[strlen(out->name) - 1] = '\0';
                snprintf(out->text, sizeof(out->text), "= $%06X", (unsigned)(v & 0x00FFFFFFu));
                return 1;
            }
            amiga_hw_names_decodeCustom(out->offset, hi, out->text, sizeof(out->text), out);
            uint16_t next = (uint16_t)((out->offset + 2u) & 0x1FEu);
            amiga_hw_names_appendf(out->text, sizeof(out->text), "; %s ", amiga_custom_regs_nameForOffset(next));
            amiga_hw_names_decodeCustom(next, lo, out->text, sizeof(out->text), out);
            return 1;
        }
        if (size != 'b') {
            uint16_t v = isClr ? 0 : (uint16_t)ops[0].imm;
            out->hasValue = 1;
            out->value = v;
            amiga_hw_names_decodeCustom(out->offset, v, out->text, sizeof(out->text), out);
        }
        return 1;
    }
    /* move.l to a pointer pair writes both words: BPL1PT, COP2LC */
    if (size == 'l' && amiga_hw_names_isPointerHigh(out->name)) {
        out->name[strlen(out->name) - 1] = '\0';
    }
    /* any access to a copper strobe restarts the copper */
    if ((out->offset == 0x088 || out->offset == 0x08A) && target == count - 1 && count >= 1 &&
        strcmp(mnem, "tst") != 0) {
        amiga_hw_names_appendf(out->text, sizeof(out->text), ": start copper list %d", out->offset == 0x088 ? 1 : 2);
    }
    return 1;
}

size_t
amiga_hw_names_format(const amiga_hw_note_t *note, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (!note || !note->name[0]) {
        return 0;
    }
    const char *sep = (note->text[0] && note->text[0] != ':') ? " " : "";
    int n = snprintf(out, cap, "%s%s%s", note->name, sep, note->text);
    if (n < 0) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)n < cap ? (size_t)n : cap - 1;
}

size_t
amiga_hw_names_tooltip(const amiga_hw_note_t *note, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (!note || !note->name[0]) {
        return 0;
    }
    if (note->custom) {
        snprintf(out, cap, "%s ($%06X): %s", amiga_custom_regs_nameForOffset(note->offset), (unsigned)note->addr,
                 amiga_custom_regs_descriptionForOffset(note->offset));
        if (note->hasValue) {
            const char *detail = amiga_custom_regs_valueTooltipForOffset(note->offset, note->value);
            if (detail && detail[0]) {
                amiga_hw_names_appendf(out, cap, "\n%s", detail);
            }
        }
    } else {
        snprintf(out, cap, "%s %s ($%06X): %s", amiga_hw_names_isCiaB(note->addr) ? "CIA-B" : "CIA-A",
                 amiga_hw_names_ciaRegs[note->offset & 15u], (unsigned)note->addr,
                 amiga_hw_names_ciaDescriptions[note->offset & 15u]);
    }
    return strlen(out);
}

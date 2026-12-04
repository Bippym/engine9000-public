/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * See COPYING for license details
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * Amiga hardware register names for disassembled lines: finds a custom chip ($DFF000-$DFF1FE) or
 * CIA ($BFExx1, $BFDxx0) address in a line such as "move.w #$0f00,$00dff180" and says which register
 * it is and, when the written value is known, what the write does ("COLOR00 = red ($F00)").
 */

#define AMIGA_HW_NAMES_MAX_SWATCHES 2

typedef struct amiga_hw_note {
    char name[24];          /* "COLOR00", "CIAA PRA" */
    uint32_t nameColor;     /* 0xRRGGBB */
    char text[112];         /* what follows the name: "= red ($F00)", ": set SPREN", "" */
    int swatchCount;
    uint32_t swatch[AMIGA_HW_NAMES_MAX_SWATCHES]; /* 0xRRGGBB */
    uint32_t addr;          /* the register's address */
    int custom;             /* 1: custom chip register (offset below), 0: CIA */
    uint16_t offset;
    int hasValue;
    uint16_t value;         /* the 16-bit value written, when hasValue */
} amiga_hw_note_t;

int
amiga_hw_names_isEnabled(void);

void
amiga_hw_names_setEnabled(int enabled);

/* Finds a hardware register in a disassembled 68k line; returns 1 and fills out when there is one. */
int
amiga_hw_names_annotate(const char *line, amiga_hw_note_t *out);

/*
 * Lines in order: remembers address registers loaded with a hardware base (lea $dff000,a4; move.l #$bfd100,a3) so
 * that (a4,$009a) after it is INTENA, until a4 changes or the code ends (rts, rte, bra, jmp). Otherwise (An,$d)
 * uses the effective address the core printed, which comes from the registers now (right at the PC).
 */
typedef struct amiga_hw_names_ctx {
    uint32_t base[8];
    uint8_t known[8];
} amiga_hw_names_ctx_t;

void
amiga_hw_names_ctxReset(amiga_hw_names_ctx_t *ctx);

int
amiga_hw_names_annotateCtx(const char *line, amiga_hw_names_ctx_t *ctx, amiga_hw_note_t *out);

/* "NAME text" ("COLOR00 = red ($F00)"); returns the length. */
size_t
amiga_hw_names_format(const amiga_hw_note_t *note, char *out, size_t cap);

/* The register's description and, for a known value, the long decode (multi-line). */
size_t
amiga_hw_names_tooltip(const amiga_hw_note_t *note, char *out, size_t cap);

/* A colour's name from 12-bit $RGB ("red", "dark blue", "light grey"). */
const char *
amiga_hw_names_colorName(uint16_t rgb12);

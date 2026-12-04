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
 * AmigaOS library calls in disassembled lines: "jsr (a6,-$00c6)" with a6 holding exec's base is exec AllocMem.
 * Offsets come from a table generated from the NDK's .fd files (amiga_lvo_table.c, tools/fd2c.py) and from any
 * folder of .fd files read at run time. Which library a register holds is followed line by line (move.l 4.w,a6;
 * lea dosname,a1 + OpenLibrary + move.l d0,a6), read from memory (move.l _GfxBase,a6: the pointer it loads, if it
 * points at a library node), or read from the register itself at the PC.
 */

typedef struct amiga_lvo_fn {
    uint16_t offset;        /* positive: the call is jsr -offset(An) */
    const char *name;       /* "AllocMem" */
    const char *args;       /* "byteSize,requirements" */
    const char *regs;       /* "d0/d1" */
} amiga_lvo_fn_t;

typedef struct amiga_lvo_lib {
    const char *stem;       /* "exec" */
    const char *node;       /* lib_Node.ln_Name: "exec.library" */
    const amiga_lvo_fn_t *fns;
    int count;
} amiga_lvo_lib_t;

extern const amiga_lvo_lib_t amiga_lvo_table[];
extern const int amiga_lvo_tableCount;

/* Memory and registers of the machine now, for reading library bases; any callback may be NULL. */
typedef struct amiga_lvo_mem {
    int (*read)(uint32_t addr, void *out, size_t len, void *user);
    int (*regs)(uint32_t out[18], void *user); /* D0-D7, A0-A7, SR, PC */
    void *user;
} amiga_lvo_mem_t;

/* What the lines before put in a register (d0-d7 = 0-7, a0-a7 = 8-15), for a call's arguments. */
typedef struct amiga_lvo_arg {
    uint8_t known;          /* src holds where it came from */
    uint8_t hasValue;       /* value is known */
    uint8_t isAddr;         /* value is an address (lea), not an immediate */
    uint32_t value;
    char src[28];           /* "#$400", "(a5)", "_size", "d3" */
} amiga_lvo_arg_t;

/* Lines in order: what each address register and d0 hold. */
typedef struct amiga_lvo_ctx {
    const amiga_lvo_lib_t *areg[8];
    const amiga_lvo_lib_t *d0;      /* returned by the last OpenLibrary seen */
    const amiga_lvo_lib_t *pending; /* named by the last lea name,a1 seen */
    amiga_lvo_arg_t reg[16];
} amiga_lvo_ctx_t;

#define AMIGA_LVO_MAX_ARGS 8

typedef struct amiga_lvo_note {
    const amiga_lvo_lib_t *lib;
    const amiga_lvo_fn_t *fn;
    int areg;               /* the base register */
    int guessed;            /* no library known for the register: exec's offset table, shown with a ? */
    uint16_t offset;
    int argCount;
    char args[AMIGA_LVO_MAX_ARGS][48]; /* each argument's value as the code set it ("#MEMF_CHIP"), or "" */
} amiga_lvo_note_t;

int
amiga_lvo_isEnabled(void);

void
amiga_lvo_setEnabled(int enabled);

/* The function's name in the instruction itself: jsr (a6,AllocMem). Off by default. */
int
amiga_lvo_isInline(void);

void
amiga_lvo_setInline(int enabled);

/* Reads every .fd file in dir (adds libraries, replaces built-in ones of the same name); returns how many. */
int
amiga_lvo_loadFdDir(const char *dir);

const char *
amiga_lvo_fdDir(void);

/* "dos.library", "dos", "gadgets/button.gadget" */
const amiga_lvo_lib_t *
amiga_lvo_findLib(const char *name);

const amiga_lvo_fn_t *
amiga_lvo_findFn(const amiga_lvo_lib_t *lib, uint16_t offset);

void
amiga_lvo_ctxReset(amiga_lvo_ctx_t *ctx);

/* Names the library call in a disassembled line at pc; updates ctx (may be NULL). Returns 1 for a call. */
int
amiga_lvo_annotate(const char *line, uint32_t pc, amiga_lvo_ctx_t *ctx, const amiga_lvo_mem_t *mem,
                   amiga_lvo_note_t *out);

/* "exec AllocMem(byteSize=#$400, requirements=#MEMF_CHIP)"; an argument with nothing known is "byteSize/d0".
   Without the function's name (for a line that has it inline): "exec: byteSize=#$400, ..." */
size_t
amiga_lvo_format(const amiga_lvo_note_t *note, char *out, size_t cap);

size_t
amiga_lvo_formatArgs(const amiga_lvo_note_t *note, char *out, size_t cap);

/* The line with the call's offset replaced by the function's name, its "== $addr" dropped: jsr (a6,AllocMem).
   Returns 0 (out a copy of line) when there is nothing to replace. */
int
amiga_lvo_rewrite(const char *line, const amiga_lvo_note_t *note, char *out, size_t cap);

/* Library, offset, and each argument with its register (and value, when regs is given). */
size_t
amiga_lvo_tooltip(const amiga_lvo_note_t *note, const uint32_t *regs, char *out, size_t cap);

/* The library's colour for its name (0xRRGGBB). */
uint32_t
amiga_lvo_libColor(const amiga_lvo_lib_t *lib);

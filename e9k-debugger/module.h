/*
 * Relocatable symbol modules.
 *
 * A module is a program file (an AmigaDOS hunk executable, or a raw binary) plus its
 * symbols, stored relative to the start of each hunk. "Locating" a module finds where
 * the program sits in emulated RAM by matching its bytes (relocated longwords are
 * masked out, and a few patched bytes are tolerated). Its symbols then resolve to
 * absolute addresses wherever the program was loaded: WHDLoad, ADF, HDF or a savestate.
 *
 * Symbols come from the hunk file's HUNK_SYMBOL blocks and/or a map file: a vlink -M map (its sections are
 * the hunks; UTF-16 files are read too), or lines of:
 *     OFFSET NAME [function|variable|unknown] [hunk=N]
 *
 * Watched modules are looked for every 100 frames until found, and found again when they move (a game
 * loaded from disk, a reset). A range module names an address range with no file (a buffer the program
 * fills, such as an arcade ROM copy): its start is an address, a symbol or the longword stored at one,
 * worked out again as the program runs, and addresses in it show as name+$offset or by its map's symbols.
 *
 * Copyright © 2026 Mark Green
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stdint.h>

#define MODULE_MAX_MODULES 16

/* Load (or reload) a module from a hunk/raw file. Returns 1 on success. */
int
module_load(const char *name, const char *path);

/* Add symbols from a map file to a loaded module. Returns the number added, -1 on error. */
int
module_loadMap(const char *name, const char *path);

/* Search RAM for the module. start/end of 0/0 searches the system's default ranges.
 * Returns 1 if found. */
int
module_locate(const char *name, uint32_t start, uint32_t end);

/* Set a hunk's base address by hand. */
int
module_setBase(const char *name, int hunk, uint32_t base);

int
module_unload(const char *name);

void
module_unloadAll(void);

/* Print the loaded modules to the console. */
void
module_list(void);

/* Resolve "Symbol", "Symbol+0x10" or "module:Symbol" to an absolute address.
 * Only located modules resolve. Returns 1 if found. */
int
module_resolve(const char *text, uint32_t *outAddr);

/* Find the nearest symbol at or below addr inside a located module's hunk.
 * Writes "Symbol" or "Symbol+$12" into out. Returns 1 if found. */
int
module_describeAddr(uint32_t addr, char *out, int cap);

/* As module_describeAddr, ignoring symbols whose names start with skipPrefix
 * (e.g. "L_" for auto-generated labels), so addresses fold into the nearest named one. */
int
module_describeAddrEx(uint32_t addr, char *out, int cap, const char *skipPrefix);

/* Number of loaded modules. */
int
module_count(void);

typedef struct module_info {
    const char *name;
    const char *path;
    int hunkCount;
    int symbolCount;
    int located;        /* 1 when every hunk with data has a base */
    double match;       /* fraction of compared bytes that matched (0..1) */
} module_info_t;

typedef struct module_hunk_info {
    int type;           /* 0 code, 1 data, 2 bss */
    uint32_t size;
    int hasBase;
    uint32_t base;
} module_hunk_info_t;

int
module_getInfo(int index, module_info_t *out);

int
module_getHunkInfo(int index, int hunk, module_hunk_info_t *out);

/* Enumerate symbols matching a substring (NULL = all) of located modules.
 * Calls cb for each; stops when cb returns 0. */
void
module_forEachSymbol(const char *filter, int (*cb)(const char *module, const char *name, uint32_t addr, int kind, void *user), void *user);

/* Load a module and keep finding it: now if it is in memory, else every 100 frames; again when it moves. */
int
module_watch(const char *name, const char *path, const char *mapPath);

/* --module name=file[,map] (before the core runs): watched once it does. Returns 0 for a bad spec. */
int
module_watchRequest(const char *spec);

/* A named address range: start is "$addr", "symbol[+off]" or "[symbol]" (the pointer stored there); `offset`
 * is what its first byte is called (a ROM copy loaded at $200000 from ROM offset 0: offset 0). */
int
module_defineRange(const char *name, const char *startExpr, uint32_t len, uint32_t offset);

/* Hook (main loop): requested and watched modules looked for and checked, every 100 frames each. */
void
module_poll(void);

/* Check every watched module now (before a profile or report resolves names). */
void
module_refresh(void);

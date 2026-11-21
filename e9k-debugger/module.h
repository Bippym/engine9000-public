/*
 * Relocatable symbol modules.
 *
 * A module is a program file (an AmigaDOS hunk executable, or a raw binary) plus its
 * symbols, stored relative to the start of each hunk. "Locating" a module finds where
 * the program sits in emulated RAM by matching its bytes (relocated longwords are
 * masked out, and a few patched bytes are tolerated). Its symbols then resolve to
 * absolute addresses wherever the program was loaded: WHDLoad, ADF, HDF or a savestate.
 *
 * Symbols come from the hunk file's HUNK_SYMBOL blocks and/or a map file with lines:
 *     OFFSET NAME [function|variable|unknown] [hunk=N]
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

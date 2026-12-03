/*
 * "module" console command: relocatable symbol modules (see module.h).
 *
 * Copyright © 2026 Mark Green
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "console_cmd_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "debug.h"
#include "module.h"

static int
console_cmd_module_parseAddr(const char *text, uint32_t *out)
{
    if (!text || !*text) {
        return 0;
    }
    if (text[0] == '$') {
        text++;
    }
    return console_cmd_parseHex(text, out);
}

typedef struct {
    int shown;
    int limit;
} console_cmd_module_symList_t;

static int
console_cmd_module_printSym(const char *module, const char *name, uint32_t addr, int kind, void *user)
{
    console_cmd_module_symList_t *st = (console_cmd_module_symList_t *)user;
    if (st->shown >= st->limit) {
        return 0;
    }
    debug_printf("$%06X %s:%s %s", (unsigned)addr, module, name,
                 kind == 1 ? "function" : (kind == 2 ? "variable" : "unknown"));
    st->shown++;
    return 1;
}

int
console_cmd_module_command(int argc, char **argv)
{
    const char *sub = argc >= 2 ? argv[1] : "list";

    if (strcmp(sub, "list") == 0) {
        module_list();
        return 1;
    }
    if (strcmp(sub, "load") == 0) {
        if (argc < 4) {
            debug_error("usage: module load <name> <hunk-or-binary-file> [mapfile]");
            return 0;
        }
        if (!module_load(argv[2], argv[3])) {
            return 0;
        }
        if (argc >= 5 && module_loadMap(argv[2], argv[4]) < 0) {
            return 0;
        }
        if (!module_locate(argv[2], 0, 0)) {
            debug_printf("module: run 'module locate %s' once the program is in memory", argv[2]);
        }
        return 1;
    }
    if (strcmp(sub, "watch") == 0) {
        if (argc < 4) {
            debug_error("usage: module watch <name> <hunk-or-binary-file> [mapfile]");
            return 0;
        }
        return module_watch(argv[2], argv[3], argc >= 5 ? argv[4] : NULL);
    }
    if (strcmp(sub, "range") == 0) {
        /* module range <name> <start> <length> [offset] [mapfile] */
        uint32_t len = 0, offset = 0;
        if (argc < 5 || !console_cmd_module_parseAddr(argv[4], &len)) {
            debug_error("usage: module range <name> <start|symbol|[symbol]> <length> [offset] [mapfile]");
            return 0;
        }
        const char *map = NULL;
        if (argc >= 6) {
            if (console_cmd_module_parseAddr(argv[5], &offset)) {
                map = argc >= 7 ? argv[6] : NULL;
            } else {
                map = argv[5];
            }
        }
        if (!module_defineRange(argv[2], argv[3], len, offset)) {
            return 0;
        }
        return !map || module_loadMap(argv[2], map) >= 0;
    }
    if (strcmp(sub, "map") == 0) {
        if (argc < 4) {
            debug_error("usage: module map <name> <mapfile>");
            return 0;
        }
        return module_loadMap(argv[2], argv[3]) >= 0;
    }
    if (strcmp(sub, "locate") == 0) {
        if (argc < 3) {
            debug_error("usage: module locate <name> [start end]");
            return 0;
        }
        uint32_t start = 0, end = 0;
        if (argc >= 5 && (!console_cmd_module_parseAddr(argv[3], &start) ||
                          !console_cmd_module_parseAddr(argv[4], &end))) {
            debug_error("usage: module locate <name> [start end]");
            return 0;
        }
        return module_locate(argv[2], start, end);
    }
    if (strcmp(sub, "base") == 0) {
        uint32_t addr = 0;
        if (argc < 4 || !console_cmd_module_parseAddr(argv[3], &addr)) {
            debug_error("usage: module base <name> <addr> [hunk]");
            return 0;
        }
        int hunk = argc >= 5 ? atoi(argv[4]) : 0;
        return module_setBase(argv[2], hunk, addr);
    }
    if (strcmp(sub, "unload") == 0) {
        if (argc < 3) {
            debug_error("usage: module unload <name|all>");
            return 0;
        }
        if (strcmp(argv[2], "all") == 0) {
            module_unloadAll();
            debug_printf("module: all unloaded");
            return 1;
        }
        return module_unload(argv[2]);
    }
    if (strcmp(sub, "sym") == 0 || strcmp(sub, "symbols") == 0) {
        console_cmd_module_symList_t st = { 0, 200 };
        module_forEachSymbol(argc >= 3 ? argv[2] : NULL, console_cmd_module_printSym, &st);
        if (st.shown == 0) {
            debug_printf("module: no matching symbols in located modules");
        } else if (st.shown >= st.limit) {
            debug_printf("module: first %d shown; narrow with a filter", st.limit);
        }
        return 1;
    }
    if (strcmp(sub, "where") == 0) {
        uint32_t addr = 0;
        if (argc < 3 || !console_cmd_module_parseAddr(argv[2], &addr)) {
            debug_error("usage: module where <addr>");
            return 0;
        }
        char desc[160];
        if (module_describeAddr(addr, desc, (int)sizeof(desc))) {
            debug_printf("$%06X = %s", (unsigned)addr, desc);
        } else {
            debug_printf("$%06X is not inside a located module", (unsigned)addr);
        }
        return 1;
    }
    if (strcmp(sub, "addr") == 0) {
        uint32_t addr = 0;
        if (argc < 3 || !module_resolve(argv[2], &addr)) {
            debug_error("module: '%s' not found in located modules", argc >= 3 ? argv[2] : "");
            return 0;
        }
        debug_printf("%s = $%06X", argv[2], (unsigned)addr);
        return 1;
    }
    debug_error("usage: module [list|load|watch|range|map|locate|base|unload|sym|where|addr] ...");
    return 0;
}

/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * Modified November 2026 by Mark Green (github.com/Bippym/engine9000-public):
 *   module, history, seek, rewind, stats and looptime commands registered; quoted arguments.
 *
 * See COPYING for license details
 */

#include <errno.h>

#include "context_menu.h"
#include "version.h"
#include "console_cmd.h"
#include "console_cmd_internal.h"
#include "amiga_hw_names_ui.h"
#include "amiga_sprites_ui.h"
#include "amiga_planes_ui.h"
#include "amiga_system_ui.h"
#include "debugger.h"
#include "alloc.h"
#include "libretro_host.h"
#include "machine.h"
#include "ui.h"
#include "video_export.h"

typedef struct console_cmd_entry {
    const char *name;
    const char *shortcut;
    const char *usage;
    const char *help;
    console_cmd_handler_t handler;
    console_cmd_complete_t complete;
} console_cmd_entry_t;

static int console_cmd_help(int argc, char **argv);
static int console_cmd_version(int argc, char **argv);

static const console_cmd_entry_t console_cmd_entries[] = {
    { "help",  "h", "help [command]", "Show available commands or detailed help.", console_cmd_help, NULL },
    { "version", NULL, "version", "Which build this is: the version, the commit (-dirty: built with uncommitted changes), the build date, and the loaded core's version.", console_cmd_version, NULL },
    { "base",  NULL, "base [text|data|bss] [addr|clear]", "Set or show section base addresses (subtracted from addresses passed to toolchain tools).", console_cmd_base_command, NULL },
    { "break", "b", "break <addr|symbol|file:line>", "Set a breakpoint at an address, symbol, or file:line.", console_cmd_break_command, console_cmd_break_complete },    
    { "cls",  NULL, "cls", "Clear the console output.", console_cmd_cls_command, NULL },    
    { "coreopt", NULL, "coreopt\ncoreopt all [text]\ncoreopt <key>\ncoreopt <key> <value|default>", "The running core's options: those changed from their defaults, all of them (only keys containing text), one with its values, or set one. A new value goes to the core at once and most apply on the next frame (Amiga: sound, video, CPU speed and compatibility, blitter, crop; machine, memory, CPU model and ROM options wait for a restart). Not saved: Settings > Core Options saves.", console_cmd_coreopt_command, NULL },
    { "pad", NULL, "pad\npad test [on|off]\npad port [automatic|joystick|cd32pad|mouse]", "The game pad: which one is open, the port it drives (Amiga: the joystick port and what the game sees there) and what each button sends. test prints each press as you make it. port (Amiga) sets what the joystick port is, at once and saved for this game: cd32pad gives A Red, B Blue, X Green, Y Yellow, LB/RB Rewind/Fast-forward, Menu Play.", console_cmd_pad_command, NULL },
    { "continue", "c", "continue", "Continue execution and defocus the prompt.", console_cmd_continue_command, NULL },
    { "diff", NULL, "diff <fromFrame> <toFrame> [size=8|16|32]", "Show RAM addresses that differ between two recorded frames.", console_cmd_diff_command, NULL },    
    { "loop", NULL, "loop <from> <to>\nloop\nloop clear", "Loop between two recorded frame numbers (decimal).", console_cmd_loop_command, NULL },
    { "print", "p", "print <expr> [size=8|16|32]\nprint addr <expr>", "Print an expression using DWARF + symbol info. Use size=8|16|32 to force a memory read size, or 'print addr <expr>' to show the resolved runtime address.", console_cmd_print_command, console_cmd_print_complete },   
    { "protect", NULL, "protect\nprotect clear\nprotect del <addr> [size=8|16|32]\nprotect <addr> block [size=8|16|32]\nprotect <addr> set=0x...|$... [size=8|16|32]", "Protect addresses by blocking writes or forcing a value (core-side).", console_cmd_protect_command, NULL },    
    { "next", "n", "next", "Step over the next line.", console_cmd_next_command, NULL },    
    { "finish", "f", "finish", "Step out of the current function.", console_cmd_finish_command, NULL },
    { "step", "s", "step", "Step to next source line.", console_cmd_step_command, NULL },
    { "stepi", "i", "stepi", "Step one instruction.", console_cmd_stepi_command, NULL },
    { "history", NULL, "history\nhistory on|off|clear\nhistory replay on|off", "Rolling state history (time travel): range, size, on/off; replay on/off sets whether inputs are replayed after a seek.", console_cmd_history_command, NULL },
    { "seek", NULL, "seek <frame>", "Pause and restore a recorded frame; running on replays the inputs that followed it.", console_cmd_history_seekCommand, NULL },
    { "rewind", NULL, "rewind <frames>", "Go back that many frames (see seek).", console_cmd_history_seekCommand, NULL },
    { "speed", NULL, "speed\nspeed <factor>","Playback speed: 1 = real time, 0.25 = quarter speed, 2 = double (0.05 to 8). Sound is muted away from 1x.", console_cmd_history_speedCommand, NULL },
    { "autostep", NULL, "autostep\nautostep <rate> [line|instr|over]\nautostep off", "Step by itself at <rate> steps a second (default source lines; code without source runs through), updating the code, registers and memory each step. Seek back first to watch a recorded run replay. Breakpoints, watchpoints and Continue stop it.", console_cmd_history_autostepCommand, NULL },
    { "video", NULL, "video\nvideo export <from> <to> [<file|folder>] [scale=N]\nvideo export <from>-<to> [<file|folder>]\nvideo export loop [<file|folder>]\nvideo record on [<file|folder>] [scale=N]\nvideo record off\nvideo record\nvideo ffmpeg [<path>|auto]", "Export recorded frames from the time-travel history: they are replayed (sound muted, the window waits) and written exactly, every frame with its sound, then e9k goes back to the frame it was on. The file type picks the output: .mp4 .mkv .mov .webm (H.264 or VP9 with AAC/Opus sound) and .gif need ffmpeg (on the PATH, beside e9k-debugger, $E9K_FFMPEG or video ffmpeg <path>, saved in the settings; video ffmpeg auto forgets it); .wav is the sound only; a folder gets frame_000000.png... and audio.wav, no ffmpeg needed. loop takes the stats chart's loop range; with no file a save dialog opens. video files repeat each pixel a whole number of times so none is lost (an Amiga frame's lines are doubled), times scale (1-8; default: the smallest giving 540 lines or more), then the width follows the core's aspect. video record on records live from now on: every emulated frame with its sound (paused: nothing; warp or slow motion: still one video frame each), encoded on a writer thread (x264 veryfast) so the game does not wait; with no file it goes to a videos folder beside the saves folder as <game>-<date>-<time>.mp4 (a folder of PNGs without ffmpeg). video record off finishes the file; video record shows how far it is. If the writer falls behind, the picture before is held (and counted). With no arguments: the ffmpeg found and the frames in the history.", console_cmd_video_command, NULL },
    { "stats", NULL, "stats\nstats on|off|clear|window|pause|record\nstats glass [on|off|10-90]\nstats span <seconds|all>\nstats keep <seconds>\nstats episodes [n]\nstats profile <#>\nstats slowdowns\nstats export <file.csv>\nstats report <file> [shots=N] [profile=N] [blits=N] [calls=N]\nstats markers [prefix|all]\nstats blits <frame|from-to|#ep> [all]\nstats phases [add <loc> [name]|del <name|loc>|name <id> [text]|clear]\nstats waterfall <frame|from-to|#ep> [start=<marker>]\nstats calls <frame|from-to|#ep> [diff] [flat] [depth=N] [min=PCT]","Per-frame statistics (bus use by owner, game frame rate) in a chart window. span sets the chart's time span (default 10 s; the wheel zooms, Shift+wheel pans); keep sets how much is kept (clears it; reports the memory used); pause stops recording; record starts a fresh recording (clears the statistics and the history); glass makes the window see-through while it sits over the game picture (opaque under the mouse; the number is how much of the picture shows through, default 60). Click a legend entry to show or hide it, click the chart to seek. episodes lists the slowdowns (game slower than usual) and how bus use differed from the frames around them; profile replays one from the history with the profiler on and lists the busiest functions; export writes every frame to a CSV file; report writes the whole log as an HTML page and JSON (summary, chart, each episode with its table, a picture of its slowest frame for the worst shots=10 and a profile for the worst profile=5, blits and time per routine for the worst blits=10 / calls=5); markers puts the game's debug text on the chart (only lines starting with the prefix when one is set). blits lists every blit of a game frame (who started it, size, channels, minterm, DMA cycles, repeats); phases sets phase markers (the game's writes to $DFF1FE always count, plus PCs); waterfall cuts the frame's longest loop pass into phases on the raster; calls gives the time in each routine (inclusive, self, calls, call tree; diff against a normal frame) and opens the FRAME CALLS window. A frame is <frame> (the game frame shown at or after it), <from>-<to>, or #<n> (episode n's slowest game frame).", console_cmd_stats_command, NULL },
    { "layout", NULL, "layout\nlayout reset\nlayout show|hide <id>\nlayout float|dock <id>\nlayout set <text>", "Main window panel layout: prints it and the panel ids; reset, show, hide, float (own window) or dock a panel, or set the layout text (see e9ui_dock.h). Panels can also be dragged by their titlebar or tab; right-click anywhere for the menu (View lists every panel and tool window).", ui_layoutCommand, NULL },
    { "menu", NULL, "menu [x y]\nmenu run <x> <y> <Item/Sub item/...>", "The right-click menu: lists what it holds when opened at x,y (window pixels; without them, no panel under it), or runs an item by its labels, e.g. menu run 0 0 View/Stack/Hide.", context_menu_command, NULL },
    { "hwnames", NULL, "hwnames\nhwnames on|off\nhwnames <instruction>", "Amiga hardware register names in the disassembly views (off by default; saved): custom chip and CIA addresses are named in colour after the instruction, with what a write does when the value is known (move.w #$0f00,$dff180 -> COLOR00 = red). Hover a note for the register's description and value decode. With an instruction, names the register in it.", amiga_hw_names_ui_command, NULL },
    { "font", NULL, "font\nfont list\nfont ui|code <name|file> [size]\nfont ui|code <size>\nfont reset", "The fonts and sizes (10-24, 16 by default) of the interface (ui) and of code: source, disassembly, memory, registers, stack, console. list names the bundled and installed fonts; a .ttf/.otf file is given with its full path. Code needs a monospaced font. Applied at once and saved; also Settings > Fonts.", console_cmd_font_command, NULL },
    { "srcpanes", NULL, "srcpanes\nsrcpanes 1|2", "The SOURCE panel: two code panes side by side (2, the default) or one with all the width (1: the left pane; the right one keeps its place for when you switch back). Saved. Also on the right-click menu over the SOURCE panel.", ui_sourcePanesCommand, NULL },
    { "sprites", NULL, "sprites [on|off] | sprites zoom fit|1|2|4|8 | sprites pause|live | sprites hide|show|solo <0-7> | sprites all", "Open or close the Amiga SPRITES window: every hardware sprite each frame shows, with its control words, colours and where they came from (DMA, copper, CPU); attached pairs show each half and the pair. zoom sets the pictures' size (also the header buttons, Ctrl+wheel); double-click a card for the detail view, right-click to save it as a PNG. pause holds the window's frame; hide/show/solo turn channels off and on in the picture (all: every one).", amiga_sprites_ui_command, NULL },
    { "system", NULL, "system [on|off] | system info | system tab machine|memory|tasks|libs|interrupts | system region <addr> | system track on|off | system break on|off | system reset", "Open or close the Amiga SYSTEM window: the machine (model, CPU, chipset, Kickstart, RAM, memory map), exec's memory regions with a map of what uses each, tasks, libraries and interrupts. It says whether the OS is still running; after a game takes over it shows exec as it last was and what the hardware uses. info prints a summary; region opens the memory map of the region holding an address; track follows the OS from now on (to catch the takeover), break pauses when the OS stops running; reset forgets the takeover.", amiga_system_ui_command, NULL },
    { "planes", NULL, "planes [on|off] | planes zoom fit|1|2 | planes pause|live | planes outline on|off | planes tab bitplanes|blits | planes bycaller on|off | planes hide|show|solo <1-8> | planes all", "Open or close the Amiga PLANES window. Bitplanes: the display registers decoded and each plane's picture as the last frame fetched it, with pointer, modulo and the lines where the pointer jumped; outline draws the display window and fetched area on the picture; hide/show/solo turn planes off and on (all: every one). Blits: the blits that showed in the frame grouped by caller (needs the Blitter Visualiser); bycaller colours the visualiser's areas by caller.", amiga_planes_ui_command, NULL },
    { "libnames", NULL, "libnames\nlibnames on|off\nlibnames inline on|off\nlibnames fd <dir>\nlibnames <instruction>", "AmigaOS library calls in the disassembly views (off by default; saved): jsr (a6,-$00c6) with a6 holding exec is named exec AllocMem(byteSize=#$400, requirements=#MEMF_CHIP), each argument as the lines before set it (immediates with MEMF_, MODE_, SHARED_LOCK, OFFSET_, SIGBREAKF_ names, strings, the register or memory it came from; byteSize/d0 when nothing is known). inline on also writes the name into the instruction: jsr (a6,AllocMem). Which library a register holds comes from the lines before (move.l 4.w,a6; lea dosname,a1 + OpenLibrary + move.l d0,a6), from memory (move.l _GfxBase,a6) or, at the PC, from the register; otherwise a6 calls show exec's name with a ?. Hover a note for the arguments (with their values at the PC). fd <dir> reads .fd files (more libraries, newer versions). With an instruction, names the call in it.", amiga_hw_names_ui_libCommand, NULL },
    { "looptime", NULL, "looptime", "Main loop timing over the last second: emulated frames per real second, passes, time per phase (events, emulation, remote, UI drawing, present/vsync, extra windows), audio queue underruns and overflows.", console_cmd_looptime_command, NULL },
    { "module", NULL, "module list\nmodule load <name> <hunk-or-binary> [mapfile]\nmodule watch <name> <hunk-or-binary> [mapfile]\nmodule range <name> <start|symbol|[symbol]> <length> [offset] [mapfile]\nmodule map <name> <mapfile>\nmodule locate <name> [start end]\nmodule base <name> <addr> [hunk]\nmodule sym [filter]\nmodule where <addr>\nmodule addr <symbol>\nmodule unload <name|all>", "Load a program file and its symbols, find it in memory, and use its symbol names wherever it was loaded. watch keeps finding it (until it loads, and when it moves); range names an address range with no file, such as a ROM copy (name+$offset). Maps: vlink -M output or OFFSET NAME lines.", console_cmd_module_command, NULL },
    { "symbols", "y", "symbols export <path>\nsymbols load <path>\nsymbols save\nsymbols list\nsymbols show <symbol>\nsymbols lookup <addr>\nsymbols add <symbol> <addr> <function|variable|unknown>\nsymbols delete <symbol>\nsymbols reset", "Export, load, and edit text-map symbols.", console_cmd_symbols_command, NULL },
    { "train", NULL, "train <from> <to> [size=8|16|32]\ntrain ignore\ntrain clear", "Train by breaking on a value transition (from/to accept decimal or 0x... or $...).", console_cmd_train_command, NULL },    
    { "transition", NULL, "transition <slide|explode|doom|flip|rbar|random|cycle|none>", "Set the transition mode for startup and fullscreen.", console_cmd_transition_command, console_cmd_transition_complete },
    { "watch", "wa", NULL, "Set or list watchpoints.", console_cmd_watch_command, NULL },    
    { "write", NULL, "write <dest> <value>", "Write a hex value to an address or symbol.", console_cmd_write_command, console_cmd_write_complete },

};

static const size_t console_cmd_entryCount = sizeof(console_cmd_entries) / sizeof(console_cmd_entries[0]);

typedef struct console_completion {
    char **items;
    int count;
    int cap;
} console_completion_t;

static void
console_cmd_completionAdd(console_completion_t *list, const char *s)
{
    if (!list || !s || !*s) {
        return;
    }
    if (list->count >= list->cap) {
        int next = list->cap ? list->cap * 2 : 32;
        char **tmp = (char**)alloc_realloc(list->items, (size_t)next * sizeof(char*));
        if (!tmp) {
            return;
        }
        list->items = tmp;
        list->cap = next;
    }
    size_t len = strlen(s);
    char *dup = (char*)alloc_alloc(len + 1);
    if (!dup) {
        return;
    }
    memcpy(dup, s, len + 1);
    list->items[list->count++] = dup;
}

static int
console_cmd_tokenize(char *buf, char **argv, int cap)
{
    int argc = 0;
    char *p = buf;
    while (p && *p) {
        while (*p && isspace((unsigned char)*p)) {
            ++p;
        }
        if (!*p) {
            break;
        }
        if (*p == '"') {
            /* "a quoted argument" (paths with spaces), quotes dropped */
            ++p;
            if (argc < cap) {
                argv[argc++] = p;
            }
            while (*p && *p != '"') {
                ++p;
            }
            if (*p) {
                *p++ = '\0';
            }
            continue;
        }
        if (argc < cap) {
            argv[argc++] = p;
        }
        while (*p && !isspace((unsigned char)*p)) {
            ++p;
        }
        if (*p) {
            *p++ = '\0';
        }
    }
    return argc;
}

static const console_cmd_entry_t *
console_cmd_find(const char *name)
{
    if (!name || !*name) {
        return NULL;
    }
    for (size_t i = 0; i < console_cmd_entryCount; ++i) {
        const console_cmd_entry_t *cmd = &console_cmd_entries[i];
        if ((cmd->name && strcasecmp(cmd->name, name) == 0) ||
            (cmd->shortcut && strcasecmp(cmd->shortcut, name) == 0)) {
            return cmd;
        }
    }
    return NULL;
}

int
console_cmd_parseHex(const char *s, uint32_t *out)
{
    if (!s || !*s || !out) {
        return 0;
    }
    const char *p = s;
    if (*p == '$') {
        p += 1;
    } else if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
    }
    if (!*p) {
        return 0;
    }
    for (const char *q = p; *q; ++q) {
        if (!isxdigit((unsigned char)*q)) {
            return 0;
        }
    }
    errno = 0;
    unsigned long v = strtoul(p, NULL, 16);
    if (errno != 0) {
        return 0;
    }
    *out = (uint32_t)(v & 0x00ffffffu);
    return 1;
}

int
console_cmd_parseHexStrict(const char *s, uint64_t *out, int *outDigits)
{
    if (out) {
        *out = 0;
    }
    if (outDigits) {
        *outDigits = 0;
    }
    if (!s || !*s || !out || !outDigits) {
        return 0;
    }
    const char *p = s;
    const char *digitsStart = NULL;
    if (*p == '$') {
        p += 1;
    } else if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
    } else {
        return 0;
    }
    if (!*p) {
        return 0;
    }
    digitsStart = p;
    int digits = 0;
    while (*p) {
        if (!isxdigit((unsigned char)*p)) {
            return 0;
        }
        ++digits;
        ++p;
    }
    errno = 0;
    unsigned long long v = strtoull(digitsStart, NULL, 16);
    if (errno != 0) {
        return 0;
    }
    *out = (uint64_t)v;
    *outDigits = digits;
    return 1;
}

int
console_cmd_parseU32Strict(const char *s, uint32_t *out)
{
    if (out) {
        *out = 0;
    }
    uint64_t v = 0;
    int digits = 0;
    if (!console_cmd_parseHexStrict(s, &v, &digits)) {
        return 0;
    }
    if (v > 0xffffffffULL) {
        return 0;
    }
    if (out) {
        *out = (uint32_t)v;
    }
    return 1;
}

int
console_cmd_parseU32Auto(const char *s, uint32_t *out)
{
    if (out) {
        *out = 0;
    }
    if (!s || !*s || !out) {
        return 0;
    }
    if (s[0] == '-') {
        return 0;
    }
    errno = 0;
    char *end = NULL;
    const char *p = s;
    int base = 0;
    if (*p == '$') {
        p += 1;
        base = 16;
    }
    unsigned long long v = strtoull(p, &end, base);
    if (errno != 0 || !end || end == p || *end != '\0') {
        return 0;
    }
    if (v > 0xffffffffULL) {
        return 0;
    }
    *out = (uint32_t)v;
    return 1;
}

int
console_cmd_parseU64Dec(const char *s, uint64_t *out)
{
    if (out) {
        *out = 0;
    }
    if (!s || !*s || !out) {
        return 0;
    }
    for (const char *p = s; *p; ++p) {
        if (*p < '0' || *p > '9') {
            return 0;
        }
    }
    errno = 0;
    unsigned long long v = strtoull(s, NULL, 10);
    if (errno != 0) {
        return 0;
    }
    *out = (uint64_t)v;
    return 1;
}

int
console_cmd_parseSizeBitsOpt(const char *tok, uint32_t *out_size_bits)
{
    if (!tok || !out_size_bits) {
        return 0;
    }
    if (strncasecmp(tok, "size=", 5) != 0) {
        return 0;
    }
    int sz = atoi(tok + 5);
    if (sz != 8 && sz != 16 && sz != 32) {
        return -1;
    }
    *out_size_bits = (uint32_t)sz;
    return 1;
}

static int
console_cmd_help(int argc, char **argv)
{
    if (argc < 2) {
        debug_printf("Commands:\n");
        for (size_t i = 0; i < console_cmd_entryCount; ++i) {
            const console_cmd_entry_t *cmd = &console_cmd_entries[i];
            const char *usage = cmd->usage;
            if (cmd->name && strcmp(cmd->name, "watch") == 0) {
                usage = console_cmd_watch_usage();
            }
            if (cmd->shortcut) {
                debug_printf("  %s (%s)\n", cmd->name, cmd->shortcut, usage);
            } else {
                debug_printf("  %s\n", cmd->name, usage);
            }
        }
        return 1;
    }
    const console_cmd_entry_t *cmd = console_cmd_find(argv[1]);
    if (!cmd) {
        debug_error("help: unknown command '%s'", argv[1]);
        return 0;
    }
    {
        const char *usage = cmd->usage;
        if (cmd->name && strcmp(cmd->name, "watch") == 0) {
            usage = console_cmd_watch_usage();
        }
        debug_printf("\n%s\n\n%s\n", cmd->help, usage ? usage : "");
    }
    return 1;
}

static int
console_cmd_completeCommands(const char *prefix, char ***out_list, int *out_count)
{
    if (out_list) {
        *out_list = NULL;
    }
    if (out_count) {
        *out_count = 0;
    }
    if (!out_list || !out_count) {
        return 0;
    }
    console_completion_t list = {0};
    for (size_t i = 0; i < console_cmd_entryCount; ++i) {
        const console_cmd_entry_t *cmd = &console_cmd_entries[i];
        if (!cmd->name) {
            continue;
        }
        if (prefix && *prefix && strncmp(cmd->name, prefix, strlen(prefix)) != 0) {
            continue;
        }
        console_cmd_completionAdd(&list, cmd->name);
        if (cmd->shortcut) {
            if (!prefix || !*prefix || strncmp(cmd->shortcut, prefix, strlen(prefix)) == 0) {
                console_cmd_completionAdd(&list, cmd->shortcut);
            }
        }
    }
    if (list.count == 0) {
        alloc_free(list.items);
        return 0;
    }
    *out_list = list.items;
    *out_count = list.count;
    return 1;
}

int
console_cmd_complete(const char *line, int cursor, char ***out_list, int *out_count, int *out_prefix_pos)
{
    if (out_list) {
        *out_list = NULL;
    }
    if (out_count) {
        *out_count = 0;
    }
    if (out_prefix_pos) {
        *out_prefix_pos = 0;
    }
    if (!line || !out_list || !out_count || !out_prefix_pos) {
        return 0;
    }
    int len = (int)strlen(line);
    if (cursor < 0) {
        cursor = 0;
    }
    if (cursor > len) {
        cursor = len;
    }
    int token_start = cursor;
    while (token_start > 0 && !isspace((unsigned char)line[token_start - 1])) {
        token_start--;
    }
    int token_len = cursor - token_start;
    int cmd_start = 0;
    while (cmd_start < len && isspace((unsigned char)line[cmd_start])) {
        cmd_start++;
    }
    int cmd_end = cmd_start;
    while (cmd_end < len && !isspace((unsigned char)line[cmd_end])) {
        cmd_end++;
    }
    if (cursor <= cmd_end) {
        *out_prefix_pos = token_start;
        char prefix[256];
        if (token_len >= (int)sizeof(prefix)) {
            token_len = (int)sizeof(prefix) - 1;
        }
        memcpy(prefix, line + token_start, (size_t)token_len);
        prefix[token_len] = '\0';
        return console_cmd_completeCommands(prefix, out_list, out_count);
    }
    char cmd_buf[64];
    int cmd_len = cmd_end - cmd_start;
    if (cmd_len <= 0 || cmd_len >= (int)sizeof(cmd_buf)) {
        return 0;
    }
    memcpy(cmd_buf, line + cmd_start, (size_t)cmd_len);
    cmd_buf[cmd_len] = '\0';
    const console_cmd_entry_t *cmd = console_cmd_find(cmd_buf);
    if (!cmd || !cmd->complete) {
        return 0;
    }
    *out_prefix_pos = token_start;
    char prefix[256];
    if (token_len >= (int)sizeof(prefix)) {
        token_len = (int)sizeof(prefix) - 1;
    }
    memcpy(prefix, line + token_start, (size_t)token_len);
    prefix[token_len] = '\0';
    return cmd->complete(prefix, out_list, out_count);
}

void
console_cmd_freeCompletions(char **list, int count)
{
    if (!list || count <= 0) {
        return;
    }
    for (int i = 0; i < count; ++i) {
        alloc_free(list[i]);
    }
    alloc_free(list);
}

void
console_cmd_sendLine(const char *s)
{
    if (!s) {
        return;
    }
    char buf[1024];
    strncpy(buf, s, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    char *argv[16];
    int argc = console_cmd_tokenize(buf, argv, (int)(sizeof(argv) / sizeof(argv[0])));
    if (argc <= 0) {
        return;
    }
    const console_cmd_entry_t *cmd = console_cmd_find(argv[0]);
    if (!cmd) {
        debug_error("console: unknown command '%s'", argv[0]);
        return;
    }
    if (video_export_isBusy() && strcmp(argv[0], "video") != 0 && strcmp(argv[0], "help") != 0 &&
        strcmp(argv[0], "version") != 0) {
        /* the export job owns the machine until it ends */
        debug_error("console: a video export is running (video export cancel, or Esc)");
        return;
    }
    cmd->handler(argc, argv);
}

void
console_cmd_sendInterrupt(void)
{
    if (libretro_host_debugPause()) {
        machine_setRunning(&debugger.machine, 0);
        debugger_clearFrameStep();
        return;
    }
    debug_error("console: interrupt failed");
}

static int
console_cmd_version(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    debug_printf("%s", version_full());
    char core[160];
    if (libretro_host_getCoreVersion(core, sizeof(core))) {
        debug_printf("core: %s (%s)", core, libretro_host_getCorePath());
    } else {
        debug_printf("core: none loaded");
    }
    return 1;
}

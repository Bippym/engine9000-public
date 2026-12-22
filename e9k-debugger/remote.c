/*
 * Remote control server for e9k-debugger.
 *
 * Single-client, line-based TCP server bound to 127.0.0.1. Requests are plain
 * text ("cmd arg arg..."), replies are one JSON object per line. Commands that
 * need emulated time to pass (wait, frames, press) are completed from
 * remote_poll() on later loop iterations, so the UI never blocks.
 *
 * Copyright © 2026 Mark Green
 * GNU General Public License version 2; see COPYING for license details.
 */

#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__)
/* macOS hides INADDR_LOOPBACK and other BSD names under plain _POSIX_C_SOURCE. */
#define _DARWIN_C_SOURCE
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdarg.h>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET remote_socket_t;
#define REMOTE_INVALID_SOCKET INVALID_SOCKET
#define remote_closeSocket closesocket
#else
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <sys/socket.h>
typedef int remote_socket_t;
#define REMOTE_INVALID_SOCKET (-1)
#define remote_closeSocket close
#endif

/* Linux: a send to a client that went away must not kill the debugger with SIGPIPE. */
#if defined(MSG_NOSIGNAL)
#define REMOTE_SEND_FLAGS MSG_NOSIGNAL
#else
#define REMOTE_SEND_FLAGS 0
#endif

#include <SDL.h>
#include <SDL_image.h>

#include "version.h"
#include "remote.h"
#include "breakpoints.h"
#include "console_cmd.h"
#include "debug.h"
#include "debugger.h"
#include "libretro.h"
#include "libretro_host.h"
#include "machine.h"
#include "module.h"
#include "amiga_hw_names.h"
#include "amiga_hw_names_ui.h"
#include "amiga_lvo.h"
#include "runtime.h"
#include "state_buffer.h"
#include "step_player.h"
#include "ui.h"
#include "input_journal.h"
#include "time_travel.h"
#include "frame_stats_ui.h"
#include "video_export.h"
#include "video_export_ui.h"
#include "video_record.h"
#include "video_writer.h"
#include "frame_stats.h"
#include "frame_stats_episodes.h"
#include "frame_stats_profile.h"
#include "frame_stats_blits.h"
#include "frame_stats_phases.h"
#include "frame_stats_calls.h"
#include "amiga_timing.h"
#include "console_cmd.h"
#include "frame_stats_report.h"
#include "amiga_logger.h"
#include "target.h"
#include "analyse.h"
#include "smoke_test.h"

/* console_cmd_module.c */
int
console_cmd_module_command(int argc, char **argv);
#include "addr2line.h"
#include "print_eval.h"
#include "strutil.h"
#include "profile.h"
#if E9K_ENABLE_AMIGA
#include "amiga_custom_regs.h"
#include "amiga_custom_ui.h"
#include "libretro_host_amiga_audio.h"
#include "libretro_host_amiga_sprites.h"
#include "libretro_host_amiga_planes.h"
#include "libretro_host_amiga_system.h"
#include "amiga_blittervis.h"
#endif

#define REMOTE_LOG_CAP        4096u
#define REMOTE_RECV_CAP       (64u * 1024u)
#define REMOTE_MAX_READ       (64u * 1024u)
#define REMOTE_DEFAULT_WAIT_MS 10000u
#define REMOTE_MAX_PROCESSORS 8
#define REMOTE_MAX_REGS       64

typedef enum {
    REMOTE_PENDING_NONE = 0,
    REMOTE_PENDING_WAIT,     /* until the core is paused */
    REMOTE_PENDING_FRAMES,   /* until frameCounter reaches target (or a break) */
    REMOTE_PENDING_PRESS,    /* hold a button until frameCounter reaches target */
    REMOTE_PENDING_RUN       /* "run": until an exception, breakpoint, location, text, frame count or timeout */
} remote_pending_kind_t;

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} remote_str_t;

typedef struct {
    int isError;
    char *text;
} remote_log_line_t;

static struct {
    int active;
    int port;
    int wsaStarted;
    remote_socket_t listenSock;
    remote_socket_t clientSock;
    char recvBuf[REMOTE_RECV_CAP];
    size_t recvLen;

    remote_log_line_t log[REMOTE_LOG_CAP];
    uint64_t logSeq;        /* sequence number of the next line to be added */
    uint64_t logReadSeq;    /* next line the client has not read via "log" */

    remote_pending_kind_t pending;
    uint64_t pendingLogStart;
    uint32_t pendingDeadline;
    uint64_t pendingTargetFrame;
    unsigned pendingPort;
    unsigned pendingButton;
    int pendingInput;        /* REMOTE_INPUT_*: what PRESS is holding */
} remote;

enum {
    REMOTE_INPUT_JOYPAD = 0,
    REMOTE_INPUT_MOUSE,
    REMOTE_INPUT_KEY,
    REMOTE_INPUT_MOTION
};

static unsigned
remote_mousePort(void)
{
    if (target && target->mousePort >= 0) {
        return (unsigned)target->mousePort;
    }
    return libretro_host_getMousePort();
}

static void
remote_applyInput(int input, unsigned port, unsigned id, int pressed, int dx, int dy)
{
    switch (input) {
    case REMOTE_INPUT_MOUSE:
        libretro_host_setMouseButton(port, id, pressed);
        break;
    case REMOTE_INPUT_KEY:
        libretro_host_sendKeyEvent(id, (pressed && id < 128) ? id : 0, 0, pressed);
        break;
    case REMOTE_INPUT_MOTION:
        libretro_host_addMouseMotion(port, dx, dy);
        break;
    default:
        libretro_host_setJoypadState(port, id, pressed);
        break;
    }
}

/* Inputs are journalled for time travel by libretro_host (input_journal.c). */
static void
remote_setHeldEx(int input, unsigned port, unsigned id, int pressed, int dx, int dy)
{
    remote_applyInput(input, port, id, pressed, dx, dy);
}

static void
remote_setHeld(int input, unsigned port, unsigned id, int pressed)
{
    remote_applyInput(input, port, id, pressed, 0, 0);
}

/* ------------------------------------------------------------------------ */
/* String building                                                          */
/* ------------------------------------------------------------------------ */

static void
remote_strReserve(remote_str_t *s, size_t extra)
{
    if (s->len + extra + 1 <= s->cap) {
        return;
    }
    size_t cap = s->cap ? s->cap : 256;
    while (cap < s->len + extra + 1) {
        cap *= 2;
    }
    char *next = (char *)realloc(s->buf, cap);
    if (!next) {
        return;
    }
    s->buf = next;
    s->cap = cap;
}

static void
remote_strAppendN(remote_str_t *s, const char *text, size_t n)
{
    remote_strReserve(s, n);
    if (s->len + n + 1 > s->cap) {
        return;
    }
    memcpy(s->buf + s->len, text, n);
    s->len += n;
    s->buf[s->len] = '\0';
}

static void
remote_strAppend(remote_str_t *s, const char *text)
{
    remote_strAppendN(s, text, strlen(text));
}

static void
remote_strAppendf(remote_str_t *s, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) {
        return;
    }
    if ((size_t)n < sizeof(tmp)) {
        remote_strAppendN(s, tmp, (size_t)n);
        return;
    }
    char *big = (char *)malloc((size_t)n + 1);
    if (!big) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    remote_strAppendN(s, big, (size_t)n);
    free(big);
}

static void
remote_strAppendJsonString(remote_str_t *s, const char *text)
{
    remote_strAppend(s, "\"");
    for (const unsigned char *p = (const unsigned char *)(text ? text : ""); *p; ++p) {
        switch (*p) {
        case '"':  remote_strAppend(s, "\\\""); break;
        case '\\': remote_strAppend(s, "\\\\"); break;
        case '\n': remote_strAppend(s, "\\n"); break;
        case '\r': remote_strAppend(s, "\\r"); break;
        case '\t': remote_strAppend(s, "\\t"); break;
        default:
            if (*p < 0x20) {
                remote_strAppendf(s, "\\u%04x", (unsigned)*p);
            } else {
                remote_strAppendN(s, (const char *)p, 1);
            }
            break;
        }
    }
    remote_strAppend(s, "\"");
}

/* ------------------------------------------------------------------------ */
/* Console output log                                                       */
/* ------------------------------------------------------------------------ */

void
remote_onDebugOutput(int isError, const char *text)
{
    if (!remote.active || !text) {
        return;
    }
    size_t len = strlen(text);
    while (len > 0 && (text[len - 1] == '\n' || text[len - 1] == '\r')) {
        len--;
    }
    char *copy = (char *)malloc(len + 1);
    if (!copy) {
        return;
    }
    memcpy(copy, text, len);
    copy[len] = '\0';
    remote_log_line_t *slot = &remote.log[remote.logSeq % REMOTE_LOG_CAP];
    free(slot->text);
    slot->text = copy;
    slot->isError = isError;
    remote.logSeq++;
}

static uint64_t
remote_logOldestSeq(void)
{
    return remote.logSeq > REMOTE_LOG_CAP ? remote.logSeq - REMOTE_LOG_CAP : 0;
}

/* Appends ,"output":[...],"errors":[...] for lines in [fromSeq, logSeq). */
static void
remote_appendOutput(remote_str_t *s, uint64_t fromSeq)
{
    uint64_t oldest = remote_logOldestSeq();
    if (fromSeq < oldest) {
        fromSeq = oldest;
    }
    for (int pass = 0; pass < 2; ++pass) {
        remote_strAppend(s, pass == 0 ? ",\"output\":[" : ",\"errors\":[");
        int first = 1;
        for (uint64_t seq = fromSeq; seq < remote.logSeq; ++seq) {
            remote_log_line_t *line = &remote.log[seq % REMOTE_LOG_CAP];
            if (line->isError != pass || !line->text) {
                continue;
            }
            if (!first) {
                remote_strAppend(s, ",");
            }
            first = 0;
            remote_strAppendJsonString(s, line->text);
        }
        remote_strAppend(s, "]");
    }
}

/* ------------------------------------------------------------------------ */
/* Socket helpers                                                           */
/* ------------------------------------------------------------------------ */

static void
remote_setNonBlocking(remote_socket_t sock)
{
#if defined(_WIN32)
    u_long mode = 1;
    ioctlsocket(sock, FIONBIO, &mode);
#else
    int flags = fcntl(sock, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(sock, F_SETFL, flags | O_NONBLOCK);
    }
#endif
}

static int
remote_wouldBlock(void)
{
#if defined(_WIN32)
    int err = WSAGetLastError();
    return err == WSAEWOULDBLOCK;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
}

static void
remote_dropClient(void)
{
    if (remote.clientSock != REMOTE_INVALID_SOCKET) {
        remote_closeSocket(remote.clientSock);
    }
    remote.clientSock = REMOTE_INVALID_SOCKET;
    remote.recvLen = 0;
    if (remote.pending == REMOTE_PENDING_PRESS) {
        remote_setHeld(remote.pendingInput, remote.pendingPort, remote.pendingButton, 0);
    }
    remote.pending = REMOTE_PENDING_NONE;
}

static void
remote_sendAll(const char *data, size_t len)
{
    if (remote.clientSock == REMOTE_INVALID_SOCKET) {
        return;
    }
    size_t sent = 0;
    uint32_t start = SDL_GetTicks();
    while (sent < len) {
        int n = (int)send(remote.clientSock, data + sent, (int)(len - sent), REMOTE_SEND_FLAGS);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && remote_wouldBlock() && SDL_GetTicks() - start < 5000u) {
            SDL_Delay(1);
            continue;
        }
        remote_dropClient();
        return;
    }
}

static void
remote_sendReply(remote_str_t *s)
{
    remote_strAppend(s, "}\n");
    if (s->buf) {
        remote_sendAll(s->buf, s->len);
    }
    free(s->buf);
    s->buf = NULL;
    s->len = s->cap = 0;
}

static void
remote_replyError(const char *message)
{
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":false,\"error\":");
    remote_strAppendJsonString(&s, message);
    remote_sendReply(&s);
}

/* ------------------------------------------------------------------------ */
/* Parsing helpers                                                          */
/* ------------------------------------------------------------------------ */

static int
remote_tokenize(char *line, char **argv, int cap)
{
    int argc = 0;
    char *p = line;
    while (*p && argc < cap) {
        while (*p && isspace((unsigned char)*p)) {
            p++;
        }
        if (!*p) {
            break;
        }
        if (*p == '"') {
            p++;
            argv[argc++] = p;
            while (*p && *p != '"') {
                p++;
            }
        } else {
            argv[argc++] = p;
            while (*p && !isspace((unsigned char)*p)) {
                p++;
            }
        }
        if (*p) {
            *p++ = '\0';
        }
    }
    return argc;
}

static int
remote_parseU32(const char *text, uint32_t *out)
{
    if (!text || !*text) {
        return 0;
    }
    int base = 0;
    if (text[0] == '$') {
        text++;
        base = 16;
    }
    char *end = NULL;
    unsigned long long v = strtoull(text, &end, base);
    if (!end || *end != '\0' || v > 0xffffffffull) {
        return 0;
    }
    *out = (uint32_t)v;
    return 1;
}

static int
remote_parseAddr(const char *text, uint32_t *out)
{
    if (module_resolve(text, out)) {
        return 1;
    }
    return remote_parseU32(text, out);
}

static int
remote_parseButton(const char *name, unsigned *out)
{
    static const struct { const char *name; unsigned id; } map[] = {
        { "b", RETRO_DEVICE_ID_JOYPAD_B },         { "y", RETRO_DEVICE_ID_JOYPAD_Y },
        { "select", RETRO_DEVICE_ID_JOYPAD_SELECT }, { "start", RETRO_DEVICE_ID_JOYPAD_START },
        { "up", RETRO_DEVICE_ID_JOYPAD_UP },       { "down", RETRO_DEVICE_ID_JOYPAD_DOWN },
        { "left", RETRO_DEVICE_ID_JOYPAD_LEFT },   { "right", RETRO_DEVICE_ID_JOYPAD_RIGHT },
        { "a", RETRO_DEVICE_ID_JOYPAD_A },         { "x", RETRO_DEVICE_ID_JOYPAD_X },
        { "l", RETRO_DEVICE_ID_JOYPAD_L },         { "r", RETRO_DEVICE_ID_JOYPAD_R },
        { "l2", RETRO_DEVICE_ID_JOYPAD_L2 },       { "r2", RETRO_DEVICE_ID_JOYPAD_R2 },
        { "l3", RETRO_DEVICE_ID_JOYPAD_L3 },       { "r3", RETRO_DEVICE_ID_JOYPAD_R3 },
    };
    if (!name) {
        return 0;
    }
    char lower[16];
    size_t i = 0;
    for (; name[i] && i + 1 < sizeof(lower); ++i) {
        lower[i] = (char)tolower((unsigned char)name[i]);
    }
    lower[i] = '\0';
    for (size_t k = 0; k < sizeof(map) / sizeof(map[0]); ++k) {
        if (strcmp(lower, map[k].name) == 0) {
            *out = map[k].id;
            return 1;
        }
    }
    uint32_t id = 0;
    if (remote_parseU32(name, &id) && id < 16) {
        *out = id;
        return 1;
    }
    return 0;
}

static int
remote_isPaused(void)
{
    int paused = 0;
    if (libretro_host_debugIsPaused(&paused)) {
        return paused;
    }
    return machine_getRunning(debugger.machine) ? 0 : 1;
}

static int
remote_readPc(uint32_t *outPc)
{
    e9k_debug_processor_reg_t regs[REMOTE_MAX_REGS];
    size_t count = 0;
    if (!libretro_host_debugReadProcessorRegs(0, regs, REMOTE_MAX_REGS, &count)) {
        return 0;
    }
    for (size_t i = 0; i < count; ++i) {
        if (SDL_strcasecmp(regs[i].name, "PC") == 0) {
            *outPc = (uint32_t)regs[i].value;
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Source-level helpers (debug info through e9k's addr2line)                */
/* ------------------------------------------------------------------------ */

/* 1 if a debug-info program (ELF with DWARF, or an Amiga hunk with line debug) is configured. */
static int
remote_srcAvailable(void)
{
    const char *exe = debugger.libretro.exePath;
    if (!exe || !*exe || !debugger.elfValid || debugger.symbolFileKind == DEBUGGER_SYMBOL_FILE_KIND_TEXT_MAP) {
        return 0;
    }
    return addr2line_start(exe) ? 1 : 0;
}

static int
remote_srcResolve(uint32_t addr, char *file, size_t fileCap, int *line, char *func, size_t funcCap)
{
    if (file && fileCap) {
        file[0] = '\0';
    }
    if (func && funcCap) {
        func[0] = '\0';
    }
    *line = 0;
    if (!remote_srcAvailable()) {
        return 0;
    }
    addr &= 0x00ffffffu;
    if (!addr2line_resolveDetailed((uint64_t)addr, file, fileCap, line, func, funcCap) || !file[0] || *line <= 0) {
        return 0;
    }
    /* addr2line reports "??" for unknown functions. */
    if (func && strcmp(func, "??") == 0) {
        func[0] = '\0';
    }
    return 1;
}

/* Open a source file the way the source pane does: the source folder first, then the path as given. */
static FILE *
remote_srcOpen(const char *path, char *resolved, size_t cap)
{
    const char *srcDir = debugger.libretro.sourceDir;
    const char *base = path;
    for (const char *p = path; *p; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    char candidate[PATH_MAX];
    if (srcDir && *srcDir) {
        strutil_pathJoinTrunc(candidate, sizeof(candidate), srcDir, path);
        FILE *f = fopen(candidate, "r");
        if (!f && base != path) {
            strutil_pathJoinTrunc(candidate, sizeof(candidate), srcDir, base);
            f = fopen(candidate, "r");
        }
        if (f) {
            snprintf(resolved, cap, "%s", candidate);
            return f;
        }
    }
    FILE *f = fopen(path, "r");
    if (f) {
        snprintf(resolved, cap, "%s", path);
    }
    return f;
}

static void
remote_trimEol(char *text)
{
    size_t n = strlen(text);
    while (n > 0 && (text[n - 1] == '\n' || text[n - 1] == '\r')) {
        text[--n] = '\0';
    }
}

static int
remote_srcLineText(const char *path, int line, char *out, size_t cap)
{
    char resolved[PATH_MAX];
    FILE *f = remote_srcOpen(path, resolved, sizeof(resolved));
    if (!f) {
        return 0;
    }
    char buf[1024];
    int n = 0, found = 0;
    while (fgets(buf, sizeof(buf), f)) {
        size_t len = strlen(buf);
        int complete = len > 0 && buf[len - 1] == '\n';
        if (++n == line) {
            remote_trimEol(buf);
            snprintf(out, cap, "%s", buf);
            found = 1;
            break;
        }
        while (!complete && fgets(buf, sizeof(buf), f)) {   /* skip the rest of a long line */
            len = strlen(buf);
            complete = len > 0 && buf[len - 1] == '\n';
        }
    }
    fclose(f);
    return found;
}

/* Appends "paused":..,"frame":..,"pc":.. fields (with leading comma). */
static void
remote_appendState(remote_str_t *s)
{
    remote_strAppendf(s, ",\"paused\":%s,\"frame\":%llu",
                      remote_isPaused() ? "true" : "false",
                      (unsigned long long)debugger.frameCounter);
    uint32_t pc = 0;
    if (remote_readPc(&pc)) {
        remote_strAppendf(s, ",\"pc\":\"0x%06X\"", (unsigned)pc);
        char sym[160];
        if (module_describeAddr(pc, sym, (int)sizeof(sym))) {
            remote_strAppend(s, ",\"pc_sym\":");
            remote_strAppendJsonString(s, sym);
        }
        /* With debug info (--elf / --hunk), a paused PC also gets its source line. */
        char file[PATH_MAX], func[160];
        int line = 0;
        if (remote_isPaused() && remote_srcResolve(pc, file, sizeof(file), &line, func, sizeof(func))) {
            remote_strAppend(s, ",\"src_file\":");
            remote_strAppendJsonString(s, file);
            remote_strAppendf(s, ",\"src_line\":%d", line);
            if (func[0]) {
                remote_strAppend(s, ",\"src_func\":");
                remote_strAppendJsonString(s, func);
            }
            char text[512];
            if (remote_srcLineText(file, line, text, sizeof(text))) {
                remote_strAppend(s, ",\"src_text\":");
                remote_strAppendJsonString(s, text);
            }
        }
    }
}

static void
remote_resume(void)
{
    debugger_clearFrameStep();
    if (libretro_host_debugResume()) {
        machine_setRunning(&debugger.machine, 1);
    }
}

static void
remote_pause(void)
{
    if (libretro_host_debugPause()) {
        machine_setRunning(&debugger.machine, 0);
        debugger_clearFrameStep();
    }
}

/* ------------------------------------------------------------------------ */
/* Commands                                                                 */
/* ------------------------------------------------------------------------ */

static void
remote_cmdHelp(void)
{
    static const char *lines[] = {
        "ping                         - check the connection",
        "status                       - paused/frame/pc/system/rom",
        "console <line>               - run any debugger console command (break, step, print, watch...)",
        "pause | resume               - pause or resume emulation",
        "wait [timeoutMs]             - block until emulation is paused (e.g. a breakpoint hits)",
        "frames <n> [timeoutMs]       - run n frames then pause (stops early on a breakpoint)",
        "regs                         - all CPU registers for every processor",
        "read <addr> <len>            - read memory, returns hex (len <= 65536)",
        "write <addr> <hexbytes>      - write bytes to memory",
        "disasm <addr> [count]        - disassemble instructions (Amiga: hw = register names, lib = library calls, call = the line with the function's name)",
        "screenshot <path.png>        - save the current frame as PNG",
        "video export <from> <to>|loop <path> [scale=N] [wait=0] - replay recorded frames into .mp4/.mkv/.mov/.webm/.gif (ffmpeg), .wav, or a folder of PNGs + audio.wav (waits for it; wait=0: a job in the main loop, the GUI shows its progress); video export status|cancel; video [ffmpeg [path|auto]]",
        "video record on [path] [scale=N] | off | status - record live: every emulated frame with its sound, on a writer thread (no path: videos/<game>-<date>-<time>.mp4 beside the saves folder)",
        "input <button> <0|1> [port]  - hold or release a RetroPad button",
        "press <button> [frames] [port] - press a button for n frames (default 6), then release",
        "click [left|right|middle] [frames] - click a mouse button (held 3 frames by default)",
        "mouse move <dx> <dy>         - move the mouse by a relative amount",
        "mouse <left|right|middle> <0|1> - hold or release a mouse button",
        "key <name> [frames|down|up]  - press a key (a-z 0-9 f1-f12 space return escape up/down/left/right kp0-kp9 help del ...)",
        "savestate <path> | loadstate <path> - save/load the emulator state to a file",
        "breakpoints                  - list breakpoints (add them with: console break <addr|symbol|file:line>)",
        "unbreak <addr|all>           - remove one breakpoint or all of them",
        "history [on|off|clear|replay on|off] - rolling state history: range, capacity, enable; input replay",
        "stats [on|off|clear|pause|record] | stats keep [frames] | stats frames <from> [to] | stats slow [n] - per-frame DMA load and game frame rate",
        "stats episodes [n] | stats profile <#> | stats export <file.csv> | stats report <file> [shots=N] [profile=N] [blits=N] [calls=N] | stats markers [prefix|all] - slowdowns against the frames around them, one replayed with the profiler, CSV of every frame, the game's debug text as markers",
        "stats blits <frame>|<from>-<to>|#<episode> [max=N|all] - replay those frames and list every blit (who started it, size, channels, minterm, pointers, DMA cycles used, repeats)",
        "stats phases [add <loc> [name]|del <name|loc>|name <id> [text]|clear] | stats waterfall <frame>|<from>-<to>|#<episode> [start=<marker>] - phase markers ($DFF1FE writes, PCs) and the longest loop pass cut into phases on the raster",
        "stats calls <frame>|<from>-<to>|#<episode> [diff] [max=N] - replay a game frame with the core's call log on: time per routine (inclusive and self, calls), the call tree, diff against a normal game frame",
        "seek <frame> | rewind <n>    - pause and restore a recorded frame; running on replays the recorded inputs and frames",
        "smoke [status|mark]          - smoke-test (regression baseline) mode; mark ends a --make-smoke recording at this frame",
        "module load|watch|range|map|locate|base|sym|where|addr|list|unload ... - symbol modules (as the console command; quoted paths allowed)",
        "modules                      - loaded symbol modules and where they are (load with: console module load ...)",
        "syms [filter] [limit]        - symbols of located modules with their current addresses",
        "where <addr|symbol>          - which module symbol an address is in",
        "(addresses may be given as module symbols: Name, Name+0x10, module:Name)",
        "run [at=LOC] [text=STR] [frames=N] [rewind=N] [timeout=ms] [nocatch] [traps] [vbr=ADDR] - resume until an exception "
        "(caught by default, frame decoded), a breakpoint/watchpoint, LOC is reached, the program prints STR, N frames pass, or timeout",
        "source [addr|symbol|file:line] [context=N] - source around the PC (or a place), with file, line, function",
        "stack [max]                  - call stack, each frame with function, file, line and source text",
        "eval <expression>            - evaluate a C expression (variables, locals in scope, struct members)",
        "step | next | finish | stepi [timeoutMs] - step by source line / over calls / out / one instruction, reply when stopped",
        "trace [n=N] [mode=line|instr|over] [until=LOC] [timeout=ms] - N steps in one reply: pc, frame, source line or "
        "instruction, changed registers; stops early at a breakpoint/watchpoint or LOC",
        "(paused state replies carry src_file, src_line, src_func, src_text when debug info is loaded)",
        "profile start|stop|reset|status - the sampling profiler",
        "profile report [top] [group=function|label|pc] [by=samples] [skip=L_] - hotspots, named by module symbols (skip folds auto-labels into named routines)",
        "checkpoints [reset]          - checkpoint profiler stats (cycles and scanlines per segment)",
        "custom [filter] [all]        - Amiga custom registers: last value written, by copper or CPU, from where",
        "copper list [addr] [max=N]   - decode the copper list in memory (default: COP1LC)",
        "copper debug on|off / copper frame [max=N] [filter] - copper instructions as executed last frame, with beam positions",
        "customlog on|off / customlog [filter] [source=copper|cpu] [max=N] - every custom register write last frame",
        "audio on|off | audio | audio mute <0-3> [on|off] - Amiga Paula: per channel level, volume, period, Hz, note, DMA/CPU, "
        "sample address; output levels (the frames since the last audio call); channel mutes",
        "sprites on|off | sprites [pixels] - Amiga hardware sprites the last frame showed: channel, position, POS/CTL, width, "
        "attached, set by DMA/copper/CPU and from where, each line's source, colours (pixels: the picture as hex digits); "
        "sprites hide|show|solo <0-7> | sprites all - which channels are drawn (channels_enabled)",
        "planes | planes hide|show|solo <1-8> | planes all - Amiga bitplanes as the last frame fetched them: BPLCONx, "
        "modulos, DDF, DIW decoded; per plane its pointer, bytes a line, lines and where the pointer jumped; which "
        "planes are drawn (planes_enabled)",
        "blits on|off | blits bycaller on|off | blits - the Blitter Visualiser on/off, its colours by caller; the blits "
        "that showed in the last frame grouped by caller (blits, words, channels, minterm, area, each blit)",
        "system [all|machine|memory|tasks|libs|interrupts] - the Amiga as a system: model, CPU, chipset, Kickstart, RAM, "
        "memory map; whether the OS runs (os, taken_over); exec's memory regions, tasks, libraries, devices, resources, "
        "interrupt servers (as exec last was once the OS is gone); CPU interrupt vectors; system owners [<start> <end>] - "
        "what uses memory (free chunks, stacks, code, libraries, bitplanes, copper, sprites, audio, disk, handlers, modules); "
        "system track|break on|off - follow the OS / pause when it stops running; system reset",
        "layout [reset|show|hide|float|dock <id>|set <text>] - the window layout (dock): its text and every panel (id, title, docked/floating/hidden/window/closed); tool windows are w_<title>",
        "log                          - console output since the last log call",
        "quit                         - exit the debugger",
    };
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true,\"commands\":[");
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); ++i) {
        if (i) {
            remote_strAppend(&s, ",");
        }
        remote_strAppendJsonString(&s, lines[i]);
    }
    remote_strAppend(&s, "]");
    remote_sendReply(&s);
}

static void
remote_cmdStatus(void)
{
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true");
    remote_strAppendf(&s, ",\"core_loaded\":%s", debugger.libretro.enabled ? "true" : "false");
    remote_appendState(&s);
    remote_strAppend(&s, ",\"rom\":");
    remote_strAppendJsonString(&s, libretro_host_getRomPath());
    remote_strAppend(&s, ",\"core\":");
    remote_strAppendJsonString(&s, libretro_host_getCorePath());
    remote_strAppend(&s, ",\"version\":");
    remote_strAppendJsonString(&s, version_full());
    char coreVersion[160];
    if (libretro_host_getCoreVersion(coreVersion, sizeof(coreVersion))) {
        remote_strAppend(&s, ",\"core_version\":");
        remote_strAppendJsonString(&s, coreVersion);
    }
    const uint8_t *data = NULL;
    int w = 0, h = 0;
    size_t pitch = 0;
    if (libretro_host_getFrame(&data, &w, &h, &pitch)) {
        remote_strAppendf(&s, ",\"width\":%d,\"height\":%d", w, h);
    }
    remote_sendReply(&s);
}

static void
remote_cmdConsole(const char *line)
{
    uint64_t start = remote.logSeq;
    console_cmd_sendLine(line);
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true");
    remote_appendState(&s);
    remote_appendOutput(&s, start);
    remote_sendReply(&s);
}

static void
remote_cmdRegs(void)
{
    e9k_debug_processor_info_t procs[REMOTE_MAX_PROCESSORS];
    size_t procCount = 0;
    if (!libretro_host_debugReadProcessors(procs, REMOTE_MAX_PROCESSORS, &procCount) || procCount == 0) {
        remote_replyError("no processor info available (is a core loaded?)");
        return;
    }
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true,\"processors\":[");
    for (size_t p = 0; p < procCount; ++p) {
        if (p) {
            remote_strAppend(&s, ",");
        }
        remote_strAppendf(&s, "{\"id\":%u,\"name\":", (unsigned)procs[p].id);
        remote_strAppendJsonString(&s, procs[p].name);
        remote_strAppend(&s, ",\"role\":");
        remote_strAppendJsonString(&s, procs[p].role);
        remote_strAppend(&s, ",\"regs\":{");
        e9k_debug_processor_reg_t regs[REMOTE_MAX_REGS];
        size_t regCount = 0;
        libretro_host_debugReadProcessorRegs(procs[p].id, regs, REMOTE_MAX_REGS, &regCount);
        for (size_t r = 0; r < regCount; ++r) {
            if (r) {
                remote_strAppend(&s, ",");
            }
            char name[sizeof(regs[r].name) + 1];
            memcpy(name, regs[r].name, sizeof(regs[r].name));
            name[sizeof(regs[r].name)] = '\0';
            remote_strAppendJsonString(&s, name);
            int digits = regs[r].bits ? (regs[r].bits + 3) / 4 : 8;
            remote_strAppendf(&s, ":\"0x%0*llX\"", digits, (unsigned long long)regs[r].value);
        }
        remote_strAppend(&s, "}}");
    }
    remote_strAppend(&s, "]");
    remote_sendReply(&s);
}

static void
remote_cmdRead(int argc, char **argv)
{
    uint32_t addr = 0, len = 0;
    if (argc < 3 || !remote_parseAddr(argv[1], &addr) || !remote_parseU32(argv[2], &len) ||
        len == 0 || len > REMOTE_MAX_READ) {
        remote_replyError("usage: read <addr> <len>  (len 1..65536)");
        return;
    }
    uint8_t *buf = (uint8_t *)malloc(len);
    if (!buf) {
        remote_replyError("out of memory");
        return;
    }
    if (!libretro_host_debugReadMemory(addr, buf, len)) {
        free(buf);
        remote_replyError("memory read failed");
        return;
    }
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"addr\":\"0x%06X\",\"len\":%u,\"hex\":\"", (unsigned)addr, (unsigned)len);
    static const char hex[] = "0123456789abcdef";
    remote_strReserve(&s, (size_t)len * 2 + 8);
    for (uint32_t i = 0; i < len; ++i) {
        char pair[2] = { hex[buf[i] >> 4], hex[buf[i] & 15] };
        remote_strAppendN(&s, pair, 2);
    }
    remote_strAppend(&s, "\"");
    free(buf);
    remote_sendReply(&s);
}

static int
remote_hexNibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void
remote_cmdWrite(int argc, char **argv)
{
    uint32_t addr = 0;
    if (argc < 3 || !remote_parseAddr(argv[1], &addr)) {
        remote_replyError("usage: write <addr> <hexbytes>");
        return;
    }
    const char *hex = argv[2];
    if (hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) {
        hex += 2;
    }
    size_t n = strlen(hex);
    if (n == 0 || (n & 1)) {
        remote_replyError("hexbytes must be an even number of hex digits");
        return;
    }
    for (size_t i = 0; i < n; i += 2) {
        int hi = remote_hexNibble(hex[i]);
        int lo = remote_hexNibble(hex[i + 1]);
        if (hi < 0 || lo < 0) {
            remote_replyError("hexbytes contains a non-hex character");
            return;
        }
        if (!libretro_host_debugWriteMemory(addr + (uint32_t)(i / 2), (uint32_t)((hi << 4) | lo), 1)) {
            remote_replyError("memory write failed");
            return;
        }
    }
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"written\":%u", (unsigned)(n / 2));
    remote_sendReply(&s);
}

static void
remote_cmdDisasm(int argc, char **argv)
{
    uint32_t addr = 0, count = 16;
    if (argc < 2 || !remote_parseAddr(argv[1], &addr) ||
        (argc >= 3 && !remote_parseU32(argv[2], &count)) || count == 0 || count > 1024) {
        remote_replyError("usage: disasm <addr> [count 1..1024]");
        return;
    }
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true,\"lines\":[");
    amiga_hw_names_ctx_t hwCtx;
    amiga_hw_names_ctxReset(&hwCtx);
    amiga_lvo_ctx_t libCtx;
    amiga_lvo_ctxReset(&libCtx);
    for (uint32_t i = 0; i < count; ++i) {
        char text[256];
        size_t len = 0;
        if (!libretro_host_debugDisassembleQuick(addr, text, sizeof(text), &len) || len == 0) {
            break;
        }
        if (i) {
            remote_strAppend(&s, ",");
        }
        remote_strAppendf(&s, "{\"addr\":\"0x%06X\",\"len\":%u,\"text\":", (unsigned)addr, (unsigned)len);
        size_t tl = strlen(text);
        while (tl > 0 && isspace((unsigned char)text[tl - 1])) {
            text[--tl] = '\0';
        }
        remote_strAppendJsonString(&s, text);
        char label[160];
        if (module_describeAddr(addr, label, (int)sizeof(label)) && !strchr(label, '+')) {
            remote_strAppend(&s, ",\"label\":");
            remote_strAppendJsonString(&s, label);
        }
        amiga_hw_note_t hw;
        if (target == target_amiga() && amiga_hw_names_annotateCtx(text, &hwCtx, &hw)) {
            char hwText[160];
            amiga_hw_names_format(&hw, hwText, sizeof(hwText));
            remote_strAppend(&s, ",\"hw\":");
            remote_strAppendJsonString(&s, hwText);
        }
        amiga_lvo_note_t lib;
        if (target == target_amiga() &&
            amiga_lvo_annotate(text, addr, &libCtx, (const amiga_lvo_mem_t *)amiga_hw_names_ui_machine(), &lib)) {
            char libText[384];
            amiga_lvo_format(&lib, libText, sizeof(libText));
            remote_strAppend(&s, ",\"lib\":");
            remote_strAppendJsonString(&s, libText);
            char callText[512];
            if (amiga_lvo_rewrite(text, &lib, callText, sizeof(callText))) {
                remote_strAppend(&s, ",\"call\":");
                remote_strAppendJsonString(&s, callText);
            }
        }
        remote_strAppend(&s, "}");
        addr += (uint32_t)len;
    }
    remote_strAppend(&s, "]");
    remote_sendReply(&s);
}

/* history [on|off|clear]: e9k's rolling state buffer (keyframes + deltas, older history thinned).
 * Fields: enabled, frame, count, oldest/newest (frame numbers), exact_from (every frame is kept from
 * here on), levels (frames stored per thinning level), used_bytes/max_bytes, seconds_exact, inputs_logged /
 * inputs_to_replay (the input journal). */
static void
remote_appendHistory(remote_str_t *s)
{
    state_buffer_info_t info;
    input_journal_info_t inputs;
    state_buffer_getInfo(&info);
    input_journal_getInfo(&inputs);
    remote_strAppendf(s, ",\"enabled\":%s,\"frame\":%llu,\"count\":%llu,\"oldest\":%llu,\"newest\":%llu,"
                         "\"exact_from\":%llu,\"used_bytes\":%llu,\"max_bytes\":%llu,\"levels\":[",
                      info.rollingPaused ? "false" : "true", (unsigned long long)debugger.frameCounter,
                      (unsigned long long)info.count, (unsigned long long)info.oldestFrameNo,
                      (unsigned long long)info.newestFrameNo, (unsigned long long)info.exactOldestFrameNo,
                      (unsigned long long)info.usedBytes, (unsigned long long)info.maxBytes);
    for (int i = 0; i < info.levels; ++i) {
        remote_strAppendf(s, "%s%llu", i ? "," : "", (unsigned long long)info.levelCount[i]);
    }
    double fps = libretro_host_getTimingFps();
    if (fps < 1.0) {
        fps = 60.0;
    }
    double exactFrames = info.count ? (double)(info.newestFrameNo - info.exactOldestFrameNo + 1) : 0.0;
    remote_strAppendf(s, "],\"seconds_exact\":%.1f,\"replay\":%s,\"inputs_logged\":%llu,\"inputs_to_replay\":%llu", exactFrames / fps,
                      inputs.replay ? "true" : "false",
                      (unsigned long long)inputs.logged, (unsigned long long)inputs.toReplay);
}

static void
remote_cmdHistory(int argc, char **argv)
{
    if (argc >= 2) {
        if (strcmp(argv[1], "on") == 0) {
            time_travel_setHistory(1);
        } else if (strcmp(argv[1], "off") == 0) {
            time_travel_setHistory(0);
        } else if (strcmp(argv[1], "clear") == 0) {
            time_travel_clearHistory();
        } else if (strcmp(argv[1], "replay") == 0 && argc >= 3 &&
                   (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "off") == 0)) {
            input_journal_setReplay(strcmp(argv[2], "on") == 0);
        } else {
            remote_replyError("usage: history [on|off|clear|replay on|off]");
            return;
        }
    }
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true");
    remote_appendHistory(&s);
    remote_sendReply(&s);
}

/* stats [on|off|clear] | stats frames <from> [to] | stats slow [n]
 * Per-frame statistics (frame_stats.c): DMA slots per owner and game frames (display flips). */
static const char *remote_statsOwnerNames[FRAME_STATS_OWNERS] = {
    "cpu", "copper", "audio", "blitter", "bitplane", "sprite", "disk", "other", "idle"
};

static void
remote_appendStatsRecord(remote_str_t *s, const frame_stats_record_t *r)
{
    remote_strAppendf(s, "{\"frame\":%llu,\"flip\":%s", (unsigned long long)r->frame, r->flip ? "true" : "false");
    if (r->updateFrames) {
        remote_strAppendf(s, ",\"update_frames\":%u", (unsigned)r->updateFrames);
    }
    remote_strAppendf(s, ",\"writes\":%u,\"copper_writes\":%u", r->customWrites, r->copperWrites);
    if (r->haveBpl) {
        remote_strAppendf(s, ",\"bpl1\":[%u,%u]", r->bplFirst, r->bplLast);
    }
    if (r->flip) {
        remote_strAppendf(s, ",\"flip_by\":\"%s\"", r->byBitplanes ? "bitplanes" : "copper");
    }
    if (r->slotTotal) {
        remote_strAppend(s, ",\"dma\":{");
        for (int i = 0; i < FRAME_STATS_OWNERS; ++i) {
            remote_strAppendf(s, "%s\"%s\":%u", i ? "," : "", remote_statsOwnerNames[i], r->slots[i]);
        }
        remote_strAppendf(s, ",\"total\":%u}", r->slotTotal);
    }
    remote_strAppend(s, "}");
}

static void
remote_cmdStats(int argc, char **argv)
{
    const char *sub = argc >= 2 ? argv[1] : "";
    uint64_t oldest = 0, newest = 0;
    if (strcmp(sub, "keep") == 0 && argc >= 3) {
        uint32_t keep = 0;
        if (!remote_parseU32(argv[2], &keep) || keep == 0) {
            remote_replyError("usage: stats keep <frames>");
            return;
        }
        if (!frame_stats_setCapacity(keep)) {
            remote_replyError("not enough memory");
            return;
        }
        sub = "";   /* reply with the status */
    }
    if (strcmp(sub, "pause") == 0 || strcmp(sub, "record") == 0) {
        frame_stats_setRecording(strcmp(sub, "record") == 0);
        sub = "";   /* reply with the status */
    }
    if (strcmp(sub, "on") == 0 || strcmp(sub, "off") == 0 || strcmp(sub, "clear") == 0 || strcmp(sub, "keep") == 0 ||
        sub[0] == '\0') {
        if (strcmp(sub, "on") == 0) {
            frame_stats_setEnabled(1);
        } else if (strcmp(sub, "off") == 0) {
            frame_stats_setEnabled(0);
        } else if (strcmp(sub, "clear") == 0) {
            frame_stats_clear();
        }
        int have = frame_stats_range(&oldest, &newest);
        uint64_t flips = 0, slow = 0, frames = 0;
        if (have) {
            for (uint64_t f = oldest; f <= newest; ++f) {
                const frame_stats_record_t *r = frame_stats_get(f);
                if (!r) {
                    continue;
                }
                frames++;
                flips += r->flip;
                slow += (r->updateFrames >= 2 && r->updateFrames <= frame_stats_pauseFrames()) ? 1 : 0;   /* longer is a pause */
            }
        }
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"enabled\":%s,\"frames\":%llu", frame_stats_isEnabled() ? "true" : "false",
                          (unsigned long long)frames);
        int dmaH = 0, dmaV = 0;
        uint32_t dmaRecords = 0;
        frame_stats_getDmaLayout(&dmaH, &dmaV, &dmaRecords);
        remote_strAppendf(&s, ",\"recording\":%s", frame_stats_isRecording() ? "true" : "false");
        if (libretro_host_amiga_getCustomRegs()) {
            amiga_timing_t timing;
            amiga_timing_get(&timing);
            remote_strAppendf(&s, ",\"video\":{\"standard\":\"%s\",\"fps\":%.3f,\"lines_per_frame\":%d,\"clocks_per_line\":%.1f,"
                              "\"chipset_clock\":%.0f,\"from_core\":%s}",
                              timing.ntsc ? "NTSC" : "PAL", timing.fps, timing.linesPerFrame, timing.clocksPerLine, timing.chipsetClock,
                              timing.fromCore ? "true" : "false");
        }
        remote_strAppendf(&s, ",\"keep_frames\":%zu,\"keep_bytes\":%zu", frame_stats_getCapacity(),
                          frame_stats_getCapacity() * frame_stats_recordBytes());
        remote_strAppendf(&s, ",\"custom_logger\":%s", amiga_logger_isOn() ? "true" : "false");
        remote_strAppendf(&s, ",\"dma_layout\":{\"hpos\":%d,\"vpos\":%d,\"records\":%u}", dmaH, dmaV, dmaRecords);
        if (have) {
            double fps = libretro_host_getTimingFps();
            if (fps < 1.0) {
                fps = 50.0;
            }
            remote_strAppendf(&s, ",\"oldest\":%llu,\"newest\":%llu,\"game_frames\":%llu,\"slow_game_frames\":%llu,"
                                  "\"game_fps\":%.1f",
                              (unsigned long long)oldest, (unsigned long long)newest, (unsigned long long)flips,
                              (unsigned long long)slow, frames ? (double)flips * fps / (double)frames : 0.0);
        }
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "frames") == 0) {
        uint32_t from = 0, to = 0;
        if (argc < 3 || !remote_parseU32(argv[2], &from) || (argc >= 4 && !remote_parseU32(argv[3], &to))) {
            remote_replyError("usage: stats frames <from> [to]");
            return;
        }
        if (argc < 4) {
            to = from;
        }
        if (to < from || to - from >= 2000u) {
            remote_replyError("give a range of at most 2000 frames");
            return;
        }
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true,\"records\":[");
        int first = 1;
        for (uint64_t f = from; f <= to; ++f) {
            const frame_stats_record_t *r = frame_stats_get(f);
            if (!r) {
                continue;
            }
            if (!first) {
                remote_strAppend(&s, ",");
            }
            remote_appendStatsRecord(&s, r);
            first = 0;
        }
        remote_strAppend(&s, "]");
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "slow") == 0) {
        uint32_t want = 10;
        if (argc >= 3 && (!remote_parseU32(argv[2], &want) || want == 0 || want > 200)) {
            remote_replyError("usage: stats slow [n<=200]");
            return;
        }
        if (!frame_stats_range(&oldest, &newest)) {
            remote_replyError("no statistics recorded (\"stats on\", then run)");
            return;
        }
        /* the game frames that took longest (2..50 video frames; longer is a pause, not slowdown) */
        typedef struct { uint64_t frame; unsigned took; } remote_slow_t;
        remote_slow_t top[200];
        size_t n = 0;
        for (uint64_t f = oldest; f <= newest; ++f) {
            const frame_stats_record_t *r = frame_stats_get(f);
            if (!r || r->updateFrames < 2 || r->updateFrames > frame_stats_pauseFrames()) {
                continue;
            }
            size_t pos = n;
            while (pos > 0 && top[pos - 1].took < r->updateFrames) {
                pos--;
            }
            if (pos >= want) {
                continue;
            }
            if (n < want) {
                n++;
            }
            memmove(&top[pos + 1], &top[pos], (n - 1 - pos) * sizeof(top[0]));
            top[pos].frame = f;
            top[pos].took = r->updateFrames;
        }
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true,\"slow\":[");
        for (size_t i = 0; i < n; ++i) {
            /* average the DMA load over the video frames this game frame took */
            uint64_t sum[FRAME_STATS_OWNERS] = {0}, total = 0;
            for (uint64_t f = top[i].frame + 1 - top[i].took; f <= top[i].frame; ++f) {
                const frame_stats_record_t *r = frame_stats_get(f);
                if (!r) {
                    continue;
                }
                for (int k = 0; k < FRAME_STATS_OWNERS; ++k) {
                    sum[k] += r->slots[k];
                }
                total += r->slotTotal;
            }
            remote_strAppendf(&s, "%s{\"ended\":%llu,\"started\":%llu,\"video_frames\":%u", i ? "," : "",
                              (unsigned long long)top[i].frame,
                              (unsigned long long)(top[i].frame + 1 - top[i].took), top[i].took);
            if (total) {
                remote_strAppend(&s, ",\"dma_percent\":{");
                for (int k = 0; k < FRAME_STATS_OWNERS; ++k) {
                    remote_strAppendf(&s, "%s\"%s\":%.1f", k ? "," : "", remote_statsOwnerNames[k],
                                      100.0 * (double)sum[k] / (double)total);
                }
                remote_strAppend(&s, "}");
            }
            remote_strAppend(&s, "}");
        }
        remote_strAppend(&s, "]");
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "episodes") == 0) {
        uint32_t want = 20;
        if (argc >= 3 && (!remote_parseU32(argv[2], &want) || want == 0 || want > 200)) {
            remote_replyError("usage: stats episodes [n<=200]");
            return;
        }
        if (!frame_stats_range(&oldest, &newest)) {
            remote_replyError("no statistics recorded (\"stats on\", then run)");
            return;
        }
        frame_stats_episode_t *eps = (frame_stats_episode_t *)calloc(want, sizeof(*eps));
        if (!eps) {
            remote_replyError("out of memory");
            return;
        }
        int usual = frame_stats_usualUpdate(oldest, newest);
        int total = frame_stats_findEpisodes(oldest, newest, usual, eps, (int)want);
        int shown = total < (int)want ? total : (int)want;
        double fps = libretro_host_getTimingFps();
        if (fps < 1.0) {
            fps = 50.0;
        }
        int markerCount = frame_stats_markerCount();
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"total\":%d,\"usual_update\":%d,\"usual_fps\":%.1f,\"episodes\":[", total, usual,
                          fps / (double)usual);
        for (int i = 0; i < shown; ++i) {
            const frame_stats_episode_t *ep = &eps[i];
            char summary[256];
            frame_stats_episodeSummary(ep, summary, sizeof(summary));
            remote_strAppendf(&s, "%s{\"number\":%d,\"start\":%llu,\"end\":%llu,\"game_frames\":%u,\"slow_game_frames\":%u,"
                                  "\"worst\":%u,\"lost\":%u,\"fps\":%.1f,\"base_fps\":%.1f,"
                                  "\"writes\":%.1f,\"base_writes\":%.1f,\"copper_writes\":%.1f,\"base_copper_writes\":%.1f",
                              i ? "," : "", total - shown + i + 1, (unsigned long long)ep->start,
                              (unsigned long long)ep->end, ep->gameFrames, ep->slowGameFrames, ep->worst, ep->lost,
                              ep->fps, ep->baseFps, ep->writes, ep->baseWrites, ep->copperWrites, ep->baseCopperWrites);
            if (ep->haveDma) {
                remote_strAppendf(&s, ",\"busy\":%.1f,\"base_busy\":%.1f,\"dma_percent\":{", ep->busy, ep->baseBusy);
                for (int k = 0; k < FRAME_STATS_OWNERS; ++k) {
                    remote_strAppendf(&s, "%s\"%s\":[%.1f,%.1f]", k ? "," : "", remote_statsOwnerNames[k],
                                      ep->baseShare[k], ep->share[k]);
                }
                remote_strAppend(&s, "}");
            }
            /* markers during it, and the last one before it */
            const frame_stats_marker_t *last = NULL;
            remote_strAppend(&s, ",\"markers\":[");
            int firstMarker = 1;
            for (int m = 0; m < markerCount; ++m) {
                const frame_stats_marker_t *mk = frame_stats_markerAt(m);
                if (!mk || mk->frame > ep->end) {
                    break;
                }
                if (mk->frame < ep->start) {
                    last = mk;
                    continue;
                }
                remote_strAppendf(&s, "%s{\"frame\":%llu,\"text\":", firstMarker ? "" : ",", (unsigned long long)mk->frame);
                remote_strAppendJsonString(&s, mk->text);
                remote_strAppend(&s, "}");
                firstMarker = 0;
            }
            remote_strAppend(&s, "]");
            if (last) {
                remote_strAppendf(&s, ",\"marker_before\":{\"frame\":%llu,\"text\":", (unsigned long long)last->frame);
                remote_strAppendJsonString(&s, last->text);
                remote_strAppend(&s, "}");
            }
            remote_strAppend(&s, ",\"summary\":");
            remote_strAppendJsonString(&s, summary);
            remote_strAppend(&s, "}");
        }
        remote_strAppend(&s, "]");
        free(eps);
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "profile") == 0) {
        uint32_t number = 0;
        if (argc < 3 || !remote_parseU32(argv[2], &number) || number == 0) {
            remote_replyError("usage: stats profile <episode number>");
            return;
        }
        if (!frame_stats_range(&oldest, &newest)) {
            remote_replyError("no statistics recorded (\"stats on\", then run)");
            return;
        }
        int total = frame_stats_findEpisodes(oldest, newest, 0, NULL, 0);
        frame_stats_episode_t ep;
        if (!frame_stats_getEpisode(oldest, newest, (int)number, &ep)) {
            char msg[96];
            snprintf(msg, sizeof(msg), "no episode %u (there are %d)", (unsigned)number, total);
            remote_replyError(msg);
            return;
        }
        frame_stats_profile_entry_t top[30];
        unsigned long long samples = 0;
        char err[160];
        int n = frame_stats_profileFrames(ep.start, ep.end, top, 30, &samples, err, sizeof(err));
        if (n < 0) {
            remote_replyError(err);
            return;
        }
        /* the normal frames just before it (else after it), to show what grew */
        state_buffer_info_t hinfo;
        state_buffer_getInfo(&hinfo);
        double vfps = libretro_host_getTimingFps();
        uint64_t ctx = (uint64_t)(3.0 * (vfps >= 1.0 ? vfps : 50.0));
        uint64_t bFrom = 0, bTo = 0;
        int haveBase = 0;
        if (ep.start > hinfo.oldestFrameNo + 25) {
            bTo = ep.start - 1;
            bFrom = ep.start > hinfo.oldestFrameNo + ctx ? ep.start - ctx : hinfo.oldestFrameNo;
            haveBase = 1;
        } else if (ep.end + 25 < hinfo.newestFrameNo) {
            bFrom = ep.end + 1;
            bTo = ep.end + ctx < hinfo.newestFrameNo ? ep.end + ctx : hinfo.newestFrameNo;
            haveBase = 1;
        }
        static frame_stats_profile_entry_t base[200];
        char baseErr[160];
        int bn = haveBase ? frame_stats_profileFrames(bFrom, bTo, base, 200, NULL, baseErr, sizeof(baseErr)) : -1;
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"number\":%u,\"start\":%llu,\"end\":%llu,\"samples\":%llu", (unsigned)number,
                          (unsigned long long)ep.start, (unsigned long long)ep.end, samples);
        if (bn >= 0) {
            remote_strAppendf(&s, ",\"base_frames\":[%llu,%llu]", (unsigned long long)bFrom, (unsigned long long)bTo);
        }
        if (err[0]) {
            remote_strAppend(&s, ",\"note\":");
            remote_strAppendJsonString(&s, err);
        }
        remote_strAppend(&s, ",\"functions\":[");
        for (int i = 0; i < n; ++i) {
            remote_strAppendf(&s, "%s{\"name\":", i ? "," : "");
            remote_strAppendJsonString(&s, top[i].name);
            remote_strAppendf(&s, ",\"pct\":%.2f,\"samples\":%llu,\"cycles\":%llu", top[i].pct, top[i].samples,
                              top[i].cycles);
            if (bn >= 0) {
                double bp = 0.0;
                for (int b = 0; b < bn; ++b) {
                    if (strcmp(base[b].name, top[i].name) == 0) {
                        bp = base[b].pct;
                        break;
                    }
                }
                remote_strAppendf(&s, ",\"base_pct\":%.2f,\"change\":%.2f", bp, top[i].pct - bp);
            }
            remote_strAppend(&s, "}");
        }
        remote_strAppend(&s, "]");
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "calls") == 0) {
        const char *spec = NULL;
        int diff = 0;
        uint32_t max = 60;
        for (int i = 2; i < argc; ++i) {
            uint32_t v = 0;
            if (strcmp(argv[i], "diff") == 0) {
                diff = 1;
            } else if (strncmp(argv[i], "max=", 4) == 0 && remote_parseU32(argv[i] + 4, &v)) {
                max = v;
            } else {
                spec = argv[i];
            }
        }
        uint64_t from = 0, to = 0;
        int episode = 0;
        char err[200];
        if (!frame_stats_callsResolve(spec, 0, &from, &to, &episode, err, sizeof(err))) {
            remote_replyError(err);
            return;
        }
        frame_stats_calls_t c, base;
        if (!frame_stats_captureCalls(from, to, &c, err, sizeof(err))) {
            remote_replyError(err);
            return;
        }
        int haveBase = 0;
        uint64_t bFrom = 0, bTo = 0;
        char bErr[200] = "";
        if (diff) {
            int unused = 0;
            haveBase = frame_stats_callsResolve(spec, 1, &bFrom, &bTo, &unused, bErr, sizeof(bErr)) &&
                       frame_stats_captureCalls(bFrom, bTo, &base, bErr, sizeof(bErr));
        }
        double ms = (double)c.total / c.clocksPerLine * c.lineMs;
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"from\":%llu,\"to\":%llu", (unsigned long long)from, (unsigned long long)to);
        if (episode) {
            remote_strAppendf(&s, ",\"episode\":%d", episode);
        }
        remote_strAppendf(&s, ",\"ms\":%.3f,\"clocks\":%llu,\"lines_per_frame\":%d,\"routines\":%d,\"events\":%u,\"dropped\":%u,"
                          "\"max_depth\":%d",
                          ms, (unsigned long long)c.total, c.linesPerFrame, c.fnCount, c.events, c.dropped, c.maxDepth);
        if (err[0]) {
            remote_strAppend(&s, ",\"note\":");
            remote_strAppendJsonString(&s, err);
        }
        if (haveBase) {
            remote_strAppendf(&s, ",\"normal_frames\":[%llu,%llu],\"normal_ms\":%.3f", (unsigned long long)bFrom,
                              (unsigned long long)bTo, (double)base.total / base.clocksPerLine * base.lineMs);
        } else if (diff) {
            remote_strAppend(&s, ",\"normal_note\":");
            remote_strAppendJsonString(&s, bErr);
        }
        remote_strAppend(&s, ",\"functions\":[");
        int *order = (int *)malloc((size_t)(c.fnCount ? c.fnCount : 1) * sizeof(int));
        int n = order ? frame_stats_callsByInclusive(&c, order, c.fnCount) : 0;
        uint32_t shown = 0;
        for (int i = 0; i < n && shown < max; ++i) {
            const frame_stats_call_fn_t *fn = &c.fns[order[i]];
            if (fn->inclusive == 0 && fn->calls == 0) {
                continue;
            }
            double inc = (double)fn->inclusive / c.clocksPerLine * c.lineMs;
            remote_strAppendf(&s, "%s{\"name\":", shown ? "," : "");
            remote_strAppendJsonString(&s, fn->name);
            remote_strAppendf(&s, ",\"entry\":\"0x%06X\",\"kind\":\"%s\",\"incl_ms\":%.3f,\"self_ms\":%.3f,\"calls\":%u,\"pct\":%.2f",
                              (unsigned)fn->entry,
                              fn->kind == FRAME_STATS_CALL_FN_EXCEPTION ? "exception"
                                                                         : (fn->kind == FRAME_STATS_CALL_FN_IMPLICIT ? "running" : "routine"),
                              inc, (double)fn->self / c.clocksPerLine * c.lineMs, fn->calls,
                              c.total ? 100.0 * (double)fn->inclusive / (double)c.total : 0.0);
            if (haveBase) {
                uint32_t bCalls = 0;
                double b = (double)frame_stats_callsInclusiveOf(&base, fn->name, &bCalls) / base.clocksPerLine * base.lineMs;
                remote_strAppendf(&s, ",\"normal_ms\":%.3f,\"normal_calls\":%u,\"change_ms\":%.3f", b, bCalls, inc - b);
            }
            remote_strAppend(&s, "}");
            shown++;
        }
        free(order);
        remote_strAppend(&s, "],\"tree\":[");
        int first = 1;
        for (int i = 0; i < c.nodeCount; ++i) {
            const frame_stats_call_node_t *nd = &c.nodes[i];
            if (!c.total || (double)nd->inclusive * 200.0 < (double)c.total) {
                continue;   /* under 0.5% */
            }
            remote_strAppendf(&s, "%s{\"id\":%d,\"parent\":%d,\"depth\":%d,\"name\":", first ? "" : ",", i, nd->parent, nd->depth);
            remote_strAppendJsonString(&s, c.fns[nd->fn].name);
            remote_strAppendf(&s, ",\"incl_ms\":%.3f,\"self_ms\":%.3f,\"calls\":%u}", (double)nd->inclusive / c.clocksPerLine * c.lineMs,
                              (double)nd->self / c.clocksPerLine * c.lineMs, nd->calls);
            first = 0;
        }
        remote_strAppend(&s, "]");
        if (haveBase) {
            frame_stats_callsFree(&base);
        }
        frame_stats_callsFree(&c);
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "phases") == 0) {
        if (argc >= 4 && strcmp(argv[2], "add") == 0) {
            uint32_t pc = 0;
            if (!console_cmd_break_resolveLocation("stats phases", argv[3], &pc)) {
                remote_replyError("unknown location (symbol, file:line or address)");
                return;
            }
            if (frame_stats_phases_addPc(pc, argc >= 5 ? argv[4] : NULL) < 0) {
                remote_replyError("too many PC markers");
                return;
            }
        } else if (argc >= 4 && strcmp(argv[2], "del") == 0) {
            uint32_t pc = 0;
            if (!frame_stats_phases_removePc(argv[3], 0, 0) &&
                !(console_cmd_break_resolveLocation("stats phases", argv[3], &pc) && frame_stats_phases_removePc(NULL, pc, 1))) {
                remote_replyError("no such PC marker");
                return;
            }
        } else if (argc >= 4 && strcmp(argv[2], "name") == 0) {
            char *end = NULL;
            const char *num = argv[3][0] == '$' ? argv[3] + 1 : argv[3];
            unsigned long id = strtoul(num, &end, argv[3][0] == '$' ? 16 : 0);
            if (!end || *end || id > 0xFFFFu) {
                remote_replyError("usage: stats phases name <id> [name]");
                return;
            }
            frame_stats_phases_nameWrite((uint16_t)id, argc >= 5 ? argv[4] : "");
        } else if (argc >= 3 && strcmp(argv[2], "clear") == 0) {
            frame_stats_phases_clear();
        } else if (argc >= 3) {
            remote_replyError("usage: stats phases [add <loc> [name]|del <name|loc>|name <id> [text]|clear]");
            return;
        }
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"marker_register\":\"0xDFF1FE\",\"pc_markers\":[");
        for (int i = 0; i < frame_stats_phases_pcCount(); ++i) {
            uint32_t pc = 0;
            const char *name = NULL;
            char who[128];
            frame_stats_phases_pcAt(i, &pc, &name);
            frame_stats_blitWho(pc, 0, who, sizeof(who));
            remote_strAppendf(&s, "%s{\"pc\":\"0x%06X\",\"where\":", i ? "," : "", (unsigned)pc);
            remote_strAppendJsonString(&s, who);
            remote_strAppend(&s, ",\"name\":");
            remote_strAppendJsonString(&s, name ? name : "");
            remote_strAppend(&s, "}");
        }
        remote_strAppend(&s, "],\"names\":[");
        for (int i = 0; i < frame_stats_phases_writeNameCount(); ++i) {
            uint16_t id = 0;
            const char *name = NULL;
            frame_stats_phases_writeNameAt(i, &id, &name);
            remote_strAppendf(&s, "%s{\"id\":%u,\"name\":", i ? "," : "", (unsigned)id);
            remote_strAppendJsonString(&s, name ? name : "");
            remote_strAppend(&s, "}");
        }
        remote_strAppend(&s, "]");
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "waterfall") == 0) {
        const char *spec = NULL, *start = NULL;
        for (int i = 2; i < argc; ++i) {
            if (strncmp(argv[i], "start=", 6) == 0) {
                start = argv[i] + 6;
            } else {
                spec = argv[i];
            }
        }
        uint64_t from = 0, to = 0;
        int episode = 0;
        char err[200];
        if (!frame_stats_waterfallResolve(spec, &from, &to, &episode, err, sizeof(err))) {
            remote_replyError(err);
            return;
        }
        frame_stats_waterfall_t wf;
        if (!frame_stats_waterfall(from, to, start, &wf, err, sizeof(err))) {
            remote_replyError(err);
            return;
        }
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"from\":%llu,\"to\":%llu", (unsigned long long)from, (unsigned long long)to);
        if (episode) {
            remote_strAppendf(&s, ",\"episode\":%d", episode);
        }
        remote_strAppend(&s, ",\"loop\":");
        remote_strAppendJsonString(&s, wf.loopName);
        remote_strAppendf(&s, ",\"passes\":%d,\"pass_frame\":%llu,\"lines\":%.1f,\"ms\":%.3f,\"video_frames\":%.3f,"
                          "\"lines_per_frame\":%d,\"lines_over_one_frame\":%.1f,\"markers\":%d",
                          wf.passes, (unsigned long long)wf.passFrame, wf.lines, wf.ms, wf.frames, wf.linesPerFrame,
                          wf.lines - (double)wf.linesPerFrame, wf.markCount);
        if (err[0]) {
            remote_strAppend(&s, ",\"note\":");
            remote_strAppendJsonString(&s, err);
        }
        remote_strAppend(&s, ",\"phases\":[");
        for (int p = 0; p < wf.count; ++p) {
            const frame_stats_phase_t *ph = &wf.phases[p];
            remote_strAppendf(&s, "%s{\"name\":", p ? "," : "");
            remote_strAppendJsonString(&s, ph->name);
            remote_strAppendf(&s, ",\"kind\":\"%s\"", ph->kind == FRAME_STATS_MARK_PC ? "pc" : "write");
            if (ph->kind == FRAME_STATS_MARK_PC) {
                remote_strAppendf(&s, ",\"pc\":\"0x%06X\"", (unsigned)ph->pc);
            } else {
                remote_strAppendf(&s, ",\"id\":%u,\"pc\":\"0x%06X\"", (unsigned)ph->id, (unsigned)ph->pc);
            }
            remote_strAppendf(&s, ",\"frame\":%llu,\"line\":%u,\"hpos\":%u,\"start\":%.1f,\"end\":%.1f,\"lines\":%.1f,\"ms\":%.3f,"
                              "\"blits\":%u,\"blit_words\":%u,\"blit_dma_cycles\":%u,\"ints\":{\"vertb\":%u,\"copper\":%u,"
                              "\"blitter\":%u},\"crossed_vbl\":%s,\"exact\":%s}",
                              (unsigned long long)ph->frame, (unsigned)ph->line, (unsigned)ph->hpos, ph->start, ph->end,
                              ph->end - ph->start, ph->ms, ph->blits, ph->blitWords, ph->blitCycles, ph->intAcks[0],
                              ph->intAcks[1], ph->intAcks[2], ph->crossedVbl ? "true" : "false", ph->exact ? "true" : "false");
        }
        remote_strAppend(&s, "]");
        frame_stats_waterfallFree(&wf);
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "blits") == 0) {
        const char *spec = NULL;
        size_t max = 200;
        for (int i = 2; i < argc; ++i) {
            uint32_t v = 0;
            if (strcmp(argv[i], "all") == 0) {
                max = (size_t)-1;
            } else if (strncmp(argv[i], "max=", 4) == 0 && remote_parseU32(argv[i] + 4, &v)) {
                max = v;
            } else {
                spec = argv[i];
            }
        }
        uint64_t from = 0, to = 0;
        int episode = 0;
        char err[160];
        if (!frame_stats_blitsResolve(spec, &from, &to, &episode, err, sizeof(err))) {
            remote_replyError(err);
            return;
        }
        frame_stats_blit_list_t list;
        if (!frame_stats_captureBlits(from, to, &list, err, sizeof(err))) {
            remote_replyError(err);
            return;
        }
        uint32_t words = 0, repeats = 0;
        for (size_t i = 0; i < list.count; ++i) {
            words += frame_stats_blitWords(&list.blits[i]);
            repeats += list.blits[i].repeatOf ? 1u : 0u;
        }
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"from\":%llu,\"to\":%llu", (unsigned long long)from, (unsigned long long)to);
        if (episode) {
            remote_strAppendf(&s, ",\"episode\":%d", episode);
        }
        remote_strAppendf(&s, ",\"count\":%zu,\"words\":%u,\"dma_cycles\":%u,\"dma_ms\":%.3f,\"carried_cycles\":%u,"
                          "\"repeats\":%u,\"dma_frames\":%u,\"estimated\":%s",
                          list.count, words, list.dmaSlots, frame_stats_blitMicros(list.dmaSlots) / 1000.0, list.carriedSlots,
                          repeats, list.dmaFrames, list.estimated ? "true" : "false");
        if (err[0]) {
            remote_strAppend(&s, ",\"note\":");
            remote_strAppendJsonString(&s, err);
        }
        remote_strAppend(&s, ",\"swaps\":[");
        int firstSwap = 1;
        for (uint64_t f = from; f <= to && f - from < FRAME_STATS_BLITS_MAX_FRAMES; ++f) {
            if (list.swapLine[f - from] != FRAME_STATS_BLITS_NO_LINE) {
                remote_strAppendf(&s, "%s{\"frame\":%llu,\"line\":%u}", firstSwap ? "" : ",", (unsigned long long)f,
                                  (unsigned)list.swapLine[f - from]);
                firstSwap = 0;
            }
        }
        remote_strAppend(&s, "],\"groups\":[");
        frame_stats_blit_group_t groups[30];
        int ng = frame_stats_blitGroups(&list, groups, 30);
        for (int g = 0; g < ng; ++g) {
            char who[128];
            frame_stats_blitWho(groups[g].pc, groups[g].copper, who, sizeof(who));
            remote_strAppendf(&s, "%s{\"who\":", g ? "," : "");
            remote_strAppendJsonString(&s, who);
            remote_strAppendf(&s, ",\"pc\":\"0x%06X\",\"copper\":%s,\"count\":%u,\"words\":%u,\"dma_cycles\":%u,\"dma_ms\":%.3f,"
                              "\"repeats\":%u,\"width\":[%u,%u],\"height\":[%u,%u]}",
                              (unsigned)groups[g].pc, groups[g].copper ? "true" : "false", groups[g].count, groups[g].words,
                              groups[g].dmaSlots, frame_stats_blitMicros(groups[g].dmaSlots) / 1000.0, groups[g].repeats,
                              groups[g].minW, groups[g].maxW, groups[g].minH, groups[g].maxH);
        }
        remote_strAppend(&s, "],\"blits\":[");
        size_t shown = list.count < max ? list.count : max;
        for (size_t i = 0; i < shown; ++i) {
            const frame_stats_blit_t *b = &list.blits[i];
            char ch[8], who[128];
            frame_stats_blitChannels(b, ch, sizeof(ch));
            frame_stats_blitWho(b->pc, b->copper, who, sizeof(who));
            remote_strAppendf(&s, "%s{\"n\":%zu,\"frame\":%llu,\"line\":%u,\"hpos\":%u", i ? "," : "", i + 1,
                              (unsigned long long)b->frame, (unsigned)b->line, (unsigned)b->hpos);
            if (b->dmaSlots) {
                remote_strAppendf(&s, ",\"end_frame\":%llu,\"end_line\":%u,\"end_hpos\":%u", (unsigned long long)b->endFrame,
                                  (unsigned)b->endLine, (unsigned)b->endHpos);
            }
            remote_strAppend(&s, ",\"who\":");
            remote_strAppendJsonString(&s, who);
            remote_strAppendf(&s, ",\"pc\":\"0x%06X\",\"copper\":%s,\"width\":%u,\"height\":%u,\"channels\":\"%s\","
                              "\"minterm\":\"%02X\",\"bltcon0\":\"%04X\",\"bltcon1\":\"%04X\",\"afwm\":\"%04X\",\"alwm\":\"%04X\","
                              "\"pt\":[\"0x%06X\",\"0x%06X\",\"0x%06X\",\"0x%06X\"],\"mod\":[%d,%d,%d,%d],\"dma_cycles\":%u,"
                              "\"finished\":%s",
                              (unsigned)b->pc, b->copper ? "true" : "false", (unsigned)b->width, (unsigned)b->height, ch,
                              (unsigned)(b->con0 & 0xFFu), (unsigned)b->con0, (unsigned)b->con1, (unsigned)b->afwm,
                              (unsigned)b->alwm, (unsigned)b->pt[0], (unsigned)b->pt[1], (unsigned)b->pt[2], (unsigned)b->pt[3],
                              b->mod[0], b->mod[1], b->mod[2], b->mod[3], b->dmaSlots, b->finished ? "true" : "false");
            if (b->repeatOf) {
                remote_strAppendf(&s, ",\"repeat_of\":%u", (unsigned)b->repeatOf);
            }
            if (b->carried) {
                remote_strAppend(&s, ",\"carried\":true");
            }
            remote_strAppend(&s, "}");
        }
        remote_strAppend(&s, "]");
        if (shown < list.count) {
            remote_strAppendf(&s, ",\"blits_shown\":%zu", shown);
        }
        frame_stats_blitListFree(&list);
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "export") == 0) {
        if (argc < 3) {
            remote_replyError("usage: stats export <file.csv>");
            return;
        }
        if (!frame_stats_range(&oldest, &newest)) {
            remote_replyError("no statistics recorded (\"stats on\", then run)");
            return;
        }
        long rows = frame_stats_exportCsv(argv[2], oldest, newest);
        if (rows < 0) {
            remote_replyError("could not write the file");
            return;
        }
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"rows\":%ld,\"path\":", rows);
        remote_strAppendJsonString(&s, argv[2]);
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "report") == 0) {
        frame_stats_report_options_t opt = { 10, 5, 10, 5 };
        const char *path = NULL;
        for (int i = 2; i < argc; ++i) {
            uint32_t v = 0;
            if (strncmp(argv[i], "shots=", 6) == 0 && remote_parseU32(argv[i] + 6, &v)) {
                opt.shots = (int)v;
            } else if (strncmp(argv[i], "profile=", 8) == 0 && remote_parseU32(argv[i] + 8, &v)) {
                opt.profile = (int)v;
            } else if (strncmp(argv[i], "blits=", 6) == 0 && remote_parseU32(argv[i] + 6, &v)) {
                opt.blits = (int)v;
            } else if (strncmp(argv[i], "calls=", 6) == 0 && remote_parseU32(argv[i] + 6, &v)) {
                opt.calls = (int)v;
            } else {
                path = argv[i];
            }
        }
        if (!path) {
            remote_replyError("usage: stats report <file> [shots=N] [profile=N] [blits=N] [calls=N]");
            return;
        }
        char base[PATH_MAX], err[160];
        if (!frame_stats_writeReport(path, &opt, base, sizeof(base), err, sizeof(err))) {
            remote_replyError(err);
            return;
        }
        char html[PATH_MAX + 8], json[PATH_MAX + 8];
        snprintf(html, sizeof(html), "%s.html", base);
        snprintf(json, sizeof(json), "%s.json", base);
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true,\"html\":");
        remote_strAppendJsonString(&s, html);
        remote_strAppend(&s, ",\"json\":");
        remote_strAppendJsonString(&s, json);
        if (err[0]) {
            remote_strAppend(&s, ",\"note\":");
            remote_strAppendJsonString(&s, err);
        }
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "markers") == 0) {
        if (argc >= 3) {
            frame_stats_setMarkerPrefix(strcmp(argv[2], "all") == 0 ? "" : argv[2]);
        }
        int count = frame_stats_markerCount();
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true,\"prefix\":");
        remote_strAppendJsonString(&s, frame_stats_getMarkerPrefix());
        remote_strAppendf(&s, ",\"count\":%d,\"markers\":[", count);
        int from = count > 200 ? count - 200 : 0;
        for (int i = from; i < count; ++i) {
            const frame_stats_marker_t *m = frame_stats_markerAt(i);
            if (!m) {
                break;
            }
            remote_strAppendf(&s, "%s{\"frame\":%llu,\"text\":", i > from ? "," : "", (unsigned long long)m->frame);
            remote_strAppendJsonString(&s, m->text);
            remote_strAppend(&s, "}");
        }
        remote_strAppend(&s, "]");
        remote_sendReply(&s);
        return;
    }
    remote_replyError("usage: stats [on|off|clear] | stats frames <from> [to] | stats slow [n] | stats episodes [n] | "
                      "stats profile <#> | stats blits <frame|from-to|#ep> | stats phases ... | stats waterfall <frame|from-to|#ep> | stats calls <frame|from-to|#ep> [diff] | stats export <file> | stats report <file> [shots=N] [profile=N] [blits=N] [calls=N] | stats markers [prefix|all]");
}

/* seek <frame> / rewind <n> */
static void
remote_cmdSeek(const char *cmd, int argc, char **argv)
{
    uint32_t arg = 0;
    if (argc < 2 || !remote_parseU32(argv[1], &arg)) {
        remote_replyError(strcmp(cmd, "rewind") == 0 ? "usage: rewind <frames>" : "usage: seek <frame>");
        return;
    }
    uint64_t want = arg;
    if (strcmp(cmd, "rewind") == 0) {
        want = debugger.frameCounter > arg ? debugger.frameCounter - arg : 0;
    }
    uint64_t restored = 0;
    const char *err = time_travel_seek(want, &restored);
    if (err) {
        remote_replyError(err);
        return;
    }
    input_journal_info_t inputs;
    input_journal_getInfo(&inputs);
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"requested\":%llu,\"restored\":%llu,\"exact\":%s,\"inputs_exact\":%s",
                      (unsigned long long)want, (unsigned long long)restored, restored == want ? "true" : "false",
                      inputs.complete ? "true" : "false");
    remote_appendState(&s);
    remote_sendReply(&s);
}

/* smoke [status|mark]: e9k's smoke tester (regression baselines).
 * A baseline is recorded by starting the debugger with --make-smoke DIR and driving the game;
 * "smoke mark" writes an end marker at the current frame so a later --smoke-test DIR replay
 * compares every recorded frame, not only up to the last input event. */
static void
remote_cmdSmoke(int argc, char **argv)
{
    static const char *modes[] = { "none", "record", "compare", "remake" };
    int mode = debugger.smokeTestMode;
    const char *modeName = (mode >= 0 && mode <= 3) ? modes[mode] : "unknown";
    if (argc >= 2 && strcmp(argv[1], "mark") == 0) {
        if (mode != SMOKE_TEST_MODE_RECORD) {
            remote_replyError("not recording a baseline (start the debugger with --make-smoke DIR)");
            return;
        }
        libretro_host_clearJoypadState();   /* recorded as an input event at the next frame */
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"marked_frame\":%llu,\"note\":\"run one more frame, then quit\"",
                          (unsigned long long)(debugger.frameCounter + 1));
        remote_sendReply(&s);
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "status") != 0) {
        remote_replyError("usage: smoke [status|mark]");
        return;
    }
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true,\"mode\":");
    remote_strAppendJsonString(&s, modeName);
    remote_strAppend(&s, ",\"folder\":");
    remote_strAppendJsonString(&s, debugger.smokeTestPath);
    remote_strAppendf(&s, ",\"frame\":%llu", (unsigned long long)debugger.frameCounter);
    remote_sendReply(&s);
}

static void
remote_cmdModules(void)
{
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true,\"modules\":[");
    module_info_t info;
    for (int i = 0; module_getInfo(i, &info); ++i) {
        if (i) {
            remote_strAppend(&s, ",");
        }
        remote_strAppend(&s, "{\"name\":");
        remote_strAppendJsonString(&s, info.name);
        remote_strAppend(&s, ",\"path\":");
        remote_strAppendJsonString(&s, info.path);
        remote_strAppendf(&s, ",\"symbols\":%d,\"located\":%s,\"match\":%.4f,\"hunks\":[",
                          info.symbolCount, info.located ? "true" : "false", info.match);
        for (int h = 0; h < info.hunkCount; ++h) {
            module_hunk_info_t hi;
            if (!module_getHunkInfo(i, h, &hi)) {
                continue;
            }
            if (h) {
                remote_strAppend(&s, ",");
            }
            remote_strAppendf(&s, "{\"type\":\"%s\",\"size\":%u", hi.type == 0 ? "code" : (hi.type == 1 ? "data" : "bss"),
                              (unsigned)hi.size);
            if (hi.hasBase) {
                remote_strAppendf(&s, ",\"base\":\"0x%06X\"", (unsigned)hi.base);
            }
            remote_strAppend(&s, "}");
        }
        remote_strAppend(&s, "]}");
    }
    remote_strAppend(&s, "]");
    remote_sendReply(&s);
}

typedef struct {
    remote_str_t *s;
    int count;
    int limit;
} remote_symCollect_t;

static int
remote_symCollect(const char *module, const char *name, uint32_t addr, int kind, void *user)
{
    remote_symCollect_t *c = (remote_symCollect_t *)user;
    if (c->count >= c->limit) {
        return 0;
    }
    if (c->count) {
        remote_strAppend(c->s, ",");
    }
    remote_strAppend(c->s, "{\"module\":");
    remote_strAppendJsonString(c->s, module);
    remote_strAppend(c->s, ",\"name\":");
    remote_strAppendJsonString(c->s, name);
    remote_strAppendf(c->s, ",\"addr\":\"0x%06X\",\"kind\":\"%s\"}", (unsigned)addr,
                      kind == 1 ? "function" : (kind == 2 ? "variable" : "unknown"));
    c->count++;
    return 1;
}

static void
remote_cmdSyms(int argc, char **argv)
{
    uint32_t limit = 500;
    if (argc >= 3 && (!remote_parseU32(argv[2], &limit) || limit == 0)) {
        remote_replyError("usage: syms [filter] [limit]");
        return;
    }
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true,\"symbols\":[");
    remote_symCollect_t c = { &s, 0, (int)limit };
    const char *filter = argc >= 2 && strcmp(argv[1], "*") != 0 ? argv[1] : NULL;
    module_forEachSymbol(filter, remote_symCollect, &c);
    remote_strAppendf(&s, "],\"count\":%d,\"truncated\":%s", c.count, c.count >= (int)limit ? "true" : "false");
    remote_sendReply(&s);
}

/* ------------------------------------------------------------------------ */
/* Profiler                                                                 */
/* ------------------------------------------------------------------------ */

typedef struct {
    char name[160];
    unsigned long long samples;
    unsigned long long cycles;
    uint32_t firstPc;
    int pcCount;
} remote_profGroup_t;

static int
remote_profCompareCycles(const void *a, const void *b)
{
    const remote_profGroup_t *x = (const remote_profGroup_t *)a;
    const remote_profGroup_t *y = (const remote_profGroup_t *)b;
    if (x->cycles != y->cycles) {
        return x->cycles < y->cycles ? 1 : -1;
    }
    return x->samples < y->samples ? 1 : (x->samples > y->samples ? -1 : 0);
}

static int
remote_profCompareSamples(const void *a, const void *b)
{
    const remote_profGroup_t *x = (const remote_profGroup_t *)a;
    const remote_profGroup_t *y = (const remote_profGroup_t *)b;
    if (x->samples != y->samples) {
        return x->samples < y->samples ? 1 : -1;
    }
    return x->cycles < y->cycles ? 1 : (x->cycles > y->cycles ? -1 : 0);
}

/* group: 0 = function (Name, locals folded in), 1 = label (Name.local kept), 2 = pc */
static void
remote_profKey(uint32_t pc, const char *location, int group, const char *skip, char *out, size_t cap)
{
    char desc[160];
    if (group != 2 && module_describeAddrEx(pc, desc, (int)sizeof(desc), skip)) {
        char *plus = strchr(desc, '+');
        if (plus) {
            *plus = '\0';
        }
        if (group == 0) {
            char *dot = strchr(desc, '.');
            if (dot && dot != desc) {
                *dot = '\0';
            }
        }
        snprintf(out, cap, "%s", desc);
        return;
    }
    if (group != 2 && location && *location) {
        snprintf(out, cap, "%s", location);
        return;
    }
    snprintf(out, cap, "$%06X", (unsigned)pc);
}

static void
remote_cmdProfileReport(int argc, char **argv)
{
    uint32_t top = 30;
    int group = 0;
    int bySamples = 0;
    const char *skip = NULL;
    for (int i = 2; i < argc; ++i) {
        if (strncmp(argv[i], "skip=", 5) == 0) {
            skip = argv[i][5] ? argv[i] + 5 : NULL;
        } else if (strncmp(argv[i], "group=", 6) == 0) {
            const char *g = argv[i] + 6;
            group = strcmp(g, "label") == 0 ? 1 : (strcmp(g, "pc") == 0 ? 2 : 0);
        } else if (strcmp(argv[i], "by=samples") == 0) {
            bySamples = 1;
        } else if (!remote_parseU32(argv[i], &top) || top == 0) {
            remote_replyError("usage: profile report [top] [group=function|label|pc] [by=samples] [skip=PREFIX]");
            return;
        }
    }
    profile_drainAll();
    analyse_profile_sample_entry *entries = NULL;
    size_t count = 0;
    if (!analyse_profileSnapshot(&entries, &count)) {
        count = 0;
    }
    remote_profGroup_t *groups = count ? (remote_profGroup_t *)calloc(count, sizeof(*groups)) : NULL;
    size_t groupCount = 0;
    unsigned long long totalSamples = 0, totalCycles = 0;
    for (size_t i = 0; i < count; ++i) {
        char key[160];
        remote_profKey(entries[i].pc & 0x00ffffffu, entries[i].location, group, skip, key, sizeof(key));
        totalSamples += entries[i].samples;
        totalCycles += entries[i].cycles;
        size_t g = 0;
        for (; g < groupCount; ++g) {
            if (strcmp(groups[g].name, key) == 0) {
                break;
            }
        }
        if (g == groupCount) {
            snprintf(groups[g].name, sizeof(groups[g].name), "%s", key);
            groups[g].firstPc = entries[i].pc & 0x00ffffffu;
            groupCount++;
        }
        groups[g].samples += entries[i].samples;
        groups[g].cycles += entries[i].cycles;
        groups[g].pcCount++;
        if ((entries[i].pc & 0x00ffffffu) < groups[g].firstPc) {
            groups[g].firstPc = entries[i].pc & 0x00ffffffu;
        }
    }
    if (entries) {
        analyse_profileSnapshotFree(entries);
    }
    if (totalCycles == 0) {
        bySamples = 1;
    }
    if (groups && groupCount > 1) {
        qsort(groups, groupCount, sizeof(*groups), bySamples ? remote_profCompareSamples : remote_profCompareCycles);
    }
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"running\":%s,\"total_samples\":%llu,\"total_cycles\":%llu,"
                          "\"distinct_pcs\":%u,\"groups\":%u,\"sorted_by\":\"%s\",\"entries\":[",
                      debugger.geo.profilerEnabled ? "true" : "false", totalSamples, totalCycles,
                      (unsigned)count, (unsigned)groupCount, bySamples ? "samples" : "cycles");
    for (size_t g = 0; g < groupCount && g < top; ++g) {
        if (g) {
            remote_strAppend(&s, ",");
        }
        double ps = totalSamples ? 100.0 * (double)groups[g].samples / (double)totalSamples : 0.0;
        double pcy = totalCycles ? 100.0 * (double)groups[g].cycles / (double)totalCycles : 0.0;
        remote_strAppend(&s, "{\"name\":");
        remote_strAppendJsonString(&s, groups[g].name);
        remote_strAppendf(&s, ",\"samples\":%llu,\"cycles\":%llu,\"pct_samples\":%.2f,\"pct_cycles\":%.2f,"
                              "\"first_pc\":\"0x%06X\",\"pcs\":%d}",
                          groups[g].samples, groups[g].cycles, ps, pcy, (unsigned)groups[g].firstPc, groups[g].pcCount);
    }
    remote_strAppend(&s, "]");
    free(groups);
    remote_sendReply(&s);
}

static void
remote_cmdProfile(int argc, char **argv)
{
    const char *sub = argc >= 2 ? argv[1] : "status";
    if (!debugger.libretro.enabled) {
        remote_replyError("no core loaded");
        return;
    }
    if (strcmp(sub, "report") == 0) {
        remote_cmdProfileReport(argc, argv);
        return;
    }
    if (strcmp(sub, "start") == 0) {
        if (!debugger.geo.profilerEnabled) {
            profile_uiToggle(NULL, NULL);   /* starts the core's sampler and resets the aggregator */
        }
    } else if (strcmp(sub, "stop") == 0) {
        if (debugger.geo.profilerEnabled) {
            profile_drainAll();
            profile_uiToggle(NULL, NULL);
            profile_drainAll();
        }
    } else if (strcmp(sub, "reset") == 0) {
        profile_uiReset(NULL, NULL);
    } else if (strcmp(sub, "status") != 0) {
        remote_replyError("usage: profile start|stop|reset|status|report [top] [group=function|label|pc] [by=samples]");
        return;
    }
    int enabled = 0;
    libretro_host_profilerIsEnabled(&enabled);
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"running\":%s,\"packets\":%llu",
                      debugger.geo.profilerEnabled ? "true" : "false",
                      (unsigned long long)debugger.geo.streamPacketCount);
    remote_sendReply(&s);
}

static void
remote_cmdCheckpoints(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "reset") == 0) {
        libretro_host_debugResetCheckpoints();
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true,\"reset\":true");
        remote_sendReply(&s);
        return;
    }
    e9k_debug_checkpoint_t cps[E9K_CHECKPOINT_COUNT];
    memset(cps, 0, sizeof(cps));
    size_t n = libretro_host_debugReadCheckpoints(cps, E9K_CHECKPOINT_COUNT);
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true,\"checkpoints\":[");
    int first = 1;
    for (size_t i = 0; i < n && i < E9K_CHECKPOINT_COUNT; ++i) {
        if (cps[i].count == 0 && !cps[i].name[0]) {
            continue;
        }
        if (!first) {
            remote_strAppend(&s, ",");
        }
        first = 0;
        char name[E9K_CHECKPOINT_NAME_MAX + 1];
        memcpy(name, cps[i].name, E9K_CHECKPOINT_NAME_MAX);
        name[E9K_CHECKPOINT_NAME_MAX] = '\0';
        remote_strAppendf(&s, "{\"index\":%u,\"name\":", (unsigned)i);
        remote_strAppendJsonString(&s, name);
        remote_strAppendf(&s, ",\"count\":%llu,\"cycles_last\":%llu,\"cycles_avg\":%llu,\"cycles_min\":%llu,"
                              "\"cycles_max\":%llu,\"scanline_last\":%llu,\"scanline_avg\":%llu,"
                              "\"scanline_min\":%llu,\"scanline_max\":%llu}",
                          (unsigned long long)cps[i].count, (unsigned long long)cps[i].current,
                          (unsigned long long)cps[i].average, (unsigned long long)cps[i].minimum,
                          (unsigned long long)cps[i].maximum, (unsigned long long)cps[i].scanlineLast,
                          (unsigned long long)cps[i].scanlineAverage, (unsigned long long)cps[i].scanlineMinimum,
                          (unsigned long long)cps[i].scanlineMaximum);
    }
    remote_strAppend(&s, "]");
    remote_sendReply(&s);
}

/* ------------------------------------------------------------------------ */
/* Amiga custom chips: registers, copper, write log                         */
/* ------------------------------------------------------------------------ */

static const char *
remote_regName(uint16_t offset)
{
#if E9K_ENABLE_AMIGA
    return amiga_custom_regs_nameForOffset(offset);
#else
    (void)offset;
    return "UNKNOWN";
#endif
}

static int
remote_matchFilter(const char *name, const char *filter)
{
    if (!filter || !*filter || strcmp(filter, "*") == 0) {
        return 1;
    }
    /* Comma-separated, case-insensitive substrings. */
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", filter);
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        size_t tl = strlen(tok);
        for (const char *p = name; *p; ++p) {
            if (SDL_strncasecmp(p, tok, tl) == 0) {
                return 1;
            }
        }
    }
    return 0;
}

static int
remote_requireAmiga(void)
{
    if (!target || target->coreIndex != TARGET_AMIGA) {
        remote_replyError("this command needs the Amiga core");
        return 0;
    }
    return 1;
}

static void
remote_appendSourceSym(remote_str_t *s, uint32_t addr)
{
    char sym[160];
    if (module_describeAddr(addr, sym, (int)sizeof(sym))) {
        remote_strAppend(s, ",\"source_sym\":");
        remote_strAppendJsonString(s, sym);
    }
}

static void
remote_cmdAudio(int argc, char **argv)
{
    if (!remote_requireAmiga()) {
        return;
    }
    const char *sub = argc >= 2 ? argv[1] : "";
    if (strcmp(sub, "on") == 0 || strcmp(sub, "off") == 0) {
        int on = strcmp(sub, "on") == 0;
        if (!libretro_host_amiga_audioUse(LIBRETRO_HOST_AMIGA_AUDIO_USER_REMOTE, on)) {
            remote_replyError("the core does not report audio (rebuild ami9000)");
            return;
        }
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"audio\":%s", on ? "true" : "false");
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "mute") == 0) {
        if (argc < 3) {
            remote_replyError("usage: audio mute <0-3> [on|off]");
            return;
        }
        int ch = atoi(argv[2]);
        if (ch < 0 || ch >= E9K_DEBUG_AMI_AUDIO_CHANNELS) {
            remote_replyError("channel must be 0-3");
            return;
        }
        if (argc >= 4) {
            amiga_custom_ui_setAudioChannelEnabled(ch, strcmp(argv[3], "off") == 0 ? 1 : 0);
        }
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"channel\":%d,\"muted\":%s", ch,
                          amiga_custom_ui_getAudioChannelEnabled(ch) ? "false" : "true");
        remote_sendReply(&s);
        return;
    }
    if (sub[0]) {
        remote_replyError("usage: audio [on|off|mute <0-3> [on|off]]");
        return;
    }
    if (!libretro_host_amiga_audioInUse(LIBRETRO_HOST_AMIGA_AUDIO_USER_REMOTE)) {
        remote_replyError("audio is off: send 'audio on', run some frames, then 'audio'");
        return;
    }
    static e9k_debug_ami_audio_frame_t f;
    int frames = libretro_host_amiga_audioTakeRemote(&f);
    if (!frames) {
        remote_replyError("no frames since the last audio call: run some frames");
        return;
    }
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"frames\":%d,\"sample_rate\":%u,\"chipset_clock\":%u,\"peak_l\":%d,\"peak_r\":%d,"
                      "\"channels\":[",
                      frames, (unsigned)f.sampleRate, (unsigned)f.chipsetClock, (int)f.peakL, (int)f.peakR);
    for (int i = 0; i < E9K_DEBUG_AMI_AUDIO_CHANNELS; i++) {
        const e9k_debug_ami_audio_channel_t *c = &f.ch[i];
        char note[8];
        char sym[160];
        libretro_host_amiga_audioNoteName(c->per, note, sizeof(note));
        remote_strAppendf(&s, "%s{\"channel\":%d,\"side\":\"%s\",\"peak\":%d,\"volume\":%u,\"period\":%u,\"hz\":%.1f,"
                          "\"note\":\"%s\",\"dma\":%s,\"cpu_writes\":%u,\"loops\":%u,\"sample\":\"0x%06X\",\"length_words\":%u,"
                          "\"pointer\":\"0x%06X\",\"data\":\"0x%04X\",\"muted\":%s,\"modulates_next\":%s",
                          i ? "," : "", i, (i == 0 || i == 3) ? "left" : "right", (int)c->peak, (unsigned)c->vol,
                          (unsigned)c->per, libretro_host_amiga_audioChannelHz(&f, i), note, c->dma ? "true" : "false",
                          (unsigned)c->cpuWrites, (unsigned)c->loops, (unsigned)c->lc, (unsigned)c->len, (unsigned)c->pt,
                          (unsigned)c->dat, c->muted ? "true" : "false", c->attached ? "true" : "false");
        if (c->lc && module_describeAddr(c->lc, sym, (int)sizeof(sym))) {
            remote_strAppend(&s, ",\"sample_sym\":");
            remote_strAppendJsonString(&s, sym);
        }
        remote_strAppend(&s, "}");
    }
    remote_strAppend(&s, "]");
    remote_sendReply(&s);
}

static void
remote_appendSpriteAddr(remote_str_t *s, const char *key, uint32_t addr)
{
    char sym[160];
    remote_strAppendf(s, ",\"%s\":\"0x%06X\"", key, (unsigned)addr);
    if (addr && module_describeAddr(addr, sym, (int)sizeof(sym))) {
        remote_strAppendf(s, ",\"%s_sym\":", key);
        remote_strAppendJsonString(s, sym);
    }
}

static const char *
remote_spriteSourceKey(int source)
{
    return source == E9K_DEBUG_AMI_SPRITE_SRC_COPPER ? "copper" : source == E9K_DEBUG_AMI_SPRITE_SRC_CPU ? "cpu" : "dma";
}

/* sprites on|off | sprites [pixels]: the hardware sprites the last frame showed (see e9k_sprites.c) */
static void
remote_cmdSprites(int argc, char **argv)
{
    if (!remote_requireAmiga()) {
        return;
    }
    const char *sub = argc >= 2 ? argv[1] : "";
    if (strcmp(sub, "on") == 0 || strcmp(sub, "off") == 0) {
        int on = strcmp(sub, "on") == 0;
        if (!libretro_host_amiga_spritesUse(LIBRETRO_HOST_AMIGA_SPRITES_USER_REMOTE, on)) {
            remote_replyError("the core does not report sprites (rebuild ami9000)");
            return;
        }
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"sprites\":%s", on ? "true" : "false");
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "hide") == 0 || strcmp(sub, "show") == 0 || strcmp(sub, "solo") == 0 || strcmp(sub, "all") == 0) {
        /* the drawn channels, shared with the custom chip window's Sprite boxes and the SPRITES window */
        int all = strcmp(sub, "all") == 0;
        char *end = NULL;
        long ch = argc >= 3 ? strtol(argv[2], &end, 0) : -1;
        if (!all && (argc < 3 || !end || *end || ch < 0 || ch > 7)) {
            remote_replyError("usage: sprites hide|show|solo <0-7> | sprites all");
            return;
        }
        for (int i = 0; i < 8; i++) {
            if (all || strcmp(sub, "solo") == 0) {
                amiga_custom_ui_setSpriteChannelEnabled(i, all || i == ch);
            } else if (i == ch) {
                amiga_custom_ui_setSpriteChannelEnabled(i, strcmp(sub, "show") == 0);
            }
        }
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true,\"channels_enabled\":[");
        for (int i = 0; i < 8; i++) {
            remote_strAppendf(&s, "%s%s", i ? "," : "", amiga_custom_ui_getSpriteChannelEnabled(i) ? "true" : "false");
        }
        remote_strAppend(&s, "]");
        remote_sendReply(&s);
        return;
    }
    int pixels = strcmp(sub, "pixels") == 0;
    if (sub[0] && !pixels) {
        remote_replyError("usage: sprites [on|off|pixels|hide|show|solo <0-7>|all]");
        return;
    }
    if (!libretro_host_amiga_spritesInUse(0)) {
        remote_replyError("sprites are off: send 'sprites on', run a frame, then 'sprites'");
        return;
    }
    const e9k_debug_ami_sprite_frame_t *f = libretro_host_amiga_spritesLast();
    if (!f) {
        remote_replyError("no sprite frame yet: run a frame");
        return;
    }
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"frame_no\":%llu,\"aga\":%s,\"sprite_dma\":%s,\"fmode\":\"0x%04X\","
                      "\"bplcon3\":\"0x%04X\",\"bplcon4\":\"0x%04X\",\"dropped\":%u,\"count\":%u,\"sprites\":[",
                      (unsigned long long)f->frameNo, f->aga ? "true" : "false",
                      ((f->dmacon & 0x0200) && (f->dmacon & 0x0020)) ? "true" : "false", (unsigned)f->fmode,
                      (unsigned)f->bplcon3, (unsigned)f->bplcon4, (unsigned)f->dropped, (unsigned)f->count);
    static uint8_t pix[64 * 1024];
    for (uint32_t i = 0; i < f->count && i < E9K_DEBUG_AMI_SPRITE_MAX; i++) {
        const e9k_debug_ami_sprite_t *e = &f->sprites[i];
        int firstLine = e->lineCount ? f->lines[e->lineFirst].vpos : e->vstart;
        remote_strAppendf(&s, "%s{\"channel\":%u,\"x\":%u,\"y\":%u,\"vstop\":%u,\"lines\":%u,\"first_line\":%d,"
                          "\"pos\":\"0x%04X\",\"ctl\":\"0x%04X\",\"width\":%u,\"attached\":%s,\"source\":\"%s\"",
                          i ? "," : "", (unsigned)e->channel, (unsigned)e->hstart, (unsigned)e->vstart,
                          (unsigned)e->vstop, (unsigned)e->lineCount, firstLine, (unsigned)e->pos, (unsigned)e->ctl,
                          (unsigned)e->width, e->attached ? "true" : "false",
                          remote_spriteSourceKey(e->source));
        remote_appendSpriteAddr(&s, "ctl_addr", e->ctlAddr);
        if (e->lineCount) {
            remote_strAppendf(&s, ",\"data_source\":\"%s\"", remote_spriteSourceKey(e->dataSource));
            remote_appendSpriteAddr(&s, "data_addr", e->dataAddr);
            /* who wrote each line's words, and whether DATB came from the latch (written on an earlier line) */
            remote_strAppend(&s, ",\"line_sources\":[");
            for (int y = 0; y < e->lineCount; y++) {
                const e9k_debug_ami_sprite_line_t *ln = &f->lines[e->lineFirst + y];
                remote_strAppendf(&s, "%s\"%s%s\"", y ? "," : "", remote_spriteSourceKey(ln->source),
                                  (ln->written & 2) || ln->source == E9K_DEBUG_AMI_SPRITE_SRC_DMA ? "" : "+latch");
            }
            remote_strAppend(&s, "]");
        }
        int n = e->attached ? 16 : 4;
        remote_strAppend(&s, ",\"colors\":[");
        for (int c = 0; c < n; c++) {
            uint32_t rgb = e->attached ? e->colors[c] : e->colors[((e->channel >> 1) * 4 + c) & 15];
            remote_strAppendf(&s, "%s\"#%06X\"", c ? "," : "", (unsigned)(rgb & 0xFFFFFFu));
        }
        remote_strAppend(&s, "]");
        if (pixels && e->lineCount) {
            const e9k_debug_ami_sprite_t *partner = libretro_host_amiga_spritesPartner(f, e);
            int w = libretro_host_amiga_spritesPixels(f, e, partner, pix, sizeof(pix));
            if (w > 0) {
                /* one string a line: a hex digit a pixel (0 transparent) */
                remote_strAppend(&s, ",\"pixels\":[");
                char row[72];
                for (int y = 0; y < e->lineCount; y++) {
                    for (int x = 0; x < w; x++) {
                        row[x] = "0123456789ABCDEF"[pix[y * w + x] & 15];
                    }
                    row[w] = '\0';
                    remote_strAppendf(&s, "%s\"%s\"", y ? "," : "", row);
                }
                remote_strAppend(&s, "]");
            }
        }
        remote_strAppend(&s, "}");
    }
    remote_strAppend(&s, "],\"channels_enabled\":[");
    for (int i = 0; i < 8; i++) {
        remote_strAppendf(&s, "%s%s", i ? "," : "", amiga_custom_ui_getSpriteChannelEnabled(i) ? "true" : "false");
    }
    remote_strAppend(&s, "]");
    remote_sendReply(&s);
}

static void
remote_appendSymKey(remote_str_t *s, const char *key, uint32_t addr)
{
    char sym[160];
    if (module_describeAddr(addr, sym, (int)sizeof(sym))) {
        remote_strAppendf(s, ",\"%s\":", key);
        remote_strAppendJsonString(s, sym);
    }
}

static void
remote_appendPlanesEnabled(remote_str_t *s)
{
    remote_strAppend(s, ",\"planes_enabled\":[");
    for (int i = 0; i < LIBRETRO_HOST_AMIGA_PLANES_MAX; i++) {
        remote_strAppendf(s, "%s%s", i ? "," : "", amiga_custom_ui_getBitplaneEnabled(i) ? "true" : "false");
    }
    remote_strAppend(s, "]");
}

/* planes | planes hide|show|solo <1-8> | planes all: the bitplanes as the last frame fetched them (the PLANES window) */
static void
remote_cmdPlanes(int argc, char **argv)
{
    if (!remote_requireAmiga()) {
        return;
    }
    const char *sub = argc >= 2 ? argv[1] : "";
    if (strcmp(sub, "hide") == 0 || strcmp(sub, "show") == 0 || strcmp(sub, "solo") == 0 || strcmp(sub, "all") == 0) {
        int all = strcmp(sub, "all") == 0;
        char *end = NULL;
        long n = argc >= 3 ? strtol(argv[2], &end, 0) : 0;
        if (!all && (argc < 3 || !end || *end || n < 1 || n > 8)) {
            remote_replyError("usage: planes hide|show|solo <1-8> | planes all");
            return;
        }
        for (int i = 0; i < LIBRETRO_HOST_AMIGA_PLANES_MAX; i++) {
            if (all || strcmp(sub, "solo") == 0) {
                amiga_custom_ui_setBitplaneEnabled(i, all || i == n - 1);
            } else if (i == n - 1) {
                amiga_custom_ui_setBitplaneEnabled(i, strcmp(sub, "show") == 0);
            }
        }
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true");
        remote_appendPlanesEnabled(&s);
        remote_sendReply(&s);
        return;
    }
    if (sub[0]) {
        remote_replyError("usage: planes | planes hide|show|solo <1-8> | planes all");
        return;
    }
    static libretro_host_amiga_planes_t pl;
    if (!libretro_host_amiga_planesCapture(&pl)) {
        remote_replyError("the core does not report the bitplanes");
        return;
    }
    char mode[96];
    libretro_host_amiga_planesModeText(&pl, mode, sizeof(mode));
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"frame_no\":%llu,\"aga\":%s,\"mode\":", (unsigned long long)pl.frameNo,
                      pl.aga ? "true" : "false");
    remote_strAppendJsonString(&s, mode);
    remote_strAppendf(&s, ",\"plane_count\":%d,\"hires\":%s,\"shres\":%s,\"lace\":%s,\"ham\":%s,\"ehb\":%s,"
                      "\"dual_playfield\":%s,\"bplcon0\":\"0x%04X\",\"bplcon1\":\"0x%04X\",\"bplcon2\":\"0x%04X\","
                      "\"bplcon3\":\"0x%04X\",\"bplcon4\":\"0x%04X\",\"fmode\":\"0x%04X\",\"pf1_scroll\":%d,"
                      "\"pf2_scroll\":%d,\"bpl1mod\":%d,\"bpl2mod\":%d,\"ddfstrt\":\"0x%02X\",\"ddfstop\":\"0x%02X\","
                      "\"diwstrt\":\"0x%04X\",\"diwstop\":\"0x%04X\",\"diw\":{\"x0\":%d,\"x1\":%d,\"y0\":%d,\"y1\":%d},"
                      "\"video_lines\":%d,\"fetch_first\":%d,\"fetch_last\":%d",
                      pl.planeCount, pl.hires ? "true" : "false", pl.shres ? "true" : "false",
                      pl.lace ? "true" : "false", pl.ham ? "true" : "false", pl.ehb ? "true" : "false",
                      pl.dpf ? "true" : "false", (unsigned)pl.bplcon0, (unsigned)pl.bplcon1, (unsigned)pl.bplcon2,
                      (unsigned)pl.bplcon3, (unsigned)pl.bplcon4, (unsigned)pl.fmode, pl.pf1Scroll, pl.pf2Scroll,
                      (int)(int16_t)pl.bpl1mod, (int)(int16_t)pl.bpl2mod, (unsigned)pl.ddfstrt, (unsigned)pl.ddfstop,
                      (unsigned)pl.diwstrt, (unsigned)pl.diwstop, pl.diwHStart, pl.diwHStop, pl.diwVStart,
                      pl.diwVStop, pl.videoLines, pl.fetchFirst, pl.fetchLast);
    remote_appendPlanesEnabled(&s);
    remote_strAppend(&s, ",\"planes\":[");
    int first = 1;
    for (int p = 0; p < LIBRETRO_HOST_AMIGA_PLANES_MAX; p++) {
        const libretro_host_amiga_plane_t *pi = &pl.plane[p];
        if (!pi->lines && p >= pl.planeCount) {
            continue;
        }
        remote_strAppendf(&s, "%s{\"plane\":%d,\"lines\":%d,\"first_line\":%d,\"last_line\":%d,\"ptr\":\"0x%06X\"",
                          first ? "" : ",", p + 1, pi->lines, pi->firstLine, pi->lastLine, (unsigned)pi->firstPtr);
        first = 0;
        if (pi->lines) {
            remote_appendSymKey(&s, "ptr_sym", pi->firstPtr);
        }
        remote_strAppendf(&s, ",\"step\":%d,\"bytes_per_line\":%d,\"modulo\":%d,\"jumps\":[", pi->step,
                          pi->bytesPerLine, pi->modulo);
        int shown = pi->jumpCount < LIBRETRO_HOST_AMIGA_PLANES_MAX_JUMPS ? pi->jumpCount
                                                                          : LIBRETRO_HOST_AMIGA_PLANES_MAX_JUMPS;
        for (int k = 0; k < shown; k++) {
            remote_strAppendf(&s, "%s{\"line\":%d,\"ptr\":\"0x%06X\"}", k ? "," : "", pi->jumpLine[k],
                              (unsigned)pi->jumpPtr[k]);
        }
        remote_strAppendf(&s, "],\"jump_count\":%d}", pi->jumpCount);
    }
    remote_strAppend(&s, "]");
    remote_sendReply(&s);
}

/* blits on|off | blits: the blits that showed in the last frame, grouped by caller (the Blitter Visualiser's record) */
static void
remote_sysStr(remote_str_t *s, const char *key, const char *value)
{
    remote_strAppendf(s, ",\"%s\":", key);
    remote_strAppendJsonString(s, value ? value : "");
}

static void
remote_sysLibs(remote_str_t *s, const char *key, const amiga_sys_lib_t *libs, int count)
{
    remote_strAppendf(s, ",\"%s\":[", key);
    for (int i = 0; i < count; i++) {
        const amiga_sys_lib_t *l = &libs[i];
        remote_strAppendf(s, "%s{\"addr\":\"0x%08X\"", i ? "," : "", (unsigned)l->addr);
        remote_sysStr(s, "name", l->name);
        remote_strAppendf(s, ",\"version\":%u,\"revision\":%u,\"open\":%u,\"neg_size\":%u,\"pos_size\":%u", l->version,
                          l->revision, l->openCnt, l->negSize, l->posSize);
        remote_sysStr(s, "id", l->idString);
        remote_strAppend(s, "}");
    }
    remote_strAppend(s, "]");
}

static void
remote_sysOs(remote_str_t *s, const amiga_sys_os_t *os, int fromSnapshot, int all)
{
    remote_strAppendf(s, ",\"exec\":{\"from_snapshot\":%s,\"frame\":%llu,\"exec_base\":\"0x%08X\",\"version\":%u,"
                      "\"revision\":%u,\"attn_flags\":\"0x%04X\",\"vblank_hz\":%u,\"power_hz\":%u,\"id_nest\":%d,"
                      "\"td_nest\":%d,\"this_task\":\"0x%08X\",\"max_loc_mem\":%u,\"sys_stack\":[\"0x%08X\",\"0x%08X\"],"
                      "\"truncated\":%s",
                      fromSnapshot ? "true" : "false", (unsigned long long)os->frameNo, (unsigned)os->execBase, os->version,
                      os->revision, os->attnFlags, os->vblankFreq, os->powerFreq, os->idNestCnt, os->tdNestCnt,
                      (unsigned)os->thisTask, (unsigned)os->maxLocMem, (unsigned)os->sysStkLower,
                      (unsigned)os->sysStkUpper, os->truncated ? "true" : "false");
    remote_sysStr(s, "id", os->idString);
    remote_strAppend(s, "}");
    if (all & 1) {
        remote_strAppend(s, ",\"regions\":[");
        for (int i = 0; i < os->regionCount; i++) {
            const amiga_sys_region_t *r = &os->regions[i];
            char memf[64];
            libretro_host_amiga_systemMemfText(r->attributes, memf, sizeof(memf));
            remote_strAppendf(s, "%s{\"addr\":\"0x%08X\"", i ? "," : "", (unsigned)r->addr);
            remote_sysStr(s, "name", r->name);
            remote_strAppendf(s, ",\"attributes\":\"0x%04X\"", r->attributes);
            remote_sysStr(s, "memf", memf);
            remote_strAppendf(s, ",\"pri\":%d,\"lower\":\"0x%08X\",\"upper\":\"0x%08X\",\"size\":%u,\"free\":%u,"
                              "\"largest\":%u,\"chunks\":%d}", r->pri, (unsigned)r->lower, (unsigned)r->upper,
                              (unsigned)(r->upper - r->lower), (unsigned)r->free, (unsigned)r->largest, r->chunkCount);
        }
        remote_strAppend(s, "]");
    }
    if (all & 2) {
        remote_strAppend(s, ",\"tasks\":[");
        for (int i = 0; i < os->taskCount; i++) {
            const amiga_sys_task_t *t = &os->tasks[i];
            remote_strAppendf(s, "%s{\"addr\":\"0x%08X\"", i ? "," : "", (unsigned)t->addr);
            remote_sysStr(s, "name", t->name);
            if (t->command[0]) {
                remote_sysStr(s, "command", t->command);
            }
            remote_strAppendf(s, ",\"type\":\"%s\",\"pri\":%d", t->type == 13 ? (t->cli ? "cli" : "process") : "task",
                              t->pri);
            remote_sysStr(s, "state", libretro_host_amiga_systemTaskStateName(t->state));
            remote_strAppendf(s, ",\"sp\":\"0x%08X\",\"stack\":[\"0x%08X\",\"0x%08X\"],\"sig_alloc\":\"0x%08X\","
                              "\"sig_wait\":\"0x%08X\",\"sig_recvd\":\"0x%08X\",\"segments\":[",
                              (unsigned)t->spReg, (unsigned)t->spLower, (unsigned)t->spUpper, (unsigned)t->sigAlloc,
                              (unsigned)t->sigWait, (unsigned)t->sigRecvd);
            for (int k = 0; k < t->segCount; k++) {
                remote_strAppendf(s, "%s{\"start\":\"0x%08X\",\"size\":%u}", k ? "," : "", (unsigned)t->segs[k].start,
                                  (unsigned)t->segs[k].size);
            }
            remote_strAppend(s, "]}");
        }
        remote_strAppend(s, "]");
    }
    if (all & 4) {
        remote_sysLibs(s, "libraries", os->libs, os->libCount);
        remote_sysLibs(s, "devices", os->devs, os->devCount);
        remote_sysLibs(s, "resources", os->res, os->resCount);
    }
    if (all & 8) {
        remote_strAppend(s, ",\"servers\":[");
        for (int i = 0; i < os->serverCount; i++) {
            const amiga_sys_server_t *sv = &os->servers[i];
            remote_strAppendf(s, "%s{\"int\":\"%s\",\"server\":%s,\"pri\":%d,\"code\":\"0x%08X\",\"data\":\"0x%08X\"",
                              i ? "," : "", libretro_host_amiga_systemIntName(sv->intNum), sv->isServer ? "true" : "false",
                              sv->pri, (unsigned)sv->code, (unsigned)sv->data);
            remote_sysStr(s, "name", sv->name);
            remote_appendSymKey(s, "code_sym", sv->code);
            remote_strAppend(s, "}");
        }
        remote_strAppend(s, "]");
    }
}

/* system [all|machine|memory|tasks|libs|interrupts] | system owners [<start> <end>] | system track|break on|off |
   system reset */
static void
remote_cmdSystem(int argc, char **argv)
{
    if (!remote_requireAmiga()) {
        return;
    }
    const char *sub = argc >= 2 ? argv[1] : "all";
    if ((strcmp(sub, "track") == 0 || strcmp(sub, "break") == 0) && argc >= 3) {
        int on = strcmp(argv[2], "on") == 0;
        if (strcmp(sub, "track") == 0) {
            libretro_host_amiga_systemSetTracking(on);
        } else {
            libretro_host_amiga_systemSetBreakOnTakeover(on);
        }
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"tracking\":%s,\"break_on_takeover\":%s",
                          libretro_host_amiga_systemGetTracking() ? "true" : "false",
                          libretro_host_amiga_systemGetBreakOnTakeover() ? "true" : "false");
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "reset") == 0) {
        libretro_host_amiga_systemReset();
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true");
        remote_sendReply(&s);
        return;
    }
    int parts = 0;           /* 1 regions, 2 tasks, 4 libs, 8 servers, 16 machine, 32 owners */
    if (strcmp(sub, "all") == 0) {
        parts = 1 | 2 | 4 | 8 | 16;
    } else if (strcmp(sub, "machine") == 0) {
        parts = 16;
    } else if (strcmp(sub, "memory") == 0) {
        parts = 1 | 16;
    } else if (strcmp(sub, "tasks") == 0) {
        parts = 2;
    } else if (strcmp(sub, "libs") == 0) {
        parts = 4;
    } else if (strcmp(sub, "interrupts") == 0) {
        parts = 8;
    } else if (strcmp(sub, "owners") == 0) {
        parts = 32;
    } else {
        remote_replyError("usage: system [all|machine|memory|tasks|libs|interrupts] | system owners [<start> <end>] | "
                          "system track|break on|off | system reset");
        return;
    }
    const amiga_sys_t *sys = libretro_host_amiga_systemRefresh();
    if (!sys) {
        remote_replyError("no Amiga core running");
        return;
    }
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"frame\":%llu", (unsigned long long)libretro_host_getFrameCount());
    remote_sysStr(&s, "os_state", libretro_host_amiga_systemStateName(sys->state));
    {
        static const char *const keys[] = { "unknown", "running", "forbid", "disabled", "vectors", "gone" };
        remote_strAppendf(&s, ",\"os\":\"%s\",\"os_since\":%llu,\"tracking\":%s,\"break_on_takeover\":%s",
                          keys[sys->state], (unsigned long long)sys->stateSince,
                          libretro_host_amiga_systemGetTracking() ? "true" : "false",
                          libretro_host_amiga_systemGetBreakOnTakeover() ? "true" : "false");
    }
    if (sys->takenFrame) {
        remote_strAppendf(&s, ",\"taken_over\":{\"frame\":%llu,\"pc\":\"0x%06X\"", (unsigned long long)sys->takenFrame,
                          (unsigned)sys->takenPc);
        remote_appendSymKey(&s, "pc_sym", sys->takenPc);
        remote_sysStr(&s, "why", sys->takenWhy);
        remote_strAppend(&s, "}");
    }
    if (parts & 16) {
        const e9k_debug_ami_system_t *m = &sys->machine;
        remote_strAppendf(&s, ",\"machine\":{\"reported\":%s", sys->hasMachine ? "true" : "false");
        remote_sysStr(&s, "model", sys->modelName);
        remote_sysStr(&s, "cpu", sys->cpuName);
        remote_sysStr(&s, "chipset", sys->chipsetName);
        if (sys->hasMachine) {
            remote_strAppendf(&s, ",\"cpu_model\":%d,\"fpu_model\":%d,\"chipset_mask\":%u,\"aga\":%s,\"ntsc\":%s,"
                              "\"address_space_24\":%s,\"chip_size\":%u,\"slow_size\":%u,\"fast_size\":[%u,%u,%u,%u],"
                              "\"z3_size\":[%u,%u,%u,%u],\"vbr\":\"0x%08X\",\"usp\":\"0x%08X\",\"ssp\":\"0x%08X\","
                              "\"supervisor\":%s,\"ipl\":%d,\"intena\":\"0x%04X\",\"intreq\":\"0x%04X\",\"dmacon\":\"0x%04X\"",
                              m->cpuModel, m->fpuModel, (unsigned)m->chipsetMask, (m->chipsetMask & 4) ? "true" : "false",
                              m->ntsc ? "true" : "false", m->addressSpace24 ? "true" : "false", (unsigned)m->chipSize,
                              (unsigned)m->slowSize, (unsigned)m->fastSize[0], (unsigned)m->fastSize[1],
                              (unsigned)m->fastSize[2], (unsigned)m->fastSize[3], (unsigned)m->z3Size[0],
                              (unsigned)m->z3Size[1], (unsigned)m->z3Size[2], (unsigned)m->z3Size[3], (unsigned)m->vbr,
                              (unsigned)m->usp, (unsigned)m->isp, m->supervisor ? "true" : "false", m->intmask,
                              m->intena, m->intreq, m->dmacon);
            remote_sysStr(&s, "rom_file", m->romFile);
        }
        remote_strAppend(&s, "}");
        const amiga_sys_kick_t *k = &sys->kick;
        remote_strAppendf(&s, ",\"kickstart\":{\"found\":%s", k->found ? "true" : "false");
        if (k->found) {
            remote_strAppendf(&s, ",\"base\":\"0x%06X\",\"size\":%u,\"version\":%u,\"revision\":%u,\"checksum\":\"0x%08X\","
                              "\"checksum_ok\":%s", (unsigned)k->base, (unsigned)k->size, k->version, k->revision,
                              (unsigned)k->checksum, k->checksumOk ? "true" : "false");
            remote_sysStr(&s, "name", k->name);
            remote_sysStr(&s, "id", k->idString);
        }
        remote_strAppend(&s, "},\"banks\":[");
        for (int i = 0; i < sys->bankCount; i++) {
            const e9k_debug_ami_bank_t *b = &sys->banks[i];
            remote_strAppendf(&s, "%s{\"start\":\"0x%08X\",\"size\":%u,\"memory\":%u,\"ram\":%s,\"rom\":%s,\"chip\":%s,"
                              "\"io\":%s", i ? "," : "", (unsigned)b->start, (unsigned)b->size, (unsigned)b->bankSize,
                              (b->flags & E9K_DEBUG_AMI_BANK_RAM) ? "true" : "false",
                              (b->flags & E9K_DEBUG_AMI_BANK_ROM) ? "true" : "false",
                              (b->flags & E9K_DEBUG_AMI_BANK_CHIPRAM) ? "true" : "false",
                              (b->flags & E9K_DEBUG_AMI_BANK_IO) ? "true" : "false");
            if (b->mirrorOf != 0xffffffffu) {
                remote_strAppendf(&s, ",\"mirror_of\":\"0x%08X\"", (unsigned)b->mirrorOf);
            }
            remote_sysStr(&s, "name", b->name);
            remote_strAppend(&s, "}");
        }
        remote_strAppend(&s, "]");
    }
    if (parts & 8) {
        remote_strAppend(&s, ",\"vectors\":[");
        for (int l = 0; l < 7; l++) {
            const amiga_sys_vector_t *v = &sys->vectors[l];
            remote_strAppendf(&s, "%s{\"level\":%d,\"addr\":\"0x%08X\",\"handler\":\"0x%08X\",\"in_rom\":%s", l ? "," : "",
                              v->level, (unsigned)v->addr, (unsigned)v->handler, v->inRom ? "true" : "false");
            remote_appendSymKey(&s, "handler_sym", v->handler);
            remote_strAppend(&s, "}");
        }
        remote_strAppend(&s, "]");
    }
    if (parts & 15) {
        const amiga_sys_os_t *os = NULL;
        int snap = 0;
        if (sys->os.valid && sys->state < AMIGA_SYS_OS_GONE) {
            os = &sys->os;
        } else if (sys->hasSnapshot) {
            os = &sys->snapshot;
            snap = 1;
        }
        if (os) {
            remote_sysOs(&s, os, snap, parts & 15);
        }
    }
    if (parts & 32) {
        uint32_t from = 0;
        uint32_t to = 0xffffffffu;
        if (argc >= 4) {
            from = (uint32_t)strtoul(argv[2], NULL, 0);
            to = (uint32_t)strtoul(argv[3], NULL, 0);
        }
        static amiga_sys_owner_t owners[AMIGA_SYS_OWNERS];
        int n = libretro_host_amiga_systemOwnersIn(sys, from, to, owners, AMIGA_SYS_OWNERS);
        remote_strAppendf(&s, ",\"owner_count\":%d,\"owners\":[", n);
        for (int i = 0; i < n; i++) {
            const amiga_sys_owner_t *o = &owners[i];
            remote_strAppendf(&s, "%s{\"start\":\"0x%08X\",\"end\":\"0x%08X\",\"size\":%u,\"kind\":\"%s\",\"before_takeover\":%s",
                              i ? "," : "", (unsigned)o->start, (unsigned)o->end, (unsigned)(o->end - o->start),
                              libretro_host_amiga_systemOwnerKindName(o->kind), o->fromSnapshot ? "true" : "false");
            remote_sysStr(&s, "name", o->name);
            remote_strAppend(&s, "}");
        }
        remote_strAppend(&s, "]");
    }
    remote_sendReply(&s);
}

static void
remote_cmdBlits(int argc, char **argv)
{
    if (!remote_requireAmiga()) {
        return;
    }
    const char *sub = argc >= 2 ? argv[1] : "";
    if (strcmp(sub, "on") == 0 || strcmp(sub, "off") == 0) {
        amiga_custom_ui_setBlitterVisEnabled(strcmp(sub, "on") == 0);
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"blitter_visualiser\":%s",
                          amiga_custom_ui_getBlitterVisEnabled() ? "true" : "false");
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "bycaller") == 0 && argc >= 3) {
        amiga_blittervis_setColorByCaller(strcmp(argv[2], "on") == 0);
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"by_caller\":%s", amiga_blittervis_getColorByCaller() ? "true" : "false");
        remote_sendReply(&s);
        return;
    }
    if (sub[0]) {
        remote_replyError("usage: blits [on|off] | blits bycaller on|off");
        return;
    }
    static libretro_host_amiga_blits_t bl;
    if (!libretro_host_amiga_blitsCapture(&bl)) {
        remote_replyError("the Blitter Visualiser is off: send 'blits on', run a frame, then 'blits'");
        return;
    }
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"frame_no\":%llu,\"frame_w\":%d,\"frame_h\":%d,\"blit_count\":%d,"
                      "\"dropped\":%d,\"callers\":[", (unsigned long long)bl.frameNo, bl.frameW, bl.frameH,
                      bl.blitCount, bl.dropped);
    for (int i = 0; i < bl.callerCount; i++) {
        const libretro_host_amiga_blit_caller_t *c = &bl.callers[i];
        char ch[5] = { (c->channels & 8) ? 'A' : '-', (c->channels & 4) ? 'B' : '-', (c->channels & 2) ? 'C' : '-',
                       (c->channels & 1) ? 'D' : '-', 0 };
        remote_strAppendf(&s, "%s{\"addr\":\"0x%06X\",\"copper\":%s", i ? "," : "", (unsigned)c->addr,
                          c->copper ? "true" : "false");
        if (!c->copper) {
            remote_appendSymKey(&s, "sym", c->addr);
        }
        remote_strAppendf(&s, ",\"blits\":%d,\"words\":%u,\"channels\":\"%s\",\"minterm\":\"0x%02X\",\"mixed\":%s,"
                          "\"area\":{\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d},\"list\":[",
                          c->blits, (unsigned)c->words, ch, (unsigned)c->minterm, c->mixed ? "true" : "false", c->x0,
                          c->y0, c->x1 - c->x0 + 1, c->y1 - c->y0 + 1);
        int n = 0;
        for (int k = 0; k < bl.blitCount && n < 32; k++) {
            const libretro_host_amiga_blit_t *b = &bl.blits[k];
            if (b->caller != i) {
                continue;
            }
            remote_strAppendf(&s, "%s{\"width_words\":%u,\"height\":%u,\"line\":%s,\"d\":\"0x%06X\",\"x\":%d,\"y\":%d,"
                              "\"w\":%d,\"h\":%d}", n ? "," : "", (unsigned)b->info.widthWords,
                              (unsigned)b->info.heightLines, b->info.lineMode ? "true" : "false",
                              (unsigned)b->info.channelDAddr, b->x0, b->y0, b->x1 - b->x0 + 1, b->y1 - b->y0 + 1);
            n++;
        }
        remote_strAppend(&s, "]}");
    }
    remote_strAppend(&s, "]");
    remote_sendReply(&s);
}

/* layout [reset | show|hide|float|dock <id> | set <text>]: the dock arrangement (as the console command), with every
 * panel's state. */
static void
remote_cmdLayout(int argc, char **argv)
{
    char err[2200];
    if (!ui_layoutRun(argc, argv, err, sizeof(err))) {
        remote_replyError(err);
        return;
    }
    char text[2048];
    if (!ui_layoutText(text, sizeof(text))) {
        remote_replyError("no layout");
        return;
    }
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true,\"layout\":");
    remote_strAppendJsonString(&s, text);
    remote_strAppend(&s, ",\"panels\":[");
    int first = 1;
    for (int i = 0; i < ui_layoutPanelCount(); i++) {
        ui_layout_panel_t p;
        if (!ui_layoutPanel(i, &p)) {
            continue;
        }
        remote_strAppend(&s, first ? "{\"id\":" : ",{\"id\":");
        first = 0;
        remote_strAppendJsonString(&s, p.id ? p.id : "");
        remote_strAppend(&s, ",\"title\":");
        remote_strAppendJsonString(&s, p.title ? p.title : "");
        /* a closed tool window keeps its place in the tree as a placeholder: "closed" */
        const char *where = p.hidden ? "hidden" : (p.tool && !p.open) ? "closed" : p.floating ? "floating" :
                            p.docked ? "docked" : "window";
        remote_strAppendf(&s, ",\"where\":\"%s\",\"fixed\":%s,\"tool\":%s,\"open\":%s}", where,
                          p.fixed ? "true" : "false", p.tool ? "true" : "false", p.open ? "true" : "false");
    }
    remote_strAppend(&s, "]");
    remote_sendReply(&s);
}

static void
remote_cmdCustom(int argc, char **argv)
{
    if (!remote_requireAmiga()) {
        return;
    }
    const e9k_debug_ami_custom_reg_state_t *regs = libretro_host_amiga_getCustomRegs();
    if (!regs) {
        remote_replyError("the core does not report custom registers");
        return;
    }
    const char *filter = argc >= 2 ? argv[1] : NULL;
    int all = argc >= 3 && strcmp(argv[2], "all") == 0;
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true,\"registers\":[");
    int first = 1;
    for (int i = 0; i < 256; ++i) {
        uint16_t offset = (uint16_t)(i * 2);
        const char *name = remote_regName(offset);
        if (!all && regs[i].pc == 0) {
            continue;   /* never written */
        }
        if (!remote_matchFilter(name, filter)) {
            continue;
        }
        if (!first) {
            remote_strAppend(&s, ",");
        }
        first = 0;
        remote_strAppend(&s, "{\"name\":");
        remote_strAppendJsonString(&s, name);
        remote_strAppendf(&s, ",\"offset\":\"0x%03X\",\"value\":\"0x%04X\"", (unsigned)offset, (unsigned)regs[i].value);
        if (regs[i].pc) {
            uint32_t src = regs[i].pc & 0x00fffffeu;
            remote_strAppendf(&s, ",\"source\":\"%s\",\"source_addr\":\"0x%06X\"", (regs[i].pc & 1u) ? "copper" : "cpu",
                              (unsigned)src);
            remote_appendSourceSym(&s, src);
        }
        remote_strAppend(&s, "}");
    }
    remote_strAppend(&s, "]");
    remote_sendReply(&s);
}

/* Decode one copper instruction into JSON fields (no braces). */
static void
remote_appendCopperInsn(remote_str_t *s, uint16_t w1, uint16_t w2)
{
    remote_strAppendf(s, ",\"words\":\"%04X %04X\"", (unsigned)w1, (unsigned)w2);
    if (!(w1 & 1u)) {
        uint16_t reg = (uint16_t)(w1 & 0x01feu);
        remote_strAppendf(s, ",\"op\":\"MOVE\",\"reg\":");
        remote_strAppendJsonString(s, remote_regName(reg));
        remote_strAppendf(s, ",\"value\":\"0x%04X\"", (unsigned)w2);
        return;
    }
    if (w1 == 0xFFFFu && w2 == 0xFFFEu) {
        remote_strAppend(s, ",\"op\":\"END\"");
        return;
    }
    unsigned vp = (w1 >> 8) & 0xffu, hp = w1 & 0xfeu;
    unsigned ve = (w2 >> 8) & 0x7fu, he = w2 & 0xfeu;
    remote_strAppendf(s, ",\"op\":\"%s\",\"vpos\":%u,\"hpos\":%u", (w2 & 1u) ? "SKIP" : "WAIT", vp, hp);
    if (ve != 0x7fu || he != 0xfeu) {
        remote_strAppendf(s, ",\"vmask\":\"0x%02X\",\"hmask\":\"0x%02X\"", ve, he);
    }
    if (!(w2 & 0x8000u)) {
        remote_strAppend(s, ",\"blitter_wait\":true");
    }
}

static void
remote_cmdCopperList(int argc, char **argv)
{
    uint32_t addr = 0, max = 256;
    int ai = 2;
    if (argc > ai && strncmp(argv[ai], "max=", 4) != 0) {
        if (!remote_parseAddr(argv[ai], &addr)) {
            remote_replyError("usage: copper list [addr] [max=N]");
            return;
        }
        ai++;
    }
    if (argc > ai && strncmp(argv[ai], "max=", 4) == 0 && (!remote_parseU32(argv[ai] + 4, &max) || max == 0)) {
        remote_replyError("usage: copper list [addr] [max=N]");
        return;
    }
    if (max > 4096) {
        max = 4096;
    }
    if (!addr) {
        const e9k_debug_ami_custom_reg_state_t *regs = libretro_host_amiga_getCustomRegs();
        if (!regs) {
            remote_replyError("no custom register state; pass the copper list address");
            return;
        }
        addr = ((uint32_t)regs[0x080 / 2].value << 16) | regs[0x082 / 2].value;   /* COP1LCH:COP1LCL */
        if (!addr) {
            remote_replyError("COP1LC has not been written; pass the copper list address");
            return;
        }
    }
    addr &= 0x00fffffeu;
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"addr\":\"0x%06X\"", (unsigned)addr);
    remote_appendSourceSym(&s, addr);
    remote_strAppend(&s, ",\"instructions\":[");
    int ended = 0;
    uint32_t i = 0;
    for (; i < max; ++i) {
        uint8_t b[4];
        uint32_t a = addr + i * 4;
        if (!libretro_host_debugReadMemory(a, b, 4)) {
            break;
        }
        uint16_t w1 = (uint16_t)((b[0] << 8) | b[1]);
        uint16_t w2 = (uint16_t)((b[2] << 8) | b[3]);
        if (i) {
            remote_strAppend(&s, ",");
        }
        remote_strAppendf(&s, "{\"addr\":\"0x%06X\"", (unsigned)a);
        remote_appendCopperInsn(&s, w1, w2);
        remote_strAppend(&s, "}");
        if (w1 == 0xFFFFu && w2 == 0xFFFEu) {
            ended = 1;
            i++;
            break;
        }
    }
    remote_strAppendf(&s, "],\"count\":%u,\"ended\":%s", (unsigned)i, ended ? "true" : "false");
    remote_sendReply(&s);
}

static void
remote_cmdCopperFrame(int argc, char **argv)
{
    uint32_t max = 512;
    const char *filter = NULL;
    for (int i = 2; i < argc; ++i) {
        if (strncmp(argv[i], "max=", 4) == 0) {
            if (!remote_parseU32(argv[i] + 4, &max) || max == 0) {
                remote_replyError("usage: copper frame [max=N] [filter]");
                return;
            }
        } else {
            filter = argv[i];
        }
    }
    int *debugCopper = debugger.amigaDebug.debugCopper;
    if (!debugCopper || !*debugCopper) {
        remote_replyError("copper recording is off: 'copper debug on', run a frame, then ask again");
        return;
    }
    const e9k_debug_ami_copper_debug_frame_view_t *view =
        libretro_host_amiga_getCopperDebugFrameView(E9K_DEBUG_AMI_COPPER_DEBUG_FRAME_LATEST_COMPLETE);
    if (!view || !view->records) {
        remote_replyError("no recorded copper frame yet: run a frame");
        return;
    }
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"frame\":%d,\"recorded\":%u,\"instructions\":[",
                      (int)view->info.frameNumber, (unsigned)view->info.recordCount);
    uint32_t shown = 0;
    for (uint32_t i = 0; i < view->info.recordCount && shown < max; ++i) {
        const e9k_debug_ami_copper_debug_raw_record_t *r = &view->records[i];
        if (filter) {
            const char *name = (r->w1 & 1u) ? ((r->w2 & 1u) ? "SKIP" : "WAIT") : remote_regName((uint16_t)(r->w1 & 0x1feu));
            if (!remote_matchFilter(name, filter)) {
                continue;
            }
        }
        if (shown) {
            remote_strAppend(&s, ",");
        }
        remote_strAppendf(&s, "{\"addr\":\"0x%06X\",\"at_vpos\":%d,\"at_hpos\":%d",
                          (unsigned)(r->addr & 0x00ffffffu), (int)r->vpos, (int)r->hpos);
        remote_appendCopperInsn(&s, r->w1, r->w2);
        remote_strAppend(&s, "}");
        shown++;
    }
    remote_strAppendf(&s, "],\"shown\":%u", (unsigned)shown);
    remote_sendReply(&s);
}

static void
remote_cmdCopper(int argc, char **argv)
{
    if (!remote_requireAmiga()) {
        return;
    }
    const char *sub = argc >= 2 ? argv[1] : "list";
    if (strcmp(sub, "list") == 0) {
        remote_cmdCopperList(argc, argv);
    } else if (strcmp(sub, "frame") == 0) {
        remote_cmdCopperFrame(argc, argv);
    } else if (strcmp(sub, "debug") == 0) {
        int *debugCopper = debugger.amigaDebug.debugCopper;
        if (!debugCopper) {
            remote_replyError("the core does not offer copper recording");
            return;
        }
        if (argc >= 3) {
            *debugCopper = strcmp(argv[2], "on") == 0 ? 1 : 0;
        }
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"copper_debug\":%s", *debugCopper ? "true" : "false");
        remote_sendReply(&s);
    } else {
        remote_replyError("usage: copper list [addr] [max=N] | copper frame [max=N] [filter] | copper debug on|off");
    }
}

/* Latest frame of the custom register write log. */
static e9k_debug_ami_custom_log_entry_t *remote_customLog;
static size_t remote_customLogCount;
static uint32_t remote_customLogDropped;
static uint64_t remote_customLogFrame;
static int remote_customLogOn;

void
remote_onCustomLogFrame(const void *entries, size_t count, uint32_t dropped, uint64_t frameNo)
{
    if (!remote_customLogOn) {
        return;
    }
    e9k_debug_ami_custom_log_entry_t *copy = NULL;
    if (count) {
        copy = (e9k_debug_ami_custom_log_entry_t *)malloc(count * sizeof(*copy));
        if (!copy) {
            return;
        }
        memcpy(copy, entries, count * sizeof(*copy));
    }
    free(remote_customLog);
    remote_customLog = copy;
    remote_customLogCount = count;
    remote_customLogDropped = dropped;
    remote_customLogFrame = frameNo;
}

static void
remote_cmdCustomLog(int argc, char **argv)
{
    if (!remote_requireAmiga()) {
        return;
    }
    if (argc >= 2 && (strcmp(argv[1], "on") == 0 || strcmp(argv[1], "off") == 0)) {
        int on = strcmp(argv[1], "on") == 0;
        if (!amiga_logger_want(AMIGA_LOGGER_REMOTE, on)) {
            remote_replyError("the core does not offer the custom register logger");
            return;
        }
        remote_customLogOn = on;
        if (!on) {
            free(remote_customLog);
            remote_customLog = NULL;
            remote_customLogCount = 0;
        }
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"logging\":%s", on ? "true" : "false");
        remote_sendReply(&s);
        return;
    }
    if (!remote_customLogOn) {
        remote_replyError("the write log is off: 'customlog on', run a frame, then ask again");
        return;
    }
    const char *filter = NULL;
    const char *source = NULL;
    uint32_t max = 500;
    for (int i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "max=", 4) == 0) {
            if (!remote_parseU32(argv[i] + 4, &max) || max == 0) {
                remote_replyError("usage: customlog [filter] [source=copper|cpu] [max=N]");
                return;
            }
        } else if (strncmp(argv[i], "source=", 7) == 0) {
            source = argv[i] + 7;
        } else {
            filter = argv[i];
        }
    }
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"frame\":%llu,\"writes\":%u,\"dropped\":%u,\"entries\":[",
                      (unsigned long long)remote_customLogFrame, (unsigned)remote_customLogCount,
                      (unsigned)remote_customLogDropped);
    uint32_t shown = 0;
    for (size_t i = 0; i < remote_customLogCount && shown < max; ++i) {
        const e9k_debug_ami_custom_log_entry_t *e = &remote_customLog[i];
        const char *name = remote_regName(e->reg);
        if (!remote_matchFilter(name, filter)) {
            continue;
        }
        if (source && ((strcmp(source, "copper") == 0) != (e->sourceIsCopper != 0))) {
            continue;
        }
        if (shown) {
            remote_strAppend(&s, ",");
        }
        remote_strAppendf(&s, "{\"vpos\":%u,\"hpos\":%u,\"reg\":", (unsigned)e->vpos, (unsigned)e->hpos);
        remote_strAppendJsonString(&s, name);
        remote_strAppendf(&s, ",\"value\":\"0x%04X\",\"source\":\"%s\",\"source_addr\":\"0x%06X\"",
                          (unsigned)e->value, e->sourceIsCopper ? "copper" : "cpu",
                          (unsigned)(e->sourceAddr & 0x00ffffffu));
        remote_appendSourceSym(&s, e->sourceAddr & 0x00ffffffu);
        remote_strAppend(&s, "}");
        shown++;
    }
    remote_strAppendf(&s, "],\"shown\":%u", (unsigned)shown);
    remote_sendReply(&s);
}

static void
remote_cmdWhere(int argc, char **argv)
{
    uint32_t addr = 0;
    if (argc < 2 || !remote_parseAddr(argv[1], &addr)) {
        remote_replyError("usage: where <addr|symbol>");
        return;
    }
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"addr\":\"0x%06X\"", (unsigned)addr);
    char desc[160];
    if (module_describeAddr(addr, desc, (int)sizeof(desc))) {
        remote_strAppend(&s, ",\"sym\":");
        remote_strAppendJsonString(&s, desc);
    }
    remote_sendReply(&s);
}

static void
remote_videoRecordJson(remote_str_t *s, const video_record_status_t *st)
{
    remote_strAppend(s, ",\"path\":");
    remote_strAppendJsonString(s, st->path);
    remote_strAppendf(s, ",\"kind\":\"%s\",\"frames\":%llu,\"held\":%llu,\"lost\":%llu,\"samples\":%llu,\"queued\":%d,"
                      "\"width\":%d,\"height\":%d,\"out_width\":%d,\"out_height\":%d,\"fps\":%.4f,\"seconds\":%.3f,"
                      "\"elapsed\":%.2f",
                      st->kind, (unsigned long long)st->frames, (unsigned long long)st->held,
                      (unsigned long long)st->lost, (unsigned long long)st->samples, st->queued, st->width, st->height,
                      st->outWidth, st->outHeight, st->fps, st->seconds, st->elapsed);
}

/* video record on [path] [scale=N] | off | status */
static void
remote_cmdVideoRecord(int argc, char **argv)
{
    const char *sub = argc >= 3 ? argv[2] : "status";
    video_record_status_t st;
    char err[512];
    if (strcmp(sub, "on") == 0 || strcmp(sub, "start") == 0) {
        const char *path = NULL;
        int scale = 0;
        for (int i = 3; i < argc; ++i) {
            if (strncmp(argv[i], "scale=", 6) == 0) {
                scale = atoi(argv[i] + 6);
            } else if (!path) {
                path = argv[i];
            }
        }
        if (!video_record_start(path, scale, err, sizeof(err))) {
            remote_replyError(err);
            return;
        }
        video_record_getStatus(&st, NULL, 0);
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true,\"recording\":true,\"path\":");
        remote_strAppendJsonString(&s, st.path);
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "off") == 0 || strcmp(sub, "stop") == 0) {
        if (!video_record_stop(&st, err, sizeof(err))) {
            remote_replyError(err);
            return;
        }
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true,\"recording\":false");
        remote_videoRecordJson(&s, &st);
        remote_sendReply(&s);
        return;
    }
    if (strcmp(sub, "status") != 0) {
        remote_replyError("usage: video record on [path] [scale=N] | off | status");
        return;
    }
    video_record_getStatus(&st, err, sizeof(err));
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"recording\":%s", st.active ? "true" : "false");
    if (st.active) {
        remote_videoRecordJson(&s, &st);
    }
    if (err[0]) {
        remote_strAppend(&s, ",\"error\":");
        remote_strAppendJsonString(&s, err);
    }
    remote_sendReply(&s);
}

/* video export status: the running job's progress, or the last one's outcome */
static void
remote_cmdVideoExportStatus(int cancelling)
{
    video_export_progress_t p;
    video_export_getProgress(&p);
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"running\":%s", p.active ? "true" : "false");
    if (p.active) {
        remote_strAppend(&s, ",\"path\":");
        remote_strAppendJsonString(&s, p.path);
        remote_strAppendf(&s, ",\"from\":%llu,\"to\":%llu,\"done\":%llu,\"total\":%llu,\"elapsed\":%.2f,"
                          "\"eta\":%.2f,\"finishing\":%s,\"cancelling\":%s",
                          (unsigned long long)p.from, (unsigned long long)p.to, (unsigned long long)p.done,
                          (unsigned long long)p.total, p.elapsed, p.eta, p.finishing ? "true" : "false",
                          (p.cancelling || cancelling) ? "true" : "false");
    }
    video_export_last_t last;
    video_export_getLast(&last);
    if (last.ended) {
        remote_strAppendf(&s, ",\"last\":{\"ok\":%s,\"cancelled\":%s,\"from\":%llu,\"to\":%llu,\"path\":",
                          last.ok ? "true" : "false", last.cancelled ? "true" : "false",
                          (unsigned long long)last.from, (unsigned long long)last.to);
        remote_strAppendJsonString(&s, last.path);
        remote_strAppendf(&s, ",\"kind\":\"%s\",\"frames\":%llu,\"samples\":%llu,\"seconds\":%.2f",
                          last.result.kind, (unsigned long long)last.result.frames,
                          (unsigned long long)last.result.samples, last.result.seconds);
        if (last.err[0]) {
            remote_strAppend(&s, ",\"error\":");
            remote_strAppendJsonString(&s, last.err);
        }
        remote_strAppend(&s, "}");
    }
    remote_sendReply(&s);
}

/* video export <from> <to> <path> [scale=N] | video export loop <path> [scale=N] | video record ... |
 * video [ffmpeg [path|auto]] */
static void
remote_cmdVideo(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "record") == 0) {
        remote_cmdVideoRecord(argc, argv);
        return;
    }
    if (argc < 2 || strcmp(argv[1], "ffmpeg") == 0) {
        if (argc >= 3) {
            video_writer_setFfmpegPath(strcmp(argv[2], "auto") == 0 ? NULL : argv[2]);
        }
        const char *ffmpeg = video_writer_ffmpegPath();
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true,\"ffmpeg\":");
        if (ffmpeg) {
            remote_strAppendJsonString(&s, ffmpeg);
        } else {
            remote_strAppend(&s, "null");
        }
        uint64_t a = 0, b = 0;
        if (frame_stats_ui_getLoop(&a, &b, NULL)) {
            remote_strAppendf(&s, ",\"loop\":[%llu,%llu]", (unsigned long long)a, (unsigned long long)b);
        }
        remote_strAppendf(&s, ",\"recording\":%s,\"exporting\":%s", video_record_isActive() ? "true" : "false",
                          video_export_isBusy() ? "true" : "false");
        remote_sendReply(&s);
        return;
    }
    if (strcmp(argv[1], "export") != 0) {
        remote_replyError("usage: video [ffmpeg [path|auto]] | video export <from> <to>|loop <path> [scale=N] [wait=0] | "
                          "video export status|cancel | "
                          "video record on [path] [scale=N]|off|status");
        return;
    }
    if (argc >= 3 && (strcmp(argv[2], "status") == 0 || strcmp(argv[2], "cancel") == 0)) {
        int cancelled = strcmp(argv[2], "cancel") == 0 ? video_export_cancel() : 0;
        if (strcmp(argv[2], "cancel") == 0 && !cancelled) {
            remote_replyError("no video export is running");
            return;
        }
        remote_cmdVideoExportStatus(cancelled);
        return;
    }
    uint64_t from = 0, to = 0;
    int next = 0;
    if (argc >= 4 && strcmp(argv[2], "loop") == 0) {
        if (!frame_stats_ui_getLoop(&from, &to, NULL)) {
            remote_replyError("no stats loop range");
            return;
        }
        next = 3;
    } else if (argc >= 5) {
        char *e1 = NULL, *e2 = NULL;
        from = strtoull(argv[2], &e1, 10);
        to = strtoull(argv[3], &e2, 10);
        if (e1 == argv[2] || *e1 || e2 == argv[3] || *e2) {
            remote_replyError("usage: video export <from> <to> <path> [scale=N]");
            return;
        }
        next = 4;
    } else {
        remote_replyError("usage: video export <from> <to>|loop <path> [scale=N]");
        return;
    }
    int scale = 0;
    int wait = 1;
    for (int i = next + 1; i < argc; ++i) {
        if (strncmp(argv[i], "scale=", 6) == 0) {
            scale = atoi(argv[i] + 6);
        } else if (strncmp(argv[i], "wait=", 5) == 0) {
            wait = atoi(argv[i] + 5) != 0;
        }
    }
    video_export_result_t r;
    char err[512];
    if (!wait) {
        /* a job the main loop runs (with the GUI's progress window); video export status / cancel follow it */
        if (!video_export_ui_start(from, to, argv[next], scale, err, sizeof(err))) {
            remote_replyError(err);
            return;
        }
        remote_cmdVideoExportStatus(0);
        return;
    }
    if (!video_export_range(from, to, argv[next], scale, &r, err, sizeof(err))) {
        remote_replyError(err);
        return;
    }
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true,\"path\":");
    remote_strAppendJsonString(&s, argv[next]);
    remote_strAppendf(&s, ",\"kind\":\"%s\",\"from\":%llu,\"to\":%llu,\"frames\":%llu,\"samples\":%llu,"
                      "\"width\":%d,\"height\":%d,\"out_width\":%d,\"out_height\":%d,\"fps\":%.4f,\"seconds\":%.2f",
                      r.kind, (unsigned long long)from, (unsigned long long)to, (unsigned long long)r.frames,
                      (unsigned long long)r.samples, r.width, r.height, r.outWidth, r.outHeight, r.fps, r.seconds);
    if (err[0]) {
        remote_strAppend(&s, ",\"note\":");
        remote_strAppendJsonString(&s, err);
    }
    remote_sendReply(&s);
}

static void
remote_cmdScreenshot(int argc, char **argv)
{
    if (argc < 2) {
        remote_replyError("usage: screenshot <path.png>");
        return;
    }
    const uint8_t *data = NULL;
    int w = 0, h = 0;
    size_t pitch = 0;
    if (!libretro_host_getFrame(&data, &w, &h, &pitch)) {
        remote_replyError("no video frame available yet");
        return;
    }
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormatFrom((void *)data, w, h, 32, (int)pitch,
                                                              SDL_PIXELFORMAT_XRGB8888);
    if (!surface) {
        remote_replyError(SDL_GetError());
        return;
    }
    int rc = IMG_SavePNG(surface, argv[1]);
    SDL_FreeSurface(surface);
    if (rc != 0) {
        remote_replyError(IMG_GetError());
        return;
    }
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true,\"path\":");
    remote_strAppendJsonString(&s, argv[1]);
    remote_strAppendf(&s, ",\"width\":%d,\"height\":%d,\"frame\":%llu", w, h,
                      (unsigned long long)debugger.frameCounter);
    remote_sendReply(&s);
}

static void
remote_cmdSaveState(int argc, char **argv)
{
    size_t size = 0;
    if (argc < 2) {
        remote_replyError("usage: savestate <path>");
        return;
    }
    if (!libretro_host_getSerializeSize(&size) || size == 0) {
        remote_replyError("core does not support save states");
        return;
    }
    void *buf = malloc(size);
    if (!buf) {
        remote_replyError("out of memory");
        return;
    }
    if (!libretro_host_serializeTo(buf, size)) {
        free(buf);
        remote_replyError("serialize failed");
        return;
    }
    FILE *f = fopen(argv[1], "wb");
    size_t wrote = f ? fwrite(buf, 1, size, f) : 0;
    if (f) {
        fclose(f);
    }
    free(buf);
    if (wrote != size) {
        remote_replyError("could not write state file");
        return;
    }
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"bytes\":%llu,\"frame\":%llu", (unsigned long long)size,
                      (unsigned long long)debugger.frameCounter);
    remote_sendReply(&s);
}

static void
remote_cmdLoadState(int argc, char **argv)
{
    if (argc < 2) {
        remote_replyError("usage: loadstate <path>");
        return;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        remote_replyError("could not open state file");
        return;
    }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len <= 0) {
        fclose(f);
        remote_replyError("state file is empty");
        return;
    }
    void *buf = malloc((size_t)len);
    size_t got = buf ? fread(buf, 1, (size_t)len, f) : 0;
    fclose(f);
    if (!buf || got != (size_t)len) {
        free(buf);
        remote_replyError("could not read state file");
        return;
    }
    int ok = libretro_host_unserializeFrom(buf, (size_t)len) ? 1 : 0;
    free(buf);
    if (!ok) {
        remote_replyError("core rejected the state (wrong core or version?)");
        return;
    }
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true");
    remote_appendState(&s);
    remote_sendReply(&s);
}

static void
remote_cmdBreakpoints(void)
{
    const machine_breakpoint_t *bps = NULL;
    int count = 0;
    machine_getBreakpoints(&debugger.machine, &bps, &count);
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true,\"breakpoints\":[");
    for (int i = 0; bps && i < count; ++i) {
        if (i) {
            remote_strAppend(&s, ",");
        }
        remote_strAppendf(&s, "{\"number\":%d,\"processor\":%u,\"addr\":\"0x%06llX\",\"enabled\":%s",
                          bps[i].number, (unsigned)bps[i].processorId, bps[i].addr,
                          bps[i].enabled ? "true" : "false");
        if (bps[i].func[0]) {
            remote_strAppend(&s, ",\"func\":");
            remote_strAppendJsonString(&s, bps[i].func);
        }
        if (bps[i].file[0]) {
            remote_strAppend(&s, ",\"file\":");
            remote_strAppendJsonString(&s, bps[i].file);
            remote_strAppendf(&s, ",\"line\":%d", bps[i].line);
        }
        remote_strAppend(&s, "}");
    }
    remote_strAppend(&s, "]");
    remote_sendReply(&s);
}

static void
remote_cmdUnbreak(int argc, char **argv)
{
    if (argc < 2) {
        remote_replyError("usage: unbreak <addr|all>");
        return;
    }
    int removed = 0;
    if (strcmp(argv[1], "all") == 0) {
        const machine_breakpoint_t *bps = NULL;
        int count = 0;
        machine_getBreakpoints(&debugger.machine, &bps, &count);
        for (int i = 0; bps && i < count; ++i) {
            uint32_t addr = bps[i].processorId == MACHINE_PROCESSOR_PRIMARY
                ? (uint32_t)(bps[i].addr & 0x00ffffffu)
                : (uint32_t)(bps[i].addr & 0x0000ffffu);
            libretro_host_debugRemoveProcessorBreakpoint(bps[i].processorId, addr);
        }
        removed = count;
        machine_clearBreakpoints(&debugger.machine);
    } else {
        uint32_t addr = 0;
        if (!remote_parseAddr(argv[1], &addr)) {
            remote_replyError("usage: unbreak <addr|all>");
            return;
        }
        addr &= 0x00ffffffu;
        if (machine_removeBreakpointByAddr(&debugger.machine, addr)) {
            libretro_host_debugRemoveBreakpoint(addr);
            removed = 1;
        }
    }
    breakpoints_markDirty();
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"removed\":%d", removed);
    remote_sendReply(&s);
}

static void
remote_cmdLog(void)
{
    remote_str_t s = {0};
    uint64_t oldest = remote_logOldestSeq();
    int dropped = remote.logReadSeq < oldest;
    remote_strAppendf(&s, "{\"ok\":true,\"truncated\":%s", dropped ? "true" : "false");
    remote_appendOutput(&s, remote.logReadSeq);
    remote.logReadSeq = remote.logSeq;
    remote_sendReply(&s);
}

static void remote_appendStopInfo(remote_str_t *s, uint64_t logStart);

static void
remote_finishPending(const char *reason)
{
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true,\"reason\":");
    remote_strAppendJsonString(&s, reason);
    if (remote_isPaused()) {
        remote_appendStopInfo(&s, remote.pendingLogStart);
    }
    remote_appendState(&s);
    remote_appendOutput(&s, remote.pendingLogStart);
    remote.pending = REMOTE_PENDING_NONE;
    remote_sendReply(&s);
}

static void
remote_startPending(remote_pending_kind_t kind, uint32_t timeoutMs)
{
    remote.pending = kind;
    remote.pendingLogStart = remote.logSeq;
    remote.pendingDeadline = SDL_GetTicks() + timeoutMs;
}

/* Hold an input for n frames, then release it and reply (resumes if paused). */
static void
remote_startHold(int input, unsigned port, unsigned id, uint32_t frames)
{
    remote_startPending(REMOTE_PENDING_PRESS, 60000u);
    remote.pendingTargetFrame = debugger.frameCounter + frames;
    remote.pendingInput = input;
    remote.pendingPort = port;
    remote.pendingButton = id;
    remote_setHeld(input, port, id, 1);
    if (remote_isPaused()) {
        remote_resume();
    }
}

static int
remote_parseMouseButton(const char *name, unsigned *out)
{
    if (!name) {
        return 0;
    }
    if (SDL_strcasecmp(name, "left") == 0 || SDL_strcasecmp(name, "lmb") == 0) {
        *out = RETRO_DEVICE_ID_MOUSE_LEFT;
    } else if (SDL_strcasecmp(name, "right") == 0 || SDL_strcasecmp(name, "rmb") == 0) {
        *out = RETRO_DEVICE_ID_MOUSE_RIGHT;
    } else if (SDL_strcasecmp(name, "middle") == 0 || SDL_strcasecmp(name, "mmb") == 0) {
        *out = RETRO_DEVICE_ID_MOUSE_MIDDLE;
    } else {
        return 0;
    }
    return 1;
}

static int
remote_parseKey(const char *name, unsigned *out)
{
    static const struct { const char *name; unsigned code; } map[] = {
        { "space", RETROK_SPACE },   { "return", RETROK_RETURN }, { "enter", RETROK_RETURN },
        { "escape", RETROK_ESCAPE }, { "esc", RETROK_ESCAPE },    { "tab", RETROK_TAB },
        { "backspace", RETROK_BACKSPACE }, { "del", RETROK_DELETE }, { "delete", RETROK_DELETE },
        { "help", RETROK_HELP },     { "up", RETROK_UP },         { "down", RETROK_DOWN },
        { "left", RETROK_LEFT },     { "right", RETROK_RIGHT },   { "kpenter", RETROK_KP_ENTER },
        { "kpperiod", RETROK_KP_PERIOD }, { "kpminus", RETROK_KP_MINUS }, { "kpplus", RETROK_KP_PLUS },
        { "kpdivide", RETROK_KP_DIVIDE }, { "kpmultiply", RETROK_KP_MULTIPLY },
        { "lshift", RETROK_LSHIFT }, { "rshift", RETROK_RSHIFT }, { "ctrl", RETROK_LCTRL },
        { "lalt", RETROK_LALT },     { "ralt", RETROK_RALT },     { "lamiga", RETROK_LSUPER },
        { "ramiga", RETROK_RSUPER }, { "capslock", RETROK_CAPSLOCK },
    };
    if (!name || !*name) {
        return 0;
    }
    char lower[16];
    size_t i = 0;
    for (; name[i] && i + 1 < sizeof(lower); ++i) {
        lower[i] = (char)tolower((unsigned char)name[i]);
    }
    lower[i] = '\0';
    if (name[i]) {
        return 0;
    }
    if (lower[1] == '\0' && ((lower[0] >= 'a' && lower[0] <= 'z') || (lower[0] >= '0' && lower[0] <= '9'))) {
        *out = (unsigned char)lower[0];   /* RETROK_a.. and RETROK_0.. are ASCII */
        return 1;
    }
    if (lower[0] == 'f' && lower[1] >= '1' && lower[1] <= '9') {
        int n = atoi(lower + 1);
        if (n >= 1 && n <= 12) {
            *out = RETROK_F1 + (unsigned)(n - 1);
            return 1;
        }
    }
    if (lower[0] == 'k' && lower[1] == 'p' && lower[2] >= '0' && lower[2] <= '9' && lower[3] == '\0') {
        *out = RETROK_KP0 + (unsigned)(lower[2] - '0');
        return 1;
    }
    for (size_t k = 0; k < sizeof(map) / sizeof(map[0]); ++k) {
        if (strcmp(lower, map[k].name) == 0) {
            *out = map[k].code;
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Source-level commands                                                    */
/* ------------------------------------------------------------------------ */

static void
remote_appendSourceLines(remote_str_t *s, const char *path, int center, int context)
{
    char resolved[PATH_MAX];
    FILE *f = remote_srcOpen(path, resolved, sizeof(resolved));
    if (!f) {
        remote_strAppend(s, ",\"source_found\":false");
        return;
    }
    int first = center - context, last = center + context;
    if (first < 1) {
        first = 1;
    }
    remote_strAppend(s, ",\"path\":");
    remote_strAppendJsonString(s, resolved);
    remote_strAppend(s, ",\"lines\":[");
    char buf[1024];
    int n = 0, shown = 0;
    while (n < last && fgets(buf, sizeof(buf), f)) {
        size_t len = strlen(buf);
        int complete = len > 0 && buf[len - 1] == '\n';
        n++;
        if (n >= first) {
            remote_trimEol(buf);
            if (shown++) {
                remote_strAppend(s, ",");
            }
            remote_strAppendf(s, "{\"n\":%d,\"text\":", n);
            remote_strAppendJsonString(s, buf);
            remote_strAppend(s, n == center ? ",\"current\":true}" : "}");
        }
        while (!complete && fgets(buf, sizeof(buf), f)) {
            len = strlen(buf);
            complete = len > 0 && buf[len - 1] == '\n';
        }
    }
    fclose(f);
    remote_strAppend(s, "]");
}

static void
remote_cmdSource(int argc, char **argv)
{
    uint32_t context = 8;
    const char *where = NULL;
    for (int i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "context=", 8) == 0) {
            if (!remote_parseU32(argv[i] + 8, &context) || context > 500) {
                remote_replyError("usage: source [addr|symbol|file:line] [context=N]");
                return;
            }
        } else {
            where = argv[i];
        }
    }
    /* file:line names a place in a source file directly. */
    const char *colon = where ? strrchr(where, ':') : NULL;
    if (colon && colon != where && colon[1] && strspn(colon + 1, "0123456789") == strlen(colon + 1)) {
        char file[PATH_MAX];
        size_t len = (size_t)(colon - where);
        if (len >= sizeof(file)) {
            len = sizeof(file) - 1;
        }
        memcpy(file, where, len);
        file[len] = '\0';
        int line = atoi(colon + 1);
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true,\"file\":");
        remote_strAppendJsonString(&s, file);
        remote_strAppendf(&s, ",\"line\":%d", line);
        remote_appendSourceLines(&s, file, line, (int)context);
        remote_sendReply(&s);
        return;
    }
    uint32_t addr = 0;
    if (where) {
        if (!remote_parseAddr(where, &addr)) {
            remote_replyError("usage: source [addr|symbol|file:line] [context=N]");
            return;
        }
    } else if (!remote_readPc(&addr)) {
        remote_replyError("no PC available");
        return;
    }
    if (!remote_srcAvailable()) {
        const char *exe = debugger.libretro.exePath;
        if (exe && *exe && debugger.elfValid && debugger.symbolFileKind != DEBUGGER_SYMBOL_FILE_KIND_TEXT_MAP) {
            remote_replyError("debug info is loaded but the toolchain's addr2line could not be started: set "
                              "--toolchain-prefix (e9k's own tools for vasm hunks: ./system/v-hunk-; "
                              "gcc: e.g. m68k-amigaos-, m68k-elf-, m68k-neogeo-elf-) and check it is on PATH");
        } else {
            remote_replyError("no debug info: start the debugger with --elf (Neo Geo, Mega Drive) or --hunk (Amiga), "
                              "plus --source-dir and --toolchain-prefix");
        }
        return;
    }
    char file[PATH_MAX], func[160];
    int line = 0;
    if (!remote_srcResolve(addr, file, sizeof(file), &line, func, sizeof(func))) {
        char msg[96];
        snprintf(msg, sizeof(msg), "no source line for $%06X (outside the program, or no line info there)", (unsigned)addr);
        remote_replyError(msg);
        return;
    }
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"addr\":\"0x%06X\",\"file\":", (unsigned)addr);
    remote_strAppendJsonString(&s, file);
    remote_strAppendf(&s, ",\"line\":%d", line);
    if (func[0]) {
        remote_strAppend(&s, ",\"func\":");
        remote_strAppendJsonString(&s, func);
    }
    remote_appendSourceLines(&s, file, line, (int)context);
    remote_sendReply(&s);
}

static void
remote_cmdStack(int argc, char **argv)
{
    uint32_t max = 32;
    if (argc >= 2 && (!remote_parseU32(argv[1], &max) || max == 0)) {
        remote_replyError("usage: stack [max]");
        return;
    }
    machine_refresh();
    const machine_frame_t *frames = NULL;
    int count = 0;
    machine_getStack(&debugger.machine, &frames, &count);
    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"depth\":%d,\"frames\":[", count);
    for (int i = 0; i < count && (uint32_t)i < max; ++i) {
        const machine_frame_t *f = &frames[i];
        if (i) {
            remote_strAppend(&s, ",");
        }
        remote_strAppendf(&s, "{\"level\":%d,\"addr\":\"0x%06X\"", f->level, (unsigned)(f->addr & 0x00ffffffu));
        char func[160] = "";
        if (f->func[0] && !(f->func[0] == '0' && f->func[1] == 'x')) {
            snprintf(func, sizeof(func), "%s", f->func);
        } else {
            char ignoreFile[PATH_MAX];
            int ignoreLine = 0;
            (void)remote_srcResolve(f->addr, ignoreFile, sizeof(ignoreFile), &ignoreLine, func, sizeof(func));
        }
        if (func[0]) {
            remote_strAppend(&s, ",\"func\":");
            remote_strAppendJsonString(&s, func);
        }
        if (f->file[0] && f->line > 0) {
            remote_strAppend(&s, ",\"file\":");
            remote_strAppendJsonString(&s, f->file);
            remote_strAppendf(&s, ",\"line\":%d", f->line);
            if (f->source[0]) {
                remote_strAppend(&s, ",\"text\":");
                remote_strAppendJsonString(&s, f->source);
            }
        }
        char sym[160];
        if (module_describeAddr(f->addr, sym, (int)sizeof(sym))) {
            remote_strAppend(&s, ",\"sym\":");
            remote_strAppendJsonString(&s, sym);
        }
        remote_strAppend(&s, "}");
    }
    remote_strAppend(&s, "]");
    remote_sendReply(&s);
}

static void
remote_cmdEval(const char *expr)
{
    uint64_t start = remote.logSeq;
    char value[4096];
    value[0] = '\0';
    int ok = print_eval_eval(expr, value, sizeof(value));
    remote_str_t s = {0};
    if (ok) {
        remote_trimEol(value);
        remote_strAppend(&s, "{\"ok\":true,\"expr\":");
        remote_strAppendJsonString(&s, expr);
        remote_strAppend(&s, ",\"value\":");
        remote_strAppendJsonString(&s, value);
    } else {
        remote_strAppend(&s, "{\"ok\":false,\"error\":");
        remote_strAppendJsonString(&s, value[0] ? value : "could not evaluate (needs debug info for names)");
        remote_strAppend(&s, ",\"expr\":");
        remote_strAppendJsonString(&s, expr);
    }
    remote_appendOutput(&s, start);
    remote_sendReply(&s);
}

/* ------------------------------------------------------------------------ */
/* run: resume until something happens, and say what                        */
/* ------------------------------------------------------------------------ */

typedef struct {
    int vector;
    const char *name;
} remote_vector_t;

static const remote_vector_t remote_faultVectors[] = {
    { 2, "bus error" }, { 3, "address error" }, { 4, "illegal instruction" }, { 5, "divide by zero" },
    { 6, "CHK" }, { 7, "TRAPV" }, { 8, "privilege violation" }, { 10, "line-A" }, { 11, "line-F" },
    { 14, "format error" },
};

#define REMOTE_RUN_MAX_TRAPS 32

static struct {
    int armed;
    int trapCount;
    int trapVector[REMOTE_RUN_MAX_TRAPS];
    uint32_t trapHandler[REMOTE_RUN_MAX_TRAPS];
    uint32_t vbr;
    int atSet;
    uint32_t at;
    char text[256];
    uint64_t textSeq;        /* next log line to scan for text */
    char textHit[512];
    uint64_t startFrame;
    uint64_t frameLimit;     /* 0 = none */
    uint32_t rearmHandler;   /* trap to set again once execution has left it */
    int osSkipped;           /* exceptions the OS raises and handles itself, passed over */
} remote_run;

static const char *
remote_vectorName(int vector)
{
    for (size_t i = 0; i < sizeof(remote_faultVectors) / sizeof(remote_faultVectors[0]); ++i) {
        if (remote_faultVectors[i].vector == vector) {
            return remote_faultVectors[i].name;
        }
    }
    if (vector >= 32 && vector <= 47) {
        return "TRAP";
    }
    return "exception";
}

static uint32_t
remote_read32(uint32_t addr, int *ok)
{
    uint8_t b[4];
    if (!libretro_host_debugReadMemory(addr & 0x00ffffffu, b, 4)) {
        *ok = 0;
        return 0;
    }
    *ok = 1;
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
}

static uint16_t
remote_read16(uint32_t addr, int *ok)
{
    uint8_t b[2];
    if (!libretro_host_debugReadMemory(addr & 0x00ffffffu, b, 2)) {
        *ok = 0;
        return 0;
    }
    *ok = 1;
    return (uint16_t)((b[0] << 8) | b[1]);
}

static void
remote_runDisarm(void)
{
    for (int i = 0; i < remote_run.trapCount; ++i) {
        libretro_host_debugRemoveTempBreakpoint(remote_run.trapHandler[i]);
    }
    remote_run.trapCount = 0;
    if (remote_run.atSet) {
        libretro_host_debugRemoveTempBreakpoint(remote_run.at);
    }
    remote_run.armed = 0;
}

/* One-shot breakpoints on the handlers of the fault vectors (and TRAP #0-15 if asked). */
static void
remote_runArmExceptions(int traps, uint32_t pc)
{
    int vectors[64];
    int n = 0;
    for (size_t i = 0; i < sizeof(remote_faultVectors) / sizeof(remote_faultVectors[0]); ++i) {
        vectors[n++] = remote_faultVectors[i].vector;
    }
    if (traps) {
        for (int v = 32; v <= 47; ++v) {
            vectors[n++] = v;
        }
    }
    remote_run.trapCount = 0;
    for (int i = 0; i < n && remote_run.trapCount < REMOTE_RUN_MAX_TRAPS; ++i) {
        int ok = 0;
        uint32_t handler = remote_read32(remote_run.vbr + (uint32_t)vectors[i] * 4u, &ok) & 0x00ffffffu;
        if (!ok || handler == 0 || (handler & 1u) || handler == pc) {
            continue;
        }
        libretro_host_debugAddTempBreakpoint(handler);
        remote_run.trapVector[remote_run.trapCount] = vectors[i];
        remote_run.trapHandler[remote_run.trapCount] = handler;
        remote_run.trapCount++;
    }
    remote_run.armed = 1;
}

static int
remote_readReg(const char *name, uint32_t *out)
{
    e9k_debug_processor_reg_t regs[REMOTE_MAX_REGS];
    size_t count = 0;
    if (!libretro_host_debugReadProcessorRegs(0, regs, REMOTE_MAX_REGS, &count)) {
        return 0;
    }
    for (size_t i = 0; i < count; ++i) {
        if (SDL_strcasecmp(regs[i].name, name) == 0) {
            *out = (uint32_t)regs[i].value;
            return 1;
        }
    }
    return 0;
}

static void
remote_appendLocation(remote_str_t *s, const char *prefix, uint32_t addr)
{
    remote_strAppendf(s, ",\"%s_pc\":\"0x%06X\"", prefix, (unsigned)addr);
    char sym[160];
    if (module_describeAddr(addr, sym, (int)sizeof(sym))) {
        remote_strAppendf(s, ",\"%s_sym\":", prefix);
        remote_strAppendJsonString(s, sym);
    }
    char file[PATH_MAX], func[160];
    int line = 0;
    if (remote_srcResolve(addr, file, sizeof(file), &line, func, sizeof(func))) {
        remote_strAppendf(s, ",\"%s_file\":", prefix);
        remote_strAppendJsonString(s, file);
        remote_strAppendf(s, ",\"%s_line\":%d", prefix, line);
        if (func[0]) {
            remote_strAppendf(s, ",\"%s_func\":", prefix);
            remote_strAppendJsonString(s, func);
        }
        char text[512];
        if (remote_srcLineText(file, line, text, sizeof(text))) {
            remote_strAppendf(s, ",\"%s_text\":", prefix);
            remote_strAppendJsonString(s, text);
        }
    }
}

/* We stopped at an exception handler: name the exception and decode its stack frame. */
static void
remote_appendException(remote_str_t *s, uint32_t handler)
{
    int candidates[REMOTE_RUN_MAX_TRAPS];
    int nc = 0;
    for (int i = 0; i < remote_run.trapCount; ++i) {
        if (remote_run.trapHandler[i] == handler) {
            candidates[nc++] = remote_run.trapVector[i];
        }
    }
    uint32_t sp = 0;
    remote_readReg("A7", &sp);
    int ok1 = 0, ok2 = 0, ok3 = 0;
    uint16_t w0 = remote_read16(sp, &ok1);
    uint32_t l2 = remote_read32(sp + 2, &ok2);
    uint16_t w6 = remote_read16(sp + 6, &ok3);
    int vector = nc ? candidates[0] : -1;
    int is68010 = 0;
    /* 68010+: SR, PC, then a format/vector-offset word naming the vector. */
    if (ok3) {
        for (int i = 0; i < nc; ++i) {
            if ((w6 & 0x0fffu) == (uint16_t)(candidates[i] * 4)) {
                vector = candidates[i];
                is68010 = 1;
                break;
            }
        }
    }
    uint16_t sr = w0;
    uint32_t faultPc = l2 & 0x00ffffffu;
    int haveAccess = 0;
    uint32_t access = 0;
    if (!is68010 && (vector == 2 || vector == 3)) {
        /* 68000 bus/address error: status word, access address, instruction word, SR, PC. */
        int ok = 0;
        access = l2 & 0x00ffffffu;
        haveAccess = 1;
        sr = remote_read16(sp + 8, &ok);
        faultPc = remote_read32(sp + 10, &ok) & 0x00ffffffu;
    } else if (is68010) {
        unsigned format = (w6 >> 12) & 0xfu;
        if (format == 0xA || format == 0xB) {
            int ok = 0;
            access = remote_read32(sp + 0x10, &ok) & 0x00ffffffu;
            haveAccess = ok;
        } else if (format == 0x2) {
            int ok = 0;
            access = remote_read32(sp + 8, &ok) & 0x00ffffffu;   /* instruction address */
            haveAccess = ok;
        }
    }
    remote_strAppend(s, ",\"exception\":");
    remote_strAppendJsonString(s, remote_vectorName(vector));
    remote_strAppendf(s, ",\"vector\":%d", vector);
    if (nc > 1 && !is68010) {
        remote_strAppend(s, ",\"vector_candidates\":[");
        for (int i = 0; i < nc; ++i) {
            remote_strAppendf(s, "%s%d", i ? "," : "", candidates[i]);
        }
        remote_strAppend(s, "]");
    }
    remote_strAppendf(s, ",\"handler\":\"0x%06X\",\"frame_sr\":\"0x%04X\"", (unsigned)handler, (unsigned)sr);
    remote_appendLocation(s, "fault", faultPc);
    if (haveAccess) {
        remote_strAppendf(s, ",\"access_addr\":\"0x%06X\"", (unsigned)access);
    }
    if (vector == 5 || (vector >= 32 && vector <= 47) || vector == 7 || vector == 6) {
        remote_strAppend(s, ",\"note\":\"fault_pc is the instruction after the one that raised it\"");
    } else if (!is68010 && (vector == 2 || vector == 3)) {
        remote_strAppend(s, ",\"note\":\"68000 bus/address error: fault_pc can be 2-10 bytes past the faulting "
                            "instruction; access_addr is the address it tried to use\"");
    }
}

/* Says why execution is stopped (with leading comma): "stop":"exception|location|breakpoint|watchpoint|paused". */
static void
remote_appendStopInfo(remote_str_t *s, uint64_t logStart)
{
    uint32_t pc = 0;
    if (!remote_readPc(&pc)) {
        return;
    }
    pc &= 0x00ffffffu;
    if (remote_run.armed) {
        for (int i = 0; i < remote_run.trapCount; ++i) {
            if (remote_run.trapHandler[i] == pc) {
                remote_strAppend(s, ",\"stop\":\"exception\"");
                remote_appendException(s, pc);
                return;
            }
        }
        if (remote_run.atSet && remote_run.at == pc) {
            remote_strAppend(s, ",\"stop\":\"location\"");
            return;
        }
    }
    if (machine_findBreakpointByAddr(&debugger.machine, pc)) {
        remote_strAppend(s, ",\"stop\":\"breakpoint\"");
        return;
    }
    uint64_t oldest = remote_logOldestSeq();
    for (uint64_t seq = logStart < oldest ? oldest : logStart; seq < remote.logSeq; ++seq) {
        const char *t = remote.log[seq % REMOTE_LOG_CAP].text;
        if (t && strncmp(t, "watchbreak:", 11) == 0) {
            remote_strAppend(s, ",\"stop\":\"watchpoint\",\"watch\":");
            remote_strAppendJsonString(s, t);
            return;
        }
    }
    remote_strAppend(s, ",\"stop\":\"paused\"");
}

/* Kickstart's Supervisor() enters supervisor mode by provoking a privilege violation from
 * inside ROM and recognising it in its handler. That is the OS working, not a fault: when a
 * run stops on one, resume and set the trap again once execution has moved on. */
static int
remote_runSkipOsException(void)
{
    if (!remote_run.armed || !target || target->coreIndex != TARGET_AMIGA) {
        return 0;
    }
    uint32_t pc = 0;
    if (!remote_readPc(&pc)) {
        return 0;
    }
    pc &= 0x00ffffffu;
    int isPriv = 0;
    for (int i = 0; i < remote_run.trapCount; ++i) {
        if (remote_run.trapHandler[i] == pc && remote_run.trapVector[i] == 8) {
            isPriv = 1;
        }
    }
    if (!isPriv) {
        return 0;
    }
    uint32_t sp = 0;
    int ok = 0;
    remote_readReg("A7", &sp);
    uint32_t faultPc = remote_read32(sp + 2, &ok) & 0x00ffffffu;   /* group 2 frame: SR, PC */
    if (!ok || faultPc < 0xF80000u) {
        return 0;
    }
    remote_run.osSkipped++;
    remote_run.rearmHandler = pc;
    remote_resume();
    return 1;
}

static int
remote_runTextHit(void)
{
    if (!remote_run.text[0]) {
        return 0;
    }
    uint64_t oldest = remote_logOldestSeq();
    if (remote_run.textSeq < oldest) {
        remote_run.textSeq = oldest;
    }
    for (; remote_run.textSeq < remote.logSeq; ++remote_run.textSeq) {
        const char *t = remote.log[remote_run.textSeq % REMOTE_LOG_CAP].text;
        if (t && strstr(t, remote_run.text)) {
            snprintf(remote_run.textHit, sizeof(remote_run.textHit), "%s", t);
            remote_run.textSeq++;
            return 1;
        }
    }
    return 0;
}

static void
remote_finishRun(const char *reason)
{
    remote_str_t s = {0};
    remote_strAppend(&s, "{\"ok\":true,\"reason\":");
    remote_strAppendJsonString(&s, reason);
    if (strcmp(reason, "text") == 0) {
        remote_strAppend(&s, ",\"text_line\":");
        remote_strAppendJsonString(&s, remote_run.textHit);
    }
    if (remote_isPaused()) {
        remote_appendStopInfo(&s, remote.pendingLogStart);
    }
    remote_strAppendf(&s, ",\"frames_run\":%llu", (unsigned long long)(debugger.frameCounter - remote_run.startFrame));
    if (remote_run.osSkipped) {
        remote_strAppendf(&s, ",\"os_exceptions_passed\":%d", remote_run.osSkipped);
    }
    remote_appendState(&s);
    remote_appendOutput(&s, remote.pendingLogStart);
    remote_runDisarm();
    remote.pending = REMOTE_PENDING_NONE;
    remote_sendReply(&s);
}

static void
remote_cmdRun(int argc, char **argv)
{
    uint32_t timeoutMs = 60000, frames = 0, vbr = 0, rewindFrames = 0;
    int haveRewind = 0;
    int catchExceptions = 1, traps = 0;
    const char *at = NULL;
    const char *text = NULL;
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (strncmp(a, "timeout=", 8) == 0) {
            if (!remote_parseU32(a + 8, &timeoutMs)) {
                goto usage;
            }
        } else if (strncmp(a, "frames=", 7) == 0) {
            if (!remote_parseU32(a + 7, &frames)) {
                goto usage;
            }
        } else if (strncmp(a, "rewind=", 7) == 0) {
            if (!remote_parseU32(a + 7, &rewindFrames)) {
                goto usage;
            }
            haveRewind = 1;
        } else if (strncmp(a, "vbr=", 4) == 0) {
            if (!remote_parseAddr(a + 4, &vbr)) {
                goto usage;
            }
        } else if (strncmp(a, "at=", 3) == 0 && a[3]) {
            at = a + 3;
        } else if (strcmp(a, "at") == 0 && i + 1 < argc) {
            at = argv[++i];
        } else if (strncmp(a, "text=", 5) == 0 && a[5]) {
            text = a + 5;
        } else if (strcmp(a, "text") == 0 && i + 1 < argc) {
            text = argv[++i];
        } else if (strcmp(a, "nocatch") == 0) {
            catchExceptions = 0;
        } else if (strcmp(a, "traps") == 0) {
            traps = 1;
        } else {
            goto usage;
        }
    }
    if (haveRewind) {
        /* time travel: go back N frames, then run on (recorded inputs replay) to the stop condition */
        uint64_t restored = 0;
        const char *err = time_travel_seek(debugger.frameCounter > rewindFrames ? debugger.frameCounter - rewindFrames : 0,
                                        &restored);
        if (err) {
            remote_replyError(err);
            return;
        }
    }
    memset(&remote_run, 0, sizeof(remote_run));
    remote_run.vbr = vbr & 0x00fffffcu;
    if (at) {
        uint64_t before = remote.logSeq;
        if (!console_cmd_break_resolveLocation("run", at, &remote_run.at)) {
            remote_str_t s = {0};
            remote_strAppend(&s, "{\"ok\":false,\"error\":");
            remote_strAppendJsonString(&s, "could not resolve the at= location");
            remote_appendOutput(&s, before);
            remote_sendReply(&s);
            return;
        }
        remote_run.at &= 0x00ffffffu;
        remote_run.atSet = 1;
    }
    if (text) {
        snprintf(remote_run.text, sizeof(remote_run.text), "%s", text);
    }
    remote_startPending(REMOTE_PENDING_RUN, timeoutMs);
    remote_run.textSeq = remote.logSeq;
    remote_run.startFrame = debugger.frameCounter;
    remote_run.frameLimit = frames;
    uint32_t pc = 0;
    remote_readPc(&pc);
    pc &= 0x00ffffffu;
    if (catchExceptions) {
        remote_runArmExceptions(traps, pc);
    }
    remote_run.armed = 1;
    if (remote_run.atSet && remote_run.at != pc) {
        libretro_host_debugAddTempBreakpoint(remote_run.at);
    }
    remote_resume();
    return;
usage:
    remote_replyError("usage: run [at=<addr|symbol|file:line>] [text=<string> | text \"<string with spaces>\"] "
                      "[frames=N] [rewind=N] [timeout=ms] [nocatch] [traps] [vbr=<addr>]");
}

/* step / next / finish / stepi: run the console command, then reply once execution stops. */
static void
remote_cmdStep(const char *cmd, int argc, char **argv)
{
    uint32_t timeoutMs = 5000;
    if (argc >= 2 && !remote_parseU32(argv[1], &timeoutMs)) {
        remote_replyError("usage: step|next|finish|stepi [timeoutMs]");
        return;
    }
    remote_startPending(REMOTE_PENDING_WAIT, timeoutMs);
    console_cmd_sendLine(cmd);
}

/* trace [n=N] [mode=line|instr|over] [until=LOC] [timeout=ms]: N steps in one reply, each with its
 * PC, frame, source line (or instruction) and the registers it changed. Runs here, not paced. */
static void
remote_cmdTrace(int argc, char **argv)
{
    uint32_t n = 20, timeoutMs = 10000;
    step_player_mode_t mode = step_player_haveSource() ? STEP_PLAYER_LINE : STEP_PLAYER_INSTR;
    const char *until = NULL;
    for (int i = 1; i < argc; ++i) {
        const char *a = argv[i];
        if (strncmp(a, "n=", 2) == 0) {
            if (!remote_parseU32(a + 2, &n) || n == 0 || n > 10000) {
                goto usage;
            }
        } else if (remote_parseU32(a, &n)) {
            if (n == 0 || n > 10000) {
                goto usage;
            }
        } else if (strncmp(a, "mode=", 5) == 0) {
            if (!step_player_parseMode(a + 5, &mode)) {
                goto usage;
            }
        } else if (step_player_parseMode(a, &mode)) {
            /* bare mode word */
        } else if (strncmp(a, "until=", 6) == 0 && a[6]) {
            until = a + 6;
        } else if (strncmp(a, "timeout=", 8) == 0) {
            if (!remote_parseU32(a + 8, &timeoutMs)) {
                goto usage;
            }
        } else {
            goto usage;
        }
    }
    if (mode != STEP_PLAYER_INSTR && !step_player_haveSource()) {
        mode = STEP_PLAYER_INSTR;   /* source-line steps need line debug info */
    }
    uint64_t logStart = remote.logSeq;
    uint32_t untilAddr = 0;
    if (until) {
        if (!console_cmd_break_resolveLocation("trace", until, &untilAddr)) {
            remote_str_t s = {0};
            remote_strAppend(&s, "{\"ok\":false,\"error\":");
            remote_strAppendJsonString(&s, "could not resolve the until= location");
            remote_appendOutput(&s, logStart);
            remote_sendReply(&s);
            return;
        }
        untilAddr &= 0x00ffffffu;
    }
    if (step_player_isActive()) {
        step_player_stop("remote trace");
    }
    if (!remote_isPaused()) {
        remote_pause();
    }

    e9k_debug_processor_reg_t prev[REMOTE_MAX_REGS], cur[REMOTE_MAX_REGS];
    size_t prevCount = 0, curCount = 0;
    libretro_host_debugReadProcessorRegs(0, prev, REMOTE_MAX_REGS, &prevCount);
    uint64_t startFrame = debugger.frameCounter;
    uint32_t deadline = SDL_GetTicks() + timeoutMs;
    const char *reason = "count";
    uint32_t done = 0;

    remote_str_t s = {0};
    remote_strAppendf(&s, "{\"ok\":true,\"mode\":\"%s\",\"steps\":[", step_player_modeName(mode));
    while (done < n) {
        step_player_result_t r = step_player_stepOnce(mode, 2);
        while (r == STEP_PLAYER_RUNNING && (int32_t)(SDL_GetTicks() - deadline) < 0) {
            r = step_player_finishStep(10);
        }
        if (r == STEP_PLAYER_RUNNING) {
            step_player_abortStep();
            reason = "timeout";
        } else if (r == STEP_PLAYER_UNSUPPORTED) {
            reason = "unsupported";
            break;
        }
        done++;
        uint32_t pc = 0;
        remote_readPc(&pc);
        pc &= 0x00ffffffu;
        remote_strAppendf(&s, "%s{\"pc\":\"0x%06X\",\"frame\":%llu", done > 1 ? "," : "", (unsigned)pc,
                          (unsigned long long)debugger.frameCounter);
        char sym[160];
        if (module_describeAddr(pc, sym, (int)sizeof(sym))) {
            remote_strAppend(&s, ",\"sym\":");
            remote_strAppendJsonString(&s, sym);
        }
        char file[PATH_MAX], func[160];
        int line = 0;
        int haveSrc = mode != STEP_PLAYER_INSTR && remote_srcResolve(pc, file, sizeof(file), &line, func, sizeof(func));
        if (haveSrc) {
            const char *base = file;
            for (const char *p = file; *p; ++p) {
                if (*p == '/' || *p == '\\') {
                    base = p + 1;
                }
            }
            char loc[PATH_MAX + 16];
            snprintf(loc, sizeof(loc), "%s:%d", base, line);
            remote_strAppend(&s, ",\"src\":");
            remote_strAppendJsonString(&s, loc);
            char text[512];
            if (remote_srcLineText(file, line, text, sizeof(text))) {
                remote_strAppend(&s, ",\"text\":");
                remote_strAppendJsonString(&s, text);
            }
        } else {
            char text[256];
            size_t len = 0;
            if (libretro_host_debugDisassembleQuick(pc, text, sizeof(text), &len) && len > 0) {
                size_t tl = strlen(text);
                while (tl > 0 && isspace((unsigned char)text[tl - 1])) {
                    text[--tl] = '\0';
                }
                remote_strAppend(&s, ",\"asm\":");
                remote_strAppendJsonString(&s, text);
            }
        }
        /* the registers this step changed (PC left out: it is above) */
        curCount = 0;
        libretro_host_debugReadProcessorRegs(0, cur, REMOTE_MAX_REGS, &curCount);
        int first = 1;
        for (size_t i = 0; i < curCount; ++i) {
            if (SDL_strcasecmp(cur[i].name, "PC") == 0) {
                continue;
            }
            int changed = 1;
            for (size_t k = 0; k < prevCount; ++k) {
                if (strncmp(prev[k].name, cur[i].name, sizeof(cur[i].name)) == 0) {
                    changed = prev[k].value != cur[i].value;
                    break;
                }
            }
            if (!changed) {
                continue;
            }
            char name[sizeof(cur[i].name) + 1];
            memcpy(name, cur[i].name, sizeof(cur[i].name));
            name[sizeof(cur[i].name)] = '\0';
            remote_strAppend(&s, first ? ",\"regs\":{" : ",");
            first = 0;
            remote_strAppendJsonString(&s, name);
            int digits = cur[i].bits ? (cur[i].bits + 3) / 4 : 8;
            remote_strAppendf(&s, ":\"0x%0*llX\"", digits, (unsigned long long)cur[i].value);
        }
        if (!first) {
            remote_strAppend(&s, "}");
        }
        remote_strAppend(&s, "}");
        memcpy(prev, cur, curCount * sizeof(cur[0]));
        prevCount = curCount;
        if (r == STEP_PLAYER_HIT) {
            reason = "break";
            break;
        }
        if (r == STEP_PLAYER_RUNNING) {
            break;   /* timeout */
        }
        if (until && pc == untilAddr) {
            reason = "until";
            break;
        }
        if ((int32_t)(SDL_GetTicks() - deadline) >= 0) {
            reason = "timeout";
            break;
        }
    }
    remote_strAppend(&s, "],\"reason\":");
    remote_strAppendJsonString(&s, reason);
    remote_strAppendf(&s, ",\"count\":%u,\"frames_run\":%llu", (unsigned)done,
                      (unsigned long long)(debugger.frameCounter - startFrame));
    remote_appendStopInfo(&s, logStart);
    remote_appendState(&s);
    remote_appendOutput(&s, logStart);
    remote_sendReply(&s);
    ui_refreshOnPause();
    return;
usage:
    remote_replyError("usage: trace [n=N (1..10000, default 20)] [mode=line|instr|over] [until=<addr|symbol|file:line>] [timeout=ms]");
}

/* While a video export job runs it owns the machine: only commands that leave it alone get through. */
static int
remote_allowedWhileExporting(const char *line)
{
    static const char *const allowed[] = { "ping", "help", "status", "video", "screenshot", "log", "quit", "exit",
                                           "console", NULL };   /* console: console_cmd_sendLine has its own gate */
    size_t n = 0;
    while (line[n] && !isspace((unsigned char)line[n])) {
        n++;
    }
    for (int i = 0; allowed[i]; ++i) {
        if (strlen(allowed[i]) == n && strncmp(line, allowed[i], n) == 0) {
            return 1;
        }
    }
    return 0;
}

static void
remote_handleLine(char *line)
{
    while (*line && isspace((unsigned char)*line)) {
        line++;
    }
    size_t len = strlen(line);
    while (len > 0 && isspace((unsigned char)line[len - 1])) {
        line[--len] = '\0';
    }
    if (len == 0) {
        return;
    }

    if (video_export_isBusy() && !remote_allowedWhileExporting(line)) {
        remote_replyError("a video export is running: video export status / video export cancel");
        return;
    }

    /* "eval" takes the rest of the line verbatim. */
    if (strncmp(line, "eval", 4) == 0 && (line[4] == '\0' || isspace((unsigned char)line[4]))) {
        const char *rest = line + 4;
        while (*rest && isspace((unsigned char)*rest)) {
            rest++;
        }
        if (!*rest) {
            remote_replyError("usage: eval <expression>");
            return;
        }
        remote_cmdEval(rest);
        return;
    }

    /* "console" takes the rest of the line verbatim. */
    if (strncmp(line, "console", 7) == 0 && (line[7] == '\0' || isspace((unsigned char)line[7]))) {
        const char *rest = line + 7;
        while (*rest && isspace((unsigned char)*rest)) {
            rest++;
        }
        if (!*rest) {
            remote_replyError("usage: console <command line>");
            return;
        }
        remote_cmdConsole(rest);
        return;
    }

    char *argv[16];
    int argc = remote_tokenize(line, argv, 16);
    if (argc == 0) {
        return;
    }
    const char *cmd = argv[0];

    if (strcmp(cmd, "ping") == 0) {
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true,\"pong\":true");
        remote_sendReply(&s);
    } else if (strcmp(cmd, "help") == 0) {
        remote_cmdHelp();
    } else if (strcmp(cmd, "status") == 0) {
        remote_cmdStatus();
    } else if (strcmp(cmd, "pause") == 0) {
        remote_pause();
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true");
        remote_appendState(&s);
        remote_sendReply(&s);
    } else if (strcmp(cmd, "resume") == 0 || strcmp(cmd, "continue") == 0) {
        remote_resume();
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true");
        remote_appendState(&s);
        remote_sendReply(&s);
    } else if (strcmp(cmd, "wait") == 0) {
        uint32_t timeoutMs = REMOTE_DEFAULT_WAIT_MS;
        if (argc >= 2 && !remote_parseU32(argv[1], &timeoutMs)) {
            remote_replyError("usage: wait [timeoutMs]");
            return;
        }
        remote_startPending(REMOTE_PENDING_WAIT, timeoutMs);
    } else if (strcmp(cmd, "frames") == 0) {
        uint32_t n = 0;
        uint32_t timeoutMs = 60000u;
        if (argc < 2 || !remote_parseU32(argv[1], &n) || n == 0 ||
            (argc >= 3 && !remote_parseU32(argv[2], &timeoutMs))) {
            remote_replyError("usage: frames <n> [timeoutMs]");
            return;
        }
        remote_startPending(REMOTE_PENDING_FRAMES, timeoutMs);
        remote.pendingTargetFrame = debugger.frameCounter + n;
        remote_resume();
    } else if (strcmp(cmd, "regs") == 0) {
        remote_cmdRegs();
    } else if (strcmp(cmd, "read") == 0) {
        remote_cmdRead(argc, argv);
    } else if (strcmp(cmd, "write") == 0) {
        remote_cmdWrite(argc, argv);
    } else if (strcmp(cmd, "disasm") == 0) {
        remote_cmdDisasm(argc, argv);
    } else if (strcmp(cmd, "screenshot") == 0) {
        remote_cmdScreenshot(argc, argv);
    } else if (strcmp(cmd, "input") == 0) {
        unsigned button = 0;
        uint32_t pressed = 0, port = 0;
        if (argc < 3 || !remote_parseButton(argv[1], &button) || !remote_parseU32(argv[2], &pressed) ||
            (argc >= 4 && !remote_parseU32(argv[3], &port))) {
            remote_replyError("usage: input <button> <0|1> [port]");
            return;
        }
        remote_setHeld(REMOTE_INPUT_JOYPAD, port, button, pressed ? 1 : 0);
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true");
        remote_sendReply(&s);
    } else if (strcmp(cmd, "press") == 0) {
        unsigned button = 0;
        uint32_t frames = 6, port = 0;
        if (argc < 2 || !remote_parseButton(argv[1], &button) ||
            (argc >= 3 && !remote_parseU32(argv[2], &frames)) ||
            (argc >= 4 && !remote_parseU32(argv[3], &port)) || frames == 0) {
            remote_replyError("usage: press <button> [frames] [port]");
            return;
        }
        remote_startHold(REMOTE_INPUT_JOYPAD, port, button, frames);
    } else if (strcmp(cmd, "click") == 0) {
        /* click [left|right|middle] [frames] */
        unsigned id = RETRO_DEVICE_ID_MOUSE_LEFT;
        uint32_t frames = 3;
        int ai = 1;
        if (argc > ai && !remote_parseMouseButton(argv[ai], &id)) {
            if (!remote_parseU32(argv[ai], &frames)) {
                remote_replyError("usage: click [left|right|middle] [frames]");
                return;
            }
        } else if (argc > ai) {
            ai++;
            if (argc > ai && !remote_parseU32(argv[ai], &frames)) {
                remote_replyError("usage: click [left|right|middle] [frames]");
                return;
            }
        }
        if (frames == 0) {
            frames = 1;
        }
        remote_startHold(REMOTE_INPUT_MOUSE, remote_mousePort(), id, frames);
    } else if (strcmp(cmd, "mouse") == 0) {
        /* mouse move <dx> <dy> | mouse <left|right|middle> <0|1> */
        if (argc >= 4 && strcmp(argv[1], "move") == 0) {
            char *end1 = NULL, *end2 = NULL;
            long dx = strtol(argv[2], &end1, 10);
            long dy = strtol(argv[3], &end2, 10);
            if (!end1 || *end1 || !end2 || *end2) {
                remote_replyError("usage: mouse move <dx> <dy>");
                return;
            }
            remote_setHeldEx(REMOTE_INPUT_MOTION, remote_mousePort(), 0, 0, (int)dx, (int)dy);
        } else {
            unsigned id = 0;
            uint32_t pressed = 0;
            if (argc < 3 || !remote_parseMouseButton(argv[1], &id) || !remote_parseU32(argv[2], &pressed)) {
                remote_replyError("usage: mouse move <dx> <dy> | mouse <left|right|middle> <0|1>");
                return;
            }
            remote_setHeld(REMOTE_INPUT_MOUSE, remote_mousePort(), id, pressed ? 1 : 0);
        }
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":true,\"port\":%u", remote_mousePort());
        remote_sendReply(&s);
    } else if (strcmp(cmd, "key") == 0) {
        /* key <name> [frames]  |  key <name> down|up */
        unsigned code = 0;
        if (argc < 2 || !remote_parseKey(argv[1], &code)) {
            remote_replyError("usage: key <name> [frames|down|up]  (a-z 0-9 f1-f10 space return escape tab "
                              "backspace del help up down left right kp0-kp9 kpenter lshift rshift ctrl lalt ralt lamiga ramiga)");
            return;
        }
        if (argc >= 3 && (strcmp(argv[2], "down") == 0 || strcmp(argv[2], "up") == 0)) {
            remote_setHeld(REMOTE_INPUT_KEY, 0, code, strcmp(argv[2], "down") == 0);
            remote_str_t s = {0};
            remote_strAppend(&s, "{\"ok\":true");
            remote_sendReply(&s);
            return;
        }
        uint32_t frames = 3;
        if (argc >= 3 && (!remote_parseU32(argv[2], &frames) || frames == 0)) {
            remote_replyError("usage: key <name> [frames|down|up]");
            return;
        }
        remote_startHold(REMOTE_INPUT_KEY, 0, code, frames);
    } else if (strcmp(cmd, "savestate") == 0) {
        remote_cmdSaveState(argc, argv);
    } else if (strcmp(cmd, "loadstate") == 0) {
        remote_cmdLoadState(argc, argv);
    } else if (strcmp(cmd, "run") == 0) {
        remote_cmdRun(argc, argv);
    } else if (strcmp(cmd, "source") == 0) {
        remote_cmdSource(argc, argv);
    } else if (strcmp(cmd, "stack") == 0) {
        remote_cmdStack(argc, argv);
    } else if (strcmp(cmd, "step") == 0 || strcmp(cmd, "next") == 0 || strcmp(cmd, "finish") == 0 ||
               strcmp(cmd, "stepi") == 0) {
        remote_cmdStep(cmd, argc, argv);
    } else if (strcmp(cmd, "trace") == 0) {
        remote_cmdTrace(argc, argv);
    } else if (strcmp(cmd, "profile") == 0) {
        remote_cmdProfile(argc, argv);
    } else if (strcmp(cmd, "checkpoints") == 0) {
        remote_cmdCheckpoints(argc, argv);
    } else if (strcmp(cmd, "audio") == 0) {
        remote_cmdAudio(argc, argv);
    } else if (strcmp(cmd, "sprites") == 0) {
        remote_cmdSprites(argc, argv);
    } else if (strcmp(cmd, "planes") == 0) {
        remote_cmdPlanes(argc, argv);
    } else if (strcmp(cmd, "blits") == 0) {
        remote_cmdBlits(argc, argv);
    } else if (strcmp(cmd, "system") == 0) {
        remote_cmdSystem(argc, argv);
    } else if (strcmp(cmd, "layout") == 0) {
        remote_cmdLayout(argc, argv);
    } else if (strcmp(cmd, "custom") == 0) {
        remote_cmdCustom(argc, argv);
    } else if (strcmp(cmd, "copper") == 0) {
        remote_cmdCopper(argc, argv);
    } else if (strcmp(cmd, "customlog") == 0) {
        remote_cmdCustomLog(argc, argv);
    } else if (strcmp(cmd, "module") == 0) {
        /* Handled here rather than through "console" so quoted paths with spaces work. */
        uint64_t start = remote.logSeq;
        int ok = console_cmd_module_command(argc, argv);
        remote_str_t s = {0};
        remote_strAppendf(&s, "{\"ok\":%s", ok ? "true" : "false");
        remote_appendOutput(&s, start);
        remote_sendReply(&s);
    } else if (strcmp(cmd, "history") == 0) {
        remote_cmdHistory(argc, argv);
    } else if (strcmp(cmd, "stats") == 0) {
        remote_cmdStats(argc, argv);
    } else if (strcmp(cmd, "video") == 0) {
        remote_cmdVideo(argc, argv);
    } else if (strcmp(cmd, "seek") == 0 || strcmp(cmd, "rewind") == 0) {
        remote_cmdSeek(cmd, argc, argv);
    } else if (strcmp(cmd, "smoke") == 0) {
        remote_cmdSmoke(argc, argv);
    } else if (strcmp(cmd, "modules") == 0) {
        remote_cmdModules();
    } else if (strcmp(cmd, "syms") == 0) {
        remote_cmdSyms(argc, argv);
    } else if (strcmp(cmd, "where") == 0) {
        remote_cmdWhere(argc, argv);
    } else if (strcmp(cmd, "breakpoints") == 0) {
        remote_cmdBreakpoints();
    } else if (strcmp(cmd, "unbreak") == 0) {
        remote_cmdUnbreak(argc, argv);
    } else if (strcmp(cmd, "log") == 0) {
        remote_cmdLog();
    } else if (strcmp(cmd, "quit") == 0 || strcmp(cmd, "exit") == 0) {
        remote_str_t s = {0};
        remote_strAppend(&s, "{\"ok\":true");
        remote_sendReply(&s);
        debugger.exitRequested = 1;
    } else {
        char msg[128];
        snprintf(msg, sizeof(msg), "unknown command '%s' (try 'help')", cmd);
        remote_replyError(msg);
    }
}

int
remote_wantsFrameStop(void)
{
    if (remote.pending == REMOTE_PENDING_FRAMES) {
        return debugger.frameCounter >= remote.pendingTargetFrame;
    }
    if (remote.pending == REMOTE_PENDING_RUN) {
        return remote_run.frameLimit && debugger.frameCounter - remote_run.startFrame >= remote_run.frameLimit;
    }
    return 0;
}

static void
remote_servicePending(void)
{
    if (remote.pending == REMOTE_PENDING_NONE) {
        return;
    }
    int timedOut = (int32_t)(SDL_GetTicks() - remote.pendingDeadline) >= 0;
    switch (remote.pending) {
    case REMOTE_PENDING_WAIT:
        if (remote_isPaused()) {
            remote_finishPending("paused");
        } else if (timedOut) {
            remote_finishPending("timeout");
        }
        break;
    case REMOTE_PENDING_FRAMES:
        if (debugger.frameCounter >= remote.pendingTargetFrame) {
            remote_pause();
            remote_finishPending("frames");
        } else if (remote_isPaused()) {
            remote_finishPending("break");
        } else if (timedOut) {
            remote_pause();
            remote_finishPending("timeout");
        }
        break;
    case REMOTE_PENDING_RUN:
        if (remote_run.rearmHandler && !remote_isPaused()) {
            libretro_host_debugAddTempBreakpoint(remote_run.rearmHandler);
            remote_run.rearmHandler = 0;
        }
        if (remote_isPaused() && remote_runSkipOsException()) {
            break;
        }
        if (remote_isPaused()) {
            remote_finishRun("stopped");
        } else if (remote_runTextHit()) {
            remote_pause();
            remote_finishRun("text");
        } else if (remote_run.frameLimit && debugger.frameCounter - remote_run.startFrame >= remote_run.frameLimit) {
            remote_pause();
            remote_finishRun("frames");
        } else if (timedOut) {
            remote_pause();
            remote_finishRun("timeout");
        }
        break;
    case REMOTE_PENDING_PRESS:
        if (debugger.frameCounter >= remote.pendingTargetFrame || remote_isPaused() || timedOut) {
            const char *reason = debugger.frameCounter >= remote.pendingTargetFrame ? "released"
                                 : (timedOut ? "timeout" : "break");
            remote_setHeld(remote.pendingInput, remote.pendingPort, remote.pendingButton, 0);
            remote_finishPending(reason);
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------------ */
/* Lifecycle                                                                */
/* ------------------------------------------------------------------------ */

int
remote_init(int port)
{
    if (remote.active) {
        return 1;
    }
    if (port <= 0 || port > 65535) {
        return 0;
    }
    remote.listenSock = REMOTE_INVALID_SOCKET;
    remote.clientSock = REMOTE_INVALID_SOCKET;
#if defined(_WIN32)
    if (!remote.wsaStarted) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            debug_error("remote: WSAStartup failed");
            return 0;
        }
        remote.wsaStarted = 1;
    }
#endif
    remote_socket_t sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == REMOTE_INVALID_SOCKET) {
        debug_error("remote: socket() failed");
        return 0;
    }
#if !defined(_WIN32)
    int reuse = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
#endif
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((unsigned short)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(sock, 1) != 0) {
        debug_error("remote: could not listen on 127.0.0.1:%d (port in use?)", port);
        remote_closeSocket(sock);
        return 0;
    }
    remote_setNonBlocking(sock);
    remote.listenSock = sock;
    remote.port = port;
    remote.active = 1;
    debug_printf("remote: listening on 127.0.0.1:%d", port);
    return 1;
}

void
remote_poll(void)
{
    if (!remote.active) {
        return;
    }
    if (remote.clientSock == REMOTE_INVALID_SOCKET) {
        remote_socket_t client = accept(remote.listenSock, NULL, NULL);
        if (client == REMOTE_INVALID_SOCKET) {
            return;
        }
        remote_setNonBlocking(client);
        int nodelay = 1;
        setsockopt(client, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
#if defined(SO_NOSIGPIPE)
        int noSigpipe = 1;   /* macOS/BSD: a client that went away must not raise SIGPIPE */
        setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&noSigpipe, sizeof(noSigpipe));
#endif
        remote.clientSock = client;
        remote.recvLen = 0;
        remote.pending = REMOTE_PENDING_NONE;
        /* logReadSeq persists across connections so one-shot clients can use "log". */
    }

    /* Read whatever is available. */
    for (;;) {
        if (remote.recvLen >= REMOTE_RECV_CAP - 1) {
            remote_replyError("request line too long");
            remote_dropClient();
            return;
        }
        int n = (int)recv(remote.clientSock, remote.recvBuf + remote.recvLen,
                          (int)(REMOTE_RECV_CAP - 1 - remote.recvLen), 0);
        if (n > 0) {
            remote.recvLen += (size_t)n;
            continue;
        }
        if (n == 0 || !remote_wouldBlock()) {
            remote_dropClient();
            return;
        }
        break;
    }

    remote_servicePending();

    /* Handle complete lines, but only one long-running command at a time. */
    while (remote.pending == REMOTE_PENDING_NONE && remote.clientSock != REMOTE_INVALID_SOCKET) {
        char *nl = memchr(remote.recvBuf, '\n', remote.recvLen);
        if (!nl) {
            break;
        }
        *nl = '\0';
        size_t lineLen = (size_t)(nl - remote.recvBuf) + 1;
        char line[REMOTE_RECV_CAP];
        memcpy(line, remote.recvBuf, lineLen);
        memmove(remote.recvBuf, remote.recvBuf + lineLen, remote.recvLen - lineLen);
        remote.recvLen -= lineLen;
        remote_handleLine(line);
    }
}

int
remote_isActive(void)
{
    return remote.active ? 1 : 0;
}

int
remote_getPort(void)
{
    return remote.active ? remote.port : 0;
}

int
remote_hasClient(void)
{
    return (remote.active && remote.clientSock != REMOTE_INVALID_SOCKET) ? 1 : 0;
}

void
remote_shutdown(void)
{
    if (!remote.active) {
        return;
    }
    remote_dropClient();
    if (remote.listenSock != REMOTE_INVALID_SOCKET) {
        remote_closeSocket(remote.listenSock);
    }
    remote.listenSock = REMOTE_INVALID_SOCKET;
    remote.active = 0;
    for (size_t i = 0; i < REMOTE_LOG_CAP; ++i) {
        free(remote.log[i].text);
        remote.log[i].text = NULL;
    }
    remote.logSeq = remote.logReadSeq = 0;
}

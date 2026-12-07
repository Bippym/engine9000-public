/*
 * The Amiga as a system (see libretro_host_amiga_system.h). exec's structures are read through the debugger's
 * memory reads (no side effects), only inside RAM or ROM banks of the core's memory map, with every list walk
 * bounded, so a game that reused the memory gives a broken reading, never a hang.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "debug.h"
#include "debugger.h"
#include "libretro_host.h"
#include "libretro_host_amiga_planes.h"
#include "libretro_host_amiga_system.h"
#include "libretro_host_internal.h"
#include "machine.h"
#include "module.h"
#include "target.h"

typedef int (*amiga_sys_get_system_fn_t)(e9k_debug_ami_system_t *out);
typedef int (*amiga_sys_get_map_fn_t)(e9k_debug_ami_bank_t *out, int cap);

static amiga_sys_t *amiga_sys_state = NULL;
static void *amiga_sys_lib = NULL;
static amiga_sys_get_system_fn_t amiga_sys_getSystem = NULL;
static amiga_sys_get_map_fn_t amiga_sys_getMap = NULL;
static int amiga_sys_tracking = 0;
static int amiga_sys_breakOnTakeover = 0;
static uint32_t amiga_sys_lastWantMs = 0;
static int amiga_sys_disabledPolls = 0;
static int amiga_sys_haveBaseline = 0;
static uint32_t amiga_sys_baseline[7];
static uint32_t amiga_sys_kickKey = 0;     /* the ROM the Kickstart reading is for */

/* ------------------------------------------------------------------------------------------------------------ */
/* memory reads, only where the map has RAM or ROM */

static int
amiga_sys_readable(uint32_t addr, uint32_t len)
{
    const amiga_sys_t *s = amiga_sys_state;
    if (!s || len == 0) {
        return 0;
    }
    uint32_t end = addr + len;
    if (end < addr) {
        return 0;
    }
    for (int i = 0; i < s->bankCount; i++) {
        const e9k_debug_ami_bank_t *b = &s->banks[i];
        if (!(b->flags & (E9K_DEBUG_AMI_BANK_RAM | E9K_DEBUG_AMI_BANK_ROM)) || (b->flags & E9K_DEBUG_AMI_BANK_IO)) {
            continue;
        }
        if (addr >= b->start && end <= b->start + b->size) {
            return 1;
        }
    }
    return 0;
}

static int
amiga_sys_rd(uint32_t addr, void *out, uint32_t len)
{
    if (!amiga_sys_readable(addr, len)) {
        return 0;
    }
    return libretro_host_debugReadMemory(addr, out, len) ? 1 : 0;
}

static int
amiga_sys_rd8(uint32_t addr, uint8_t *v)
{
    return amiga_sys_rd(addr, v, 1);
}

static int
amiga_sys_rd16(uint32_t addr, uint16_t *v)
{
    uint8_t b[2];
    if ((addr & 1) || !amiga_sys_rd(addr, b, 2)) {
        return 0;
    }
    *v = (uint16_t)((b[0] << 8) | b[1]);
    return 1;
}

static int
amiga_sys_rd32(uint32_t addr, uint32_t *v)
{
    uint8_t b[4];
    if ((addr & 1) || !amiga_sys_rd(addr, b, 4)) {
        return 0;
    }
    *v = ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) | ((uint32_t)b[2] << 8) | b[3];
    return 1;
}

static uint32_t
amiga_sys_get32(uint32_t addr)
{
    uint32_t v = 0;
    return amiga_sys_rd32(addr, &v) ? v : 0;
}

static uint16_t
amiga_sys_get16(uint32_t addr)
{
    uint16_t v = 0;
    return amiga_sys_rd16(addr, &v) ? v : 0;
}

static uint8_t
amiga_sys_get8(uint32_t addr)
{
    uint8_t v = 0;
    return amiga_sys_rd8(addr, &v) ? v : 0;
}

static int
amiga_sys_ptrOk(uint32_t addr, uint32_t len)
{
    return addr && !(addr & 1) && amiga_sys_readable(addr, len);
}

/* A C string (control bytes shown as '?'); empty when unreadable. */
static void
amiga_sys_str(uint32_t addr, char *out, size_t cap)
{
    if (!out || cap == 0) {
        return;
    }
    out[0] = '\0';
    if (!addr) {
        return;
    }
    size_t n = 0;
    while (n + 1 < cap) {
        uint8_t chunk[16];
        uint32_t want = (uint32_t)(cap - 1 - n) < 16u ? (uint32_t)(cap - 1 - n) : 16u;
        if (!amiga_sys_rd(addr + (uint32_t)n, chunk, want)) {
            break;
        }
        for (uint32_t i = 0; i < want; i++) {
            if (chunk[i] == 0) {
                out[n] = '\0';
                return;
            }
            out[n++] = (chunk[i] == '\r' || chunk[i] == '\n') ? '\0' : ((chunk[i] < 32 || chunk[i] > 126) ? '?' : (char)chunk[i]);
            if (out[n - 1] == '\0') {
                return;
            }
        }
    }
    out[n] = '\0';
}

/* A BCPL string at a BPTR. */
static void
amiga_sys_bstr(uint32_t bptr, char *out, size_t cap)
{
    out[0] = '\0';
    uint32_t addr = bptr << 2;
    uint8_t len = 0;
    if (!bptr || !amiga_sys_rd8(addr, &len)) {
        return;
    }
    size_t n = 0;
    for (uint32_t i = 0; i < len && n + 1 < cap; i++) {
        uint8_t c = 0;
        if (!amiga_sys_rd8(addr + 1 + i, &c)) {
            break;
        }
        out[n++] = (c < 32 || c > 126) ? '?' : (char)c;
    }
    out[n] = '\0';
}

/* ------------------------------------------------------------------------------------------------------------ */
/* names */

const char *
libretro_host_amiga_systemStateName(amiga_sys_os_state_t state)
{
    switch (state) {
    case AMIGA_SYS_OS_RUNNING: return "running";
    case AMIGA_SYS_OS_FORBID: return "multitasking stopped (Forbid)";
    case AMIGA_SYS_OS_DISABLED: return "interrupts stopped (Disable)";
    case AMIGA_SYS_OS_VECTORS: return "taken over (own interrupt vectors)";
    case AMIGA_SYS_OS_GONE: return "gone (ExecBase not valid)";
    default: return "not read";
    }
}

const char *
libretro_host_amiga_systemOwnerKindName(int kind)
{
    static const char *const names[AMIGA_SYS_OWN_KINDS] = {
        "free", "bitplanes", "copper", "sprite", "audio", "disk", "blit", "stack", "code", "module", "library",
        "handler", "pc", "exec"
    };
    return kind >= 0 && kind < AMIGA_SYS_OWN_KINDS ? names[kind] : "?";
}

void
libretro_host_amiga_systemMemfText(uint16_t a, char *out, size_t cap)
{
    snprintf(out, cap, "%s%s%s%s%s%s", (a & 2) ? "chip " : "", (a & 4) ? "fast " : "", (a & 1) ? "public " : "",
             (a & 0x100) ? "local " : "", (a & 0x200) ? "24-bit " : "", (a & 0x400) ? "kick " : "");
    size_t n = strlen(out);
    if (n && out[n - 1] == ' ') {
        out[n - 1] = '\0';
    }
}

const char *
libretro_host_amiga_systemTaskStateName(uint8_t state)
{
    switch (state) {
    case 1: return "added";
    case 2: return "running";
    case 3: return "ready";
    case 4: return "waiting";
    case 5: return "exception";
    case 6: return "removed";
    default: return "?";
    }
}

const char *
libretro_host_amiga_systemIntName(int n)
{
    static const char *const names[16] = { "TBE", "DSKBLK", "SOFTINT", "PORTS", "COPER", "VERTB", "BLIT", "AUD0",
                                           "AUD1", "AUD2", "AUD3", "RBF", "DSKSYNC", "EXTER", "INTEN", "NMI" };
    return n >= 0 && n < 16 ? names[n] : "?";
}

static const char *
amiga_sys_modelName(int model)
{
    static const char *const names[] = { "custom", "generic", "CDTV", "CDTV-CR", "CD32", "A500", "A500+", "A600",
                                         "A1000", "A1200", "A2000", "A3000", "A3000T", "A4000", "A4000T", "Velvet",
                                         "Casablanca", "DraCo" };
    return model >= 0 && model < (int)(sizeof(names) / sizeof(names[0])) ? names[model] : "?";
}

static const char *
amiga_sys_kickName(uint16_t version)
{
    switch (version) {
    case 30: return "1.0";
    case 31: return "1.1";
    case 32: return "1.1";
    case 33: return "1.2";
    case 34: return "1.3";
    case 35: return "1.3";
    case 36: return "2.0";
    case 37: return "2.04/2.05";
    case 38: return "2.1";
    case 39: return "3.0";
    case 40: return "3.1";
    case 44: return "3.5";
    case 45: return "3.9";
    case 46: return "3.1.4";
    case 47: return "3.2";
    default: return version > 47 ? "3.2+" : "?";
    }
}

static void
amiga_sys_names(amiga_sys_t *s)
{
    const e9k_debug_ami_system_t *m = &s->machine;
    snprintf(s->modelName, sizeof(s->modelName), "%s", amiga_sys_modelName(m->model));
    const char *agnus = "8370/8371 Agnus";
    const char *denise = "8362 Denise";
    const char *kind = "OCS";
    if (m->chipsetMask & 4) {
        kind = "AGA";
        agnus = "Alice";
        denise = "Lisa";
    } else if ((m->chipsetMask & 3) == 3) {
        kind = "ECS";
        agnus = (m->model == 6 || m->model == 7) ? "8375 Agnus" : "8372 Agnus";
        denise = "8373 Super Denise";
    } else if (m->chipsetMask & 1) {
        kind = "ECS Agnus";
        agnus = "8372 Agnus";
    }
    snprintf(s->chipsetName, sizeof(s->chipsetName), "%s (%s, %s) %s", kind, agnus, denise, m->ntsc ? "NTSC" : "PAL");
    char fpu[16] = "";
    if (m->fpuModel) {
        snprintf(fpu, sizeof(fpu), " + %d", m->fpuModel);
    }
    snprintf(s->cpuName, sizeof(s->cpuName), "%d%s%s, %s", m->cpuModel, fpu, m->mmuModel ? " MMU" : "",
             m->cpuCycleExact ? "cycle-exact" : (m->cpuSpeed < 0 ? "fastest" : (m->cpuCompatible ? "compatible" : "fast")));
}

/* ------------------------------------------------------------------------------------------------------------ */
/* the machine */

static int
amiga_sys_bindCore(void)
{
    if (amiga_sys_lib != libretro_host.lib) {
        amiga_sys_lib = libretro_host.lib;
        amiga_sys_getSystem = libretro_host.lib ?
            (amiga_sys_get_system_fn_t)libretro_host_loadSymbol("e9k_debug_amiga_get_system") : NULL;
        amiga_sys_getMap = libretro_host.lib ?
            (amiga_sys_get_map_fn_t)libretro_host_loadSymbol("e9k_debug_amiga_get_memory_map") : NULL;
        amiga_sys_kickKey = 0;
    }
    return libretro_host.lib != NULL;
}

static void
amiga_sys_readMap(amiga_sys_t *s)
{
    if (amiga_sys_getMap) {
        static e9k_debug_ami_bank_t banks[1024];
        int n = amiga_sys_getMap(banks, 1024);
        s->bankCount = 0;
        for (int i = 0; i < n && s->bankCount < AMIGA_SYS_BANKS; i++) {
            if ((banks[i].flags & E9K_DEBUG_AMI_BANK_NONE) && !(banks[i].flags & (E9K_DEBUG_AMI_BANK_RAM |
                                                                                   E9K_DEBUG_AMI_BANK_ROM))) {
                continue;     /* unmapped space */
            }
            s->banks[s->bankCount++] = banks[i];
        }
        /* a ROM seen at several addresses is named at its usual home in $F80000-$FFFFFF, the others its mirrors */
        for (int i = 0; i < s->bankCount; i++) {
            e9k_debug_ami_bank_t *home = &s->banks[i];
            if (!(home->flags & E9K_DEBUG_AMI_BANK_ROM) || home->start < 0xF80000u || home->start >= 0x1000000u ||
                home->mirrorOf == 0xffffffffu) {
                continue;
            }
            uint32_t old = home->mirrorOf;
            for (int k = 0; k < s->bankCount; k++) {
                e9k_debug_ami_bank_t *b = &s->banks[k];
                if (k != i && (b->start == old || b->mirrorOf == old)) {
                    b->mirrorOf = home->start;
                }
            }
            home->mirrorOf = 0xffffffffu;
        }
        return;
    }
    /* an older core: chip RAM and the ROM, as every Amiga has them */
    s->bankCount = 2;
    memset(s->banks, 0, sizeof(s->banks[0]) * 2);
    s->banks[0] = (e9k_debug_ami_bank_t){ 0x000000u, 0x200000u, 0x200000u,
                                           E9K_DEBUG_AMI_BANK_RAM | E9K_DEBUG_AMI_BANK_CHIPRAM, 0xffffffffu,
                                           "Chip memory", "chip" };
    s->banks[1] = (e9k_debug_ami_bank_t){ 0xF80000u, 0x80000u, 0x80000u, E9K_DEBUG_AMI_BANK_ROM, 0xffffffffu,
                                           "Kickstart ROM", "kick" };
}

static void
amiga_sys_readKick(amiga_sys_t *s)
{
    amiga_sys_kick_t *k = &s->kick;
    uint16_t magic512 = 0;
    uint16_t magic256 = 0;
    uint32_t base = 0;
    uint32_t size = 0;
    if (amiga_sys_rd16(0xF80000u, &magic512) && magic512 == 0x1114) {
        base = 0xF80000u;
        size = 0x80000u;
    } else if (amiga_sys_rd16(0xFC0000u, &magic256) && (magic256 == 0x1111 || magic256 == 0x1114)) {
        base = 0xFC0000u;
        size = 0x40000u;
    }
    if (!base) {
        memset(k, 0, sizeof(*k));
        return;
    }
    uint16_t version = amiga_sys_get16(base + 12);
    uint16_t revision = amiga_sys_get16(base + 14);
    uint32_t key = (base ^ ((uint32_t)version << 16) ^ revision ^ (uint32_t)amiga_sys_get32(base + 0x18)) | 1u;
    if (k->found && key == amiga_sys_kickKey) {
        return;
    }
    memset(k, 0, sizeof(*k));
    k->found = 1;
    k->base = base;
    k->size = size;
    k->version = version;
    k->revision = revision;
    snprintf(k->name, sizeof(k->name), "%s (%u.%u)", amiga_sys_kickName(version), version, revision);
    /* the checksum: every longword summed with the carry added back in */
    static uint8_t buf[4096];
    uint32_t sum = 0;
    int ok = 1;
    for (uint32_t off = 0; off < size && ok; off += sizeof(buf)) {
        if (!libretro_host_debugReadMemory(base + off, buf, sizeof(buf))) {
            ok = 0;
            break;
        }
        for (size_t i = 0; i < sizeof(buf); i += 4) {
            uint32_t v = ((uint32_t)buf[i] << 24) | ((uint32_t)buf[i + 1] << 16) | ((uint32_t)buf[i + 2] << 8) | buf[i + 3];
            uint32_t prev = sum;
            sum += v;
            if (sum < prev) {
                sum++;
            }
        }
        /* exec's id string ("exec 40.10 (15.7.93)") is near the start */
        if (off < 0x10000u && !k->idString[0]) {
            for (size_t i = 0; i + 8 < sizeof(buf); i++) {
                if (memcmp(buf + i, "exec ", 5) == 0 && buf[i + 5] >= '0' && buf[i + 5] <= '9') {
                    size_t n = 0;
                    while (n + 1 < sizeof(k->idString) && i + n < sizeof(buf) && buf[i + n] >= 32 && buf[i + n] < 127) {
                        k->idString[n] = (char)buf[i + n];
                        n++;
                    }
                    k->idString[n] = '\0';
                    break;
                }
            }
        }
    }
    k->checksum = sum;
    k->checksumOk = ok && sum == 0xFFFFFFFFu;
    amiga_sys_kickKey = key;
}

static int
amiga_sys_inRom(const amiga_sys_t *s, uint32_t addr)
{
    if (s->kick.found && addr >= s->kick.base && addr < s->kick.base + s->kick.size) {
        return 1;
    }
    return addr >= 0xF80000u && addr < 0x1000000u;   /* also the 256 KB ROM's mirror and the ROM area */
}

static void
amiga_sys_readVectors(amiga_sys_t *s)
{
    uint32_t vbr = s->hasMachine ? s->machine.vbr : 0;
    for (int l = 0; l < 7; l++) {
        amiga_sys_vector_t *v = &s->vectors[l];
        v->level = l + 1;
        v->addr = vbr + 0x64u + (uint32_t)l * 4u;
        v->handler = amiga_sys_get32(v->addr);
        v->inRom = amiga_sys_inRom(s, v->handler);
    }
}

/* ------------------------------------------------------------------------------------------------------------ */
/* exec */

#define AMIGA_SYS_LIST_GUARD 512

static void
amiga_sys_readLibList(uint32_t list, amiga_sys_lib_t *out, int *count, int *truncated)
{
    *count = 0;
    uint32_t node = amiga_sys_get32(list);
    for (int guard = 0; node && guard < AMIGA_SYS_LIST_GUARD; guard++) {
        if (!amiga_sys_ptrOk(node, 34)) {
            *truncated = 1;
            return;
        }
        uint32_t succ = amiga_sys_get32(node);
        if (!succ) {
            return;            /* the list's tail node */
        }
        if (*count >= AMIGA_SYS_LIBS) {
            *truncated = 1;
            return;
        }
        amiga_sys_lib_t *l = &out[(*count)++];
        memset(l, 0, sizeof(*l));
        l->addr = node;
        l->type = amiga_sys_get8(node + 8);
        amiga_sys_str(amiga_sys_get32(node + 10), l->name, sizeof(l->name));
        l->flags = amiga_sys_get8(node + 14);
        l->negSize = amiga_sys_get16(node + 16);
        l->posSize = amiga_sys_get16(node + 18);
        l->version = amiga_sys_get16(node + 20);
        l->revision = amiga_sys_get16(node + 22);
        amiga_sys_str(amiga_sys_get32(node + 24), l->idString, sizeof(l->idString));
        l->openCnt = amiga_sys_get16(node + 32);
        node = succ;
    }
}

static void
amiga_sys_readSegs(uint32_t seglistBptr, amiga_sys_task_t *t)
{
    uint32_t bptr = seglistBptr;
    for (int guard = 0; bptr && guard < 256 && t->segCount < AMIGA_SYS_SEGS; guard++) {
        uint32_t seg = bptr << 2;
        if (!amiga_sys_ptrOk(seg - 4, 8)) {
            return;
        }
        uint32_t size = amiga_sys_get32(seg - 4);
        if (size < 8 || size > 0x4000000u) {
            return;
        }
        t->segs[t->segCount].start = seg + 4;
        t->segs[t->segCount].size = size - 8;
        t->segCount++;
        bptr = amiga_sys_get32(seg);
    }
}

static void
amiga_sys_readTask(amiga_sys_os_t *os, uint32_t addr, uint32_t a7)
{
    if (os->taskCount >= AMIGA_SYS_TASKS) {
        os->truncated = 1;
        return;
    }
    if (!amiga_sys_ptrOk(addr, 92)) {
        os->truncated = 1;
        return;
    }
    amiga_sys_task_t *t = &os->tasks[os->taskCount++];
    memset(t, 0, sizeof(*t));
    t->addr = addr;
    t->type = amiga_sys_get8(addr + 8);
    t->pri = (int8_t)amiga_sys_get8(addr + 9);
    amiga_sys_str(amiga_sys_get32(addr + 10), t->name, sizeof(t->name));
    t->state = amiga_sys_get8(addr + 15);
    t->sigAlloc = amiga_sys_get32(addr + 18);
    t->sigWait = amiga_sys_get32(addr + 22);
    t->sigRecvd = amiga_sys_get32(addr + 26);
    t->spReg = addr == os->thisTask && a7 ? a7 : amiga_sys_get32(addr + 54);
    t->spLower = amiga_sys_get32(addr + 58);
    t->spUpper = amiga_sys_get32(addr + 62);
    if (t->type == 13 && amiga_sys_ptrOk(addr, 180)) {
        uint32_t cli = amiga_sys_get32(addr + 172) << 2;
        if (cli && amiga_sys_ptrOk(cli, 64)) {
            t->cli = 1;
            amiga_sys_bstr(amiga_sys_get32(cli + 16), t->command, sizeof(t->command));
            amiga_sys_readSegs(amiga_sys_get32(cli + 60), t);
        }
        if (!t->segCount) {
            uint32_t arr = amiga_sys_get32(addr + 128) << 2;
            if (arr && amiga_sys_ptrOk(arr, 16) && amiga_sys_get32(arr) >= 3) {
                amiga_sys_readSegs(amiga_sys_get32(arr + 12), t);
            }
        }
    }
}

static void
amiga_sys_readTaskList(amiga_sys_os_t *os, uint32_t list)
{
    uint32_t node = amiga_sys_get32(list);
    for (int guard = 0; node && guard < AMIGA_SYS_LIST_GUARD; guard++) {
        if (!amiga_sys_ptrOk(node, 14)) {
            os->truncated = 1;
            return;
        }
        uint32_t succ = amiga_sys_get32(node);
        if (!succ) {
            return;
        }
        amiga_sys_readTask(os, node, 0);
        node = succ;
    }
}

static void
amiga_sys_addServer(amiga_sys_os_t *os, int n, uint32_t node, uint32_t code, uint32_t data, int isServer)
{
    if (os->serverCount >= AMIGA_SYS_SERVERS) {
        os->truncated = 1;
        return;
    }
    amiga_sys_server_t *sv = &os->servers[os->serverCount++];
    memset(sv, 0, sizeof(*sv));
    sv->intNum = n;
    sv->node = node;
    sv->code = code;
    sv->data = data;
    sv->isServer = (uint8_t)isServer;
    if (node && amiga_sys_ptrOk(node, 14)) {
        sv->pri = (int8_t)amiga_sys_get8(node + 9);
        amiga_sys_str(amiga_sys_get32(node + 10), sv->name, sizeof(sv->name));
    }
}

static void
amiga_sys_readServers(amiga_sys_os_t *os)
{
    for (int n = 0; n < 16; n++) {
        uint32_t iv = os->execBase + 84u + (uint32_t)n * 12u;
        uint32_t data = amiga_sys_get32(iv);
        uint32_t code = amiga_sys_get32(iv + 4);
        uint32_t node = amiga_sys_get32(iv + 8);
        int chain = n == 3 || n == 4 || n == 5 || n == 13 || n == 15;
        if (chain && data && amiga_sys_ptrOk(data, 14)) {
            uint32_t is = amiga_sys_get32(data);
            for (int guard = 0; is && guard < 64; guard++) {
                if (!amiga_sys_ptrOk(is, 22)) {
                    os->truncated = 1;
                    break;
                }
                uint32_t succ = amiga_sys_get32(is);
                if (!succ) {
                    break;
                }
                amiga_sys_addServer(os, n, is, amiga_sys_get32(is + 18), amiga_sys_get32(is + 14), 1);
                is = succ;
            }
        } else if (code) {
            amiga_sys_addServer(os, n, node, code, data, 0);
        }
    }
}

static void
amiga_sys_readRegions(amiga_sys_os_t *os)
{
    uint32_t node = amiga_sys_get32(os->execBase + 322);
    for (int guard = 0; node && guard < 64; guard++) {
        if (!amiga_sys_ptrOk(node, 32)) {
            os->truncated = 1;
            return;
        }
        uint32_t succ = amiga_sys_get32(node);
        if (!succ) {
            return;
        }
        if (os->regionCount >= AMIGA_SYS_REGIONS) {
            os->truncated = 1;
            return;
        }
        amiga_sys_region_t *r = &os->regions[os->regionCount++];
        memset(r, 0, sizeof(*r));
        r->addr = node;
        r->pri = (int8_t)amiga_sys_get8(node + 9);
        amiga_sys_str(amiga_sys_get32(node + 10), r->name, sizeof(r->name));
        r->attributes = amiga_sys_get16(node + 14);
        r->lower = amiga_sys_get32(node + 20);
        r->upper = amiga_sys_get32(node + 24);
        r->free = amiga_sys_get32(node + 28);
        uint32_t c = amiga_sys_get32(node + 16);
        for (int g = 0; c && g < 200000; g++) {
            if (c < r->lower || c >= r->upper || !amiga_sys_ptrOk(c, 8)) {
                os->truncated = 1;
                break;
            }
            uint32_t next = amiga_sys_get32(c);
            uint32_t bytes = amiga_sys_get32(c + 4);
            if (r->chunkCount < AMIGA_SYS_CHUNKS) {
                r->chunks[r->chunkCount] = (amiga_sys_chunk_t){ c, bytes };
            }
            r->chunkCount++;
            r->largest = bytes > r->largest ? bytes : r->largest;
            if (next && next <= c) {
                os->truncated = 1;     /* the free list is sorted; a step back is a broken list */
                break;
            }
            c = next;
        }
        node = succ;
    }
}

static void
amiga_sys_readOs(amiga_sys_t *s, amiga_sys_os_t *os)
{
    memset(os, 0, offsetof(amiga_sys_os_t, regions));
    os->regionCount = os->taskCount = os->libCount = os->devCount = os->resCount = os->serverCount = 0;
    os->frameNo = libretro_host_getFrameCount();
    uint32_t eb = amiga_sys_get32(4);
    os->execBase = eb;
    if (!amiga_sys_ptrOk(eb, 560) || amiga_sys_get32(eb + 38) != ~eb) {
        return;
    }
    os->valid = 1;
    os->version = amiga_sys_get16(eb + 20);
    os->revision = amiga_sys_get16(eb + 22);
    amiga_sys_str(amiga_sys_get32(eb + 24), os->idString, sizeof(os->idString));
    os->softVer = amiga_sys_get16(eb + 34);
    os->sysStkUpper = amiga_sys_get32(eb + 54);
    os->sysStkLower = amiga_sys_get32(eb + 58);
    os->maxLocMem = amiga_sys_get32(eb + 62);
    os->maxExtMem = amiga_sys_get32(eb + 78);
    os->thisTask = amiga_sys_get32(eb + 276);
    os->idNestCnt = (int8_t)amiga_sys_get8(eb + 294);
    os->tdNestCnt = (int8_t)amiga_sys_get8(eb + 295);
    os->attnFlags = amiga_sys_get16(eb + 296);
    os->vblankFreq = amiga_sys_get8(eb + 530);
    os->powerFreq = amiga_sys_get8(eb + 531);
    amiga_sys_readRegions(os);
    uint32_t a7 = s->hasMachine ? s->machine.usp : 0;   /* a task runs in user mode: its USP */
    if (os->thisTask) {
        amiga_sys_readTask(os, os->thisTask, a7);
    }
    amiga_sys_readTaskList(os, eb + 406);
    amiga_sys_readTaskList(os, eb + 420);
    amiga_sys_readLibList(eb + 378, os->libs, &os->libCount, &os->truncated);
    amiga_sys_readLibList(eb + 350, os->devs, &os->devCount, &os->truncated);
    amiga_sys_readLibList(eb + 336, os->res, &os->resCount, &os->truncated);
    amiga_sys_readServers(os);
}

/* ------------------------------------------------------------------------------------------------------------ */
/* owners */

static void
amiga_sys_addOwner(amiga_sys_t *s, uint32_t start, uint32_t end, int kind, int snap, const char *fmt, ...)
    __attribute__((format(printf, 6, 7)));

static void
amiga_sys_addOwner(amiga_sys_t *s, uint32_t start, uint32_t end, int kind, int snap, const char *fmt, ...)
{
    if (end <= start || s->ownerCount >= AMIGA_SYS_OWNERS) {
        return;
    }
    amiga_sys_owner_t *o = &s->owners[s->ownerCount++];
    o->start = start;
    o->end = end;
    o->kind = kind;
    o->fromSnapshot = snap;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(o->name, sizeof(o->name), fmt, ap);
    va_end(ap);
}

static uint32_t
amiga_sys_regPtr(const e9k_debug_ami_custom_reg_state_t *regs, int off)
{
    return (((uint32_t)regs[off / 2].value << 16) | regs[off / 2 + 1].value) & 0x00fffffeu;
}

/* How long a copper list is: to its end (WAIT $FFFF,$FFFE) or 16 KB. */
static uint32_t
amiga_sys_copperLen(uint32_t addr)
{
    for (uint32_t off = 0; off < 0x4000u; off += 4) {
        uint32_t w = 0;
        if (!amiga_sys_rd32(addr + off, &w)) {
            return off;
        }
        if (w == 0xFFFFFFFEu) {
            return off + 4;
        }
    }
    return 0x4000u;
}

/* How long a sprite list is: control word pairs and their lines, to the 0,0 end. */
static uint32_t
amiga_sys_spriteLen(uint32_t addr, int wordsPerLine)
{
    uint32_t off = 0;
    int bytesPerWord = wordsPerLine * 2;
    for (int guard = 0; guard < 64 && off < 0x2000u; guard++) {
        uint16_t pos = 0;
        uint16_t ctl = 0;
        if (!amiga_sys_rd16(addr + off, &pos) || !amiga_sys_rd16(addr + off + (uint32_t)bytesPerWord, &ctl)) {
            return off;
        }
        if (pos == 0 && ctl == 0) {
            return off + (uint32_t)bytesPerWord * 2;
        }
        int vstart = (pos >> 8) | ((ctl & 4) << 6);
        int vstop = (ctl >> 8) | ((ctl & 2) << 7);
        int h = vstop - vstart;
        if (h <= 0 || h > 512) {
            return off + (uint32_t)bytesPerWord * 2;
        }
        off += (uint32_t)bytesPerWord * 2 * (uint32_t)(h + 1);
    }
    return off;
}

static void
amiga_sys_hardwareOwners(amiga_sys_t *s)
{
    const e9k_debug_ami_custom_reg_state_t *regs = libretro_host_amiga_getCustomRegs();
    uint16_t dmacon = s->hasMachine ? s->machine.dmacon : 0;
    int dmaOn = (dmacon & 0x0200) != 0;
    /* bitplanes: what this frame fetched */
    static libretro_host_amiga_planes_t pl;
    if (libretro_host_amiga_planesCapture(&pl)) {
        for (int p = 0; p < LIBRETRO_HOST_AMIGA_PLANES_MAX; p++) {
            const libretro_host_amiga_plane_t *pi = &pl.plane[p];
            if (pi->lines <= 0) {
                continue;
            }
            uint32_t lo = 0xffffffffu;
            uint32_t hi = 0;
            for (int line = 0; line < pl.videoLines && line < LIBRETRO_HOST_AMIGA_PLANES_MAX_LINES; line++) {
                uint32_t ptr = pl.ptr[p][line];
                if (ptr == LIBRETRO_HOST_AMIGA_PLANES_NO_PTR) {
                    continue;
                }
                lo = ptr < lo ? ptr : lo;
                hi = ptr + (uint32_t)pi->bytesPerLine > hi ? ptr + (uint32_t)pi->bytesPerLine : hi;
            }
            if (hi > lo) {
                amiga_sys_addOwner(s, lo, hi, AMIGA_SYS_OWN_BITPLANES, 0, "BPL%d (%d lines)", p + 1, pi->lines);
            }
        }
    }
    if (!regs) {
        return;
    }
    if (dmaOn && (dmacon & 0x0080)) {
        for (int c = 0; c < 2; c++) {
            uint32_t lc = amiga_sys_regPtr(regs, 0x80 + c * 4);
            if (lc) {
                amiga_sys_addOwner(s, lc, lc + amiga_sys_copperLen(lc), AMIGA_SYS_OWN_COPPER, 0, "copper list %d", c + 1);
            }
        }
    }
    if (dmaOn && (dmacon & 0x0020)) {
        uint16_t fmode = regs[0x1FC / 2].value;
        int words = ((fmode >> 2) & 3) == 3 ? 4 : (((fmode >> 2) & 3) ? 2 : 1);
        for (int n = 0; n < 8; n++) {
            uint32_t pt = amiga_sys_regPtr(regs, 0x120 + n * 4);
            if (pt) {
                amiga_sys_addOwner(s, pt, pt + amiga_sys_spriteLen(pt, words), AMIGA_SYS_OWN_SPRITE, 0, "sprite %d", n);
            }
        }
    }
    for (int n = 0; n < 4 && dmaOn; n++) {
        if (!(dmacon & (1u << n))) {
            continue;
        }
        uint32_t lc = amiga_sys_regPtr(regs, 0xA0 + n * 16);
        uint32_t len = regs[(0xA4 + n * 16) / 2].value;
        if (lc) {
            amiga_sys_addOwner(s, lc, lc + (len ? len : 65536u) * 2u, AMIGA_SYS_OWN_AUDIO, 0, "audio %d sample", n);
        }
    }
    uint16_t dsklen = regs[0x24 / 2].value;
    if (dmaOn && (dmacon & 0x0010) && (dsklen & 0x8000)) {
        uint32_t pt = amiga_sys_regPtr(regs, 0x20);
        amiga_sys_addOwner(s, pt, pt + (uint32_t)(dsklen & 0x3fff) * 2u, AMIGA_SYS_OWN_DISK, 0, "disk DMA");
    }
    uint16_t bltsize = regs[0x58 / 2].value;
    uint32_t dpt = amiga_sys_regPtr(regs, 0x54);
    if (bltsize && dpt) {
        uint32_t h = bltsize >> 6 ? bltsize >> 6 : 1024;
        uint32_t w = bltsize & 63 ? bltsize & 63 : 64;
        int16_t mod = (int16_t)regs[0x66 / 2].value;
        int32_t row = (int32_t)w * 2 + mod;
        uint32_t len = row > 0 ? (uint32_t)row * (h - 1) + w * 2 : w * 2;
        amiga_sys_addOwner(s, dpt, dpt + len, AMIGA_SYS_OWN_BLIT, 0, "last blit, D %ux%u words", (unsigned)w, (unsigned)h);
    }
}

static void
amiga_sys_osOwners(amiga_sys_t *s, const amiga_sys_os_t *os, int snap)
{
    for (int i = 0; i < os->regionCount; i++) {
        const amiga_sys_region_t *r = &os->regions[i];
        int n = r->chunkCount < AMIGA_SYS_CHUNKS ? r->chunkCount : AMIGA_SYS_CHUNKS;
        for (int c = 0; c < n; c++) {
            amiga_sys_addOwner(s, r->chunks[c].start, r->chunks[c].start + r->chunks[c].size, AMIGA_SYS_OWN_FREE, snap,
                               "free (%s)", r->name);
        }
    }
    for (int i = 0; i < os->taskCount; i++) {
        const amiga_sys_task_t *t = &os->tasks[i];
        const char *nm = t->command[0] ? t->command : t->name;
        if (t->spUpper > t->spLower) {
            amiga_sys_addOwner(s, t->spLower, t->spUpper, AMIGA_SYS_OWN_STACK, snap, "stack: %s", t->name);
        }
        for (int k = 0; k < t->segCount; k++) {
            amiga_sys_addOwner(s, t->segs[k].start, t->segs[k].start + t->segs[k].size, AMIGA_SYS_OWN_CODE, snap,
                               "%s seg %d", nm, k);
        }
    }
    const amiga_sys_lib_t *lists[3] = { os->libs, os->devs, os->res };
    int counts[3] = { os->libCount, os->devCount, os->resCount };
    for (int l = 0; l < 3; l++) {
        for (int i = 0; i < counts[l]; i++) {
            const amiga_sys_lib_t *b = &lists[l][i];
            if (amiga_sys_inRom(s, b->addr)) {
                continue;
            }
            /* only libraries and devices keep real sizes (resources often have just a Node) */
            int sized = (b->type == 9 || b->type == 3) && b->negSize <= 0x4000 && b->posSize <= 0x4000;
            uint32_t lo = sized ? b->addr - b->negSize : b->addr;
            uint32_t hi = b->addr + (sized && b->posSize ? b->posSize : 34);
            amiga_sys_addOwner(s, lo, hi, AMIGA_SYS_OWN_LIBRARY, snap, "%s", b->name[0] ? b->name : "library");
        }
    }
    amiga_sys_addOwner(s, os->execBase - 0x200u < os->execBase ? os->execBase - 0x200u : 0, os->execBase + 0x260u,
                       AMIGA_SYS_OWN_EXEC, snap, "ExecBase");
    if (os->sysStkUpper > os->sysStkLower) {
        amiga_sys_addOwner(s, os->sysStkLower, os->sysStkUpper, AMIGA_SYS_OWN_STACK, snap, "system stack");
    }
}

static int
amiga_sys_ownerCmp(const void *a, const void *b)
{
    const amiga_sys_owner_t *x = (const amiga_sys_owner_t *)a;
    const amiga_sys_owner_t *y = (const amiga_sys_owner_t *)b;
    if (x->start != y->start) {
        return x->start < y->start ? -1 : 1;
    }
    if (x->end != y->end) {
        return x->end > y->end ? -1 : 1;
    }
    if (x->kind != y->kind) {
        return x->kind < y->kind ? -1 : 1;
    }
    return strcmp(x->name, y->name);
}

static void
amiga_sys_buildOwners(amiga_sys_t *s)
{
    s->ownerCount = 0;
    if (s->os.valid && s->state != AMIGA_SYS_OS_GONE) {
        amiga_sys_osOwners(s, &s->os, s->state >= AMIGA_SYS_OS_VECTORS);
    } else if (s->hasSnapshot) {
        amiga_sys_osOwners(s, &s->snapshot, 1);
    }
    amiga_sys_hardwareOwners(s);
    for (int l = 0; l < 7; l++) {
        const amiga_sys_vector_t *v = &s->vectors[l];
        if (v->handler && !v->inRom) {
            char sym[96] = "";
            module_describeAddr(v->handler, sym, (int)sizeof(sym));
            amiga_sys_addOwner(s, v->handler, v->handler + 4, AMIGA_SYS_OWN_HANDLER, 0, "level %d handler%s%s", l + 1,
                               sym[0] ? " " : "", sym);
        }
    }
    for (int i = 0; i < module_count(); i++) {
        module_info_t mi;
        if (!module_getInfo(i, &mi)) {
            continue;
        }
        for (int h = 0; h < mi.hunkCount; h++) {
            module_hunk_info_t hi;
            if (module_getHunkInfo(i, h, &hi) && hi.hasBase && hi.size) {
                amiga_sys_addOwner(s, hi.base, hi.base + hi.size, AMIGA_SYS_OWN_MODULE, 0, "%s hunk %d (%s)", mi.name, h,
                                   hi.type == 0 ? "code" : (hi.type == 1 ? "data" : "bss"));
            }
        }
    }
    if (s->hasMachine) {
        uint32_t usp = s->machine.usp & ~1u;
        uint32_t isp = s->machine.isp & ~1u;
        if (usp) {
            amiga_sys_addOwner(s, usp > 256 ? usp - 256 : 0, usp + 16, AMIGA_SYS_OWN_STACK, 0, "user stack pointer");
        }
        if (isp && isp != usp) {
            amiga_sys_addOwner(s, isp > 256 ? isp - 256 : 0, isp + 16, AMIGA_SYS_OWN_STACK, 0,
                               "supervisor stack pointer");
        }
    }
    amiga_sys_addOwner(s, s->pc, s->pc + 2, AMIGA_SYS_OWN_PC, 0, "PC");
    qsort(s->owners, (size_t)s->ownerCount, sizeof(s->owners[0]), amiga_sys_ownerCmp);
    /* users of exactly the same bytes (unused sprites all pointing at one null list) become one */
    int w = 0;
    for (int i = 0; i < s->ownerCount; i++) {
        amiga_sys_owner_t *o = &s->owners[i];
        if (w > 0) {
            amiga_sys_owner_t *p = &s->owners[w - 1];
            if (p->start == o->start && p->end == o->end && p->kind == o->kind && p->fromSnapshot == o->fromSnapshot) {
                const char *tail = strrchr(o->name, ' ');
                size_t n = strlen(p->name);
                snprintf(p->name + n, sizeof(p->name) - n, ",%s", tail ? tail + 1 : o->name);
                continue;
            }
        }
        if (w != i) {
            s->owners[w] = *o;
        }
        w++;
    }
    s->ownerCount = w;
}

int
libretro_host_amiga_systemOwnersIn(const amiga_sys_t *sys, uint32_t start, uint32_t end, amiga_sys_owner_t *out,
                                   int cap)
{
    int n = 0;
    if (!sys) {
        return 0;
    }
    for (int i = 0; i < sys->ownerCount && n < cap; i++) {
        const amiga_sys_owner_t *o = &sys->owners[i];
        if (o->end > start && o->start < end) {
            out[n++] = *o;
        }
    }
    return n;
}

int
libretro_host_amiga_systemTaskForStack(const amiga_sys_os_t *os, uint32_t addr)
{
    for (int i = 0; os && i < os->taskCount; i++) {
        if (addr >= os->tasks[i].spLower && addr < os->tasks[i].spUpper) {
            return i;
        }
    }
    return -1;
}

/* ------------------------------------------------------------------------------------------------------------ */
/* the OS state */

static amiga_sys_os_state_t
amiga_sys_judge(amiga_sys_t *s, char *why, size_t cap)
{
    why[0] = '\0';
    if (!s->os.valid) {
        snprintf(why, cap, "ExecBase at 4 ($%08X) is not valid", (unsigned)s->os.execBase);
        return AMIGA_SYS_OS_GONE;
    }
    for (int l = 0; l < 6; l++) {
        uint32_t h = s->vectors[l].handler;
        int own = amiga_sys_haveBaseline ? h != amiga_sys_baseline[l] : !s->vectors[l].inRom;
        if (own) {
            char sym[96] = "";
            module_describeAddr(h, sym, (int)sizeof(sym));
            snprintf(why, cap, "level %d vector -> $%06X%s%s", l + 1, (unsigned)h, sym[0] ? " " : "", sym);
            return AMIGA_SYS_OS_VECTORS;
        }
    }
    if (s->os.idNestCnt >= 0 || (s->hasMachine && !(s->machine.intena & 0x4000))) {
        snprintf(why, cap, "%s", s->os.idNestCnt >= 0 ? "Disable() held" : "INTENA master off");
        return AMIGA_SYS_OS_DISABLED;
    }
    if (s->os.tdNestCnt >= 0) {
        snprintf(why, cap, "Forbid() held");
        return AMIGA_SYS_OS_FORBID;
    }
    return AMIGA_SYS_OS_RUNNING;
}

static void
amiga_sys_takeover(amiga_sys_t *s, const char *why)
{
    s->takenFrame = libretro_host_getFrameCount();
    s->takenPc = s->pc;
    snprintf(s->takenWhy, sizeof(s->takenWhy), "%s", why);
    char sym[96] = "";
    module_describeAddr(s->pc, sym, (int)sizeof(sym));
    debug_printf("system: the OS stopped running at frame %llu, PC $%06X%s%s: %s",
                 (unsigned long long)s->takenFrame, (unsigned)s->pc, sym[0] ? " " : "", sym, why);
    if (amiga_sys_breakOnTakeover && machine_getRunning(debugger.machine) && libretro_host_debugPause()) {
        machine_setRunning(&debugger.machine, 0);
        debugger_clearFrameStep();
        debug_printf("system: paused (break on OS takeover)");
    }
}

static int
amiga_sys_readAll(amiga_sys_t *s)
{
    if (target != target_amiga() || !debugger.libretro.enabled || !amiga_sys_bindCore()) {
        return 0;
    }
    s->hasMachine = 0;
    if (amiga_sys_getSystem) {
        s->machine.structSize = sizeof(s->machine);
        s->hasMachine = amiga_sys_getSystem(&s->machine) ? 1 : 0;
    }
    if (s->hasMachine) {
        amiga_sys_names(s);
    } else {
        snprintf(s->modelName, sizeof(s->modelName), "?");
        snprintf(s->chipsetName, sizeof(s->chipsetName), "? (rebuild ami9000 for the machine)");
        snprintf(s->cpuName, sizeof(s->cpuName), "?");
    }
    uint32_t regs[18];
    size_t n = 0;
    s->pc = libretro_host_readRegs(regs, 18, &n) && n >= 18 ? regs[17] & 0x00ffffffu : 0;
    amiga_sys_readMap(s);
    amiga_sys_readKick(s);
    amiga_sys_readVectors(s);
    amiga_sys_readOs(s, &s->os);
    char why[96];
    amiga_sys_os_state_t st = amiga_sys_judge(s, why, sizeof(why));
    if (st == AMIGA_SYS_OS_RUNNING && !amiga_sys_haveBaseline) {
        for (int l = 0; l < 7; l++) {
            amiga_sys_baseline[l] = s->vectors[l].handler;
        }
        amiga_sys_haveBaseline = 1;
    }
    amiga_sys_disabledPolls = st == AMIGA_SYS_OS_DISABLED ? amiga_sys_disabledPolls + 1 : 0;
    if (st <= AMIGA_SYS_OS_FORBID && s->os.valid) {
        memcpy(&s->snapshot, &s->os, sizeof(s->snapshot));
        s->hasSnapshot = 1;
    }
    int takenNow = st >= AMIGA_SYS_OS_VECTORS || (st == AMIGA_SYS_OS_DISABLED && amiga_sys_disabledPolls == 25);
    if (st != s->state) {
        s->stateSince = libretro_host_getFrameCount();
    }
    if (!s->takenFrame && s->hasSnapshot && takenNow) {
        amiga_sys_takeover(s, why);
    }
    s->state = st;
    return 1;
}

static amiga_sys_t *
amiga_sys_get(void)
{
    if (!amiga_sys_state) {
        amiga_sys_state = (amiga_sys_t *)calloc(1, sizeof(*amiga_sys_state));
    }
    return amiga_sys_state;
}

const amiga_sys_t *
libretro_host_amiga_system(void)
{
    return amiga_sys_state;
}

const amiga_sys_t *
libretro_host_amiga_systemRefresh(void)
{
    amiga_sys_t *s = amiga_sys_get();
    if (!s) {
        return NULL;
    }
    amiga_sys_lastWantMs = SDL_GetTicks();
    if (!amiga_sys_readAll(s)) {
        return NULL;
    }
    amiga_sys_buildOwners(s);
    return s;
}

void
libretro_host_amiga_systemPoll(void)
{
    if (!amiga_sys_tracking && (!amiga_sys_lastWantMs || SDL_GetTicks() - amiga_sys_lastWantMs > 1000)) {
        return;
    }
    static uint64_t lastFrame = (uint64_t)-1;
    uint64_t frame = libretro_host_getFrameCount();
    if (frame == lastFrame) {
        return;
    }
    lastFrame = frame;
    amiga_sys_t *s = amiga_sys_get();
    if (s) {
        (void)amiga_sys_readAll(s);
    }
}

void
libretro_host_amiga_systemSetTracking(int on)
{
    amiga_sys_tracking = on ? 1 : 0;
}

int
libretro_host_amiga_systemGetTracking(void)
{
    return amiga_sys_tracking;
}

void
libretro_host_amiga_systemSetBreakOnTakeover(int on)
{
    amiga_sys_breakOnTakeover = on ? 1 : 0;
    if (on) {
        amiga_sys_tracking = 1;
    }
}

int
libretro_host_amiga_systemGetBreakOnTakeover(void)
{
    return amiga_sys_breakOnTakeover;
}

void
libretro_host_amiga_systemReset(void)
{
    amiga_sys_t *s = amiga_sys_state;
    amiga_sys_haveBaseline = 0;
    amiga_sys_disabledPolls = 0;
    if (s) {
        s->takenFrame = 0;
        s->takenPc = 0;
        s->takenWhy[0] = '\0';
        s->hasSnapshot = 0;
        s->state = AMIGA_SYS_OS_UNKNOWN;
        s->stateSince = 0;
    }
}

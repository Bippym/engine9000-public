/*
 * The machine for the debugger's SYSTEM window: the configuration the core is running, the CPU registers the main
 * register set leaves out (VBR, the stack pointers) and the memory map, read on request only.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "e9k-lib.h"

#include "libretro.h"

#include "sysconfig.h"
#include "sysdeps.h"
#include "options.h"
#include "memory.h"
#include "custom.h"
#include "newcpu.h"

#include <string.h>

#define E9K_DEBUG_EXPORT RETRO_API

static void
e9k_system_copyText(char *out, size_t cap, const TCHAR *text)
{
    if (!out || cap == 0) {
        return;
    }
    out[0] = '\0';
    if (!text) {
        return;
    }
    size_t i = 0;
    for (; text[i] && i + 1 < cap; i++) {
        out[i] = (char)text[i];
    }
    out[i] = '\0';
}

E9K_DEBUG_EXPORT int
e9k_debug_amiga_get_system(e9k_debug_ami_system_t *out)
{
    if (!out || out->structSize != sizeof(*out)) {
        return 0;
    }
    memset(out, 0, sizeof(*out));
    out->structSize = sizeof(*out);
    out->model = currprefs.cs_compatible;
    out->cpuModel = currprefs.cpu_model;
    out->fpuModel = currprefs.fpu_model;
    out->mmuModel = currprefs.mmu_model;
    out->cpuCycleExact = currprefs.cpu_cycle_exact ? 1 : 0;
    out->cpuCompatible = currprefs.cpu_compatible ? 1 : 0;
    out->cpuSpeed = currprefs.m68k_speed;
    out->cpuFrequency = currprefs.cpu_frequency;
    out->addressSpace24 = currprefs.address_space_24 ? 1 : 0;
    out->chipsetMask = currprefs.chipset_mask;
    out->ntsc = currprefs.ntscmode ? 1 : 0;
    out->agnusRev = currprefs.cs_agnusrev;
    out->deniseRev = currprefs.cs_deniserev;
    out->chipSize = currprefs.chipmem.size;
    out->slowSize = currprefs.bogomem.size;
    out->mbLowSize = currprefs.mbresmem_low.size;
    out->mbHighSize = currprefs.mbresmem_high.size;
    for (int i = 0; i < E9K_DEBUG_AMI_SYSTEM_RAMBOARDS && i < MAX_RAM_BOARDS; i++) {
        out->fastSize[i] = currprefs.fastmem[i].size;
        out->fastStart[i] = currprefs.fastmem[i].start_address;
        out->z3Size[i] = currprefs.z3fastmem[i].size;
        out->z3Start[i] = currprefs.z3fastmem[i].start_address;
    }
    out->vbr = regs.vbr;
    out->supervisor = regs.s ? 1 : 0;
    /* the active stack pointer lives in A7; the saved ones in usp/isp/msp */
    out->usp = regs.s ? regs.usp : m68k_areg(regs, 7);
    out->isp = regs.s && !regs.m ? m68k_areg(regs, 7) : regs.isp;
    out->msp = regs.s && regs.m ? m68k_areg(regs, 7) : regs.msp;
    out->intmask = regs.intmask;
    out->intena = intena;
    out->intreq = intreq;
    out->dmacon = dmacon;
    e9k_system_copyText(out->romFile, sizeof(out->romFile), currprefs.romfile);
    return 1;
}

/* The memory map as runs of banks: in a 24-bit address space all 256 banks, else the first 16 MB and then every
   bank that is not the default ("dummy") one up to 4 GB. */
E9K_DEBUG_EXPORT int
e9k_debug_amiga_get_memory_map(e9k_debug_ami_bank_t *out, int cap)
{
    if (!out || cap <= 0) {
        return 0;
    }
    if (cap > 1024) {
        cap = 1024;
    }
    int banks = currprefs.address_space_24 ? 256 : MEMORY_BANKS;
    static addrbank *seen[1024];
    int count = 0;
    addrbank *runBank = NULL;
    uint32_t runStart = 0;
    for (int b = 0; b <= banks; b++) {
        addrbank *bank = b < banks ? mem_banks[b] : NULL;
        if (bank == runBank && b < banks) {
            continue;
        }
        if (runBank) {
            uint32_t start = runStart;
            uint32_t size = (uint32_t)(b - (int)(start >> 16)) << 16;
            int skip = (start >= 0x01000000u) && (runBank->flags & ABFLAG_NONE);
            if (!skip && count < cap) {
                e9k_debug_ami_bank_t *e = &out[count];
                memset(e, 0, sizeof(*e));
                e->start = start;
                e->size = size;
                e->bankSize = runBank->allocated_size ? runBank->allocated_size : runBank->reserved_size;
                e->flags = (uint32_t)runBank->flags;
                e->mirrorOf = 0xffffffffu;
                /* a bank seen at another address is a mirror; the bank's own start (when it is one of its runs) is
                   the original, so the ROM is named at $F80000, not at an alias below it */
                if (runBank->flags & (ABFLAG_RAM | ABFLAG_ROM)) {
                    uint32_t home = runBank->start;
                    int homeIsRun = 0;
                    for (int bb = 0; bb < banks; bb++) {
                        if (mem_banks[bb] == runBank && ((uint32_t)bb << 16) == home) {
                            homeIsRun = 1;
                            break;
                        }
                    }
                    if (homeIsRun && start != home) {
                        e->mirrorOf = home;
                    } else if (!homeIsRun) {
                        for (int k = 0; k < count && k < 1024; k++) {
                            if (seen[k] == runBank && out[k].mirrorOf == 0xffffffffu) {
                                e->mirrorOf = out[k].start;
                                break;
                            }
                        }
                    }
                }
                if (count < 1024) {
                    seen[count] = runBank;
                }
                e9k_system_copyText(e->name, sizeof(e->name), runBank->name);
                e9k_system_copyText(e->label, sizeof(e->label), runBank->label);
                count++;
            }
        }
        runBank = bank;
        runStart = (uint32_t)b << 16;
    }
    return count;
}

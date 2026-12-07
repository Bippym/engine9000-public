/*
 * The Amiga as a system, for the SYSTEM window and remote "system": the machine the core runs (CPU, chipset, RAM,
 * Kickstart), its memory map, and what AmigaOS keeps about itself (exec's memory regions, tasks, libraries,
 * devices, resources, interrupt servers), read from RAM through ExecBase. Games that shut the OS down are told
 * apart (running, Forbid, Disable, own interrupt vectors, exec gone) and the last good reading of exec is kept,
 * with when and where the OS was taken over. What the hardware is using (bitplanes, copper, sprites, audio, disk,
 * stacks, interrupt handlers, located modules) needs no OS and is worked out from the chipset and CPU.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#include "e9k-lib.h"

#define AMIGA_SYS_NAME 48
#define AMIGA_SYS_BANKS 64
#define AMIGA_SYS_REGIONS 16
#define AMIGA_SYS_CHUNKS 512        /* free chunks kept per region (the map); more are counted, not kept */
#define AMIGA_SYS_TASKS 96
#define AMIGA_SYS_SEGS 32
#define AMIGA_SYS_LIBS 128
#define AMIGA_SYS_SERVERS 64
#define AMIGA_SYS_OWNERS 768

/* What the OS is doing, worst last. */
typedef enum amiga_sys_os_state {
    AMIGA_SYS_OS_UNKNOWN = 0,       /* not read yet */
    AMIGA_SYS_OS_RUNNING,           /* exec valid, interrupts and multitasking on, vectors exec's */
    AMIGA_SYS_OS_FORBID,            /* multitasking stopped (Forbid) */
    AMIGA_SYS_OS_DISABLED,          /* interrupts stopped (Disable or INTENA master off) */
    AMIGA_SYS_OS_VECTORS,           /* exec still in memory, the interrupt vectors are the program's own */
    AMIGA_SYS_OS_GONE               /* ExecBase no longer valid */
} amiga_sys_os_state_t;

typedef struct amiga_sys_chunk {
    uint32_t start;
    uint32_t size;
} amiga_sys_chunk_t;

/* One of exec's memory regions (a MemHeader on ExecBase->MemList). */
typedef struct amiga_sys_region {
    uint32_t addr;                  /* the MemHeader */
    char name[AMIGA_SYS_NAME];
    uint16_t attributes;            /* MEMF_*: 1 public, 2 chip, 4 fast, 0x100 local, 0x200 24-bit DMA, 0x400 kick */
    int8_t pri;
    uint32_t lower;
    uint32_t upper;
    uint32_t free;                  /* mh_Free */
    uint32_t largest;               /* the largest free chunk */
    int chunkCount;                 /* every free chunk, chunks[] keeps the first AMIGA_SYS_CHUNKS */
    amiga_sys_chunk_t chunks[AMIGA_SYS_CHUNKS];
} amiga_sys_region_t;

typedef struct amiga_sys_task {
    uint32_t addr;
    char name[AMIGA_SYS_NAME];
    char command[AMIGA_SYS_NAME];   /* a CLI process: the command running */
    uint8_t type;                   /* 1 task, 13 process */
    uint8_t state;                  /* TS_*: 2 run, 3 ready, 4 wait, 5 except, 6 removed */
    int8_t pri;
    uint8_t cli;
    uint32_t spReg;                 /* saved stack pointer (the running task: A7) */
    uint32_t spLower;
    uint32_t spUpper;
    uint32_t sigAlloc;
    uint32_t sigWait;
    uint32_t sigRecvd;
    int segCount;                   /* its program's segments (process seglist or CLI module) */
    amiga_sys_chunk_t segs[AMIGA_SYS_SEGS];
} amiga_sys_task_t;

/* A library, device or resource (or anything with a Library header). */
typedef struct amiga_sys_lib {
    uint32_t addr;                  /* the base */
    char name[AMIGA_SYS_NAME];
    char idString[64];
    uint16_t version;
    uint16_t revision;
    uint16_t openCnt;
    uint16_t negSize;
    uint16_t posSize;
    uint8_t flags;
    uint8_t type;                   /* ln_Type: 9 library, 3 device, 8 resource */
} amiga_sys_lib_t;

/* An interrupt server or handler exec keeps (ExecBase->IntVects). */
typedef struct amiga_sys_server {
    int intNum;                     /* 0-15: TBE DSKBLK SOFTINT PORTS COPER VERTB BLIT AUD0-3 RBF DSKSYNC EXTER INTEN NMI */
    int8_t pri;
    uint8_t isServer;               /* on a server chain (PORTS, COPER, VERTB, EXTER, NMI), else the handler */
    uint32_t node;
    uint32_t code;
    uint32_t data;
    char name[AMIGA_SYS_NAME];
} amiga_sys_server_t;

typedef struct amiga_sys_os {
    int valid;                      /* this reading found a valid ExecBase */
    uint64_t frameNo;               /* when it was read */
    uint32_t execBase;
    uint16_t version;               /* exec's */
    uint16_t revision;
    uint16_t softVer;
    uint16_t attnFlags;
    uint8_t vblankFreq;
    uint8_t powerFreq;
    int8_t idNestCnt;               /* >= 0: Disable() */
    int8_t tdNestCnt;               /* >= 0: Forbid() */
    uint32_t thisTask;
    char idString[64];
    uint32_t sysStkLower;
    uint32_t sysStkUpper;
    uint32_t maxLocMem;             /* chip RAM size exec found */
    uint32_t maxExtMem;
    int regionCount;
    amiga_sys_region_t regions[AMIGA_SYS_REGIONS];
    int taskCount;
    amiga_sys_task_t tasks[AMIGA_SYS_TASKS];
    int libCount;
    amiga_sys_lib_t libs[AMIGA_SYS_LIBS];
    int devCount;
    amiga_sys_lib_t devs[AMIGA_SYS_LIBS];
    int resCount;
    amiga_sys_lib_t res[AMIGA_SYS_LIBS];
    int serverCount;
    amiga_sys_server_t servers[AMIGA_SYS_SERVERS];
    int truncated;                  /* a list was longer than kept, or broken part way */
} amiga_sys_os_t;

/* The CPU's interrupt vectors (autovectors, levels 1-7) at VBR + $64. */
typedef struct amiga_sys_vector {
    int level;
    uint32_t addr;                  /* where the vector sits */
    uint32_t handler;
    int inRom;                      /* points into the Kickstart ROM */
} amiga_sys_vector_t;

enum {
    AMIGA_SYS_OWN_FREE = 0,         /* exec's free chunk */
    AMIGA_SYS_OWN_BITPLANES,
    AMIGA_SYS_OWN_COPPER,
    AMIGA_SYS_OWN_SPRITE,
    AMIGA_SYS_OWN_AUDIO,
    AMIGA_SYS_OWN_DISK,
    AMIGA_SYS_OWN_BLIT,
    AMIGA_SYS_OWN_STACK,
    AMIGA_SYS_OWN_CODE,             /* a task's segment or a located module's hunk */
    AMIGA_SYS_OWN_MODULE,
    AMIGA_SYS_OWN_LIBRARY,          /* a library, device or resource: base - negSize .. base + posSize */
    AMIGA_SYS_OWN_HANDLER,          /* an interrupt handler (one longword: where the code starts) */
    AMIGA_SYS_OWN_PC,
    AMIGA_SYS_OWN_EXEC,             /* ExecBase and the system stack */
    AMIGA_SYS_OWN_KINDS
};

/* Something known to use a piece of memory. */
typedef struct amiga_sys_owner {
    uint32_t start;
    uint32_t end;                   /* one past */
    int kind;                       /* AMIGA_SYS_OWN_* */
    int fromSnapshot;               /* from the last good exec reading, the OS no longer running */
    char name[AMIGA_SYS_NAME];
} amiga_sys_owner_t;

typedef struct amiga_sys_kick {
    int found;
    uint32_t base;                  /* $F80000 (512 KB) or $FC0000 (256 KB) */
    uint32_t size;
    uint16_t version;
    uint16_t revision;
    uint32_t checksum;              /* the ROM's sum with carry: $FFFFFFFF when intact */
    int checksumOk;
    char name[48];                  /* "3.1 (40.068)" */
    char idString[80];              /* exec's resident id string */
} amiga_sys_kick_t;

typedef struct amiga_sys {
    int hasMachine;                 /* the core reported its configuration */
    e9k_debug_ami_system_t machine;
    char modelName[32];
    char chipsetName[48];
    char cpuName[48];
    int bankCount;
    e9k_debug_ami_bank_t banks[AMIGA_SYS_BANKS];
    amiga_sys_kick_t kick;
    amiga_sys_vector_t vectors[7];
    uint32_t pc;
    /* the OS */
    amiga_sys_os_state_t state;
    uint64_t stateSince;            /* frame the state began */
    uint64_t takenFrame;            /* first frame the OS was not running (0: never) */
    uint32_t takenPc;
    char takenWhy[96];
    amiga_sys_os_t os;              /* the latest reading (valid or not) */
    int hasSnapshot;
    amiga_sys_os_t snapshot;        /* the last valid reading */
    /* what uses memory */
    int ownerCount;
    amiga_sys_owner_t owners[AMIGA_SYS_OWNERS];
} amiga_sys_t;

/* The shared state, read by libretro_host_amiga_systemPoll; NULL until the first poll. */
const amiga_sys_t *
libretro_host_amiga_system(void);

/* Read the machine, the OS and the owners now. Returns the state, or NULL (not an Amiga, no core). */
const amiga_sys_t *
libretro_host_amiga_systemRefresh(void);

/* Hook (main loop): follow the OS while tracking is on or a user (window, remote) asked within the last
   second, so a takeover is caught when it happens and the snapshot is the last moment exec was valid. */
void
libretro_host_amiga_systemPoll(void);

/* Track the OS every pass from now on (off by default). */
void
libretro_host_amiga_systemSetTracking(int on);

int
libretro_host_amiga_systemGetTracking(void);

/* Pause the machine the moment the OS stops running (off by default). */
void
libretro_host_amiga_systemSetBreakOnTakeover(int on);

int
libretro_host_amiga_systemGetBreakOnTakeover(void);

/* Forget the takeover and the snapshot (after a reset or a new disk). */
void
libretro_host_amiga_systemReset(void);

const char *
libretro_host_amiga_systemStateName(amiga_sys_os_state_t state);

const char *
libretro_host_amiga_systemOwnerKindName(int kind);

/* "chip public 24-bit" for MEMF_ bits. */
void
libretro_host_amiga_systemMemfText(uint16_t attributes, char *out, size_t cap);

const char *
libretro_host_amiga_systemTaskStateName(uint8_t state);

const char *
libretro_host_amiga_systemIntName(int intNum);

/* The owners overlapping [start, end) into out (sorted by address), at most cap; returns how many. */
int
libretro_host_amiga_systemOwnersIn(const amiga_sys_t *sys, uint32_t start, uint32_t end, amiga_sys_owner_t *out,
                                   int cap);

/* The task whose stack holds addr, or -1 (in the OS reading given). */
int
libretro_host_amiga_systemTaskForStack(const amiga_sys_os_t *os, uint32_t addr);

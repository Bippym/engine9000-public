/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * See COPYING for license details
 */

#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum e9k_debug_option
{
    e9k_debug_option_none = 0,
    E9K_DEBUG_OPTION_AMIGA_BLITTER = 1,
    E9K_DEBUG_OPTION_AMIGA_SPRITE0 = 2,
    E9K_DEBUG_OPTION_AMIGA_SPRITE1 = 3,
    E9K_DEBUG_OPTION_AMIGA_SPRITE2 = 4,
    E9K_DEBUG_OPTION_AMIGA_SPRITE3 = 5,
    E9K_DEBUG_OPTION_AMIGA_SPRITE4 = 6,
    E9K_DEBUG_OPTION_AMIGA_SPRITE5 = 7,
    E9K_DEBUG_OPTION_AMIGA_SPRITE6 = 8,
    E9K_DEBUG_OPTION_AMIGA_SPRITE7 = 9,
    E9K_DEBUG_OPTION_AMIGA_BITPLANE0 = 10,
    E9K_DEBUG_OPTION_AMIGA_BITPLANE1 = 11,
    E9K_DEBUG_OPTION_AMIGA_BITPLANE2 = 12,
    E9K_DEBUG_OPTION_AMIGA_BITPLANE3 = 13,
    E9K_DEBUG_OPTION_AMIGA_BITPLANE4 = 14,
    E9K_DEBUG_OPTION_AMIGA_BITPLANE5 = 15,
    E9K_DEBUG_OPTION_AMIGA_BITPLANE6 = 16,
    E9K_DEBUG_OPTION_AMIGA_BITPLANE7 = 17,
    E9K_DEBUG_OPTION_AMIGA_AUDIO0 = 18,
    E9K_DEBUG_OPTION_AMIGA_AUDIO1 = 19,
    E9K_DEBUG_OPTION_AMIGA_AUDIO2 = 20,
    E9K_DEBUG_OPTION_AMIGA_AUDIO3 = 21,
    E9K_DEBUG_OPTION_AMIGA_BPLCON1_DELAY_SCROLL = 22,
    E9K_DEBUG_OPTION_AMIGA_BLITTER_VIS_DECAY = 23,
    E9K_DEBUG_OPTION_AMIGA_BLITTER_VIS_MODE = 24,
    E9K_DEBUG_OPTION_AMIGA_COPPER_LINE_LIMIT_ENABLED = 25,
    E9K_DEBUG_OPTION_AMIGA_COPPER_LINE_LIMIT_START = 26,
    E9K_DEBUG_OPTION_AMIGA_COPPER_LINE_LIMIT_END = 27,
    E9K_DEBUG_OPTION_AMIGA_BPLPTR_BLOCK_ALL = 28,
    E9K_DEBUG_OPTION_AMIGA_BPLPTR1_BLOCK = 29,
    E9K_DEBUG_OPTION_AMIGA_BPLPTR2_BLOCK = 30,
    E9K_DEBUG_OPTION_AMIGA_BPLPTR3_BLOCK = 31,
    E9K_DEBUG_OPTION_AMIGA_BPLPTR4_BLOCK = 32,
    E9K_DEBUG_OPTION_AMIGA_BPLPTR5_BLOCK = 33,
    E9K_DEBUG_OPTION_AMIGA_BPLPTR6_BLOCK = 34,
    E9K_DEBUG_OPTION_AMIGA_BPLPTR_LINE_LIMIT_START = 35,
    E9K_DEBUG_OPTION_AMIGA_BPLPTR_LINE_LIMIT_END = 36,
    E9K_DEBUG_OPTION_AMIGA_CUSTOM_LOGGER = 38,
    E9K_DEBUG_OPTION_AMIGA_PALETTE_VIS = 39,
    E9K_DEBUG_OPTION_MEGA_VDP_SPRITES = 40,
    E9K_DEBUG_OPTION_MEGA_VDP_PLANE_A = 41,
    E9K_DEBUG_OPTION_MEGA_VDP_PLANE_B = 42,
    E9K_DEBUG_OPTION_AMIGA_PALETTE_VIS_FULL = 43
} e9k_debug_option_t;

#define E9K_DEBUG_PROCESSOR_PRIMARY          (1u << 0)
#define E9K_DEBUG_PROCESSOR_CAN_STEP         (1u << 1)
#define E9K_DEBUG_PROCESSOR_CAN_BREAKPOINT   (1u << 2)
#define E9K_DEBUG_PROCESSOR_CAN_DISASSEMBLE  (1u << 3)
#define E9K_DEBUG_PROCESSOR_CAN_WRITE_MEMORY (1u << 4)

typedef struct e9k_debug_processor_info
{
    uint32_t id;
    char name[32];
    char role[32];
    uint32_t addressBits;
    uint32_t flags;
} e9k_debug_processor_info_t;

typedef struct e9k_debug_processor_reg
{
    char name[16];
    uint64_t value;
    uint8_t bits;
    uint8_t reserved[7];
} e9k_debug_processor_reg_t;

#define E9K_CHECKPOINT_COUNT 64
#define E9K_CHECKPOINT_NAME_MAX 48
#define E9K_COUNTER_COUNT E9K_CHECKPOINT_COUNT
#define E9K_COUNTER_NAME_MAX E9K_CHECKPOINT_NAME_MAX

typedef struct e9k_debug_checkpoint {
    char name[E9K_CHECKPOINT_NAME_MAX];
    uint64_t current;
    uint64_t accumulator;
    uint64_t count;
    uint64_t average;
    uint64_t minimum;
    uint64_t maximum;
    uint64_t scanlineLast;
    uint64_t scanlineCount;
    uint64_t scanlineAccumulator;
    uint64_t scanlineAverage;
    uint64_t scanlineMinimum;
    uint64_t scanlineMaximum;
    uint64_t scanlineSpanLast;
    uint64_t scanlineSpanCount;
    uint64_t scanlineSpanAccumulator;
    uint64_t scanlineSpanAverage;
    uint64_t scanlineSpanMinimum;
    uint64_t scanlineSpanMaximum;
} e9k_debug_checkpoint_t;

typedef e9k_debug_checkpoint_t e9k_debug_counter_t;

/* Call log (Amiga core, e9k_calllog.c): what the CPU called and returned from, for per-frame call trees. */
enum {
    E9K_DEBUG_CALL_EVENT_CALL = 1,     /* pc: the routine entered (JSR/BSR target), from: the call instruction */
    E9K_DEBUG_CALL_EVENT_RETURN = 2,   /* pc: where RTS/RTD/RTR returned to, from: the return instruction */
    E9K_DEBUG_CALL_EVENT_EXCEPTION = 3,/* pc: the handler's first instruction, from: where it interrupted, vector */
    E9K_DEBUG_CALL_EVENT_RTE = 4       /* pc: where RTE resumed, from: the RTE */
};

/* The Amiga chipset's timing as the core runs it now (e9k_calllog.c): PAL or NTSC machine, or a PAL machine a
 * game switched to 60 Hz through BEAMCON0 (the core then runs the NTSC chipset clock). */
typedef struct e9k_debug_ami_timing {
    uint32_t chipsetClock;             /* colour clocks a second: 3546895 PAL, 3579545 NTSC */
    uint16_t maxhpos;                  /* colour clocks a line (NTSC lines alternate this and one more) */
    uint16_t maxvpos;                  /* lines this frame */
    float vblankHz;                    /* frames a second */
    uint8_t ntsc;                      /* runs at the NTSC rate */
    uint8_t reserved[3];
} e9k_debug_ami_timing_t;

/* Paula audio, one frame's worth (Amiga core, e9k_audio.c), for the debugger's AUDIO window and remote "audio".
 * Levels are 0-32767; a channel's level is its sample times its volume, so a full-scale sample at volume 64
 * reads 32767. Channels 0 and 3 play on the left, 1 and 2 on the right. */
#define E9K_DEBUG_AMI_AUDIO_CHANNELS 4
#define E9K_DEBUG_AMI_AUDIO_SAMPLES 1024

typedef struct e9k_debug_ami_audio_channel {
    int32_t peak;                      /* loudest output this frame, 0-32767 */
    uint32_t lc;                       /* AUDxLC: where the sample (block) starts */
    uint32_t pt;                       /* where DMA reads next */
    uint32_t loops;                    /* audio interrupts this frame: a new block started (or a CPU word was taken) */
    uint32_t cpuWrites;                /* AUDxDAT writes by the CPU this frame (CPU-fed playback) */
    uint16_t len;                      /* AUDxLEN: block length in words */
    uint16_t per;                      /* AUDxPER: colour clocks a sample */
    uint16_t dat;                      /* the sample word being played */
    uint8_t vol;                       /* AUDxVOL, 0-64 */
    uint8_t dma;                       /* channel DMA on (and master DMA) */
    uint8_t muted;                     /* muted from the debugger */
    uint8_t attached;                  /* ADKCON: this channel modulates the next one instead of playing */
    uint8_t reserved[2];
} e9k_debug_ami_audio_channel_t;

typedef struct e9k_debug_ami_audio_frame {
    uint64_t frameNo;
    e9k_debug_ami_audio_channel_t ch[E9K_DEBUG_AMI_AUDIO_CHANNELS];
    int32_t peakL;                     /* the final output (filters, stereo separation), 0-32767 */
    int32_t peakR;
    uint32_t sampleRate;               /* output samples a second */
    uint32_t chipsetClock;             /* colour clocks a second, for a channel's rate: chipsetClock / per */
    uint32_t mixedSampleCount;
    int16_t mixedSamples[E9K_DEBUG_AMI_AUDIO_SAMPLES]; /* the newest output, left and right averaged */
} e9k_debug_ami_audio_frame_t;

/* Hardware sprites, one frame's worth (Amiga core, e9k_sprites.c), for the debugger's SPRITES window and remote
 * "sprites". Each time a channel is given control words (by sprite DMA, the copper or the CPU) a sprite starts; the
 * data words it shows on each line follow in lines[]. A channel reused down the screen gives several sprites. */
#define E9K_DEBUG_AMI_SPRITE_MAX 128
#define E9K_DEBUG_AMI_SPRITE_LINES 4096

enum {
    E9K_DEBUG_AMI_SPRITE_SRC_DMA = 0,  /* fetched by sprite DMA; the address is where from */
    E9K_DEBUG_AMI_SPRITE_SRC_COPPER = 1,/* written by the copper; the address is the copper instruction */
    E9K_DEBUG_AMI_SPRITE_SRC_CPU = 2   /* written by the CPU; the address is the instruction's PC */
};

typedef struct e9k_debug_ami_sprite_line {
    uint16_t vpos;                     /* the line */
    uint16_t a[4];                     /* SPRxDATA: 16 pixels a word, as wide as the sprite (16, 32 or 64) */
    uint16_t b[4];                     /* SPRxDATB */
    uint8_t source;                    /* E9K_DEBUG_AMI_SPRITE_SRC_*: who wrote this line's words last */
    uint8_t written;                   /* bit 0: DATA written on this line, bit 1: DATB (else DATB is the latched one) */
} e9k_debug_ami_sprite_line_t;

typedef struct e9k_debug_ami_sprite {
    uint32_t ctlAddr;                  /* where POS/CTL came from (see source) */
    uint32_t dataAddr;                 /* where the first data line came from (see dataSource) */
    uint32_t colors[16];               /* 0xRRGGBB, its colour bank when it started showing: OCS/ECS COLOR16-31,
                                          AGA the 16 colours BPLCON4 picks for an even or odd channel */
    uint16_t pos;                      /* SPRxPOS */
    uint16_t ctl;                      /* SPRxCTL */
    uint16_t vstart;                   /* first line */
    uint16_t vstop;                    /* line after the last */
    uint16_t hstart;                   /* lores pixels (the 9-bit HSTART) */
    uint16_t ctlLine;                  /* the line its control words came on */
    uint16_t lineFirst;                /* its data in lines[] */
    uint16_t lineCount;
    uint8_t channel;                   /* 0-7 */
    uint8_t source;                    /* E9K_DEBUG_AMI_SPRITE_SRC_* of POS/CTL */
    uint8_t dataSource;                /* E9K_DEBUG_AMI_SPRITE_SRC_* of the data */
    uint8_t width;                     /* 16, 32 or 64 pixels */
    uint8_t attached;                  /* an odd channel with ATT: joins the channel before for 15 colours */
    uint8_t hfine;                     /* AGA: the quarter-pixel bits of HSTART (SH0, SH1) */
    uint8_t res;                       /* sprite resolution (BPLCON3 SPRES: 0 ECS default, 1 lores, 2 hires, 3 shres) */
    uint8_t reserved;
} e9k_debug_ami_sprite_t;

typedef struct e9k_debug_ami_sprite_frame {
    uint64_t frameNo;
    uint32_t count;                    /* sprites[] used */
    uint32_t lineCount;                /* lines[] used */
    uint32_t dropped;                  /* sprites or lines that did not fit */
    uint16_t bplcon3;
    uint16_t bplcon4;
    uint16_t fmode;
    uint16_t dmacon;
    uint8_t aga;
    uint8_t reserved[7];
    e9k_debug_ami_sprite_t sprites[E9K_DEBUG_AMI_SPRITE_MAX];
    e9k_debug_ami_sprite_line_t lines[E9K_DEBUG_AMI_SPRITE_LINES];
} e9k_debug_ami_sprite_frame_t;

/* The machine the Amiga core is running (e9k_system.c), for the debugger's SYSTEM window and remote "system":
 * the configuration in use (not the one asked for) and the CPU registers the main set leaves out. */
#define E9K_DEBUG_AMI_SYSTEM_RAMBOARDS 4

typedef struct e9k_debug_ami_system {
    uint32_t structSize;               /* sizeof(e9k_debug_ami_system_t), checked by the host */
    int32_t model;                     /* PUAE's CP_* (cs_compatible): 1 generic, 5 A500, 7 A600, 9 A1200, ... */
    int32_t cpuModel;                  /* 68000, 68010, 68020, 68030, 68040, 68060 */
    int32_t fpuModel;                  /* 0, 68881, 68882, 68040, 68060 */
    int32_t mmuModel;
    int32_t cpuCycleExact;
    int32_t cpuCompatible;
    int32_t cpuSpeed;                  /* m68k_speed: -1 fastest, 0 real */
    int32_t cpuFrequency;              /* Hz when set */
    int32_t addressSpace24;
    uint32_t chipsetMask;              /* 1 ECS Agnus, 2 ECS Denise, 4 AGA */
    int32_t ntsc;                      /* the running beam (BEAMCON0 may have switched it) */
    int32_t agnusRev;                  /* -1 automatic */
    int32_t deniseRev;
    uint32_t chipSize;
    uint32_t slowSize;                 /* "bogo" memory at $C00000 */
    uint32_t mbLowSize;                /* motherboard fast RAM (A3000/A4000) */
    uint32_t mbHighSize;
    uint32_t fastSize[E9K_DEBUG_AMI_SYSTEM_RAMBOARDS];   /* Zorro II boards */
    uint32_t fastStart[E9K_DEBUG_AMI_SYSTEM_RAMBOARDS];
    uint32_t z3Size[E9K_DEBUG_AMI_SYSTEM_RAMBOARDS];     /* Zorro III boards */
    uint32_t z3Start[E9K_DEBUG_AMI_SYSTEM_RAMBOARDS];
    uint32_t vbr;
    uint32_t usp;                      /* user stack pointer (A7 when in user mode) */
    uint32_t isp;                      /* interrupt (supervisor) stack pointer */
    uint32_t msp;
    int32_t supervisor;
    int32_t intmask;
    uint16_t intena;                   /* INTENAR, INTREQR, DMACONR now */
    uint16_t intreq;
    uint16_t dmacon;
    uint16_t reserved;
    char romFile[260];
} e9k_debug_ami_system_t;

/* One run of the core's memory map: 64 KB banks with the same handler joined. */
enum {
    E9K_DEBUG_AMI_BANK_RAM = 1,        /* PUAE's ABFLAG_* */
    E9K_DEBUG_AMI_BANK_ROM = 2,
    E9K_DEBUG_AMI_BANK_IO = 8,
    E9K_DEBUG_AMI_BANK_NONE = 16,
    E9K_DEBUG_AMI_BANK_CHIPRAM = 4096,
    E9K_DEBUG_AMI_BANK_CIA = 8192
};

typedef struct e9k_debug_ami_bank {
    uint32_t start;
    uint32_t size;                     /* bytes this run covers */
    uint32_t bankSize;                 /* the memory behind it (allocated or reserved); smaller than size: mirrored */
    uint32_t flags;                    /* E9K_DEBUG_AMI_BANK_* */
    uint32_t mirrorOf;                 /* start of the first run with the same bank, else 0xffffffff */
    char name[48];
    char label[16];
} e9k_debug_ami_bank_t;

typedef struct e9k_debug_call_event {
    uint64_t cycles;                   /* colour clocks (the core's cycle counter) */
    uint32_t pc;
    uint32_t from;
    uint32_t sp;                       /* A7 after the event */
    uint8_t kind;
    uint8_t vector;                    /* exceptions: the vector number (25-31: interrupt levels 1-7) */
    uint8_t supervisor;
    uint8_t reserved;
} e9k_debug_call_event_t;

typedef struct e9k_debug_ami_blitter_vis_span {
    uint16_t x;
    uint16_t y;
    uint16_t xEnd;
    uint16_t widthWords;
    uint16_t heightLines;
    uint16_t sourceRowBytes;
    int16_t sourceModulo;
    uint32_t blitId;
    uint32_t sourceAddr;
    uint32_t sourceDataAddr;
    uint32_t channelAAddr;
    uint32_t channelBAddr;
    uint32_t channelCAddr;
    uint32_t channelDAddr;
    int16_t channelAModulo;
    int16_t channelBModulo;
    int16_t channelCModulo;
    int16_t channelDModulo;
    uint8_t sourceChannelsMask;
    uint8_t minterm;
    uint8_t sourceIsCopper;
    uint8_t sourceDescending;
    uint8_t lineMode;
} e9k_debug_ami_blitter_vis_span_t;

typedef e9k_debug_ami_blitter_vis_span_t e9k_debug_ami_blitter_vis_point_t;

typedef struct e9k_debug_ami_blitter_vis_stats {
    uint32_t enabled;
    uint32_t mode;
    uint32_t activeCount;
    uint32_t blitsThisFrame;
    uint32_t writesThisFrame;
    uint32_t writeBytesThisFrame;
    uint32_t writeBytesMaxEstimateFrame;
    uint32_t frameCounter;
    uint32_t drawMarkCallsFrame;
    uint32_t drawMarkCallsSnapshot;
} e9k_debug_ami_blitter_vis_stats_t;

#define E9K_DEBUG_AMI_SPRITE_VIS_FLAG_ATTACHED 0x00000001u

typedef struct e9k_debug_ami_sprite_vis_point {
    uint16_t x;
    uint16_t y;
    uint32_t spriteIndex;
    uint32_t flags;
} e9k_debug_ami_sprite_vis_point_t;

#define E9K_DEBUG_AMI_DMA_DEBUG_FRAME_LATEST_COMPLETE 0u
#define E9K_DEBUG_AMI_DMA_DEBUG_FRAME_ACTIVE 1u
#define E9K_DEBUG_AMI_DMA_DEBUG_FRAME_INFO_VERSION 1u
#define E9K_DEBUG_AMI_COPPER_DEBUG_FRAME_LATEST_COMPLETE 0u
#define E9K_DEBUG_AMI_COPPER_DEBUG_FRAME_ACTIVE 1u
#define E9K_DEBUG_AMI_COPPER_DEBUG_FRAME_INFO_VERSION 1u
#define E9K_DEBUG_AMI_DMA_EVENT2_COPPERUSE 0x00000004u
#define E9K_DEBUG_AMI_DMA_DEBUG_MODE_VIDEO_SYNC 7u
#define E9K_DEBUG_AMI_DMA_DEBUG_MODE_COLLECT_ONLY 6u

typedef struct e9k_debug_ami_dma_debug_frame_info {
    uint32_t version;
    uint32_t frameSelect;
    int32_t frameNumber;
    int32_t recordToggle;
    int32_t hposCount;
    int32_t vposCount;
    int32_t dmaHoffset;
    uint32_t recordCount;
    uint32_t debugDmaEnabled;
} e9k_debug_ami_dma_debug_frame_info_t;

typedef struct e9k_debug_ami_dma_debug_raw_record {
    int hpos;
    int vpos;
    int dhpos;
    int dhpos_abs;
    uint16_t reg;
    uint64_t dat;
    uint16_t size;
    uint32_t addr;
    uint32_t evt;
    uint32_t evt2;
    uint32_t evtdata;
    bool evtdataset;
    int16_t type;
    uint16_t extra;
    int8_t intlev;
    int8_t ipl;
    int8_t ipl2;
    uint16_t cf_reg;
    uint16_t cf_dat;
    uint16_t cf_addr;
    int ciareg;
    int ciamask;
    bool ciarw;
    int ciaphase;
    uint16_t ciavalue;
    bool end;
} e9k_debug_ami_dma_debug_raw_record_t;

typedef struct e9k_debug_ami_dma_debug_frame_view {
    const e9k_debug_ami_dma_debug_raw_record_t *records;
    e9k_debug_ami_dma_debug_frame_info_t info;
    int32_t visibleWidth;
    int32_t visibleHeight;
    int32_t renderWidth;
    int32_t renderHeight;
    int32_t visibleOffsetX;
    int32_t visibleOffsetY;
    int32_t dhposWrap;
    int32_t dhposScale;
} e9k_debug_ami_dma_debug_frame_view_t;

typedef struct e9k_debug_ami_copper_debug_frame_info {
    uint32_t version;
    uint32_t frameSelect;
    int32_t frameNumber;
    int32_t recordToggle;
    uint32_t recordCount;
    uint32_t debugCopperEnabled;
} e9k_debug_ami_copper_debug_frame_info_t;

typedef struct e9k_debug_ami_copper_debug_raw_record {
    uint16_t w1;
    uint16_t w2;
    int32_t hpos;
    int32_t vpos;
    int32_t bhpos;
    int32_t bvpos;
    uint32_t addr;
    uint32_t nextaddr;
} e9k_debug_ami_copper_debug_raw_record_t;

typedef struct e9k_debug_ami_copper_debug_frame_view {
    const e9k_debug_ami_copper_debug_raw_record_t *records;
    e9k_debug_ami_copper_debug_frame_info_t info;
} e9k_debug_ami_copper_debug_frame_view_t;

typedef struct e9k_debug_ami_custom_log_entry {
    uint16_t vpos;
    uint16_t hpos;
    uint16_t reg;
    uint16_t value;
    uint32_t sourceAddr;
    uint8_t sourceIsCopper;
    uint8_t reserved[3];
} e9k_debug_ami_custom_log_entry_t;

typedef void (*e9k_debug_ami_custom_log_frame_callback_t)(const e9k_debug_ami_custom_log_entry_t *entries,
                                                          size_t count,
                                                          uint32_t dropped,
                                                          uint64_t frameNo,
                                                          void *user);

#define E9K_DEBUG_AMI_VIDEO_LINE_INVALID_PTR 0xffffffffu

typedef struct e9k_debug_ami_video_line_state {
    uint32_t ptr[8];
    uint8_t bplres;
    uint8_t reserved[3];
} e9k_debug_ami_video_line_state_t;

typedef struct e9k_debug_ami_custom_reg_state {
    uint16_t value;
    uint32_t pc;
} e9k_debug_ami_custom_reg_state_t;

typedef enum e9k_debug_geo_register_log_source {
    E9K_DEBUG_GEO_REGISTER_LOG_SOURCE_68K = 0,
    E9K_DEBUG_GEO_REGISTER_LOG_SOURCE_Z80 = 1
} e9k_debug_geo_register_log_source_t;

typedef struct e9k_debug_geo_register_log_entry {
    uint16_t line;
    uint16_t value;
    uint32_t reg;
    uint32_t sourceAddr;
    uint8_t sourceKind;
    uint8_t reserved[3];
} e9k_debug_geo_register_log_entry_t;

typedef void (*e9k_debug_geo_register_log_frame_callback_t)(const e9k_debug_geo_register_log_entry_t *entries,
                                                            size_t count,
                                                            uint32_t dropped,
                                                            uint64_t frameNo,
                                                            void *user);


#define E9K_WATCHPOINT_COUNT 64

// Watchpoint operation bits.
// These can be combined; operands are stored separately per watchpoint.
#define E9K_WATCH_OP_READ                 (1u << 0) // (1) Read
#define E9K_WATCH_OP_WRITE                (1u << 1) // (2) Write
#define E9K_WATCH_OP_VALUE_NEQ_OLD        (1u << 2) // (3) Value != existing value (write-only)
#define E9K_WATCH_OP_VALUE_EQ             (1u << 3) // (4) Value == operand
#define E9K_WATCH_OP_OLD_VALUE_EQ         (1u << 4) // (5) Existing value == operand
#define E9K_WATCH_OP_ACCESS_SIZE          (1u << 5) // (6) Access size (operand: 8/16/32 bits)
#define E9K_WATCH_OP_ADDR_COMPARE_MASK    (1u << 6) // (7) Address compare mask (operand: mask)
#define E9K_WATCH_OP_ACCESS_SOURCE        (1u << 7) // (8) Access source (operand: E9K_WATCH_ACCESS_SOURCE_*)

// Access kind for watchbreak reporting.
#define E9K_WATCH_ACCESS_READ             1u
#define E9K_WATCH_ACCESS_WRITE            2u

// Access source for watchbreak reporting.
#define E9K_WATCH_ACCESS_SOURCE_UNKNOWN   0u
#define E9K_WATCH_ACCESS_SOURCE_CPU       1u
#define E9K_WATCH_ACCESS_SOURCE_DMA       2u
#define E9K_WATCH_ACCESS_SOURCE_BLITTER   3u
#define E9K_WATCH_ACCESS_SOURCE_COPPER    4u
#define E9K_WATCH_ACCESS_SOURCE_AUDIO     5u
#define E9K_WATCH_ACCESS_SOURCE_VIDEO     6u
#define E9K_WATCH_ACCESS_SOURCE_PERIPHERAL 7u
#define E9K_WATCH_ACCESS_SOURCE_DISK      8u

typedef struct e9k_debug_watchpoint
{
    uint32_t addr;
    uint32_t op_mask;
    uint32_t diff_operand;      // (3) operand value
    uint32_t value_operand;     // (4) operand value
    uint32_t old_value_operand; // (5) operand value
    uint32_t size_operand;      // (6) operand size, 8/16/32 (bits)
    uint32_t addr_mask_operand; // (7) operand mask, 0 => always match
    uint32_t access_source_operand; // (8) operand source, 0 => unspecified
} e9k_debug_watchpoint_t;

typedef struct e9k_debug_watchbreak
{
    uint32_t index;             // 0..E9K_WATCHPOINT_COUNT-1

    // Snapshot of the triggering watchpoint.
    uint32_t watch_addr;
    uint32_t op_mask;
    uint32_t diff_operand;
    uint32_t value_operand;
    uint32_t old_value_operand;
    uint32_t size_operand;      // 8/16/32 (bits)
    uint32_t addr_mask_operand;
    uint32_t access_source_operand;

    // Access details.
    uint32_t access_addr;       // address used for the access (base)
    uint32_t access_kind;       // E9K_WATCH_ACCESS_*
    uint32_t access_size;       // 8/16/32 (bits)
    uint32_t value;             // value read/written (size-truncated)
    uint32_t old_value;         // existing value (if known; for reads, equals value)
    uint32_t old_value_valid;   // 1 if old_value is valid
    uint32_t access_source;     // E9K_WATCH_ACCESS_SOURCE_*
    uint32_t access_source_detail; // core-specific detail, 0 if unused
} e9k_debug_watchbreak_t;


#define E9K_PROTECT_COUNT 64
#define E9K_PROTECT_MODE_BLOCK 0u
#define E9K_PROTECT_MODE_SET   1u

typedef struct e9k_debug_protect
{
    uint32_t addr;
    uint32_t addrMask;
    uint32_t sizeBits; // protected region size: 8/16/32 (bits)
    uint32_t mode;     // E9K_PROTECT_MODE_*
    uint32_t value;    // set value (masked to sizeBits), ignored for BLOCK
} e9k_debug_protect_t;

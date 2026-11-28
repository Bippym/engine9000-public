/*
 * Step player (see step_player.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "step_player.h"

#include <string.h>

#include <SDL.h>

#include "debug.h"
#include "debugger.h"
#include "e9ui.h"
#include "libretro_host.h"
#include "machine.h"
#include "runtime.h"
#include "ui.h"

enum {
    STEP_PLAYER_FRAMES_PER_STEP = 2,    /* a step still running after this goes to the main loop */
};
#define STEP_PLAYER_PASS_BUDGET_MS 12.0  /* time one pass of the main loop may spend stepping */

static struct {
    int active;
    double rate;
    step_player_mode_t mode;
    double accum;
    int handedOff;   /* a step outlasted its frames: the main loop runs it until the core pauses */
} step_player = { 0, 5.0, STEP_PLAYER_LINE, 0.0, 0 };

static int
step_player_corePaused(void)
{
    int paused = 0;
    if (libretro_host_debugIsPaused(&paused)) {
        return paused;
    }
    return machine_getRunning(debugger.machine) ? 0 : 1;
}

int
step_player_haveSource(void)
{
    const char *exe = debugger.libretro.exePath;
    return exe && *exe && debugger.elfValid && debugger.symbolFileKind != DEBUGGER_SYMBOL_FILE_KIND_TEXT_MAP;
}

const char *
step_player_modeName(step_player_mode_t mode)
{
    switch (mode) {
    case STEP_PLAYER_INSTR:
        return "instr";
    case STEP_PLAYER_OVER:
        return "over";
    default:
        return "line";
    }
}

int
step_player_parseMode(const char *text, step_player_mode_t *out)
{
    if (!text) {
        return 0;
    }
    if (strcmp(text, "line") == 0 || strcmp(text, "step") == 0) {
        *out = STEP_PLAYER_LINE;
    } else if (strcmp(text, "instr") == 0 || strcmp(text, "stepi") == 0 || strcmp(text, "i") == 0) {
        *out = STEP_PLAYER_INSTR;
    } else if (strcmp(text, "over") == 0 || strcmp(text, "next") == 0) {
        *out = STEP_PLAYER_OVER;
    } else {
        return 0;
    }
    return 1;
}

int
step_player_isActive(void)
{
    return step_player.active;
}

double
step_player_getRate(void)
{
    return step_player.rate;
}

step_player_mode_t
step_player_getMode(void)
{
    return step_player.mode;
}

void
step_player_setMode(step_player_mode_t mode)
{
    step_player.mode = mode;
    ui_refreshStepPlayerButton();
}

/* Straight from the core: machine_refresh (registers and call stack) costs milliseconds, and the
 * UI refreshes once per pass anyway. */
static int
step_player_readPc(uint32_t *out)
{
    e9k_debug_processor_reg_t regs[64];
    size_t count = 0;
    if (!libretro_host_debugReadProcessorRegs(0, regs, 64, &count)) {
        return 0;
    }
    for (size_t i = 0; i < count; ++i) {
        if (SDL_strcasecmp(regs[i].name, "PC") == 0) {
            *out = (uint32_t)regs[i].value & 0x00ffffffu;
            return 1;
        }
    }
    return 0;
}

static machine_breakpoint_t *
step_player_breakpointAtPc(void)
{
    uint32_t pc = 0;
    if (!step_player_readPc(&pc)) {
        return NULL;
    }
    machine_breakpoint_t *bp = machine_findBreakpointByAddr(&debugger.machine, pc);
    return (bp && bp->enabled) ? bp : NULL;
}

/* As debugger_suppressBreakpointAtPC, from the core's PC (the machine's copy is only refreshed per pass). */
static void
step_player_suppressBreakpointAtPc(void)
{
    if (debugger.suppressBpActive) {
        return;
    }
    machine_breakpoint_t *bp = step_player_breakpointAtPc();
    if (!bp) {
        return;
    }
    uint32_t addr = (uint32_t)(bp->addr & 0x00ffffffu);
    debugger.suppressBpActive = 1;
    debugger.suppressBpAddr = addr;
    libretro_host_debugRemoveBreakpoint(addr);
}

/* After the core paused at the end of a step. */
static step_player_result_t
step_player_stepEnded(void)
{
    debugger.suppressVblankFrameCounter = 0;
    runtime_restoreSuppressedBreakpointNow();
    e9k_debug_watchbreak_t wb;
    if (libretro_host_debugConsumeWatchbreak(&wb)) {
        debug_printf("watchbreak: wp[%u] %s addr=0x%06X value=0x%08X\n", (unsigned)wb.index,
                     wb.access_kind == E9K_WATCH_ACCESS_WRITE ? "write" : "read",
                     (unsigned)(wb.access_addr & 0x00ffffffu), (unsigned)wb.value);
        return STEP_PLAYER_HIT;
    }
    return step_player_breakpointAtPc() ? STEP_PLAYER_HIT : STEP_PLAYER_STEPPED;
}

step_player_result_t
step_player_finishStep(int maxFrames)
{
    for (int f = 0; f < maxFrames && !step_player_corePaused(); ++f) {
        runtime_runNextFrame();
    }
    if (!step_player_corePaused()) {
        return STEP_PLAYER_RUNNING;
    }
    return step_player_stepEnded();
}

void
step_player_abortStep(void)
{
    if (!step_player_corePaused()) {
        (void)libretro_host_debugPause();
    }
    (void)step_player_stepEnded();
}

static step_player_result_t step_player_stepOnceRaw(step_player_mode_t mode, int maxFrames);

/* Source-line steps: the core's step into a call stops at the callee even without source (ROM,
 * libraries, interrupt handlers), so step on until the PC is on a source line again. */
step_player_result_t
step_player_stepOnce(step_player_mode_t mode, int maxFrames)
{
    step_player_result_t r = step_player_stepOnceRaw(mode, maxFrames);
    if (mode == STEP_PLAYER_INSTR) {
        return r;
    }
    for (int i = 0; i < 10000 && r == STEP_PLAYER_STEPPED; ++i) {
        uint32_t pc = 0;
        if (!step_player_readPc(&pc) || debugger_pcHasSourceLine(pc)) {
            break;
        }
        r = step_player_stepOnceRaw(mode, maxFrames);
    }
    return r;
}

static step_player_result_t
step_player_stepOnceRaw(step_player_mode_t mode, int maxFrames)
{
    debugger_clearFrameStep();
    step_player_suppressBreakpointAtPc();
    int ok;
    switch (mode) {
    case STEP_PLAYER_INSTR:
        ok = libretro_host_debugStepInstr();
        /* The host's stepi stops a vblank from counting a frame. Many steps in a row cross real
         * frames, and the history and input replay go by the frame counter, so count them. */
        debugger.suppressVblankFrameCounter = 0;
        break;
    case STEP_PLAYER_OVER:
        ok = libretro_host_debugStepNext();
        break;
    default:
        ok = libretro_host_debugStepLine();
        break;
    }
    if (!ok) {
        runtime_restoreSuppressedBreakpointNow();
        return STEP_PLAYER_UNSUPPORTED;
    }
    return step_player_finishStep(maxFrames);
}

static void
step_player_refreshUi(void)
{
    ui_refreshStepPlayerButton();
}

void
step_player_start(double rate, step_player_mode_t mode)
{
    if (rate < STEP_PLAYER_RATE_MIN) {
        rate = STEP_PLAYER_RATE_MIN;
    } else if (rate > STEP_PLAYER_RATE_MAX) {
        rate = STEP_PLAYER_RATE_MAX;
    }
    if (mode != STEP_PLAYER_INSTR && !step_player_haveSource()) {
        debug_printf("autostep: no program with line debug info (--elf / --hunk) is loaded: stepping instructions");
        mode = STEP_PLAYER_INSTR;
    }
    int wasActive = step_player.active;
    step_player.rate = rate;
    step_player.mode = mode;
    if (!wasActive) {
        if (!step_player_corePaused()) {
            if (libretro_host_debugPause()) {
                machine_setRunning(&debugger.machine, 0);
            }
            debugger_clearFrameStep();
        }
        step_player.active = 1;
        step_player.handedOff = 0;
        step_player.accum = 1.0 / rate;   /* the first step straight away */
    }
    step_player_refreshUi();
}

void
step_player_stop(const char *reason)
{
    if (!step_player.active) {
        return;
    }
    step_player.active = 0;
    step_player.accum = 0.0;
    if (step_player.handedOff && !step_player_corePaused()) {
        /* a step was still running: stop it where it is */
        if (libretro_host_debugPause()) {
            machine_setRunning(&debugger.machine, 0);
        }
    }
    step_player.handedOff = 0;
    if (reason && *reason) {
        debug_printf("autostep: stopped (%s)", reason);
    }
    step_player_refreshUi();
}

void
step_player_poll(double dt)
{
    if (!step_player.active || !debugger.libretro.enabled) {
        return;
    }
    if (step_player.handedOff) {
        return;   /* the main loop is running a long step; onPaused picks up */
    }
    if (!step_player_corePaused()) {
        step_player_stop("the game was resumed");
        return;
    }
    if (debugger_isSeeking() || debugger.frameStepMode) {
        return;
    }
    if (e9ui && (e9ui->settingsModal || e9ui->coreOptionsModal || e9ui->helpModal)) {
        return;
    }
    double interval = 1.0 / step_player.rate;
    step_player.accum += dt;
    if (step_player.accum < interval) {
        return;
    }
    uint64_t start = SDL_GetPerformanceCounter();
    double freq = (double)SDL_GetPerformanceFrequency();
    int stepped = 0;
    while (step_player.accum >= interval) {
        step_player.accum -= interval;
        step_player_result_t r = step_player_stepOnce(step_player.mode, STEP_PLAYER_FRAMES_PER_STEP);
        stepped = 1;
        if (r == STEP_PLAYER_HIT) {
            step_player_stop("breakpoint or watchpoint");
            break;
        }
        if (r == STEP_PLAYER_UNSUPPORTED) {
            step_player_stop("the core cannot step this way");
            break;
        }
        if (r == STEP_PLAYER_RUNNING) {
            step_player.handedOff = 1;
            machine_setRunning(&debugger.machine, 1);
            break;
        }
        if ((double)(SDL_GetPerformanceCounter() - start) * 1000.0 / freq > STEP_PLAYER_PASS_BUDGET_MS) {
            break;
        }
    }
    if (step_player.accum > interval) {
        step_player.accum = interval;   /* do not bank steps the machine could not keep up with */
    }
    if (stepped && !step_player.handedOff) {
        ui_refreshOnPause();
    }
}

void
step_player_onPaused(int hit)
{
    if (!step_player.active || !step_player.handedOff) {
        return;
    }
    step_player.handedOff = 0;
    step_player.accum = 0.0;
    if (hit) {
        step_player_stop("breakpoint or watchpoint");
    }
}

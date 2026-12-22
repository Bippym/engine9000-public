/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * Modified November 2026 by Mark Green (github.com/Bippym/engine9000-public):
 *   remote_poll(), debug-console text to the remote log, time-travel hooks,
 *   main loop timing, catch-up frames and audio-queue pacing (runtime_runRealTimeFrames);
 *   playback speed (runtime_setPlaybackSpeed); step player hooks; debug text to frame-stats markers;
 *   module_poll() (watched symbol modules found automatically), libretro_host_amiga_systemPoll() (the Amiga OS followed
 *   while the SYSTEM window, remote "system" or tracking wants it); live video recording around each frame run forward
 *   video_record_ui_poll() (the REC button) and video_export_poll() (a GUI video export, a step per pass).
 *
 * See COPYING for license details
 */

#include <stdint.h>
#include <stdlib.h>
#include <SDL.h>

#include "aux_window.h"
#include "runtime.h"
#if E9K_ENABLE_REPACK
#include "repack.h"
#endif
#include "ui.h"
#include "debug.h"
#include "e9ui.h"
#include "input_record.h"
#include "libretro_host.h"
#include "linebuf.h"
#include "machine.h"
#include "profile.h"
#include "protect.h"
#include "smoke_test.h"
#include "ui_test.h"
#include "state_buffer.h"
#include "train.h"
#include "video_record.h"
#include "video_record_ui.h"
#include "debugger_signal.h"
#include "settings.h"
#include "debugger.h"
#include "libretro_host_amiga_system.h"
#include "module.h"
#include "remote.h"
#include "time_travel.h"
#include "loop_timing.h"
#include "step_player.h"
#include "video_export.h"
#include "fonts_ui.h"
#include "frame_stats.h"
#include "frame_stats_ui.h"

static void
runtime_executeNextFrame(void);

static void
runtime_drainDebugText(void)
{
    static char dbgLine[1024];
    static size_t dbgLineLen = 0;
    char buf[256];
    size_t n = 0;
    while ((n = libretro_host_debugTextRead(buf, sizeof(buf))) > 0) {
        int stdoutNeedsFlush = 0;
        for (size_t i = 0; i < n; ++i) {
            char c = buf[i];
            if (c == '\r') {
                continue;
            }
            if (debugger.opts.redirectStdout) {
                fputc(c, stdout);
                stdoutNeedsFlush = 1;
                if (c == '\n') {
                    fflush(stdout);
                    stdoutNeedsFlush = 0;
                }
            }
            if (c == '\n') {
                dbgLine[dbgLineLen] = '\0';
                if (dbgLineLen > 0) {
                    linebuf_push(&debugger.console, dbgLine);
                    remote_onDebugOutput(0, dbgLine);
                    frame_stats_noteText(debugger.frameCounter, dbgLine);
                }
                smoke_test_captureDiskRead(dbgLine, debugger.frameCounter);
                dbgLineLen = 0;
                continue;
            }
            if (dbgLineLen + 1 < sizeof(dbgLine)) {
                dbgLine[dbgLineLen++] = c;
            } else {
                dbgLine[dbgLineLen] = '\0';
                if (dbgLineLen > 0) {
                    linebuf_push(&debugger.console, dbgLine);
                    remote_onDebugOutput(0, dbgLine);
                }
                dbgLineLen = 0;
            }
        }
        if (stdoutNeedsFlush) {
            fflush(stdout);
        }
    }
}


static const char *
runtime_watchAccessSourceName(uint32_t accessSource)
{
    switch (accessSource) {
    case E9K_WATCH_ACCESS_SOURCE_CPU:
        return "cpu";
    case E9K_WATCH_ACCESS_SOURCE_DMA:
        return "dma";
    case E9K_WATCH_ACCESS_SOURCE_BLITTER:
        return "blitter";
    case E9K_WATCH_ACCESS_SOURCE_COPPER:
        return "copper";
    case E9K_WATCH_ACCESS_SOURCE_AUDIO:
        return "audio";
    case E9K_WATCH_ACCESS_SOURCE_VIDEO:
        return "video";
    case E9K_WATCH_ACCESS_SOURCE_PERIPHERAL:
        return "peripheral";
    case E9K_WATCH_ACCESS_SOURCE_DISK:
        return "disk";
    default:
        return "unknown";
    }
}

static void
runtime_markSmokeTestFailed(void)
{
    if (!debugger.smokeTestFailed) {
        debug_error("*** SMOKE TEST FAILED ***");
    }
    debugger.smokeTestFailed = 1;
    debugger.smokeTestExitCode = 1;
}

static void
runtime_captureSmokeFrame(int videoAvailable)
{
    if (!debugger.smokeTestFailed && !debugger.smokeTestCompleted) {
        int smokeResult = smoke_test_captureFrame(debugger.frameCounter, videoAvailable);
        if (smokeResult == 1) {
            runtime_markSmokeTestFailed();
        } else if (smokeResult == 2) {
            if (smoke_test_finishAudioCompare() != 0) {
                runtime_markSmokeTestFailed();
            } else {
                debugger.smokeTestCompleted = 1;
                debugger.smokeTestExitCode = 0;
                debug_printf("*** SMOKE TEST PASSED ***");
            }
        }
    }
}

void
runtime_onVblank(void *user)
{
    (void)user;
    if (state_buffer_isPaused()) {
        return;
    }
    target->onVblank();
    if (debugger.suppressVblankFrameCounter) {
        return;
    }
    debugger.frameCounter++;
    if (!debugger.smokeTestOnPresent) {
        runtime_captureSmokeFrame(1);
    }
}

void
runtime_onVideoFrame(int videoAvailable)
{
    if (debugger.smokeTestOnPresent && !state_buffer_isPaused() &&
        !debugger.suppressVblankFrameCounter) {
        runtime_captureSmokeFrame(videoAvailable);
    }
}

void
runtime_executeFrame(debugger_run_mode_t mode, int restoreFrame)
{
    (void)restoreFrame;
    if (mode == DEBUGGER_RUNMODE_CAPTURE) {
        state_buffer_setCurrentFrameNo(debugger.frameCounter);
        state_buffer_capture();
    } else if (mode == DEBUGGER_RUNMODE_RESTORE) {
        state_buffer_setCurrentFrameNo(restoreFrame);
        state_buffer_restoreFrameNo(restoreFrame);
    }
    int recording = mode == DEBUGGER_RUNMODE_CAPTURE && video_record_isActive();
    if (recording) {
        video_record_frameBegin();
    }
    _libretro_host_runOnce();
    if (recording) {
        video_record_frameEnd();
    }
    if (debugger.smokeDiskFramesPath[0] || frame_stats_isRecording()) {
        runtime_drainDebugText();   /* each frame: markers carry the frame the text appeared on */
    }
}

int
runtime_refreshCurrentFrameFromPrevious(void)
{
    uint64_t currentFrame = debugger.frameCounter;
    uint64_t restoreFrame;

    if (machine_getRunning(debugger.machine) && !debugger.frameStepMode) {
        return 0;
    }
    if (currentFrame < 2 || state_buffer_isRollingPaused()) {
        return 0;
    }
    restoreFrame = currentFrame - 2;
    if (!state_buffer_hasFrameNo(restoreFrame)) {
        return 0;
    }
    runtime_executeFrame(DEBUGGER_RUNMODE_RESTORE, (int)restoreFrame);
    debugger.frameCounter -= 2;
    runtime_executeNextFrame();
    ui_refreshOnPause();
    return 1;
}

static void
runtime_restoreSuppressedBreakpoint(void)
{
    if (!debugger.suppressBpActive) {
        return;
    }
    uint32_t addr = debugger.suppressBpAddr;
    libretro_host_debugAddBreakpoint(addr);
    debugger.suppressBpActive = 0;
}

static int
runtime_isUiTestDeterministicMode(void)
{
    if (!ui_test_isEnabled()) {
        return 0;
    }
    ui_test_mode_t mode = ui_test_getMode();
    if (mode == UI_TEST_MODE_RECORD ||
        mode == UI_TEST_MODE_COMPARE ||
        mode == UI_TEST_MODE_REMAKE) {
        return 1;
    }
    return 0;
}

static int
runtime_isBreakpointHit(void)
{
    unsigned long pc = 0;
    if (!machine_findReg(&debugger.machine, "PC", &pc)) {
        return 0;
    }
    machine_breakpoint_t *bp =
        machine_findBreakpointByAddr(&debugger.machine, (uint32_t)(pc & 0x00ffffffu));
    if (!bp) {
        return 0;
    }
    return bp->enabled ? 1 : 0;
}

void
runtime_resetFrameTiming(void)
{
    debugger.frameTimeCounter = SDL_GetPerformanceCounter();
    debugger.frameTimeAccum = 0.0;
}

static void
runtime_executeNextFrame(void)
{
    if (debugger.loopEnabled) {
        if (debugger.frameCounter < debugger.loopFrom ||
            debugger.frameCounter >= debugger.loopTo) {
            debugger.frameCounter = debugger.loopFrom;
        } else {
            runtime_executeFrame(DEBUGGER_RUNMODE_RESTORE, debugger.frameCounter + 1);
        }
    } else {
        input_record_applyFrame(debugger.frameCounter + 1);
        time_travel_beforeFrame(debugger.frameCounter + 1);
        runtime_executeFrame(DEBUGGER_RUNMODE_CAPTURE, 0);
    }
}

void
runtime_runNextFrame(void)
{
    runtime_executeNextFrame();
}

void
runtime_restoreSuppressedBreakpointNow(void)
{
    runtime_restoreSuppressedBreakpoint();
}

enum {
    RUNTIME_MAX_FRAMES_PER_PASS = 4,  /* catch-up limit for one pass of the main loop */
};
#define RUNTIME_AUDIO_TARGET_MS 60.0  /* sound kept queued, to ride over slow passes */
#define RUNTIME_AUDIO_HIGH_MS   100.0 /* above this, wait for the sound to play */

static double runtime_playbackSpeed = 1.0;   /* 1 = real time; 0.5 = half speed (slow motion) */

void
runtime_setPlaybackSpeed(double speed)
{
    if (speed < RUNTIME_PLAYBACK_SPEED_MIN) {
        speed = RUNTIME_PLAYBACK_SPEED_MIN;
    } else if (speed > RUNTIME_PLAYBACK_SPEED_MAX) {
        speed = RUNTIME_PLAYBACK_SPEED_MAX;
    }
    if (speed > 0.999 && speed < 1.001) {
        speed = 1.0;
    }
    runtime_playbackSpeed = speed;
    /* The sound would not match the picture away from 1x: drop it until back at real time. */
    libretro_host_setAudioSuppressed(speed != 1.0);
    debugger.frameTimeAccum = 0.0;
}

double
runtime_getPlaybackSpeed(void)
{
    return runtime_playbackSpeed;
}

static int
runtime_shouldStopCatchUp(void)
{
    int paused = 0;
    if (libretro_host_debugIsPaused(&paused) && paused) {
        return 1;
    }
    if (debugger.frameStepMode || debugger_isSeeking() || remote_wantsFrameStop()) {
        return 1;
    }
#if E9K_ENABLE_REPACK
    /* A repack replay pauses at its last frame: do not run catch-up frames past it. Only the pass
     * that reaches the end stops, so running on after the inspection pause still catches up. */
    static int runtime_repackEndReached = 0;
    int finished = repack_replayFinished();
    if (finished && !runtime_repackEndReached) {
        runtime_repackEndReached = 1;
        return 1;
    }
    if (!finished) {
        runtime_repackEndReached = 0;
    }
#endif
    return 0;
}

/* Run the emulated frames real time asks for since the last pass. A pass can take longer
 * than a frame (UI drawing, a vsync wait, history), so this runs several frames to catch up
 * instead of letting the emulation fall behind. While sound is playing, the sound queue
 * steers it: a little ahead when the queue runs low, waiting when it is well ahead (the
 * sound card's clock and the system clock drift apart). */
static void
runtime_runRealTimeFrames(double dt)
{
    double fps = libretro_host_getTimingFps();
    double frameTime = (fps > 1e-3) ? (1.0 / fps) : (1.0 / 60.0);
    frameTime /= runtime_playbackSpeed;
    /* above real time a pass may need more frames (4x on a 60 Hz screen is about 3.3 a pass) */
    int maxFrames = RUNTIME_MAX_FRAMES_PER_PASS;
    if (runtime_playbackSpeed > 1.0) {
        maxFrames = (int)(RUNTIME_MAX_FRAMES_PER_PASS * runtime_playbackSpeed + 0.5);
    }
    double aheadLimit = frameTime * 3.0;
    loop_timing_setFrameTime(frameTime);
    if (dt > frameTime * 8.0) {
        /* A long stall (loading, a modal dialog, the window being dragged): do not race to catch up. */
        loop_timing_addDropped(dt);
        dt = 0.0;
    }
    debugger.frameTimeAccum += dt;
    int ran = 0;
    while (ran < maxFrames) {
        int run = debugger.frameTimeAccum >= frameTime;
        double queuedMs = 0.0;
        if (libretro_host_getAudioQueuedMs(&queuedMs)) {
            if (queuedMs > RUNTIME_AUDIO_HIGH_MS) {
                run = 0;
            } else if (queuedMs < RUNTIME_AUDIO_TARGET_MS && debugger.frameTimeAccum > -aheadLimit) {
                run = 1;
            }
        }
        if (!run) {
            break;
        }
        runtime_executeNextFrame();
        debugger.frameTimeAccum -= frameTime;
        ++ran;
        if (runtime_shouldStopCatchUp()) {
            break;
        }
    }
    if (debugger.frameTimeAccum < -aheadLimit) {
        debugger.frameTimeAccum = -aheadLimit;
    }
    double behindLimit = frameTime * maxFrames;
    if (debugger.frameTimeAccum > behindLimit) {
        /* Further behind than catching up can recover: give the time up. */
        loop_timing_addDropped(debugger.frameTimeAccum - behindLimit);
        debugger.frameTimeAccum = behindLimit;
    }
}

void
runtime_runLoop(void)
{
    SDL_StartTextInput();
#if E9K_ENABLE_REPACK
    int replayPaused = 0;
#endif
    time_travel_reset();
    while (1) {
        loop_timing_passBegin();
#if E9K_ENABLE_REPACK
        if (repack_replayFailed()) {
            break;
        }
        if (!replayPaused && repack_replayFinished()) {
            replayPaused = 1;
            libretro_host_debugPause();
            machine_setRunning(&debugger.machine, 0);
            debugger_clearFrameStep();
            input_record_stopPlayback();
            ui_refreshOnPause();
            runtime_resetFrameTiming();
            e9ui_showTransientMessage("REPLAY COMPLETE - PAUSED FOR INSPECTION");
            printf("repack: playback paused at frame %llu\n", (unsigned long long)input_record_getSessionFrame(debugger.frameCounter));
            fflush(stdout);
        }
#endif
        if (e9ui->transition.inTransition < 0) {
            e9ui->transition.inTransition += 5;
            if (e9ui->transition.inTransition > 0) {
                e9ui->transition.inTransition = 0;
            }
        }
        input_record_applyUiFrame(debugger.uiFrameCounter + 1);
        if (signal_getExitCode() || e9ui_processEvents()) {
            break;
        }
        if (debugger.restartRequested) {
            break;
        }
        if (debugger.exitRequested) {
            break;
        }
        if (e9ui->pendingRemove) {
            e9ui_component_t *hostRoot = e9ui_getOverlayHost();
            e9ui_component_t *removeParent = NULL;
            if (hostRoot) {
                for (list_t *ptr = hostRoot->children; ptr; ptr = ptr->next) {
                    e9ui_component_child_t *container = (e9ui_component_child_t *)ptr->data;
                    if (container && container->component == e9ui->pendingRemove) {
                        removeParent = hostRoot;
                        break;
                    }
                }
            }
            if (!removeParent && e9ui->root) {
                removeParent = e9ui->root;
            }
            if (removeParent) {
                e9ui_childRemove(removeParent, e9ui->pendingRemove, &e9ui->ctx);
            }
            e9ui->pendingRemove = NULL;
        }
        fonts_ui_poll(&e9ui->ctx);
        settings_pollRebuild(&e9ui->ctx);
        /* a video export replays its frames here, a step per pass; meanwhile nothing else runs the core */
        int exporting = video_export_poll();
        if (debugger.libretro.enabled) {
            int paused = 0;
            if (libretro_host_debugIsPaused(&paused)) {
                int wasRunning = machine_getRunning(debugger.machine);
                machine_setRunning(&debugger.machine, paused ? 0 : 1);
                if (paused && wasRunning) {
                    debugger.suppressVblankFrameCounter = 0;
                    debugger_clearFrameStep();
                    runtime_restoreSuppressedBreakpoint();
                    int watchbreakHit = 0;
                    e9k_debug_watchbreak_t watchbreak;
                    if (libretro_host_debugConsumeWatchbreak(&watchbreak)) {
                        watchbreakHit = 1;
                        train_setLastWatchbreak(&watchbreak);
                        if (protect_handleWatchbreak(&watchbreak)) {
                            libretro_host_debugResume();
                            machine_setRunning(&debugger.machine, 1);
                            continue;
                        }
                        if (train_isIgnoredAddr(watchbreak.access_addr & 0x00ffffffu)) {
                            libretro_host_debugResume();
                            machine_setRunning(&debugger.machine, 1);
                            continue;
                        }
                        const char *kind = watchbreak.access_kind == E9K_WATCH_ACCESS_WRITE ? "write" : "read";
                        const char *source = runtime_watchAccessSourceName(watchbreak.access_source);
                        if (watchbreak.old_value_valid) {
                            debug_printf("watchbreak: wp[%u] %s/%s addr=0x%06X value=0x%08X old=0x%08X\n",
                                        (unsigned)watchbreak.index, kind, source,
                                        (unsigned)(watchbreak.access_addr & 0x00ffffffu),
                                        (unsigned)watchbreak.value, (unsigned)watchbreak.old_value);
                        } else {
                            debug_printf("watchbreak: wp[%u] %s/%s addr=0x%06X value=0x%08X\n",
                                        (unsigned)watchbreak.index, kind, source,
                                        (unsigned)(watchbreak.access_addr & 0x00ffffffu),
                                        (unsigned)watchbreak.value);
                        }
                    }
                    int bpHit = !watchbreakHit && runtime_isBreakpointHit();
                    if (bpHit) {
                        e9ui_showTransientMessage("BREAKPOINT HIT");
                    }
                    step_player_onPaused(watchbreakHit || bpHit);
                }
            }
            uint64_t now = SDL_GetPerformanceCounter();
            if (debugger.frameTimeCounter == 0) {
                debugger.frameTimeCounter = now;
            }
            double dt = (double)(now - debugger.frameTimeCounter) / (double)SDL_GetPerformanceFrequency();
            debugger.frameTimeCounter = now;

            if (!exporting) {
                step_player_poll(dt);   /* steps by itself at a set rate while on (step_player.c) */
            }
            int running = machine_getRunning(debugger.machine);
            int modalOpen = (e9ui && (e9ui->settingsModal || e9ui->coreOptionsModal || e9ui->helpModal)) ? 1 : 0;
            if (exporting) {
                modalOpen = 1;
            }
            if (modalOpen) {
                running = 0;
            }
            if (debugger_isSeeking() || debugger.frameStepMode || !running) {
                debugger.frameTimeAccum = 0.0;
            }

            loop_timing_phaseEnd(LOOP_TIMING_EVENTS);
            uint64_t framesBefore = debugger.frameCounter;
            if (!debugger_isSeeking() && !modalOpen) {
                if (debugger.frameStepMode) {
                    if (debugger.frameStepPending) {
                        if (debugger.frameStepPending > 0) {
                            //runtime_executeFrame(DEBUGGER_RUNMODE_CAPTURE, 0);
                            runtime_executeNextFrame();
                        } else if (debugger.frameStepPending < 0) {
                            runtime_executeFrame(DEBUGGER_RUNMODE_RESTORE, debugger.frameCounter - 2);
                            debugger.frameCounter -= 2;
                            time_travel_uiSeeked(debugger.frameCounter);
                        }
                        debugger.frameStepPending = 0;
                        ui_refreshOnPause();
                    }
                } else if (running) {
                    if (runtime_isUiTestDeterministicMode()) {
                        debugger.frameTimeAccum = 0.0;
                        runtime_executeNextFrame();
                    } else {
                        int mult = debugger.speedMultiplier > 0 ? debugger.speedMultiplier : 1;
                        if (mult > 1) {
                            debugger.frameTimeAccum = 0.0;
                            for (int frameIndex = 0; frameIndex < mult; ++frameIndex) {
                                input_record_applyFrame(debugger.frameCounter + 1);
                                time_travel_beforeFrame(debugger.frameCounter + 1);
                                runtime_executeFrame(DEBUGGER_RUNMODE_CAPTURE, 0);
#if E9K_ENABLE_REPACK
                                if (!replayPaused && repack_replayFinished()) {
                                    break;
                                }
#endif
                            }
                        } else {
                            runtime_runRealTimeFrames(dt);
                        }
                    }
                }
            }
            if (debugger.frameCounter > framesBefore) {
                loop_timing_addFrames((uint32_t)(debugger.frameCounter - framesBefore));
            }
            runtime_drainDebugText();
            loop_timing_phaseEnd(LOOP_TIMING_EMU);
        }
        if (!exporting) {
            frame_stats_ui_loopPoll();   /* the chart's loop range: back to its start at its end */
        }
        profile_drainStream();
        module_poll();
        libretro_host_amiga_systemPoll();
        remote_poll();
        video_record_ui_poll();   /* the REC button follows recordings started anywhere */
        loop_timing_phaseEnd(LOOP_TIMING_REMOTE);
        if (!(debugger.cliPerf && debugger.cliHeadless) && !(debugger.cliHeadless && debugger.smokeTestNoInput &&
              debugger.smokeTestMode == SMOKE_TEST_MODE_COMPARE)) {
            ui_updateSourceTitle();
            ui_updateWindowTitle();
            uint64_t renderStart = SDL_GetPerformanceCounter();
            e9ui_renderFrame();
            uint64_t renderTicks = SDL_GetPerformanceCounter() - renderStart;
            uint64_t presentTicks = e9ui_getLastPresentTicks();
            if (presentTicks > renderTicks) {
                presentTicks = renderTicks;
            }
            loop_timing_mark();
            loop_timing_addTicks(LOOP_TIMING_DRAW, renderTicks - presentTicks);
            loop_timing_addTicks(LOOP_TIMING_PRESENT, presentTicks);
            aux_window_render();
            loop_timing_phaseEnd(LOOP_TIMING_AUX);
        }
        if (debugger.smokeTestCompleted) {
            break;
        }
        if (debugger.smokeTestFailed) {
            break;
        }
        if (ui_test_hasFailed()) {
            break;
        }
        if (debugger.smokeTestMode != SMOKE_TEST_MODE_NONE &&
            debugger.smokeTestMode != SMOKE_TEST_MODE_RECORD &&
            input_record_isPlaybackComplete()) {
            if (!smoke_test_hasStarted()) {
                debug_error("smoke-test: playback completed before smoke-start-on-write");
                runtime_markSmokeTestFailed();
            } else if (debugger.smokeTestMode == SMOKE_TEST_MODE_COMPARE &&
                (smoke_test_finishScreenCompare() != 0 ||
                 smoke_test_finishAudioCompare() != 0)) {
                runtime_markSmokeTestFailed();
            } else {
                debugger.smokeTestCompleted = 1;
                debugger.smokeTestExitCode = 0;
            }
            if (debugger.smokeTestFailed) {
                break;
            } else if (debugger.smokeTestMode == SMOKE_TEST_MODE_COMPARE) {
                debug_printf("*** SMOKE TEST PASSED ***");
            } else if (debugger.smokeTestMode == SMOKE_TEST_MODE_REMAKE) {
                debug_printf("*** REMAKE SMOKE COMPLETE ***");
            }
            break;
        }
        if (ui_test_checkPlaybackComplete()) {
            break;
        }
        //  SDL_Delay(16);
    }
}

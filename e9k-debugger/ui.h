/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * Modified November 2026 by Mark Green (github.com/Bippym/engine9000-public):
 *   playback speed and step player button refresh.
 *
 * See COPYING for license details
 */

#pragma once

#include <stdint.h>

#include "e9ui.h"

void
ui_build(void);

void
ui_configureE9uiHost(void);

void
ui_updateSourceTitle(void);

void
ui_updateWindowTitle(void);

void
ui_refreshOnPause(void);

void
ui_centerSourceOnAddress(uint32_t addr);

void
ui_openSourceLocation(const char *file, int line, uint32_t fallbackAddr);

void
ui_centerCprSourceOnAddress(uint32_t addr);

void
ui_applySourcePaneElfMode(void);

void
ui_copyFramebufferToClipboard(void);

void
ui_refreshSpeedButton(void);

void
ui_refreshRecordButton(void);

void
ui_refreshHotkeyTooltips(void);

void
ui_toggleRollingSavePauseResume(void);

/* Show the current playback speed on the toolbar's speed button (after `speed` in the console). */
void
ui_refreshPlaybackSpeedButton(void);

/* Show the step player's state on its toolbar button (step_player.c). */
void
ui_refreshStepPlayerButton(void);

int
ui_runFullscreenTransition(e9ui_context_t *ctx,
                           int entering,
                           e9ui_component_t *from,
                           e9ui_component_t *to,
                           int width,
                           int height);

void
ui_setMainWindowFocused(e9ui_context_t *ctx, int focused);

int
ui_handleGlobalKeydown(e9ui_context_t *ctx, const SDL_KeyboardEvent *kev);

void
ui_shutdownHostUi(e9ui_context_t *ctx);

void
ui_prepareMainWindow(e9ui_context_t *ctx,
                     int cliOverrideWindowSize,
                     int startHidden,
                     int *wantX,
                     int *wantY,
                     int *wantW,
                     int *wantH,
                     Uint32 *winFlags);

int
ui_shouldUseVsync(e9ui_context_t *ctx);

void
ui_finalizeMainWindow(e9ui_context_t *ctx,
                      SDL_Window *window,
                      SDL_Renderer *renderer,
                      int wantW,
                      int wantH);

/* Console "layout": the dock arrangement, show/hide panels, reset, set. */
int
ui_layoutCommand(int argc, char **argv);

/* The SOURCE panel: 2 panes side by side (default) or 1 (the left one, full width). Saved by config.c. */
void
ui_setSourcePanes(int count);

int
ui_getSourcePanes(void);

int
ui_sourcePanesCommand(int argc, char **argv);

/* The same for the remote "layout" command. ui_layoutRun does one action (argv as the console's: "layout",
 * "reset" | "show|hide|float|dock <id>" | "set <text>"; none: nothing) and returns 1, or 0 with a reason in err. */
typedef struct ui_layout_panel {
    const char *id;
    const char *title;
    int hidden;
    int fixed;
    int floating;
    int tool;
    int open;
    int docked;
} ui_layout_panel_t;

int
ui_layoutRun(int argc, char **argv, char *err, size_t errLen);

/* A toolbar action by name: pause, continue, frame_step, frame_back, frame_continue, save_state, restore_state, warp,
 * audio_toggle, reset_core, restart. 0 for an unknown name. */
int
ui_runAction(const char *name);

/* The main window's dock (e9ui_dock), or NULL before the UI is built. */
e9ui_component_t *
ui_getDock(void);

int
ui_layoutText(char *out, size_t cap);

int
ui_layoutPanelCount(void);

int
ui_layoutPanel(int index, ui_layout_panel_t *out);

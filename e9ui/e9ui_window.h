/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * See COPYING for license details
 */

#pragma once

#include <limits.h>
#include <stdio.h>
#include <SDL.h>
#include <stdint.h>

#include "e9ui_types.h"

#define E9UI_WINDOW_COORD_UNSET INT_MIN

typedef enum e9ui_window_backend
{
    e9ui_window_backend_overlay = 0
} e9ui_window_backend_t;

typedef struct e9ui_window e9ui_window_t;

struct e9ui_menu;
typedef void (*e9ui_window_menu_fn)(struct e9ui_menu *menu, void *user);

typedef struct e9ui_window_state
{
    int open;
    e9ui_window_t *windowHost;
    int winHasSaved;
    int winX;
    int winY;
    int winW;
    int winH;
    int openMinWidthPx;
    int openMinHeightPx;
    int openMinWidthNoSavedSizePx;
    int openMinHeightNoSavedSizePx;
    int openCenterWhenNoSaved;
} e9ui_window_state_t;

typedef void (*e9ui_window_close_cb_t)(e9ui_window_t *window, void *user);

e9ui_window_t *
e9ui_windowCreate(e9ui_window_backend_t backend);

void
e9ui_windowDestroy(e9ui_window_t *window);

int
e9ui_windowOpen(e9ui_window_t *window,
                const char *title,
                e9ui_rect_t rect,
                e9ui_component_t *body,
                e9ui_window_close_cb_t onClose,
                void *onCloseUser,
                e9ui_context_t *ctx);

void
e9ui_windowSetMinSize(e9ui_window_t *window, int minWidthPx, int minHeightPx);

void
e9ui_windowSetCloseOnEscape(e9ui_window_t *window, int closeOnEscape);

void
e9ui_windowClose(e9ui_window_t *window);

void
e9ui_windowCloseAllOverlay(void);

int
e9ui_windowCloseTopOverlay(void);

void
e9ui_window_resetOverlayResources(void);

int
e9ui_windowIsOpen(const e9ui_window_t *window);

e9ui_rect_t
e9ui_windowGetRect(const e9ui_window_t *window);

int
e9ui_windowCaptureRectToInts(const e9ui_window_t *window,
                             const e9ui_context_t *ctx,
                             int *outX,
                             int *outY,
                             int *outW,
                             int *outH);

e9ui_rect_t
e9ui_windowRestoreRect(const e9ui_context_t *ctx,
                             e9ui_rect_t defaultRect,
                             int hasPos,
                             int hasSize,
                             int x,
                             int y,
                             int w,
                             int h);

void
e9ui_windowClampRectSize(e9ui_rect_t *rect,
                         const e9ui_context_t *ctx,
                         int minWidthPx,
                         int minHeightPx);

int
e9ui_windowHasSavedPosition(int x, int y);

int
e9ui_windowHasSavedSize(int w, int h);

int
e9ui_windowCaptureRectChanged(e9ui_window_t *window,
                              const e9ui_context_t *ctx,
                              int *hasSaved,
                              int *x,
                              int *y,
                              int *w,
                              int *h);

int
e9ui_windowCaptureRectSnapshot(const e9ui_window_t *window,
                               const e9ui_context_t *ctx,
                               int *hasSaved,
                               int *x,
                               int *y,
                               int *w,
                               int *h);

int
e9ui_windowCaptureStateRectChanged(e9ui_window_state_t *state,
                                   const e9ui_context_t *ctx);

int
e9ui_windowCaptureStateRectSnapshot(e9ui_window_state_t *state,
                                    const e9ui_context_t *ctx);

void
e9ui_windowPersistRect(FILE *file,
                       const char *prefix,
                       const e9ui_window_t *window,
                       const e9ui_context_t *ctx,
                       int *hasSaved,
                       int *x,
                       int *y,
                       int *w,
                       int *h);

void
e9ui_windowPersistStateRect(FILE *file,
                            const char *prefix,
                            e9ui_window_state_t *state,
                            const e9ui_context_t *ctx);

e9ui_rect_t
e9ui_windowResolveOpenRect(const e9ui_context_t *ctx,
                           e9ui_rect_t defaultRect,
                           int minWidthPx,
                           int minHeightPx,
                           int centerWhenNoSaved,
                           int x,
                           int y,
                           int w,
                           int h);

e9ui_rect_t
e9ui_windowResolveStateOpenRect(const e9ui_context_t *ctx,
                                e9ui_rect_t defaultRect,
                                const e9ui_window_state_t *state);

int
e9ui_windowDispatchKeydown(e9ui_component_t *root, e9ui_context_t *ctx, const e9ui_event_t *ev);

/* For hosts that show a window's body elsewhere (e9ui_dock): told when a window opens (opened 1) and before it closes
 * (0); one observer. */
typedef void (*e9ui_window_observer_t)(e9ui_window_t *window, int opened, void *user);

void
e9ui_windowSetObserver(e9ui_window_observer_t observer, void *user);

const char *
e9ui_windowGetTitle(const e9ui_window_t *window);

e9ui_component_t *
e9ui_windowGetBody(const e9ui_window_t *window);

/* How opaque the frame's background is, 1-255 (255, the default: opaque), within area (screen pixels; NULL:
 * the whole frame; opaque elsewhere). The title bar stays opaque; a body that wants to be see-through fills
 * its own background the same way (e9ui_windowFillSeeThrough). */
void
e9ui_windowSetBackgroundAlpha(e9ui_window_t *window, int alpha, const SDL_Rect *area);

/* The window's own options for the right-click menu (e9ui_menu): fn adds them when the menu opens over the window,
 * floating or docked. e9ui_windowFillMenu runs it (0: the window has none). */
void
e9ui_windowSetMenuFiller(e9ui_window_t *window, e9ui_window_menu_fn fn, void *user);

int
e9ui_windowFillMenu(e9ui_window_t *window, struct e9ui_menu *menu);

/* Fill rect with color, with alpha inside area (NULL: all of rect) and color's own alpha around it.
 * The caller sets the blend mode. */
void
e9ui_windowFillSeeThrough(SDL_Renderer *renderer, SDL_Rect rect, SDL_Color color, Uint8 alpha, const SDL_Rect *area);

/* Hide the window itself (its body is shown elsewhere) or show it again. */
void
e9ui_windowSetHidden(e9ui_window_t *window, int hidden);

/* The top open (not hidden) overlay window under (x, y), or NULL. */
e9ui_window_t *
e9ui_windowAt(int x, int y);

/* Draw it above the other overlay windows. */
void
e9ui_windowRaise(e9ui_window_t *window);

/* Move it back inside the main window if it is (partly) outside, and raise it. */
void
e9ui_windowBringOnScreen(e9ui_window_t *window, e9ui_context_t *ctx);

/* Close as its close button does (the owner's close callback runs). */
void
e9ui_windowRequestClose(e9ui_window_t *window);

/* The interface scale (e9ui_theme_setLayoutScale) changed: open floating windows grow or shrink with it. */
void
e9ui_windowRescaleAll(const e9ui_context_t *ctx, float oldScale, float newScale);

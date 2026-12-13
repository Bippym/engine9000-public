/*
 * A pop-up menu like any app's: items, separators, headers, ticks, greyed-out items and submenus that open on hover;
 * arrow keys, Enter and Esc; a click elsewhere closes it. One menu is open at a time; it draws above everything.
 *
 * Right-click anywhere: e9ui_menu_setContextProvider() names a function that fills the menu for a point. A right
 * click that no component claims (e9ui_menu_claimRightClick, for components with their own right-click use) opens it.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include "e9ui_context.h"

typedef struct e9ui_menu e9ui_menu_t;

typedef void (*e9ui_menu_fn)(void *user, int arg);

/* Item flags */
#define E9UI_MENU_DISABLED 0x1   /* greyed out, cannot be picked */
#define E9UI_MENU_CHECKED  0x2   /* a tick before the label */

e9ui_menu_t *
e9ui_menu_create(void);

/* Frees the menu and its submenus (a menu given to e9ui_menu_popup is freed when it closes). */
void
e9ui_menu_destroy(e9ui_menu_t *menu);

/* An item: fn(user, arg) runs when it is picked (after the menu closed). hint: grey text at the right (NULL: none). */
void
e9ui_menu_addItem(e9ui_menu_t *menu, const char *label, const char *hint, int flags, e9ui_menu_fn fn, void *user,
                  int arg);

/* An item whose fn gets a copy of `text` as user (a console line, say); the copy stays valid while fn runs. */
void
e9ui_menu_addItemText(e9ui_menu_t *menu, const char *label, const char *hint, int flags, e9ui_menu_fn fn,
                      const char *text);

/* A submenu item; returns the submenu to fill (NULL when the menu is full). */
e9ui_menu_t *
e9ui_menu_addSubmenu(e9ui_menu_t *menu, const char *label, const char *hint, int flags);

void
e9ui_menu_addSeparator(e9ui_menu_t *menu);

/* A grey title line that cannot be picked. */
void
e9ui_menu_addHeader(e9ui_menu_t *menu, const char *label);

int
e9ui_menu_itemCount(const e9ui_menu_t *menu);

/* Item i: its label, hint, flags and submenu (any pointer may be NULL); 0 past the end. Separators have an empty label
 * and E9UI_MENU_DISABLED; headers have E9UI_MENU_DISABLED and no action. */
int
e9ui_menu_itemInfo(const e9ui_menu_t *menu, int i, const char **label, const char **hint, int *flags,
                   e9ui_menu_t **sub, int *separator);

/* Run item i's action (not for submenus or disabled items); 0 if it has none. */
int
e9ui_menu_runItem(e9ui_menu_t *menu, int i);

/* Open the menu at (x, y) (screen pixels); the menu now belongs to e9ui_menu and is freed when it closes. */
void
e9ui_menu_popup(e9ui_menu_t *menu, e9ui_context_t *ctx, int x, int y);

void
e9ui_menu_close(void);

int
e9ui_menu_isOpen(void);

/* --- right-click anywhere --- */

typedef void (*e9ui_menu_context_fn)(e9ui_menu_t *menu, e9ui_context_t *ctx, int x, int y);

void
e9ui_menu_setContextProvider(e9ui_menu_context_fn fn);

int
e9ui_menu_hasContextProvider(void);

/* Fill a menu for (x, y) from the provider (for tools that list it without opening it); 0 when there is none. */
int
e9ui_menu_buildContext(e9ui_menu_t *menu, e9ui_context_t *ctx, int x, int y);

/* A component that uses this right click for itself calls this while handling the button press. */
void
e9ui_menu_claimRightClick(void);

/* --- hooks for e9ui.c --- */

/* All events while a menu is open (returns 1: taken). */
int
e9ui_menu_handleEvent(e9ui_context_t *ctx, const SDL_Event *ev);

/* Around the scene's handling of a right button press: opens the context menu if nothing claimed it. */
void
e9ui_menu_rightClickBegin(void);

void
e9ui_menu_rightClickEnd(e9ui_context_t *ctx, int x, int y);

/* Draw the open menu (last, above everything). */
void
e9ui_menu_render(e9ui_context_t *ctx);

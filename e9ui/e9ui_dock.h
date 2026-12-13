/*
 * A dock area: panels arranged in a tree of splits (side by side or stacked, any number of children, each with a
 * share of the space and a draggable grip between them) and tab groups (panels sharing one place, a tab strip
 * above them when there are two or more). The arrangement is a short text that is saved with the layout, one per
 * layout key (one per emulated system, say), so it survives restarts.
 *
 * Layout text:  node := H(share:node,share:node,...)   side by side, shares in thousandths
 *                     | V(share:node,...)              stacked top to bottom
 *                     | T<active>(id,id,...)           tab group, <active> the shown tab's index
 *                     | id                             a single panel
 *        layout := node [ /id,id,... ] [ |id:x,y,w,h ]...   after /: hidden panels; after |: floating ones and
 *                                                         their windows (pixels)
 * Example: H(700:V(200:reg,800:emu),300:T0(stk,mem))/brk
 * Unknown ids are dropped; panels the text leaves out join the last tab group; a fixed panel cannot be hidden.
 *
 * Moving: drag a panel's titlebar (a box's) or tab onto another panel (near an edge: beside it; the middle or its
 * tab strip: into its tab group) or onto an edge of the dock. Right-click a titlebar or tab: float or dock it, hide
 * it, show hidden panels, reset the layout. A floating panel is in an overlay window; drag its own titlebar over the
 * dock to dock it; closing its window hides it.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#pragma once

#include <stddef.h>

#include "e9ui_component.h"

e9ui_component_t *
e9ui_dock_make(void);

/* Add a panel (a component the dock now owns). id: short, [a-z0-9_]; title: its tab text; fixed: it must stay in
 * the layout (the emulator view). Returns 0 when the dock is full or the id is taken. */
int
e9ui_dock_addPanel(e9ui_component_t *dock, const char *id, const char *title, e9ui_component_t *panel, int fixed);

/* The layout used when none is saved for the key, and by e9ui_dock_resetLayout. Applies it now. */
void
e9ui_dock_setDefaultLayout(e9ui_component_t *dock, const char *layout);

/* Which saved layout this dock uses (e.g. the system: "amiga"). Set before the saved layouts are loaded. */
void
e9ui_dock_setLayoutKey(e9ui_component_t *dock, const char *key);

/* Replace the arrangement; 0 if the text does not parse or leaves out a fixed panel (nothing changes). */
int
e9ui_dock_setLayout(e9ui_component_t *dock, const char *layout);

/* The current arrangement as layout text; 0 if it does not fit in cap. */
int
e9ui_dock_getLayout(e9ui_component_t *dock, char *out, size_t cap);

void
e9ui_dock_resetLayout(e9ui_component_t *dock);

void
e9ui_dock_resetCursors(void);

/* Show (bring its tab to the front) or hide a panel; 0 for an unknown id or hiding a fixed panel. */
int
e9ui_dock_showPanel(e9ui_component_t *dock, const char *id, int show);

/* Float a panel in its own overlay window, or dock it again (into the last tab group); 0 for an unknown id or a
 * fixed panel. */
int
e9ui_dock_floatPanel(e9ui_component_t *dock, const char *id, int floating);

int
e9ui_dock_panelCount(e9ui_component_t *dock);

int
e9ui_dock_panelInfo(e9ui_component_t *dock, int index, const char **id, const char **title, int *hidden, int *fixed);

/* More about panel `index`: floating in its own window; a tool window's panel; open (a tool window that is open,
 * not a placeholder; always 1 for other panels); docked (in the tree). Any pointer may be NULL. */
int
e9ui_dock_panelState(e9ui_component_t *dock, int index, int *floating, int *tool, int *open, int *docked);

/* Extra item on a panel's right-click menu: label(id) returns its text, or NULL for none; action(id) runs it. */
typedef const char *(*e9ui_dock_menu_extra_label_fn)(const char *panelId);
typedef void (*e9ui_dock_menu_extra_action_fn)(const char *panelId);

void
e9ui_dock_setMenuExtra(e9ui_dock_menu_extra_label_fn label, e9ui_dock_menu_extra_action_fn action);

/* For an app's own right-click menu (e9ui_menu; when one is set the dock opens none of its own). */

/* The panel under (x, y): a floating panel or tool window on top, a tab, or a group's front panel; -1: none. */
int
e9ui_dock_panelAt(e9ui_component_t *dock, int x, int y);

/* The extra item's label for a panel (NULL: none), and running it. */
const char *
e9ui_dock_menuExtraFor(const char *panelId);

/* A tool window panel's open window (docked or not); NULL for other panels or a closed one. */
struct e9ui_window *
e9ui_dock_panelWindow(e9ui_component_t *dock, int index);

void
e9ui_dock_runMenuExtra(const char *panelId);

/* Show a panel where it is: a floating one or tool window raised and brought back on screen, a docked or hidden
 * one shown with its tab in front. 0 for an unknown id. */
int
e9ui_dock_locatePanel(e9ui_component_t *dock, e9ui_context_t *ctx, const char *id);

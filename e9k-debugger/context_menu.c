/*
 * The right-click menu (e9ui_menu): what is under the mouse (a panel or tool window: dock, float, hide, close), a View
 * submenu with every panel and tool window and where it is, Reset layout, then Settings, Core Options and Help.
 * Console `menu [x y]` lists it for a point, `menu run <x> <y> <path>` picks an item by its labels ("View/Stack/Hide").
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "context_menu.h"
#include "core_options.h"
#include "debug.h"
#include "console_cmd.h"
#include "debugger.h"
#include "e9ui_button.h"
#include "emu.h"
#include "hotkeys.h"
#include "runtime.h"
#include "e9ui.h"
#include "e9ui_dock.h"
#include "e9ui_menu.h"
#include "help.h"
#include "settings.h"
#include "ui.h"
#include "video_record.h"
#include "video_record_ui.h"

enum {
    CONTEXT_MENU_SHOW = 1,
    CONTEXT_MENU_HIDE,
    CONTEXT_MENU_FLOAT,
    CONTEXT_MENU_DOCK,
    CONTEXT_MENU_LOCATE,
    CONTEXT_MENU_EXTRA
};

/* The panel an item acts on is its index in the dock; the action is the item's user pointer. */
static void
context_menu_panelAction(void *user, int index)
{
    e9ui_component_t *dock = ui_getDock();
    ui_layout_panel_t p;
    if (!dock || !ui_layoutPanel(index, &p) || !p.id) {
        return;
    }
    switch ((int)(intptr_t)user) {
    case CONTEXT_MENU_SHOW:
        e9ui_dock_showPanel(dock, p.id, 1);
        break;
    case CONTEXT_MENU_HIDE:
        e9ui_dock_showPanel(dock, p.id, 0);   /* a tool window: closes it */
        break;
    case CONTEXT_MENU_FLOAT:
        e9ui_dock_floatPanel(dock, p.id, 1);
        break;
    case CONTEXT_MENU_DOCK:
        e9ui_dock_floatPanel(dock, p.id, 0);
        break;
    case CONTEXT_MENU_LOCATE:
        e9ui_dock_locatePanel(dock, &e9ui->ctx, p.id);
        break;
    case CONTEXT_MENU_EXTRA:
        e9ui_dock_runMenuExtra(p.id);
        break;
    default:
        break;
    }
}

/* --- the emulator picture ------------------------------------------------------------------------------------- */

#define CONTEXT_MENU_MAX_TOOLS 32

static void
context_menu_tool(void *user, int index)
{
    (void)user;
    e9ui_component_t *buttons[CONTEXT_MENU_MAX_TOOLS];
    int n = emu_listOverlayButtons(buttons, CONTEXT_MENU_MAX_TOOLS);
    if (index >= 0 && index < n) {
        e9ui_button_click(buttons[index], &e9ui->ctx);
    }
}

static void
context_menu_action(void *user, int arg)
{
    (void)arg;
    ui_runAction((const char *)user);
}

static void
context_menu_videoRecord(void *user, int arg)
{
    (void)user;
    (void)arg;
    video_record_ui_toggle();
}

static void
context_menu_screenshot(void *user, int arg)
{
    (void)user;
    (void)arg;
    ui_copyFramebufferToClipboard();
}

static void
context_menu_captureMouse(void *user, int arg)
{
    (void)user;
    (void)arg;
    emu_mouseCaptureStart(&e9ui->ctx);
}

static void
context_menu_fullscreen(void *user, int arg)
{
    (void)user;
    (void)arg;
    hotkeys_toggleFullscreen();
}

static const double context_menu_speeds[] = { 0.1, 0.25, 0.5, 1.0, 2.0, 4.0 };

static void
context_menu_speed(void *user, int index)
{
    (void)user;
    if (index >= 0 && index < (int)(sizeof(context_menu_speeds) / sizeof(context_menu_speeds[0]))) {
        runtime_setPlaybackSpeed(context_menu_speeds[index]);
        ui_refreshPlaybackSpeedButton();
    }
}

/* The key bound to a hotkey action, as the settings show it ("" when none). */
static const char *
context_menu_key(const char *action, char *buf, size_t cap)
{
    buf[0] = '\0';
    if (!hotkeys_formatActionBindingDisplay(action, buf, cap)) {
        buf[0] = '\0';
    }
    return buf;
}

static void
context_menu_addAction(e9ui_menu_t *m, const char *label, const char *action, int flags)
{
    char key[40];
    e9ui_menu_addItem(m, label, context_menu_key(action, key, sizeof(key)), flags, context_menu_action, (void *)action, 0);
}

/* The picture's own items: its tool buttons, running, states, screenshot, mouse, full screen, speed. */
static void
context_menu_addPicture(e9ui_menu_t *menu)
{
    char key[40];
    e9ui_menu_t *tools = e9ui_menu_addSubmenu(menu, "Tools", NULL, 0);
    e9ui_component_t *buttons[CONTEXT_MENU_MAX_TOOLS];
    int n = emu_listOverlayButtons(buttons, CONTEXT_MENU_MAX_TOOLS);
    for (int i = 0; i < n && tools; i++) {
        const char *label = e9ui_button_getLabel(buttons[i]);
        if (!label || !label[0]) {
            continue;
        }
        if (strcmp(label, "-") == 0) {
            label = "Zoom out";
        } else if (strcmp(label, "+") == 0) {
            label = "Zoom in";
        }
        e9ui_menu_addItem(tools, label, NULL, buttons[i]->disabled ? E9UI_MENU_DISABLED : 0, context_menu_tool, NULL, i);
    }
    int running = *machine_getRunningState(debugger.machine);
    if (running) {
        context_menu_addAction(menu, "Pause", "pause", 0);
    } else {
        context_menu_addAction(menu, "Run", "continue", 0);
    }
    context_menu_addAction(menu, "Frame step", "frame_step", 0);
    context_menu_addAction(menu, "Frame back", "frame_back", 0);
    if (debugger.frameStepMode) {
        context_menu_addAction(menu, "Leave frame stepping", "frame_continue", 0);
    }
    e9ui_menu_addSeparator(menu);
    context_menu_addAction(menu, "Save state", "save_state", 0);
    context_menu_addAction(menu, "Restore state", "restore_state", debugger.hasStateSnapshot ? 0 : E9UI_MENU_DISABLED);
    e9ui_menu_addItem(menu, "Screenshot to clipboard", context_menu_key("screenshot", key, sizeof(key)), 0,
                      context_menu_screenshot, NULL, 0);
    int recordingVideo = video_record_isActive();
    e9ui_menu_addItem(menu, recordingVideo ? "Stop recording video" : "Record video",
                      context_menu_key("video_record", key, sizeof(key)), recordingVideo ? E9UI_MENU_CHECKED : 0,
                      context_menu_videoRecord, NULL, 0);
    e9ui_menu_addSeparator(menu);
    if (emu_mouseCaptureSupported()) {
        e9ui_menu_addItem(menu, "Capture mouse", context_menu_key("mouse_release", key, sizeof(key)), 0,
                          context_menu_captureMouse, NULL, 0);
    }
    e9ui_menu_addItem(menu, "Full screen", context_menu_key("fullscreen", key, sizeof(key)),
                      e9ui->fullscreen ? E9UI_MENU_CHECKED : 0, context_menu_fullscreen, NULL, 0);
    e9ui_menu_t *speed = e9ui_menu_addSubmenu(menu, "Speed", NULL, 0);
    double now = runtime_getPlaybackSpeed();
    for (int i = 0; speed && i < (int)(sizeof(context_menu_speeds) / sizeof(context_menu_speeds[0])); i++) {
        char label[16];
        snprintf(label, sizeof(label), "%gx", context_menu_speeds[i]);
        int on = context_menu_speeds[i] > now - 0.001 && context_menu_speeds[i] < now + 0.001;
        e9ui_menu_addItem(speed, label, i == 3 ? "real time" : "muted", on ? E9UI_MENU_CHECKED : 0,
                          context_menu_speed, NULL, i);
    }
    if (speed) {
        e9ui_menu_addSeparator(speed);
        e9ui_menu_addItem(speed, "Warp", context_menu_key("warp", key, sizeof(key)),
                          debugger.speedMultiplier != 1 ? E9UI_MENU_CHECKED : 0, context_menu_action, (void *)"warp", 0);
    }
    e9ui_menu_addItem(menu, "Sound", context_menu_key("audio_toggle", key, sizeof(key)),
                      debugger_getAudioEnabled() ? E9UI_MENU_CHECKED : 0, context_menu_action, (void *)"audio_toggle", 0);
}

static void
context_menu_reset(void *user, int arg)
{
    (void)user;
    (void)arg;
    e9ui_component_t *dock = ui_getDock();
    if (dock) {
        e9ui_dock_resetLayout(dock);
    }
}

static void
context_menu_settings(void *user, int arg)
{
    (void)user;
    (void)arg;
    settings_uiOpen(&e9ui->ctx, NULL);
}

static void
context_menu_coreOptions(void *user, int arg)
{
    (void)user;
    (void)arg;
    core_options_uiOpen(&e9ui->ctx, NULL);
}

static void
context_menu_help(void *user, int arg)
{
    (void)user;
    (void)arg;
    help_showModal(&e9ui->ctx);
}

/* Where a panel is, in a word: docked, floating, hidden, window (a tool window on its own), closed. */
static const char *
context_menu_where(const ui_layout_panel_t *p)
{
    if (p->tool) {
        return !p->open ? "closed" : (p->docked ? "docked" : "window");
    }
    return p->hidden ? "hidden" : (p->floating ? "floating" : "docked");
}

#define CONTEXT_MENU_ACT(a) ((void *)(intptr_t)(a))

static void
context_menu_runLine(void *user, int arg)
{
    (void)arg;
    if (user) {
        console_cmd_sendLine((const char *)user);
    }
}

void
context_menu_addCommand(e9ui_menu_t *menu, const char *label, const char *hint, int flags, const char *line)
{
    e9ui_menu_addItemText(menu, label, hint, flags, context_menu_runLine, line);
}

/* A tool window's own options (e9ui_windowSetMenuFiller), then a separator; 0 when it has none. */
static int
context_menu_addWindowOptions(e9ui_menu_t *m, int index)
{
    e9ui_component_t *dock = ui_getDock();
    e9ui_window_t *w = dock ? e9ui_dock_panelWindow(dock, index) : NULL;
    int before = e9ui_menu_itemCount(m);
    if (!w || !e9ui_windowFillMenu(w, m) || e9ui_menu_itemCount(m) == before) {
        return 0;
    }
    e9ui_menu_addSeparator(m);
    return 1;
}

/* The actions for one panel, into `m`. */
static void
context_menu_addPanelActions(e9ui_menu_t *m, int index, const ui_layout_panel_t *p, int withLocate)
{
    const char *where = context_menu_where(p);
    int fixed = p->fixed;
    if (withLocate) {
        e9ui_menu_addItem(m, "Locate", NULL, (p->tool && !p->open) ? E9UI_MENU_DISABLED : 0, context_menu_panelAction,
                          CONTEXT_MENU_ACT(CONTEXT_MENU_LOCATE), index);
    }
    if (p->tool) {
        if (!p->open) {
            e9ui_menu_addItem(m, "Open it from its button or command", NULL, E9UI_MENU_DISABLED, NULL, NULL, 0);
            return;
        }
        if (p->docked) {
            e9ui_menu_addItem(m, "Undock (own window)", NULL, 0, context_menu_panelAction,
                              CONTEXT_MENU_ACT(CONTEXT_MENU_FLOAT), index);
        } else {
            e9ui_menu_addItem(m, "Dock", NULL, 0, context_menu_panelAction, CONTEXT_MENU_ACT(CONTEXT_MENU_DOCK), index);
        }
        e9ui_menu_addItem(m, "Close", NULL, 0, context_menu_panelAction, CONTEXT_MENU_ACT(CONTEXT_MENU_HIDE), index);
    } else {
        int hidden = strcmp(where, "hidden") == 0;
        int floating = strcmp(where, "floating") == 0;
        e9ui_menu_addItem(m, "Docked", NULL, (!hidden && !floating ? E9UI_MENU_CHECKED : 0) | (fixed ? E9UI_MENU_DISABLED : 0),
                          context_menu_panelAction, CONTEXT_MENU_ACT(hidden ? CONTEXT_MENU_SHOW : CONTEXT_MENU_DOCK), index);
        e9ui_menu_addItem(m, "Floating", NULL, (floating ? E9UI_MENU_CHECKED : 0) | (fixed ? E9UI_MENU_DISABLED : 0),
                          context_menu_panelAction, CONTEXT_MENU_ACT(CONTEXT_MENU_FLOAT), index);
        e9ui_menu_addItem(m, hidden ? "Show" : "Hide", NULL, fixed ? E9UI_MENU_DISABLED : 0, context_menu_panelAction,
                          CONTEXT_MENU_ACT(hidden ? CONTEXT_MENU_SHOW : CONTEXT_MENU_HIDE), index);
    }
    const char *extra = e9ui_dock_menuExtraFor(p->id);
    if (extra && extra[0]) {
        e9ui_menu_addSeparator(m);
        e9ui_menu_addItem(m, extra, NULL, 0, context_menu_panelAction, CONTEXT_MENU_ACT(CONTEXT_MENU_EXTRA), index);
    }
}

static void
context_menu_build(e9ui_menu_t *menu, e9ui_context_t *ctx, int x, int y)
{
    (void)ctx;
    e9ui_component_t *dock = ui_getDock();
    int n = ui_layoutPanelCount();
    /* what is under the mouse */
    int under = dock ? e9ui_dock_panelAt(dock, x, y) : -1;
    ui_layout_panel_t p;
    if (under >= 0 && ui_layoutPanel(under, &p) && p.title) {
        e9ui_menu_addHeader(menu, p.title);
        if (p.id && strcmp(p.id, "emu") == 0) {
            context_menu_addPicture(menu);   /* the emulator: its tools and controls (it cannot move) */
        } else {
            context_menu_addWindowOptions(menu, under);   /* a tool window's own options first */
            context_menu_addPanelActions(menu, under, &p, 0);
        }
        e9ui_menu_addSeparator(menu);
    }
    /* View: every panel and tool window */
    e9ui_menu_t *view = e9ui_menu_addSubmenu(menu, "View", NULL, 0);
    for (int pass = 0; pass < 2 && view; pass++) {
        if (pass == 1) {
            e9ui_menu_addSeparator(view);
        }
        for (int i = 0; i < n; i++) {
            if (!ui_layoutPanel(i, &p) || !p.title || p.tool != pass) {
                continue;   /* panels, then tool windows */
            }
            e9ui_menu_t *sub = e9ui_menu_addSubmenu(view, p.title, context_menu_where(&p), 0);
            if (sub && p.tool) {
                context_menu_addWindowOptions(sub, i);
            }
            if (sub) {
                context_menu_addPanelActions(sub, i, &p, 1);
            }
        }
    }
    if (view) {
        e9ui_menu_addSeparator(view);
        e9ui_menu_addItem(view, "Reset layout", NULL, 0, context_menu_reset, NULL, 0);
    }
    e9ui_menu_addSeparator(menu);
    e9ui_menu_addItem(menu, "Settings...", NULL, 0, context_menu_settings, NULL, 0);
    e9ui_menu_addItem(menu, "Core Options...", NULL, 0, context_menu_coreOptions, NULL, 0);
    e9ui_menu_addItem(menu, "Help", "F1", 0, context_menu_help, NULL, 0);
}

void
context_menu_init(void)
{
    e9ui_menu_setContextProvider(context_menu_build);
}

/* --- console --------------------------------------------------------------------------------------------------- */

static void
context_menu_print(e9ui_menu_t *m, int depth)
{
    for (int i = 0; i < e9ui_menu_itemCount(m); i++) {
        const char *label = NULL;
        const char *hint = NULL;
        int flags = 0;
        int sep = 0;
        e9ui_menu_t *sub = NULL;
        e9ui_menu_itemInfo(m, i, &label, &hint, &flags, &sub, &sep);
        if (sep) {
            debug_printf("%*s---", depth * 2, "");
            continue;
        }
        debug_printf("%*s%s%s%s%s%s%s", depth * 2, "", (flags & E9UI_MENU_CHECKED) ? "[x] " : "", label,
                     hint && hint[0] ? "  (" : "", hint && hint[0] ? hint : "", hint && hint[0] ? ")" : "",
                     sub ? " >" : ((flags & E9UI_MENU_DISABLED) ? "  -" : ""));
        if (sub) {
            context_menu_print(sub, depth + 1);
        }
    }
}

/* Follow "A/B/C" through the menu and run the item; 0 with a message when a part is missing. */
static int
context_menu_runPath(e9ui_menu_t *m, const char *path)
{
    char part[96];
    const char *slash = strchr(path, '/');
    size_t len = slash ? (size_t)(slash - path) : strlen(path);
    if (len >= sizeof(part)) {
        len = sizeof(part) - 1;
    }
    memcpy(part, path, len);
    part[len] = '\0';
    for (int i = 0; i < e9ui_menu_itemCount(m); i++) {
        const char *label = NULL;
        e9ui_menu_t *sub = NULL;
        e9ui_menu_itemInfo(m, i, &label, NULL, NULL, &sub, NULL);
        if (!label || strcasecmp(label, part) != 0) {
            continue;
        }
        if (slash) {
            if (sub) {
                return context_menu_runPath(sub, slash + 1);
            }
            continue;
        }
        if (e9ui_menu_runItem(m, i)) {
            return 1;
        }
        debug_error("menu: '%s' cannot be picked (a submenu, or greyed out)", part);
        return 0;
    }
    debug_error("menu: no item '%s'", part);
    return 0;
}

void
context_menu_openAt(int x, int y)
{
    e9ui_menu_t *m = e9ui_menu_create();
    if (m) {
        context_menu_build(m, &e9ui->ctx, x, y);
        e9ui_menu_popup(m, &e9ui->ctx, x, y);
    }
}

int
context_menu_command(int argc, char **argv)
{
    int run = argc >= 2 && strcmp(argv[1], "run") == 0;
    int a = run ? 2 : 1;
    int x = -1;
    int y = -1;
    if (argc >= a + 2) {
        x = atoi(argv[a]);
        y = atoi(argv[a + 1]);
    }
    if (run && argc < 5) {
        debug_error("usage: menu [x y] | menu run <x> <y> <Item/Sub item/...>");
        return 0;
    }
    e9ui_menu_t *m = e9ui_menu_create();
    if (!m) {
        return 0;
    }
    context_menu_build(m, &e9ui->ctx, x, y);
    int ok = 1;
    if (run) {
        char path[256] = "";
        for (int i = 4; i < argc; i++) {   /* labels with spaces arrive as several words */
            if (i > 4) {
                strncat(path, " ", sizeof(path) - strlen(path) - 1);
            }
            strncat(path, argv[i], sizeof(path) - strlen(path) - 1);
        }
        ok = context_menu_runPath(m, path);
        if (ok) {
            debug_printf("menu: ran %s", path);
        }
    } else {
        debug_printf("menu at %d,%d:", x, y);
        context_menu_print(m, 1);
    }
    e9ui_menu_destroy(m);
    return ok;
}

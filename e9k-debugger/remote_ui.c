/*
 * Remote control in the GUI (see remote_ui.h).
 *
 * Off on first use. Turning it on asks for the port (9000 unless changed) and remembers both, so
 * the next start turns it on again and pops up a reminder. While it is on the button glows red.
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "remote_ui.h"

#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "debugger.h"
#include "e9ui_box.h"
#include "e9ui_button.h"
#include "e9ui_center.h"
#include "e9ui_flow.h"
#include "e9ui_labeled_textbox.h"
#include "e9ui_modal.h"
#include "e9ui_overlay.h"
#include "e9ui_stack.h"
#include "e9ui_text.h"
#include "e9ui_textbox.h"
#include "e9ui_vspacer.h"
#include "smoke_test.h"
#include "ui_test.h"

#define REMOTE_UI_DEFAULT_PORT 9000

static struct {
    int enabled;                 /* the user's choice, saved: start it again next time */
    int port;                    /* saved; 0 = the default */
    e9ui_component_t *button;
    e9ui_component_t *modal;     /* the port dialog or the reminder */
    e9ui_component_t *portBox;
    char tooltip[160];
} remote_ui;

static int
remote_ui_savedPort(void)
{
    return (remote_ui.port > 0 && remote_ui.port <= 65535) ? remote_ui.port : REMOTE_UI_DEFAULT_PORT;
}

static void
remote_ui_applyState(e9ui_component_t *btn);

static e9ui_component_t *
remote_ui_validButton(void)
{
    if (!remote_ui.button || !e9ui || !e9ui->toolbar) {
        remote_ui.button = NULL;
        return NULL;
    }
    for (list_t *ptr = e9ui->toolbar->children; ptr; ptr = ptr->next) {
        e9ui_component_child_t *container = (e9ui_component_child_t *)ptr->data;
        if (container && container->component == remote_ui.button) {
            return remote_ui.button;
        }
    }
    remote_ui.button = NULL;
    return NULL;
}

void
remote_ui_refresh(void)
{
    remote_ui_applyState(remote_ui_validButton());
}

static void
remote_ui_applyState(e9ui_component_t *btn)
{
    if (!btn) {
        return;
    }
    if (remote_isActive()) {
        e9ui_button_setTheme(btn, e9ui_theme_button_preset_red());
        e9ui_button_setGlowPulse(btn, 1);
        snprintf(remote_ui.tooltip, sizeof(remote_ui.tooltip),
                 "Remote control ON: listening on 127.0.0.1:%d. Click to turn it off.", remote_getPort());
    } else {
        e9ui_button_clearTheme(btn);
        e9ui_button_setGlowPulse(btn, 0);
        snprintf(remote_ui.tooltip, sizeof(remote_ui.tooltip),
                 "Remote control off. Click to let e9k-ctl and the e9k MCP server control this debugger.");
    }
    e9ui_setTooltip(btn, remote_ui.tooltip);
}

static void
remote_ui_closeModal(void)
{
    e9ui_component_t *modal = remote_ui.modal;
    remote_ui.modal = NULL;
    remote_ui.portBox = NULL;
    if (!modal) {
        return;
    }
    e9ui_modal_setCloseCallback(modal, NULL, NULL);
    e9ui_setHidden(modal, 1);
    if (e9ui && !e9ui->pendingRemove) {
        e9ui->pendingRemove = modal;
    }
}

static void
remote_ui_modalClosed(e9ui_component_t *modal, void *user)
{
    (void)modal;
    (void)user;
    remote_ui.modal = NULL;
    remote_ui.portBox = NULL;
}

static int
remote_ui_start(int port)
{
    if (!remote_init(port)) {
        char msg[96];
        snprintf(msg, sizeof(msg), "REMOTE: PORT %d IS IN USE", port);
        e9ui_showTransientMessage(msg);
        remote_ui_refresh();
        return 0;
    }
    remote_ui_refresh();
    return 1;
}

static void
remote_ui_stop(void)
{
    remote_shutdown();
    remote_ui.enabled = 0;
    config_saveConfig();
    remote_ui_refresh();
    e9ui_showTransientMessage("REMOTE CONTROL OFF");
}

/* A modal with lines of text, an optional port box and two buttons. */
static void
remote_ui_showModal(const char *title, const char *const *lines, int withPort,
                    const char *okLabel, e9ui_button_cb okCb, const char *otherLabel, e9ui_button_cb otherCb)
{
    e9ui_context_t *ctx = &e9ui->ctx;
    if (remote_ui.modal || !ctx->renderer) {
        return;
    }
    int modalW = e9ui_scale_px(ctx, 560);
    int modalH = e9ui_scale_px(ctx, withPort ? 230 : 200);
    int x = (ctx->winW - modalW) / 2;
    int y = (ctx->winH - modalH) / 2;
    e9ui_rect_t rect = { x > 0 ? x : 0, y > 0 ? y : 0, modalW, modalH };
    remote_ui.modal = e9ui_modal_show(ctx, title, rect, remote_ui_modalClosed, NULL);
    if (!remote_ui.modal) {
        return;
    }
    e9ui_component_t *message = e9ui_stack_makeVertical();
    for (size_t i = 0; lines[i]; ++i) {
        e9ui_stack_addFixed(message, e9ui_text_make(lines[i]));
    }
    if (withPort) {
        char text[16];
        snprintf(text, sizeof(text), "%d", remote_ui_savedPort());
        remote_ui.portBox = e9ui_labeled_textbox_make("Port", 60, 180, NULL, NULL);
        if (remote_ui.portBox) {
            e9ui_labeled_textbox_setText(remote_ui.portBox, text);
            e9ui_component_t *tb = e9ui_labeled_textbox_getTextbox(remote_ui.portBox);
            if (tb) {
                e9ui_textbox_setNumericOnly(tb, 1);
            }
            e9ui_stack_addFixed(message, e9ui_vspacer_make(10));
            e9ui_stack_addFixed(message, remote_ui.portBox);
        }
    }
    e9ui_component_t *contentBox = e9ui_box_make(message);
    e9ui_box_setPadding(contentBox, 16);
    e9ui_component_t *center = e9ui_center_make(contentBox);
    e9ui_center_setSize(center, 520, withPort ? 130 : 100);

    e9ui_component_t *footer = e9ui_flow_make();
    e9ui_flow_setPadding(footer, 0);
    e9ui_flow_setSpacing(footer, 8);
    e9ui_flow_setWrap(footer, 0);
    e9ui_component_t *ok = e9ui_button_make(okLabel, okCb, NULL);
    e9ui_button_setTheme(ok, e9ui_theme_button_preset_green());
    e9ui_flow_add(footer, ok);
    e9ui_component_t *other = e9ui_button_make(otherLabel, otherCb, NULL);
    e9ui_button_setTheme(other, e9ui_theme_button_preset_red());
    e9ui_flow_add(footer, other);

    e9ui_component_t *overlay = e9ui_overlay_make(center, footer);
    e9ui_overlay_setAnchor(overlay, e9ui_anchor_bottom_right);
    e9ui_overlay_setMargin(overlay, 12);
    e9ui_modal_setBodyChild(remote_ui.modal, overlay, ctx);
}

/* ---- the port dialog (turning it on) ---- */

static void
remote_ui_dialogStart(e9ui_context_t *ctx, void *user)
{
    (void)ctx;
    (void)user;
    int port = remote_ui_savedPort();
    if (remote_ui.portBox) {
        const char *text = e9ui_labeled_textbox_getText(remote_ui.portBox);
        int value = text ? atoi(text) : 0;
        if (value <= 0 || value > 65535) {
            e9ui_showTransientMessage("REMOTE: PORT MUST BE 1-65535");
            return;
        }
        port = value;
    }
    remote_ui.port = port;
    if (remote_ui_start(port)) {
        remote_ui.enabled = 1;
        char msg[64];
        snprintf(msg, sizeof(msg), "REMOTE CONTROL ON (PORT %d)", port);
        e9ui_showTransientMessage(msg);
    }
    config_saveConfig();   /* the port is kept even if it was in use */
    remote_ui_closeModal();
}

static void
remote_ui_dialogCancel(e9ui_context_t *ctx, void *user)
{
    (void)ctx;
    (void)user;
    remote_ui_closeModal();
}

static void
remote_ui_showPortDialog(void)
{
    static const char *const lines[] = {
        "Lets programs on this computer (e9k-ctl, the e9k MCP server)",
        "control this debugger over 127.0.0.1. It stays on, also after",
        "a restart, until you turn it off.",
        NULL
    };
    remote_ui_showModal("Remote control", lines, 1, "Start", remote_ui_dialogStart, "Cancel", remote_ui_dialogCancel);
}

/* ---- the reminder (on at start-up) ---- */

static void
remote_ui_reminderOk(e9ui_context_t *ctx, void *user)
{
    (void)ctx;
    (void)user;
    remote_ui_closeModal();
}

static void
remote_ui_reminderTurnOff(e9ui_context_t *ctx, void *user)
{
    (void)ctx;
    (void)user;
    remote_ui_closeModal();
    remote_ui_stop();
}

static void
remote_ui_showReminder(void)
{
    static char line1[96];
    snprintf(line1, sizeof(line1), "Remote control is ON: listening on 127.0.0.1:%d.", remote_getPort());
    const char *lines[] = {
        line1,
        "Programs on this computer can control the debugger.",
        "Turn it off here or with the Remote button.",
        NULL
    };
    remote_ui_showModal("Remote control is on", lines, 0, "OK", remote_ui_reminderOk, "Turn off", remote_ui_reminderTurnOff);
}

/* ---- the button ---- */

static void
remote_ui_buttonClicked(e9ui_context_t *ctx, void *user)
{
    (void)ctx;
    (void)user;
    if (remote_isActive()) {
        remote_ui_stop();
    } else {
        remote_ui_showPortDialog();
    }
}

e9ui_component_t *
remote_ui_makeButton(void)
{
    /* not in the toolbar yet, so style it directly (remote_ui_refresh checks it is still there) */
    remote_ui.button = e9ui_button_make("Remote", remote_ui_buttonClicked, NULL);
    remote_ui_applyState(remote_ui.button);
    return remote_ui.button;
}

void
remote_ui_startup(void)
{
    if (!remote_ui.enabled || remote_isActive() || debugger.cliHeadless ||
        debugger.smokeTestMode != SMOKE_TEST_MODE_NONE || ui_test_getMode() != UI_TEST_MODE_NONE) {
        remote_ui_refresh();
        return;
    }
    if (remote_ui_start(remote_ui_savedPort())) {
        remote_ui_showReminder();
    }
}

void
remote_ui_persistConfig(FILE *f)
{
    if (!f) {
        return;
    }
    fprintf(f, "comp.remote.enabled=%d\n", remote_ui.enabled ? 1 : 0);
    if (remote_ui.port > 0) {
        fprintf(f, "comp.remote.port=%d\n", remote_ui.port);
    }
}

void
remote_ui_loadConfigProperty(const char *prop, const char *value)
{
    if (!prop || !value) {
        return;
    }
    if (strcmp(prop, "enabled") == 0) {
        remote_ui.enabled = atoi(value) ? 1 : 0;
    } else if (strcmp(prop, "port") == 0) {
        int port = atoi(value);
        remote_ui.port = (port > 0 && port <= 65535) ? port : 0;
    }
}

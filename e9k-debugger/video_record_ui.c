/*
 * Live video recording in the GUI (see video_record_ui.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "video_record_ui.h"

#include <stdio.h>
#include <string.h>

#include "debug.h"
#include "e9ui_button.h"
#include "hotkeys.h"
#include "video_record.h"

static struct {
    e9ui_component_t *button;
    int buttonState;            /* -1: not styled yet */
    char tooltip[200];
} video_record_ui = { NULL, -1, "" };

static void
video_record_ui_clicked(e9ui_context_t *ctx, void *user);

static e9ui_component_t *
video_record_ui_validButton(void)
{
    if (!video_record_ui.button || !e9ui || !e9ui->toolbar) {
        video_record_ui.button = NULL;
        return NULL;
    }
    for (list_t *ptr = e9ui->toolbar->children; ptr; ptr = ptr->next) {
        e9ui_component_child_t *container = (e9ui_component_child_t *)ptr->data;
        if (container && container->component == video_record_ui.button) {
            return video_record_ui.button;
        }
    }
    video_record_ui.button = NULL;
    return NULL;
}

static void
video_record_ui_applyState(e9ui_component_t *btn, int recording)
{
    if (!btn) {
        return;
    }
    char key[64] = "";
    hotkeys_formatActionBindingDisplay("video_record", key, sizeof(key));
    if (recording) {
        e9ui_button_setTheme(btn, e9ui_theme_button_preset_red());
        e9ui_button_setGlowPulse(btn, 1);
        snprintf(video_record_ui.tooltip, sizeof(video_record_ui.tooltip),
                 "Recording video. Click to stop and save it%s%s", key[0] ? " - " : "", key);
    } else {
        e9ui_button_clearTheme(btn);
        e9ui_button_setGlowPulse(btn, 0);
        snprintf(video_record_ui.tooltip, sizeof(video_record_ui.tooltip),
                 "Record video with sound into the videos folder%s%s", key[0] ? " - " : "", key);
    }
    e9ui_setTooltip(btn, video_record_ui.tooltip);
}

e9ui_component_t *
video_record_ui_makeButton(void)
{
    video_record_ui.button = e9ui_button_make("REC", video_record_ui_clicked, NULL);
    if (!video_record_ui.button) {
        return NULL;
    }
    e9ui_button_setIconAsset(video_record_ui.button, "assets/icons/video.png");
    hotkeys_registerButtonActionHotkey(video_record_ui.button, &e9ui->ctx, "video_record");
    /* not in the toolbar yet, so style it directly */
    video_record_ui.buttonState = video_record_isActive() ? 1 : 0;
    video_record_ui_applyState(video_record_ui.button, video_record_ui.buttonState);
    return video_record_ui.button;
}

static const char *
video_record_ui_baseName(const char *path)
{
    const char *base = path;
    for (const char *p = path; p && *p; ++p) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    return base;
}

void
video_record_ui_toggle(void)
{
    char err[512] = "";
    char msg[160];
    if (!video_record_isActive()) {
        if (!video_record_start(NULL, 0, err, sizeof(err))) {
            debug_error("video: %s", err);
            e9ui_showTransientMessage("VIDEO: COULD NOT START (SEE CONSOLE)");
        } else {
            video_record_status_t st;
            video_record_getStatus(&st, NULL, 0);
            debug_printf("video: recording to %s (REC again to finish)", st.path);
            if (strcmp(st.kind, "png") == 0) {
                debug_printf("video: no ffmpeg found, so it is a folder of PNGs + audio.wav "
                             "(video ffmpeg <path> names one)");
            }
            e9ui_showTransientMessage("RECORDING VIDEO");
        }
        video_record_ui_poll();
        return;
    }
    e9ui_showTransientMessage("SAVING VIDEO...");
    video_record_status_t st;
    if (!video_record_stop(&st, err, sizeof(err))) {
        debug_error("video: %s", err);
        e9ui_showTransientMessage("VIDEO: FAILED (SEE CONSOLE)");
    } else {
        debug_printf("video: wrote %s: %llu frames, %.2f s%s, recorded in %.1f s", st.path,
                     (unsigned long long)st.frames, st.seconds, st.samples ? " with sound" : "", st.elapsed);
        if (st.held || st.lost) {
            debug_printf("video: the writer fell behind: %llu pictures held (the one before repeated), %llu lost",
                         (unsigned long long)st.held, (unsigned long long)st.lost);
        }
        snprintf(msg, sizeof(msg), "VIDEO SAVED: %s", video_record_ui_baseName(st.path));
        e9ui_showTransientMessage(msg);
    }
    video_record_ui_poll();
}

static void
video_record_ui_clicked(e9ui_context_t *ctx, void *user)
{
    (void)ctx;
    (void)user;
    video_record_ui_toggle();
}

void
video_record_ui_poll(void)
{
    e9ui_component_t *btn = video_record_ui_validButton();
    if (!btn) {
        return;
    }
    int recording = video_record_isActive() ? 1 : 0;
    if (recording == video_record_ui.buttonState) {
        return;
    }
    video_record_ui.buttonState = recording;
    video_record_ui_applyState(btn, recording);
}

size_t
video_record_ui_statusText(char *out, size_t cap)
{
    if (!out || cap == 0) {
        return 0;
    }
    out[0] = '\0';
    if (!video_record_isActive()) {
        return 0;
    }
    video_record_status_t st;
    video_record_getStatus(&st, NULL, 0);
    unsigned secs = st.elapsed > 0 ? (unsigned)st.elapsed : 0;
    int n;
    if (secs >= 3600) {
        n = snprintf(out, cap, " REC %u:%02u:%02u", secs / 3600, (secs / 60) % 60, secs % 60);
    } else {
        n = snprintf(out, cap, " REC %u:%02u", secs / 60, secs % 60);
    }
    if (n > 0 && (size_t)n < cap && st.held) {
        int m = snprintf(out + n, cap - (size_t)n, " HELD:%llu", (unsigned long long)st.held);
        if (m > 0) {
            n += m;
        }
    }
    if (n > 0 && (size_t)n < cap && st.lost) {
        int m = snprintf(out + n, cap - (size_t)n, " LOST:%llu", (unsigned long long)st.lost);
        if (m > 0) {
            n += m;
        }
    }
    return n > 0 ? strlen(out) : 0;
}

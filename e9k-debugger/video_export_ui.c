/*
 * Video export in the GUI (see video_export_ui.h).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "video_export_ui.h"

#include <stdio.h>
#include <string.h>

#include "debug.h"
#include "debugger.h"
#include "e9ui.h"

static struct {
    e9ui_component_t *modal;
} video_export_ui;

static const char *
video_export_ui_baseName(const char *path)
{
    const char *base = path ? path : "";
    for (const char *c = base; *c; ++c) {
        if ((*c == '/' || *c == '\\') && c[1]) {
            base = c + 1;
        }
    }
    return base;
}

void
video_export_ui_printResult(int ok, int cancelled, const char *path, const video_export_result_t *r, const char *err)
{
    if (cancelled) {
        debug_printf("video: export to %s %s; nothing kept", path, err && *err ? err : "cancelled");
        return;
    }
    if (!ok) {
        debug_error("video: %s", err && *err ? err : "export failed");
        return;
    }
    double secs = r->fps > 0.0 ? (double)r->frames / r->fps : 0.0;
    if (strcmp(r->kind, "wav") == 0) {
        debug_printf("video: wrote %s: %.2f s of sound (%llu frames) in %.1f s", path, secs,
                     (unsigned long long)r->frames, r->seconds);
    } else if (strcmp(r->kind, "png") == 0) {
        debug_printf("video: wrote %llu PNGs (%dx%d) and audio.wav to %s: %.2f s at %.2f fps, in %.1f s",
                     (unsigned long long)r->frames, r->width, r->height, path, secs, r->fps, r->seconds);
    } else {
        debug_printf("video: wrote %s: %llu frames %dx%d (from %dx%d) at %.2f fps, %.2f s%s, in %.1f s", path,
                     (unsigned long long)r->frames, r->outWidth, r->outHeight, r->width, r->height, r->fps, secs,
                     r->samples ? " with sound" : "", r->seconds);
    }
    if (err && *err) {
        debug_printf("video: %s", err);   /* cut short */
    }
}

static void
video_export_ui_closeModal(void)
{
    e9ui_component_t *modal = video_export_ui.modal;
    video_export_ui.modal = NULL;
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
video_export_ui_modalClosed(e9ui_component_t *modal, void *user)
{
    (void)modal;
    (void)user;
    video_export_ui.modal = NULL;   /* the title bar's close box: cancel */
    (void)video_export_cancel();
}

static void
video_export_ui_cancelClicked(e9ui_context_t *ctx, void *user)
{
    (void)ctx;
    (void)user;
    (void)video_export_cancel();
}

static void
video_export_ui_done(int ok, int cancelled, const char *path, const video_export_result_t *r, const char *err,
                     void *user)
{
    (void)user;
    video_export_ui_closeModal();
    video_export_ui_printResult(ok, cancelled, path, r, err);
    if (!e9ui || debugger.cliHeadless) {
        return;
    }
    char msg[160];
    if (cancelled) {
        snprintf(msg, sizeof(msg), "VIDEO EXPORT CANCELLED");
    } else if (ok) {
        snprintf(msg, sizeof(msg), "VIDEO SAVED: %s", video_export_ui_baseName(path));
    } else {
        snprintf(msg, sizeof(msg), "VIDEO EXPORT FAILED");
    }
    e9ui_showTransientMessage(msg);
}

/* ---- the progress body ---- */

static void
video_export_ui_drawText(e9ui_context_t *ctx, TTF_Font *font, const char *text, SDL_Color color, int x, int y)
{
    int w = 0;
    int h = 0;
    SDL_Texture *tex = e9ui_text_cache_getText(ctx->renderer, font, text, color, &w, &h);
    if (tex) {
        SDL_Rect dst = { x, y, w, h };
        SDL_RenderCopy(ctx->renderer, tex, NULL, &dst);
    }
}

static void
video_export_ui_formatTime(double s, char *out, size_t cap)
{
    if (s < 0.0) {
        snprintf(out, cap, "-");
        return;
    }
    int t = (int)(s + 0.5);
    snprintf(out, cap, "%d:%02d", t / 60, t % 60);
}

static void
video_export_ui_progressLayout(e9ui_component_t *self, e9ui_context_t *ctx, e9ui_rect_t bounds)
{
    (void)ctx;
    self->bounds = bounds;
}

static void
video_export_ui_progressRender(e9ui_component_t *self, e9ui_context_t *ctx)
{
    video_export_progress_t p;
    video_export_getProgress(&p);
    TTF_Font *font = e9ui->theme.text.source ? e9ui->theme.text.source : ctx->font;
    if (!font) {
        return;
    }
    int lineH = TTF_FontHeight(font);
    int pad = e9ui_scale_px(ctx, 16);
    int x = self->bounds.x + pad;
    int y = self->bounds.y + pad;
    int w = self->bounds.w - pad * 2;
    SDL_Color text = { 220, 220, 220, 255 };
    SDL_Color dim = { 150, 150, 150, 255 };
    char line[512];

    snprintf(line, sizeof(line), "Frames %llu-%llu to %s", (unsigned long long)p.from, (unsigned long long)p.to,
             video_export_ui_baseName(p.path));
    video_export_ui_drawText(ctx, font, line, text, x, y);
    y += lineH + e9ui_scale_px(ctx, 10);

    int barH = e9ui_scale_px(ctx, 18);
    SDL_Rect bar = { x, y, w > 0 ? w : 0, barH };
    SDL_SetRenderDrawColor(ctx->renderer, 40, 40, 40, 255);
    SDL_RenderFillRect(ctx->renderer, &bar);
    double frac = p.total ? (double)p.done / (double)p.total : 0.0;
    SDL_Rect fill = { x, y, (int)((double)bar.w * frac), barH };
    if (p.cancelling) {
        SDL_SetRenderDrawColor(ctx->renderer, 170, 60, 50, 255);
    } else {
        SDL_SetRenderDrawColor(ctx->renderer, 60, 140, 200, 255);
    }
    SDL_RenderFillRect(ctx->renderer, &fill);
    SDL_SetRenderDrawColor(ctx->renderer, 90, 90, 90, 255);
    SDL_RenderDrawRect(ctx->renderer, &bar);
    y += barH + e9ui_scale_px(ctx, 8);

    char elapsed[32];
    char eta[32];
    video_export_ui_formatTime(p.elapsed, elapsed, sizeof(elapsed));
    video_export_ui_formatTime(p.eta, eta, sizeof(eta));
    if (p.cancelling) {
        snprintf(line, sizeof(line), "Cancelling...");
    } else if (p.finishing) {
        snprintf(line, sizeof(line), "%llu / %llu frames - writing the file...", (unsigned long long)p.done,
                 (unsigned long long)p.total);
    } else {
        snprintf(line, sizeof(line), "%llu / %llu frames (%d%%)   %s elapsed, about %s left",
                 (unsigned long long)p.done, (unsigned long long)p.total, (int)(frac * 100.0), elapsed, eta);
    }
    video_export_ui_drawText(ctx, font, line, text, x, y);
    y += lineH + e9ui_scale_px(ctx, 6);
    video_export_ui_drawText(ctx, font, "The emulator is paused until it is done. Esc cancels.", dim, x, y);
}

static e9ui_component_t *
video_export_ui_makeProgress(void)
{
    e9ui_component_t *c = (e9ui_component_t *)alloc_calloc(1, sizeof(*c));
    if (!c) {
        return NULL;
    }
    c->name = "video_export_progress";
    c->layout = video_export_ui_progressLayout;
    c->render = video_export_ui_progressRender;
    return c;
}

static void
video_export_ui_showModal(void)
{
    e9ui_context_t *ctx = &e9ui->ctx;
    if (video_export_ui.modal || !ctx->renderer) {
        return;
    }
    int modalW = e9ui_scale_px(ctx, 560);
    int modalH = e9ui_scale_px(ctx, 215);   /* the Cancel button below the last line */
    int x = (ctx->winW - modalW) / 2;
    int y = (ctx->winH - modalH) / 2;
    e9ui_rect_t rect = { x > 0 ? x : 0, y > 0 ? y : 0, modalW, modalH };
    video_export_ui.modal = e9ui_modal_show(ctx, "EXPORTING VIDEO", rect, video_export_ui_modalClosed, NULL);
    if (!video_export_ui.modal) {
        return;
    }
    e9ui_component_t *body = video_export_ui_makeProgress();
    e9ui_component_t *footer = e9ui_flow_make();
    e9ui_flow_setPadding(footer, 0);
    e9ui_flow_setSpacing(footer, 8);
    e9ui_flow_setWrap(footer, 0);
    e9ui_component_t *cancel = e9ui_button_make("Cancel", video_export_ui_cancelClicked, NULL);
    e9ui_button_setTheme(cancel, e9ui_theme_button_preset_red());
    e9ui_flow_add(footer, cancel);
    e9ui_component_t *overlay = e9ui_overlay_make(body, footer);
    e9ui_overlay_setAnchor(overlay, e9ui_anchor_bottom_right);
    e9ui_overlay_setMargin(overlay, 12);
    e9ui_modal_setBodyChild(video_export_ui.modal, overlay, ctx);
}

int
video_export_ui_start(uint64_t from, uint64_t to, const char *path, int scale, char *err, size_t errCap)
{
    if (!video_export_begin(from, to, path, scale, video_export_ui_done, NULL, err, errCap)) {
        return 0;
    }
    if (e9ui && !debugger.cliHeadless) {
        video_export_ui_showModal();
    }
    return 1;
}

/*
 * The Amiga AUDIO window: a level meter for each Paula channel with its volume, period, rate, note, DMA and
 * sample address, the output's left/right levels and spectrum, and a mute box per channel (the same switch as
 * the custom chip window's Audio boxes). The drawing is copied from neogeo_audio_vis.c.
 *
 * Copyright © 2026 Enable Software Pty Ltd (the drawing, from neogeo_audio_vis.c) and Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "context_menu.h"
#include "alloc.h"
#include "config.h"
#include "e9ui.h"
#include "e9ui_stack.h"
#include "e9ui_text_cache.h"
#include "libretro_host.h"
#include "amiga_audio_vis.h"
#include "amiga_custom_ui.h"
#include "libretro_host_amiga_audio.h"
#include "module.h"

#define AMIGA_AUDIO_VIS_MIN_WIDTH 420
#define AMIGA_AUDIO_VIS_MIN_HEIGHT 300
#define AMIGA_AUDIO_VIS_DEFAULT_HEIGHT 400
#define AMIGA_AUDIO_VIS_LABEL_WIDTH 230
#define AMIGA_AUDIO_VIS_LABEL_PAD 8
#define AMIGA_AUDIO_VIS_LABEL_GAP 14
#define AMIGA_AUDIO_VIS_CHECKBOX_WIDTH 18
#define AMIGA_AUDIO_VIS_CHECKBOX_GAP 8
#define AMIGA_AUDIO_VIS_METER_SEGMENTS 32
#define AMIGA_AUDIO_VIS_METER_SEGMENT_GAP 2
#define AMIGA_AUDIO_VIS_SCALE_DENOM 32768
#define AMIGA_AUDIO_VIS_SEGMENT_BRIGHTNESS_MAX 255
#define AMIGA_AUDIO_VIS_SEGMENT_HALF_LIFE_SECONDS 0.2
#define AMIGA_AUDIO_VIS_FRAME_RATE 60.0
#define AMIGA_AUDIO_VIS_ROW_COUNT (E9K_DEBUG_AMI_AUDIO_CHANNELS + 1)
#define AMIGA_AUDIO_VIS_METER_COUNT (E9K_DEBUG_AMI_AUDIO_CHANNELS + 2)
#define AMIGA_AUDIO_VIS_MUTE_ROW_COUNT E9K_DEBUG_AMI_AUDIO_CHANNELS
#define AMIGA_AUDIO_VIS_SPECTRUM_BANDS 32
#define AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE 1024
#define AMIGA_AUDIO_VIS_SPECTRUM_GAP 12
#define AMIGA_AUDIO_VIS_SPECTRUM_HEIGHT_PERCENT 30
#define AMIGA_AUDIO_VIS_SPECTRUM_MIN_HZ 110.0
#define AMIGA_AUDIO_VIS_SPECTRUM_MAX_NYQUIST_PERCENT 45
#define AMIGA_AUDIO_VIS_SPECTRUM_DB_FLOOR -90.0
#define AMIGA_AUDIO_VIS_SPECTRUM_DB_CEILING -18.0
#define AMIGA_AUDIO_VIS_SPECTRUM_RMS_GATE 0.0015
#define AMIGA_AUDIO_VIS_SPECTRUM_PEAK_GATE 96
#define AMIGA_AUDIO_VIS_PI 3.14159265358979323846
#define AMIGA_AUDIO_VIS_SPECTRUM_MAX_QUADS \
    (AMIGA_AUDIO_VIS_SPECTRUM_BANDS * AMIGA_AUDIO_VIS_METER_SEGMENTS)
#define AMIGA_AUDIO_VIS_SPECTRUM_MAX_VERTICES (AMIGA_AUDIO_VIS_SPECTRUM_MAX_QUADS * 4)
#define AMIGA_AUDIO_VIS_SPECTRUM_MAX_INDICES (AMIGA_AUDIO_VIS_SPECTRUM_MAX_QUADS * 6)

typedef struct amiga_audio_vis_state {
    e9ui_window_state_t windowState;
    e9ui_component_t *body;
    e9k_debug_ami_audio_frame_t lastFrame;
    uint32_t muteMask;
    uint8_t segmentBrightness[AMIGA_AUDIO_VIS_METER_COUNT][AMIGA_AUDIO_VIS_METER_SEGMENTS];
    uint8_t spectrumBrightness[AMIGA_AUDIO_VIS_SPECTRUM_BANDS][AMIGA_AUDIO_VIS_METER_SEGMENTS];
    int spectrumLevels[AMIGA_AUDIO_VIS_SPECTRUM_BANDS];
    int spectrumEdgeBins[AMIGA_AUDIO_VIS_SPECTRUM_BANDS + 1];
    uint32_t spectrumEdgeSampleRate;
    double hannWindow[AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE];
    double hannWindowSum;
    int hannSampleCount;
    double fftReal[AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE];
    double fftImag[AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE];
    SDL_Texture *spectrumStaticTexture;
    SDL_Renderer *spectrumStaticTextureRenderer;
    int spectrumStaticTextureW;
    int spectrumStaticTextureH;
    int spectrumEnabled;
    uint64_t lastFadeFrame;
    int hasLastFadeFrame;
    int hasLastFrame;
} amiga_audio_vis_state_t;

typedef struct amiga_audio_vis_body_state {
    e9ui_component_t *muteCheckboxes[AMIGA_AUDIO_VIS_MUTE_ROW_COUNT];
    e9ui_component_t *spectrumCheckbox;
    int suppressMuteCallbacks;
} amiga_audio_vis_body_state_t;

static amiga_audio_vis_state_t amiga_audio_vis_state = {
    .windowState.winX = E9UI_WINDOW_COORD_UNSET,
    .windowState.winY = E9UI_WINDOW_COORD_UNSET,
    .windowState.openMinWidthPx = AMIGA_AUDIO_VIS_MIN_WIDTH,
    .windowState.openMinHeightPx = AMIGA_AUDIO_VIS_MIN_HEIGHT,
    .windowState.openCenterWhenNoSaved = 1,
    .spectrumEnabled = 1,
};

static e9ui_window_backend_t
amiga_audio_vis_windowBackend(void)
{
    return e9ui_window_backend_overlay;
}

static int
amiga_audio_vis_parseInt(const char *value, int *out)
{
    if (!value || !out) {
        return 0;
    }
    char *end = NULL;
    long parsed = strtol(value, &end, 10);
    if (!end || end == value || parsed < INT_MIN || parsed > INT_MAX) {
        return 0;
    }
    *out = (int)parsed;
    return 1;
}

static e9ui_rect_t
amiga_audio_vis_windowDefaultRect(const e9ui_context_t *ctx)
{
    e9ui_rect_t rect = {
        e9ui_scale_px(ctx, 128),
        e9ui_scale_px(ctx, 128),
        e9ui_scale_px(ctx, 620),
        e9ui_scale_px(ctx, AMIGA_AUDIO_VIS_DEFAULT_HEIGHT)
    };
    return rect;
}

static void
amiga_audio_vis_fillRect(SDL_Renderer *renderer, int x, int y, int w, int h,
                          Uint8 red, Uint8 green, Uint8 blue, Uint8 alpha)
{
    SDL_Rect rect = { x, y, w, h };
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, red, green, blue, alpha);
    SDL_RenderFillRect(renderer, &rect);
}

static void
amiga_audio_vis_drawRect(SDL_Renderer *renderer, int x, int y, int w, int h,
                          Uint8 red, Uint8 green, Uint8 blue, Uint8 alpha)
{
    SDL_Rect rect = { x, y, w, h };
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, red, green, blue, alpha);
    SDL_RenderDrawRect(renderer, &rect);
}

static int
amiga_audio_vis_clampPeak(int value)
{
    if (value < 0) {
        value = -value;
    }
    if (value > AMIGA_AUDIO_VIS_SCALE_DENOM) {
        value = AMIGA_AUDIO_VIS_SCALE_DENOM;
    }
    return value;
}

static void
amiga_audio_vis_resetSegmentBrightness(void)
{
    memset(amiga_audio_vis_state.segmentBrightness, 0, sizeof(amiga_audio_vis_state.segmentBrightness));
    memset(amiga_audio_vis_state.spectrumBrightness, 0, sizeof(amiga_audio_vis_state.spectrumBrightness));
    memset(amiga_audio_vis_state.spectrumLevels, 0, sizeof(amiga_audio_vis_state.spectrumLevels));
    amiga_audio_vis_state.lastFadeFrame = 0;
    amiga_audio_vis_state.hasLastFadeFrame = 0;
}

static void
amiga_audio_vis_destroySpectrumStaticTexture(void)
{
    if (amiga_audio_vis_state.spectrumStaticTexture) {
        SDL_DestroyTexture(amiga_audio_vis_state.spectrumStaticTexture);
    }
    amiga_audio_vis_state.spectrumStaticTexture = NULL;
    amiga_audio_vis_state.spectrumStaticTextureRenderer = NULL;
    amiga_audio_vis_state.spectrumStaticTextureW = 0;
    amiga_audio_vis_state.spectrumStaticTextureH = 0;
}

static double
amiga_audio_vis_fadeFactor(uint64_t frameNo)
{
    if (!amiga_audio_vis_state.hasLastFadeFrame || frameNo <= amiga_audio_vis_state.lastFadeFrame) {
        amiga_audio_vis_state.lastFadeFrame = frameNo;
        amiga_audio_vis_state.hasLastFadeFrame = 1;
        return 1.0;
    }

    double elapsed = (double)(frameNo - amiga_audio_vis_state.lastFadeFrame) / AMIGA_AUDIO_VIS_FRAME_RATE;
    amiga_audio_vis_state.lastFadeFrame = frameNo;
    amiga_audio_vis_state.hasLastFadeFrame = 1;
    if (elapsed <= 0.0) {
        return 1.0;
    }
    return pow(0.5, elapsed / AMIGA_AUDIO_VIS_SEGMENT_HALF_LIFE_SECONDS);
}

static void
amiga_audio_vis_updateSegmentBrightness(int index, int peak, double fadeFactor)
{
    if (index < 0 || index >= AMIGA_AUDIO_VIS_METER_COUNT) {
        return;
    }

    peak = amiga_audio_vis_clampPeak(peak);
    for (int segment = 0; segment < AMIGA_AUDIO_VIS_METER_SEGMENTS; segment++) {
        uint8_t *brightness = &amiga_audio_vis_state.segmentBrightness[index][segment];
        int threshold = ((segment + 1) * AMIGA_AUDIO_VIS_SCALE_DENOM) / AMIGA_AUDIO_VIS_METER_SEGMENTS;
        if (peak >= threshold) {
            *brightness = AMIGA_AUDIO_VIS_SEGMENT_BRIGHTNESS_MAX;
        } else if (*brightness > 0) {
            int decayed = (int)((double)*brightness * fadeFactor + 0.5);
            if (decayed >= *brightness && fadeFactor < 1.0) {
                decayed = *brightness - 1;
            }
            if (decayed < 0) {
                decayed = 0;
            }
            *brightness = (uint8_t)decayed;
        }
    }
}

static void
amiga_audio_vis_segmentColor(int segment, Uint8 *red, Uint8 *green, Uint8 *blue)
{
    static const Uint8 stops[][3] = {
        { 35, 215, 80 },
        { 235, 225, 35 },
        { 245, 140, 28 },
        { 220, 30, 48 },
    };
    int stopCount = (int)(sizeof(stops) / sizeof(stops[0]));
    int scaled;
    int stopIndex;
    int frac;

    if (segment < 0) {
        segment = 0;
    }
    if (segment >= AMIGA_AUDIO_VIS_METER_SEGMENTS) {
        segment = AMIGA_AUDIO_VIS_METER_SEGMENTS - 1;
    }

    scaled = segment * 256 * (stopCount - 1) / (AMIGA_AUDIO_VIS_METER_SEGMENTS - 1);
    stopIndex = scaled / 256;
    frac = scaled % 256;
    if (stopIndex >= stopCount - 1) {
        stopIndex = stopCount - 2;
        frac = 256;
    }

    *red = (Uint8)((stops[stopIndex][0] * (256 - frac) + stops[stopIndex + 1][0] * frac) / 256);
    *green = (Uint8)((stops[stopIndex][1] * (256 - frac) + stops[stopIndex + 1][1] * frac) / 256);
    *blue = (Uint8)((stops[stopIndex][2] * (256 - frac) + stops[stopIndex + 1][2] * frac) / 256);
}

static void
amiga_audio_vis_greyscaleColor(Uint8 *red, Uint8 *green, Uint8 *blue)
{
    if (!red || !green || !blue) {
        return;
    }
    Uint8 grey = (Uint8)((30 * *red + 59 * *green + 11 * *blue) / 100);
    *red = grey;
    *green = grey;
    *blue = grey;
}

static void
amiga_audio_vis_drawMeter(SDL_Renderer *renderer, int x, int y, int w, int h, int peak, int meterIndex, int muted)
{
    int peakValue = amiga_audio_vis_clampPeak(peak);
    int segmentGap = AMIGA_AUDIO_VIS_METER_SEGMENT_GAP;
    int segmentW = (w - segmentGap * (AMIGA_AUDIO_VIS_METER_SEGMENTS - 1)) / AMIGA_AUDIO_VIS_METER_SEGMENTS;
    amiga_audio_vis_fillRect(renderer, x, y, w, h, 18, 18, 18, 255);
    if (segmentW <= 0) {
        segmentW = 1;
        segmentGap = 1;
    }
    for (int segment = 0; segment < AMIGA_AUDIO_VIS_METER_SEGMENTS; segment++) {
        Uint8 red;
        Uint8 green;
        Uint8 blue;
        int threshold = ((segment + 1) * AMIGA_AUDIO_VIS_SCALE_DENOM) / AMIGA_AUDIO_VIS_METER_SEGMENTS;
        int active = peakValue >= threshold;
        int brightness = 0;
        int segmentX = x + segment * (segmentW + segmentGap);
        int remainingW = x + w - segmentX;
        int drawW = segmentW;
        if (remainingW <= 0) {
            break;
        }
        if (drawW > remainingW) {
            drawW = remainingW;
        }
        amiga_audio_vis_segmentColor(segment, &red, &green, &blue);
        if (muted) {
            amiga_audio_vis_greyscaleColor(&red, &green, &blue);
        }
        if (meterIndex >= 0 && meterIndex < AMIGA_AUDIO_VIS_METER_COUNT) {
            brightness = amiga_audio_vis_state.segmentBrightness[meterIndex][segment];
        }
        if (active) {
            amiga_audio_vis_fillRect(renderer, segmentX, y, drawW, h, red, green, blue, 240);
        } else if (brightness > 0) {
            int dimRed = red / 5;
            int dimGreen = green / 5;
            int dimBlue = blue / 5;
            int trailRed = red / 2;
            int trailGreen = green / 2;
            int trailBlue = blue / 2;
            amiga_audio_vis_fillRect(renderer, segmentX, y, drawW, h,
                                      (Uint8)(dimRed + ((trailRed - dimRed) * brightness) / 255),
                                      (Uint8)(dimGreen + ((trailGreen - dimGreen) * brightness) / 255),
                                      (Uint8)(dimBlue + ((trailBlue - dimBlue) * brightness) / 255),
                                      (Uint8)(150 + (90 * brightness) / 255));
        } else {
            red = (Uint8)(red / 5);
            green = (Uint8)(green / 5);
            blue = (Uint8)(blue / 5);
            amiga_audio_vis_fillRect(renderer, segmentX, y, drawW, h, red, green, blue, 150);
        }
    }
    amiga_audio_vis_drawRect(renderer, x, y, w, h, 68, 68, 68, 255);
}

static void
amiga_audio_vis_drawSpectrumMeter(SDL_Renderer *renderer, int x, int y, int w, int h, int peak, int bandIndex)
{
    int peakValue = amiga_audio_vis_clampPeak(peak);
    int segmentGap = AMIGA_AUDIO_VIS_METER_SEGMENT_GAP;
    int segmentH = (h - segmentGap * (AMIGA_AUDIO_VIS_METER_SEGMENTS - 1)) / AMIGA_AUDIO_VIS_METER_SEGMENTS;
    amiga_audio_vis_fillRect(renderer, x, y, w, h, 18, 18, 18, 255);
    if (segmentH <= 0) {
        segmentH = 1;
        segmentGap = 1;
    }
    for (int segment = 0; segment < AMIGA_AUDIO_VIS_METER_SEGMENTS; segment++) {
        Uint8 red;
        Uint8 green;
        Uint8 blue;
        int threshold = ((segment + 1) * AMIGA_AUDIO_VIS_SCALE_DENOM) / AMIGA_AUDIO_VIS_METER_SEGMENTS;
        int active = peakValue >= threshold;
        int brightness = 0;
        int segmentY = y + h - (segment + 1) * segmentH - segment * segmentGap;
        int drawH = segmentH;
        if (segmentY < y) {
            drawH -= y - segmentY;
            segmentY = y;
        }
        if (drawH <= 0) {
            continue;
        }
        amiga_audio_vis_segmentColor(segment, &red, &green, &blue);
        if (bandIndex >= 0 && bandIndex < AMIGA_AUDIO_VIS_SPECTRUM_BANDS) {
            brightness = amiga_audio_vis_state.spectrumBrightness[bandIndex][segment];
        }
        if (active) {
            amiga_audio_vis_fillRect(renderer, x, segmentY, w, drawH, red, green, blue, 240);
        } else if (brightness > 0) {
            int dimRed = red / 5;
            int dimGreen = green / 5;
            int dimBlue = blue / 5;
            int trailRed = red / 2;
            int trailGreen = green / 2;
            int trailBlue = blue / 2;
            amiga_audio_vis_fillRect(renderer, x, segmentY, w, drawH,
                                      (Uint8)(dimRed + ((trailRed - dimRed) * brightness) / 255),
                                      (Uint8)(dimGreen + ((trailGreen - dimGreen) * brightness) / 255),
                                      (Uint8)(dimBlue + ((trailBlue - dimBlue) * brightness) / 255),
                                      (Uint8)(150 + (90 * brightness) / 255));
        } else {
            amiga_audio_vis_fillRect(renderer, x, segmentY, w, drawH,
                                      (Uint8)(red / 5),
                                      (Uint8)(green / 5),
                                      (Uint8)(blue / 5),
                                      150);
        }
    }
    amiga_audio_vis_drawRect(renderer, x, y, w, h, 68, 68, 68, 255);
}

static void
amiga_audio_vis_drawTextClipped(e9ui_context_t *ctx,
                                 TTF_Font *font,
                                 int x,
                                 int y,
                                 int width,
                                 const char *text,
                                 SDL_Color color)
{
    if (!ctx || !ctx->renderer || !font || !text || width <= 0) {
        return;
    }
    int textW = 0;
    int textH = 0;
    SDL_Texture *tex = e9ui_text_cache_getText(ctx->renderer, font, text, color, &textW, &textH);
    if (!tex || textW <= 0 || textH <= 0) {
        return;
    }

    SDL_Rect dst = { x, y, textW, textH };
    SDL_Rect clipRect = { x, y, width, textH };
    SDL_Rect prevClip = { 0, 0, 0, 0 };
    int hadClip = SDL_RenderIsClipEnabled(ctx->renderer) ? 1 : 0;
    if (hadClip) {
        SDL_RenderGetClipRect(ctx->renderer, &prevClip);
        SDL_Rect clipped;
        if (SDL_IntersectRect(&prevClip, &clipRect, &clipped)) {
            SDL_RenderSetClipRect(ctx->renderer, &clipped);
        } else {
            SDL_Rect empty = { 0, 0, 0, 0 };
            SDL_RenderSetClipRect(ctx->renderer, &empty);
        }
    } else {
        SDL_RenderSetClipRect(ctx->renderer, &clipRect);
    }
    SDL_RenderCopy(ctx->renderer, tex, NULL, &dst);
    if (hadClip) {
        SDL_RenderSetClipRect(ctx->renderer, &prevClip);
    } else {
        SDL_RenderSetClipRect(ctx->renderer, NULL);
    }
}

static int
amiga_audio_vis_pointInRect(int px, int py, int x, int y, int w, int h)
{
    return px >= x && py >= y && px < x + w && py < y + h;
}

static uint32_t
amiga_audio_vis_rowMuteMask(int rowIndex)
{
    if (rowIndex >= 0 && rowIndex < E9K_DEBUG_AMI_AUDIO_CHANNELS) {
        return 1u << rowIndex;
    }
    return 0;
}

static void
amiga_audio_vis_readMuteMask(void)
{
    uint32_t mask = 0;
    for (int ch = 0; ch < E9K_DEBUG_AMI_AUDIO_CHANNELS; ch++) {
        if (!amiga_custom_ui_getAudioChannelEnabled(ch)) {
            mask |= 1u << ch;
        }
    }
    amiga_audio_vis_state.muteMask = mask;
}

static void
amiga_audio_vis_applyMuteMask(void)
{
    for (int ch = 0; ch < E9K_DEBUG_AMI_AUDIO_CHANNELS; ch++) {
        int enabled = (amiga_audio_vis_state.muteMask & (1u << ch)) ? 0 : 1;
        if (amiga_custom_ui_getAudioChannelEnabled(ch) != enabled) {
            amiga_custom_ui_setAudioChannelEnabled(ch, enabled);
        }
    }
}

static void
amiga_audio_vis_saveWindowRectIfChanged(void)
{
    if (!amiga_audio_vis_state.windowState.open) {
        return;
    }
    if (e9ui_windowCaptureStateRectChanged(&amiga_audio_vis_state.windowState, &e9ui->ctx)) {
        config_saveConfig();
    }
}

static void
amiga_audio_vis_drawTooltip(e9ui_context_t *ctx, TTF_Font *font, int mouseX, int mouseY, const char *text)
{
    if (!ctx || !ctx->renderer || !font || !text || !text[0]) {
        return;
    }

    int textW = 0;
    int textH = 0;
    if (TTF_SizeUTF8(font, text, &textW, &textH) != 0 || textW <= 0 || textH <= 0) {
        return;
    }

    int padX = 8;
    int padY = 6;
    int tooltipW = textW + padX * 2;
    int tooltipH = textH + padY * 2;
    int tooltipX = mouseX + 14;
    int tooltipY = mouseY + 18;
    if (tooltipX + tooltipW > ctx->winW - 4) {
        tooltipX = ctx->winW - tooltipW - 4;
    }
    if (tooltipY + tooltipH > ctx->winH - 4) {
        tooltipY = ctx->winH - tooltipH - 4;
    }
    if (tooltipX < 4) {
        tooltipX = 4;
    }
    if (tooltipY < 4) {
        tooltipY = 4;
    }

    amiga_audio_vis_fillRect(ctx->renderer, tooltipX, tooltipY, tooltipW, tooltipH, 20, 20, 24, 242);
    amiga_audio_vis_drawRect(ctx->renderer, tooltipX, tooltipY, tooltipW, tooltipH, 92, 92, 102, 255);
    SDL_Color textColor = { 232, 232, 236, 255 };
    amiga_audio_vis_drawTextClipped(ctx, font, tooltipX + padX, tooltipY + padY, textW, text, textColor);
}

static void
amiga_audio_vis_drawSource(e9ui_context_t *ctx, TTF_Font *font, int x, int y, int w, int rowH,
                           const char *label, int peakA, int peakB, int pair,
                           int meterIndex, int muted)
{
    SDL_Renderer *renderer = ctx ? ctx->renderer : NULL;
    int labelW = AMIGA_AUDIO_VIS_LABEL_WIDTH;
    int labelPad = AMIGA_AUDIO_VIS_LABEL_PAD;
    int gap = AMIGA_AUDIO_VIS_LABEL_GAP;
    int meterX = x + labelW + gap;
    int meterW = w - labelW - gap;
    int textH = font ? TTF_FontHeight(font) : 16;
    SDL_Color textColor = e9ui->theme.button.text;

    if (!renderer || meterW <= 0 || rowH <= 6) {
        return;
    }
    if (textH <= 0) {
        textH = 16;
    }

    amiga_audio_vis_fillRect(renderer, x, y, labelW, rowH, 16, 16, 16, 230);
    amiga_audio_vis_drawTextClipped(ctx,
                                    font,
                                    x + labelPad,
                                    y + (rowH - textH) / 2,
                                    labelW - labelPad * 2,
                                    label,
                                    textColor);
    if (!pair) {
        amiga_audio_vis_drawMeter(renderer, meterX, y, meterW, rowH, peakA, meterIndex, muted);
        return;
    }
    int meterH = (rowH - 6) / 2;
    if (meterH <= 0) {
        return;
    }
    amiga_audio_vis_drawMeter(renderer, meterX, y, meterW, meterH, peakA, meterIndex, muted);
    amiga_audio_vis_drawMeter(renderer, meterX, y + meterH + 4, meterW, meterH, peakB, meterIndex + 1, muted);
}

static void
amiga_audio_vis_updateSegmentBrightnessAll(const e9k_debug_ami_audio_frame_t *frame, double fadeFactor)
{
    int meterIndex = 0;

    if (!frame) {
        return;
    }

    for (int ch = 0; ch < E9K_DEBUG_AMI_AUDIO_CHANNELS; ch++) {
        amiga_audio_vis_updateSegmentBrightness(meterIndex++, frame->ch[ch].peak, fadeFactor);
    }
    amiga_audio_vis_updateSegmentBrightness(meterIndex++, frame->peakL, fadeFactor);
    amiga_audio_vis_updateSegmentBrightness(meterIndex++, frame->peakR, fadeFactor);
}

static void
amiga_audio_vis_fft(double *real, double *imag, int n)
{
    int j = 0;
    for (int i = 1; i < n; i++) {
        int bit = n >> 1;
        while (j & bit) {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;
        if (i < j) {
            double tempReal = real[i];
            double tempImag = imag[i];
            real[i] = real[j];
            imag[i] = imag[j];
            real[j] = tempReal;
            imag[j] = tempImag;
        }
    }

    for (int len = 2; len <= n; len <<= 1) {
        double angle = -2.0 * AMIGA_AUDIO_VIS_PI / (double)len;
        double wlenReal = cos(angle);
        double wlenImag = sin(angle);
        for (int i = 0; i < n; i += len) {
            double wReal = 1.0;
            double wImag = 0.0;
            for (int k = 0; k < len / 2; k++) {
                int evenIndex = i + k;
                int oddIndex = evenIndex + len / 2;
                double oddReal = real[oddIndex] * wReal - imag[oddIndex] * wImag;
                double oddImag = real[oddIndex] * wImag + imag[oddIndex] * wReal;
                double evenReal = real[evenIndex];
                double evenImag = imag[evenIndex];
                real[evenIndex] = evenReal + oddReal;
                imag[evenIndex] = evenImag + oddImag;
                real[oddIndex] = evenReal - oddReal;
                imag[oddIndex] = evenImag - oddImag;
                double nextReal = wReal * wlenReal - wImag * wlenImag;
                double nextImag = wReal * wlenImag + wImag * wlenReal;
                wReal = nextReal;
                wImag = nextImag;
            }
        }
    }
}

static void
amiga_audio_vis_updateSpectrumEdgeBins(uint32_t sampleRate)
{
    if (sampleRate == 0) {
        sampleRate = 44100;
    }
    if (amiga_audio_vis_state.spectrumEdgeSampleRate == sampleRate) {
        return;
    }

    double minHz = AMIGA_AUDIO_VIS_SPECTRUM_MIN_HZ;
    double maxHz = ((double)sampleRate * (double)AMIGA_AUDIO_VIS_SPECTRUM_MAX_NYQUIST_PERCENT) / 100.0;
    int minBin = (int)((minHz * (double)AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE) / (double)sampleRate + 0.999999);
    if (minBin < 1) {
        minBin = 1;
    }

    for (int band = 0; band <= AMIGA_AUDIO_VIS_SPECTRUM_BANDS; band++) {
        double t = (double)band / (double)AMIGA_AUDIO_VIS_SPECTRUM_BANDS;
        double hz = minHz * pow(maxHz / minHz, t);
        int bin = (int)((hz * (double)AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE) / (double)sampleRate + 0.5);
        if (bin < minBin + band) {
            bin = minBin + band;
        }
        if (bin >= AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE / 2) {
            bin = AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE / 2 - 1;
        }
        amiga_audio_vis_state.spectrumEdgeBins[band] = bin;
    }

    amiga_audio_vis_state.spectrumEdgeSampleRate = sampleRate;
}

static void
amiga_audio_vis_updateHannWindow(int sampleCount)
{
    if (sampleCount <= 0) {
        sampleCount = 1;
    }
    if (sampleCount > AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE) {
        sampleCount = AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE;
    }
    if (amiga_audio_vis_state.hannSampleCount == sampleCount &&
        amiga_audio_vis_state.hannWindowSum > 0.0) {
        return;
    }

    double windowSum = 0.0;
    for (int i = 0; i < sampleCount; i++) {
        double window = sampleCount > 1 ?
                        0.5 - 0.5 * cos((2.0 * AMIGA_AUDIO_VIS_PI * (double)i) / (double)(sampleCount - 1)) :
                        1.0;
        amiga_audio_vis_state.hannWindow[i] = window;
        windowSum += window;
    }
    if (windowSum <= 0.0) {
        windowSum = (double)sampleCount;
    }

    amiga_audio_vis_state.hannSampleCount = sampleCount;
    amiga_audio_vis_state.hannWindowSum = windowSum;
}

static int
amiga_audio_vis_spectrumLevelFromDb(double db)
{
    double norm = (db - AMIGA_AUDIO_VIS_SPECTRUM_DB_FLOOR) /
                  (AMIGA_AUDIO_VIS_SPECTRUM_DB_CEILING - AMIGA_AUDIO_VIS_SPECTRUM_DB_FLOOR);
    if (norm < 0.0) {
        norm = 0.0;
    }
    if (norm > 1.0) {
        norm = 1.0;
    }
    return (int)(norm * (double)AMIGA_AUDIO_VIS_SCALE_DENOM + 0.5);
}

static void
amiga_audio_vis_updateSpectrumBrightness(double fadeFactor)
{
    for (int band = 0; band < AMIGA_AUDIO_VIS_SPECTRUM_BANDS; band++) {
        int peak = amiga_audio_vis_clampPeak(amiga_audio_vis_state.spectrumLevels[band]);
        for (int segment = 0; segment < AMIGA_AUDIO_VIS_METER_SEGMENTS; segment++) {
            uint8_t *brightness = &amiga_audio_vis_state.spectrumBrightness[band][segment];
            int threshold = ((segment + 1) * AMIGA_AUDIO_VIS_SCALE_DENOM) / AMIGA_AUDIO_VIS_METER_SEGMENTS;
            if (peak >= threshold) {
                *brightness = AMIGA_AUDIO_VIS_SEGMENT_BRIGHTNESS_MAX;
            } else if (*brightness > 0) {
                int decayed = (int)((double)*brightness * fadeFactor + 0.5);
                if (decayed >= *brightness && fadeFactor < 1.0) {
                    decayed = *brightness - 1;
                }
                if (decayed < 0) {
                    decayed = 0;
                }
                *brightness = (uint8_t)decayed;
            }
        }
    }
}

static void
amiga_audio_vis_updateSpectrum(const e9k_debug_ami_audio_frame_t *frame, double fadeFactor)
{
    if (!amiga_audio_vis_state.spectrumEnabled) {
        memset(amiga_audio_vis_state.spectrumLevels, 0, sizeof(amiga_audio_vis_state.spectrumLevels));
        memset(amiga_audio_vis_state.spectrumBrightness, 0, sizeof(amiga_audio_vis_state.spectrumBrightness));
        return;
    }

    if (!frame || frame->mixedSampleCount == 0 || frame->sampleRate == 0 ||
        (amiga_audio_vis_clampPeak(frame->peakL) < AMIGA_AUDIO_VIS_SPECTRUM_PEAK_GATE &&
         amiga_audio_vis_clampPeak(frame->peakR) < AMIGA_AUDIO_VIS_SPECTRUM_PEAK_GATE)) {
        memset(amiga_audio_vis_state.spectrumLevels, 0, sizeof(amiga_audio_vis_state.spectrumLevels));
        amiga_audio_vis_updateSpectrumBrightness(fadeFactor);
        return;
    }

    int sampleCount = (int)frame->mixedSampleCount;
    if (sampleCount > AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE) {
        sampleCount = AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE;
    }

    double mean = 0.0;
    for (int i = 0; i < sampleCount; i++) {
        mean += (double)frame->mixedSamples[i] / 32768.0;
    }
    mean /= (double)sampleCount;

    double sumSquares = 0.0;
    for (int i = 0; i < sampleCount; i++) {
        double centered = ((double)frame->mixedSamples[i] / 32768.0) - mean;
        sumSquares += centered * centered;
    }
    double rmsGateSquared = AMIGA_AUDIO_VIS_SPECTRUM_RMS_GATE * AMIGA_AUDIO_VIS_SPECTRUM_RMS_GATE;
    if ((sumSquares / (double)sampleCount) < rmsGateSquared) {
        memset(amiga_audio_vis_state.spectrumLevels, 0, sizeof(amiga_audio_vis_state.spectrumLevels));
        amiga_audio_vis_updateSpectrumBrightness(fadeFactor);
        return;
    }

    int zeroCount = AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE - sampleCount;
    for (int i = 0; i < zeroCount; i++) {
        amiga_audio_vis_state.fftReal[i] = 0.0;
        amiga_audio_vis_state.fftImag[i] = 0.0;
    }
    amiga_audio_vis_updateHannWindow(sampleCount);
    for (int i = 0; i < sampleCount; i++) {
        double centered = ((double)frame->mixedSamples[i] / 32768.0) - mean;
        amiga_audio_vis_state.fftReal[zeroCount + i] = centered * amiga_audio_vis_state.hannWindow[i];
        amiga_audio_vis_state.fftImag[zeroCount + i] = 0.0;
    }

    amiga_audio_vis_fft(amiga_audio_vis_state.fftReal,
                         amiga_audio_vis_state.fftImag,
                         AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE);

    amiga_audio_vis_updateSpectrumEdgeBins(frame->sampleRate);
    double windowScale = 2.0 / amiga_audio_vis_state.hannWindowSum;
    for (int band = 0; band < AMIGA_AUDIO_VIS_SPECTRUM_BANDS; band++) {
        int firstBin = amiga_audio_vis_state.spectrumEdgeBins[band];
        int lastBin = amiga_audio_vis_state.spectrumEdgeBins[band + 1] - 1;
        double peakSquared = 0.0;
        if (firstBin < 1) {
            firstBin = 1;
        }
        if (lastBin <= firstBin) {
            lastBin = firstBin + 1;
        }
        if (lastBin >= AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE / 2) {
            lastBin = AMIGA_AUDIO_VIS_SPECTRUM_FFT_SIZE / 2 - 1;
        }
        for (int bin = firstBin; bin <= lastBin; bin++) {
            double real = amiga_audio_vis_state.fftReal[bin];
            double imag = amiga_audio_vis_state.fftImag[bin];
            double magSquared = real * real + imag * imag;
            if (magSquared > peakSquared) {
                peakSquared = magSquared;
            }
        }
        double peak = sqrt(peakSquared) * windowScale;
        double db = 20.0 * log10(peak + 0.000001);
        amiga_audio_vis_state.spectrumLevels[band] = amiga_audio_vis_spectrumLevelFromDb(db);
    }

    amiga_audio_vis_updateSpectrumBrightness(fadeFactor);
}

static void
amiga_audio_vis_updateVisualStateAll(const e9k_debug_ami_audio_frame_t *frame)
{
    double fadeFactor;

    if (!frame) {
        return;
    }

    fadeFactor = amiga_audio_vis_fadeFactor(frame->frameNo);
    amiga_audio_vis_updateSegmentBrightnessAll(frame, fadeFactor);
    amiga_audio_vis_updateSpectrum(frame, fadeFactor);
}

static int
amiga_audio_vis_spectrumHeight(const e9ui_rect_t *bounds)
{
    int pad = 16;
    int rowGap = 6;
    int availableH = bounds ? bounds->h - pad * 2 - rowGap * (AMIGA_AUDIO_VIS_ROW_COUNT - 1) - AMIGA_AUDIO_VIS_SPECTRUM_GAP : 0;
    int h;
    if (availableH <= 0) {
        return 0;
    }

    h = (availableH * AMIGA_AUDIO_VIS_SPECTRUM_HEIGHT_PERCENT) / 100;
    int rowH = (availableH - h) / AMIGA_AUDIO_VIS_ROW_COUNT;
    if (rowH < 18) {
        rowH = 18;
        h = availableH - rowH * AMIGA_AUDIO_VIS_ROW_COUNT;
    }
    if (h < 0) {
        h = 0;
    }
    return h;
}

static int
amiga_audio_vis_bodyRowHeight(const e9ui_rect_t *bounds)
{
    int pad = 16;
    int rowGap = 6;
    int spectrumH = amiga_audio_vis_spectrumHeight(bounds);
    int availableH = bounds ? bounds->h - pad * 2 - spectrumH - AMIGA_AUDIO_VIS_SPECTRUM_GAP : 0;
    int rowH = (availableH - rowGap * (AMIGA_AUDIO_VIS_ROW_COUNT - 1)) / AMIGA_AUDIO_VIS_ROW_COUNT;
    if (rowH < 18) {
        rowH = 18;
    }
    return rowH;
}

static void
amiga_audio_vis_drawSpectrumContent(e9ui_context_t *ctx, TTF_Font *font, int x, int y, int w, int h)
{
    if (!ctx || !ctx->renderer || w <= 0 || h <= 0) {
        return;
    }

    int labelW = AMIGA_AUDIO_VIS_LABEL_WIDTH;
    int labelPad = AMIGA_AUDIO_VIS_LABEL_PAD;
    int gap = AMIGA_AUDIO_VIS_LABEL_GAP;
    int meterX = x + labelW + gap;
    int meterW = w - labelW - gap;
    int bandGap = AMIGA_AUDIO_VIS_METER_SEGMENT_GAP;
    int bandW = (meterW - bandGap * (AMIGA_AUDIO_VIS_SPECTRUM_BANDS - 1)) / AMIGA_AUDIO_VIS_SPECTRUM_BANDS;
    int textH = font ? TTF_FontHeight(font) : 16;
    SDL_Color textColor = e9ui->theme.button.text;
    if (meterW <= 0) {
        return;
    }
    if (bandW <= 0) {
        bandW = 1;
        bandGap = 1;
    }
    if (textH <= 0) {
        textH = 16;
    }

    amiga_audio_vis_fillRect(ctx->renderer, x, y, labelW, h, 16, 16, 16, 230);
    amiga_audio_vis_drawTextClipped(ctx,
                                     font,
                                     x + labelPad,
                                     y + (h - textH) / 2,
                                     labelW - labelPad * 2,
                                     "EQ",
                                     textColor);
    for (int band = 0; band < AMIGA_AUDIO_VIS_SPECTRUM_BANDS; band++) {
        int bandX = meterX + band * (bandW + bandGap);
        int remainingW = meterX + meterW - bandX;
        int drawW = bandW;
        if (remainingW <= 0) {
            break;
        }
        if (drawW > remainingW) {
            drawW = remainingW;
        }
        amiga_audio_vis_drawSpectrumMeter(ctx->renderer,
                                           bandX,
                                           y,
                                           drawW,
                                           h,
                                           amiga_audio_vis_state.spectrumLevels[band],
                                           band);
    }
}

static void
amiga_audio_vis_drawSpectrumStaticMeter(SDL_Renderer *renderer, int x, int y, int w, int h)
{
    int segmentGap = AMIGA_AUDIO_VIS_METER_SEGMENT_GAP;
    int segmentH = (h - segmentGap * (AMIGA_AUDIO_VIS_METER_SEGMENTS - 1)) / AMIGA_AUDIO_VIS_METER_SEGMENTS;
    amiga_audio_vis_fillRect(renderer, x, y, w, h, 18, 18, 18, 255);
    if (segmentH <= 0) {
        segmentH = 1;
        segmentGap = 1;
    }

    for (int segment = 0; segment < AMIGA_AUDIO_VIS_METER_SEGMENTS; segment++) {
        Uint8 red;
        Uint8 green;
        Uint8 blue;
        int segmentY = y + h - (segment + 1) * segmentH - segment * segmentGap;
        int drawH = segmentH;
        if (segmentY < y) {
            drawH -= y - segmentY;
            segmentY = y;
        }
        if (drawH <= 0) {
            continue;
        }

        amiga_audio_vis_segmentColor(segment, &red, &green, &blue);
        amiga_audio_vis_fillRect(renderer,
                                  x,
                                  segmentY,
                                  w,
                                  drawH,
                                  (Uint8)(red / 5),
                                  (Uint8)(green / 5),
                                  (Uint8)(blue / 5),
                                  150);
    }

    amiga_audio_vis_drawRect(renderer, x, y, w, h, 68, 68, 68, 255);
}

static void
amiga_audio_vis_buildSpectrumStaticTexture(SDL_Renderer *renderer, int w, int h)
{
    int bandGap = AMIGA_AUDIO_VIS_METER_SEGMENT_GAP;
    int bandW = (w - bandGap * (AMIGA_AUDIO_VIS_SPECTRUM_BANDS - 1)) / AMIGA_AUDIO_VIS_SPECTRUM_BANDS;
    amiga_audio_vis_fillRect(renderer, 0, 0, w, h, 18, 18, 18, 255);
    if (bandW <= 0) {
        bandW = 1;
        bandGap = 1;
    }

    for (int band = 0; band < AMIGA_AUDIO_VIS_SPECTRUM_BANDS; band++) {
        int bandX = band * (bandW + bandGap);
        int remainingW = w - bandX;
        int drawW = bandW;
        if (remainingW <= 0) {
            break;
        }
        if (drawW > remainingW) {
            drawW = remainingW;
        }
        amiga_audio_vis_drawSpectrumStaticMeter(renderer, bandX, 0, drawW, h);
    }
}

static int
amiga_audio_vis_ensureSpectrumStaticTexture(e9ui_context_t *ctx, int w, int h)
{
    SDL_Renderer *renderer = ctx ? ctx->renderer : NULL;
    SDL_Texture *prevTarget;
    SDL_BlendMode prevBlend = SDL_BLENDMODE_BLEND;
    if (!renderer || !e9ui_context_supportsTargetTexture(ctx) || w <= 0 || h <= 0) {
        return 0;
    }

    if (amiga_audio_vis_state.spectrumStaticTexture &&
        (amiga_audio_vis_state.spectrumStaticTextureRenderer != renderer ||
         amiga_audio_vis_state.spectrumStaticTextureW != w ||
         amiga_audio_vis_state.spectrumStaticTextureH != h)) {
        amiga_audio_vis_destroySpectrumStaticTexture();
    }

    if (!amiga_audio_vis_state.spectrumStaticTexture) {
        amiga_audio_vis_state.spectrumStaticTexture = SDL_CreateTexture(renderer,
                                                                         SDL_PIXELFORMAT_RGBA8888,
                                                                         SDL_TEXTUREACCESS_TARGET,
                                                                         w,
                                                                         h);
        if (!amiga_audio_vis_state.spectrumStaticTexture) {
            return 0;
        }
        SDL_SetTextureBlendMode(amiga_audio_vis_state.spectrumStaticTexture, SDL_BLENDMODE_BLEND);
        amiga_audio_vis_state.spectrumStaticTextureRenderer = renderer;
        amiga_audio_vis_state.spectrumStaticTextureW = w;
        amiga_audio_vis_state.spectrumStaticTextureH = h;

        prevTarget = SDL_GetRenderTarget(renderer);
        SDL_GetRenderDrawBlendMode(renderer, &prevBlend);
        if (SDL_SetRenderTarget(renderer, amiga_audio_vis_state.spectrumStaticTexture) != 0) {
            SDL_SetRenderTarget(renderer, prevTarget);
            SDL_SetRenderDrawBlendMode(renderer, prevBlend);
            amiga_audio_vis_destroySpectrumStaticTexture();
            return 0;
        }
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
        SDL_RenderClear(renderer);
        SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
        amiga_audio_vis_buildSpectrumStaticTexture(renderer, w, h);
        SDL_SetRenderTarget(renderer, prevTarget);
        SDL_SetRenderDrawBlendMode(renderer, prevBlend);
    }

    return 1;
}

#if SDL_VERSION_ATLEAST(2, 0, 18)
static int
amiga_audio_vis_addSpectrumQuad(SDL_Vertex *vertices,
                                 int *indices,
                                 int *vertexCount,
                                 int *indexCount,
                                 int x,
                                 int y,
                                 int w,
                                 int h,
                                 SDL_Color color)
{
    if (!vertices || !indices || !vertexCount || !indexCount ||
        w <= 0 || h <= 0 ||
        *vertexCount + 4 > AMIGA_AUDIO_VIS_SPECTRUM_MAX_VERTICES ||
        *indexCount + 6 > AMIGA_AUDIO_VIS_SPECTRUM_MAX_INDICES) {
        return 0;
    }

    int base = *vertexCount;
    vertices[base + 0].position.x = (float)x;
    vertices[base + 0].position.y = (float)y;
    vertices[base + 0].color = color;
    vertices[base + 0].tex_coord.x = 0.0f;
    vertices[base + 0].tex_coord.y = 0.0f;
    vertices[base + 1].position.x = (float)(x + w);
    vertices[base + 1].position.y = (float)y;
    vertices[base + 1].color = color;
    vertices[base + 1].tex_coord.x = 0.0f;
    vertices[base + 1].tex_coord.y = 0.0f;
    vertices[base + 2].position.x = (float)(x + w);
    vertices[base + 2].position.y = (float)(y + h);
    vertices[base + 2].color = color;
    vertices[base + 2].tex_coord.x = 0.0f;
    vertices[base + 2].tex_coord.y = 0.0f;
    vertices[base + 3].position.x = (float)x;
    vertices[base + 3].position.y = (float)(y + h);
    vertices[base + 3].color = color;
    vertices[base + 3].tex_coord.x = 0.0f;
    vertices[base + 3].tex_coord.y = 0.0f;

    indices[*indexCount + 0] = base + 0;
    indices[*indexCount + 1] = base + 1;
    indices[*indexCount + 2] = base + 2;
    indices[*indexCount + 3] = base + 0;
    indices[*indexCount + 4] = base + 2;
    indices[*indexCount + 5] = base + 3;
    *vertexCount += 4;
    *indexCount += 6;
    return 1;
}

static int
amiga_audio_vis_addSpectrumMeterGeometry(SDL_Vertex *vertices,
                                          int *indices,
                                          int *vertexCount,
                                          int *indexCount,
                                          int x,
                                          int y,
                                          int w,
                                          int h,
                                          int peak,
                                          int bandIndex)
{
    int peakValue = amiga_audio_vis_clampPeak(peak);
    int segmentGap = AMIGA_AUDIO_VIS_METER_SEGMENT_GAP;
    int segmentH = (h - segmentGap * (AMIGA_AUDIO_VIS_METER_SEGMENTS - 1)) / AMIGA_AUDIO_VIS_METER_SEGMENTS;
    if (segmentH <= 0) {
        segmentH = 1;
        segmentGap = 1;
    }

    for (int segment = 0; segment < AMIGA_AUDIO_VIS_METER_SEGMENTS; segment++) {
        Uint8 red;
        Uint8 green;
        Uint8 blue;
        int threshold = ((segment + 1) * AMIGA_AUDIO_VIS_SCALE_DENOM) / AMIGA_AUDIO_VIS_METER_SEGMENTS;
        int active = peakValue >= threshold;
        int brightness = 0;
        int segmentY = y + h - (segment + 1) * segmentH - segment * segmentGap;
        int drawH = segmentH;
        SDL_Color color;
        if (segmentY < y) {
            drawH -= y - segmentY;
            segmentY = y;
        }
        if (drawH <= 0) {
            continue;
        }

        amiga_audio_vis_segmentColor(segment, &red, &green, &blue);
        if (bandIndex >= 0 && bandIndex < AMIGA_AUDIO_VIS_SPECTRUM_BANDS) {
            brightness = amiga_audio_vis_state.spectrumBrightness[bandIndex][segment];
        }
        if (active) {
            color.r = red;
            color.g = green;
            color.b = blue;
            color.a = 240;
        } else if (brightness > 0) {
            int dimRed = red / 5;
            int dimGreen = green / 5;
            int dimBlue = blue / 5;
            int trailRed = red / 2;
            int trailGreen = green / 2;
            int trailBlue = blue / 2;
            color.r = (Uint8)(dimRed + ((trailRed - dimRed) * brightness) / 255);
            color.g = (Uint8)(dimGreen + ((trailGreen - dimGreen) * brightness) / 255);
            color.b = (Uint8)(dimBlue + ((trailBlue - dimBlue) * brightness) / 255);
            color.a = (Uint8)(150 + (90 * brightness) / 255);
        } else {
            continue;
        }
        if (!amiga_audio_vis_addSpectrumQuad(vertices,
                                              indices,
                                              vertexCount,
                                              indexCount,
                                              x,
                                              segmentY,
                                              w,
                                              drawH,
                                              color)) {
            return 0;
        }
    }

    return 1;
}

static int
amiga_audio_vis_drawSpectrumGeometry(e9ui_context_t *ctx, int x, int y, int w, int h)
{
    static SDL_Vertex vertices[AMIGA_AUDIO_VIS_SPECTRUM_MAX_VERTICES];
    static int indices[AMIGA_AUDIO_VIS_SPECTRUM_MAX_INDICES];
    int vertexCount = 0;
    int indexCount = 0;
    int bandGap = AMIGA_AUDIO_VIS_METER_SEGMENT_GAP;
    int bandW = (w - bandGap * (AMIGA_AUDIO_VIS_SPECTRUM_BANDS - 1)) / AMIGA_AUDIO_VIS_SPECTRUM_BANDS;
    if (!ctx || !ctx->renderer || w <= 0 || h <= 0) {
        return 0;
    }
    if (bandW <= 0) {
        bandW = 1;
        bandGap = 1;
    }

    for (int band = 0; band < AMIGA_AUDIO_VIS_SPECTRUM_BANDS; band++) {
        int bandX = x + band * (bandW + bandGap);
        int remainingW = x + w - bandX;
        int drawW = bandW;
        if (remainingW <= 0) {
            break;
        }
        if (drawW > remainingW) {
            drawW = remainingW;
        }
        if (!amiga_audio_vis_addSpectrumMeterGeometry(vertices,
                                                       indices,
                                                       &vertexCount,
                                                       &indexCount,
                                                       bandX,
                                                       y,
                                                       drawW,
                                                       h,
                                                       amiga_audio_vis_state.spectrumLevels[band],
                                                       band)) {
            return 0;
        }
    }

    if (vertexCount == 0 || indexCount == 0) {
        return 1;
    }
    return SDL_RenderGeometry(ctx->renderer, NULL, vertices, vertexCount, indices, indexCount) == 0;
}
#else
static int
amiga_audio_vis_drawSpectrumGeometry(e9ui_context_t *ctx, int x, int y, int w, int h)
{
    (void)ctx;
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    return 0;
}
#endif

static void
amiga_audio_vis_drawSpectrum(e9ui_context_t *ctx, TTF_Font *font, int x, int y, int w, int h)
{
    if (!ctx || !ctx->renderer || w <= 0 || h <= 0) {
        return;
    }

    int labelW = AMIGA_AUDIO_VIS_LABEL_WIDTH;
    int labelPad = AMIGA_AUDIO_VIS_LABEL_PAD;
    int gap = AMIGA_AUDIO_VIS_LABEL_GAP;
    int meterX = x + labelW + gap;
    int meterW = w - labelW - gap;
    int textH = font ? TTF_FontHeight(font) : 16;
    if (textH <= 0) {
        textH = 16;
    }

    if (!amiga_audio_vis_state.spectrumEnabled) {
        amiga_audio_vis_fillRect(ctx->renderer, x, y, labelW, h, 16, 16, 16, 230);
        amiga_audio_vis_drawTextClipped(ctx,
                                         font,
                                         x + labelPad,
                                         y + (h - textH) / 2,
                                         labelW - labelPad * 2,
                                         "EQ",
                                         e9ui->theme.button.text);
        if (meterW > 0) {
            amiga_audio_vis_fillRect(ctx->renderer, meterX, y, meterW, h, 18, 18, 18, 255);
            amiga_audio_vis_drawRect(ctx->renderer, meterX, y, meterW, h, 68, 68, 68, 255);
        }
        return;
    }

    if (meterW <= 0) {
        return;
    }

    amiga_audio_vis_fillRect(ctx->renderer, x, y, labelW, h, 16, 16, 16, 230);
    amiga_audio_vis_drawTextClipped(ctx,
                                     font,
                                     x + labelPad,
                                     y + (h - textH) / 2,
                                     labelW - labelPad * 2,
                                     "EQ",
                                     e9ui->theme.button.text);

    if (amiga_audio_vis_ensureSpectrumStaticTexture(ctx, meterW, h)) {
        SDL_Rect dst = { meterX, y, meterW, h };
        SDL_RenderCopy(ctx->renderer, amiga_audio_vis_state.spectrumStaticTexture, NULL, &dst);

        if (amiga_audio_vis_drawSpectrumGeometry(ctx, meterX, y, meterW, h)) {
            return;
        }
    }

    amiga_audio_vis_drawSpectrumContent(ctx, font, x, y, w, h);
}


static void
amiga_audio_vis_bodySyncCheckboxes(e9ui_component_t *self, e9ui_context_t *ctx)
{
    if (!self || !self->state) {
        return;
    }
    amiga_audio_vis_body_state_t *st = (amiga_audio_vis_body_state_t *)self->state;
    amiga_audio_vis_readMuteMask();
    st->suppressMuteCallbacks = 1;
    for (int rowIndex = 0; rowIndex < AMIGA_AUDIO_VIS_MUTE_ROW_COUNT; rowIndex++) {
        uint32_t muteBit = amiga_audio_vis_rowMuteMask(rowIndex);
        e9ui_checkbox_setSelected(st->muteCheckboxes[rowIndex],
                                  (amiga_audio_vis_state.muteMask & muteBit) ? 0 : 1,
                                  ctx);
    }
    if (st->spectrumCheckbox) {
        e9ui_checkbox_setSelected(st->spectrumCheckbox,
                                  amiga_audio_vis_state.spectrumEnabled ? 1 : 0,
                                  ctx);
    }
    st->suppressMuteCallbacks = 0;
}

static void
amiga_audio_vis_bodyLayout(e9ui_component_t *self, e9ui_context_t *ctx, e9ui_rect_t bounds)
{
    if (self) {
        self->bounds = bounds;
    }
    if (!self || !self->state) {
        return;
    }

    amiga_audio_vis_body_state_t *st = (amiga_audio_vis_body_state_t *)self->state;
    int pad = 16;
    int top = bounds.y + pad;
    int rowGap = 6;
    int rowH = amiga_audio_vis_bodyRowHeight(&bounds);
    int x = bounds.x + bounds.w - pad - AMIGA_AUDIO_VIS_CHECKBOX_WIDTH;
    for (int rowIndex = 0; rowIndex < AMIGA_AUDIO_VIS_MUTE_ROW_COUNT; rowIndex++) {
        if (st->muteCheckboxes[rowIndex] && st->muteCheckboxes[rowIndex]->layout) {
            e9ui_rect_t checkboxBounds = {
                x,
                top,
                AMIGA_AUDIO_VIS_CHECKBOX_WIDTH,
                rowH
            };
            st->muteCheckboxes[rowIndex]->layout(st->muteCheckboxes[rowIndex], ctx, checkboxBounds);
        }
        top += rowH + rowGap;
    }
    top += rowH + AMIGA_AUDIO_VIS_SPECTRUM_GAP;
    int spectrumH = amiga_audio_vis_spectrumHeight(&bounds);
    if (st->spectrumCheckbox && st->spectrumCheckbox->layout) {
        e9ui_rect_t checkboxBounds = {
            x,
            top,
            AMIGA_AUDIO_VIS_CHECKBOX_WIDTH,
            spectrumH
        };
        st->spectrumCheckbox->layout(st->spectrumCheckbox, ctx, checkboxBounds);
    }
    amiga_audio_vis_bodySyncCheckboxes(self, ctx);
}

static void
amiga_audio_vis_bodyRender(e9ui_component_t *self, e9ui_context_t *ctx)
{
    if (!self || !ctx || !ctx->renderer) {
        return;
    }

    e9ui_rect_t b = self->bounds;
    TTF_Font *font = e9ui->theme.text.source ? e9ui->theme.text.source : ctx->font;
    if (!font) {
        return;
    }
    SDL_Rect bodyClip = { b.x, b.y, b.w, b.h };
    SDL_Rect prevClip = { 0, 0, 0, 0 };
    int hadClip = SDL_RenderIsClipEnabled(ctx->renderer) ? 1 : 0;
    if (hadClip) {
        SDL_RenderGetClipRect(ctx->renderer, &prevClip);
        SDL_Rect clipped;
        if (SDL_IntersectRect(&prevClip, &bodyClip, &clipped)) {
            SDL_RenderSetClipRect(ctx->renderer, &clipped);
        } else {
            SDL_Rect empty = { 0, 0, 0, 0 };
            SDL_RenderSetClipRect(ctx->renderer, &empty);
        }
    } else {
        SDL_RenderSetClipRect(ctx->renderer, &bodyClip);
    }
    amiga_audio_vis_fillRect(ctx->renderer, b.x, b.y, b.w, b.h, 8, 8, 8, 255);
    if (!amiga_audio_vis_state.hasLastFrame) {
        amiga_audio_vis_drawTextClipped(ctx, font, b.x + 16, b.y + 16, b.w - 32,
                                         "NO AUDIO FRAME", e9ui->theme.button.text);
        if (hadClip) {
            SDL_RenderSetClipRect(ctx->renderer, &prevClip);
        } else {
            SDL_RenderSetClipRect(ctx->renderer, NULL);
        }
        return;
    }

    int pad = 16;
    int top = b.y + pad;
    int rowGap = 6;
    int rowH = amiga_audio_vis_bodyRowHeight(&b);
    int x = b.x + pad;
    int w = b.w - pad * 2;
    int sourceX = x;
    int sourceW = w - AMIGA_AUDIO_VIS_CHECKBOX_WIDTH - AMIGA_AUDIO_VIS_CHECKBOX_GAP;
    int meterIndex = 0;
    int rowIndex = 0;
    char tooltip[256];
    int showTooltip = 0;
    const e9k_debug_ami_audio_frame_t *frame = &amiga_audio_vis_state.lastFrame;
    amiga_audio_vis_readMuteMask();
    for (int ch = 0; ch < E9K_DEBUG_AMI_AUDIO_CHANNELS; ch++) {
        const e9k_debug_ami_audio_channel_t *c = &frame->ch[ch];
        char label[64];
        char note[8];
        double hz = libretro_host_amiga_audioChannelHz(frame, ch);
        libretro_host_amiga_audioNoteName(c->per, note, sizeof(note));
        snprintf(label, sizeof(label), "%d %c v%-2u %s %5.0fHz %s",
                 ch,
                 (ch == 0 || ch == 3) ? 'L' : 'R',
                 (unsigned)c->vol,
                 note,
                 hz,
                 c->dma ? "DMA" : (c->cpuWrites ? "CPU" : "off"));
        uint32_t muteBit = amiga_audio_vis_rowMuteMask(rowIndex++);
        amiga_audio_vis_drawSource(ctx, font, sourceX, top, sourceW, rowH, label, c->peak, 0, 0, meterIndex,
                                   (amiga_audio_vis_state.muteMask & muteBit) ? 1 : 0);
        if (amiga_audio_vis_pointInRect(ctx->mouseX, ctx->mouseY, x, top, sourceW, rowH)) {
            char where[96];
            where[0] = '\0';
            if (!module_describeAddr(c->lc, where, (int)sizeof(where))) {
                where[0] = '\0';
            }
            snprintf(tooltip, sizeof(tooltip),
                     "Audio %d: sample $%06X%s%s%s, %u words, period %u (%.1f Hz)%s, volume %u, %u loops, %u CPU writes",
                     ch,
                     (unsigned)c->lc,
                     where[0] ? " (" : "",
                     where,
                     where[0] ? ")" : "",
                     (unsigned)c->len,
                     (unsigned)c->per,
                     hz,
                     c->attached ? ", modulates the next channel" : "",
                     (unsigned)c->vol,
                     (unsigned)c->loops,
                     (unsigned)c->cpuWrites);
            showTooltip = 1;
        }
        meterIndex += 1;
        top += rowH + rowGap;
    }
    amiga_audio_vis_drawSource(ctx, font, sourceX, top, sourceW, rowH, "OUTPUT L/R", frame->peakL, frame->peakR, 1,
                               meterIndex, 0);
    top += rowH + AMIGA_AUDIO_VIS_SPECTRUM_GAP;
    int spectrumH = amiga_audio_vis_spectrumHeight(&b);
    amiga_audio_vis_drawSpectrum(ctx, font, sourceX, top, sourceW, spectrumH);
    if (self->children) {
        e9ui_child_iterator iter;
        if (e9ui_child_iterateChildren(self, &iter)) {
            for (e9ui_child_iterator *it = e9ui_child_interateNext(&iter);
                 it;
                 it = e9ui_child_interateNext(&iter)) {
                if (it->child && !e9ui_getHidden(it->child) && it->child->render) {
                    it->child->render(it->child, ctx);
                }
            }
        }
    }
    if (showTooltip) {
        amiga_audio_vis_drawTooltip(ctx, font, ctx->mouseX, ctx->mouseY, tooltip);
    }
    if (hadClip) {
        SDL_RenderSetClipRect(ctx->renderer, &prevClip);
    } else {
        SDL_RenderSetClipRect(ctx->renderer, NULL);
    }
}

static void
amiga_audio_vis_bodyDtor(e9ui_component_t *self, e9ui_context_t *ctx)
{
    (void)ctx;
    if (!self) {
        return;
    }
    alloc_free(self->state);
    self->state = NULL;
}

static void
amiga_audio_vis_muteCheckboxChanged(e9ui_component_t *self, e9ui_context_t *ctx, int selected, void *user)
{
    (void)self;
    (void)ctx;
    if (!user || !amiga_audio_vis_state.body || !amiga_audio_vis_state.body->state) {
        return;
    }

    amiga_audio_vis_body_state_t *st = (amiga_audio_vis_body_state_t *)amiga_audio_vis_state.body->state;
    if (st->suppressMuteCallbacks) {
        return;
    }

    int rowIndex = *(int *)user;
    uint32_t muteBit = amiga_audio_vis_rowMuteMask(rowIndex);
    if (!muteBit) {
        return;
    }
    if (selected) {
        amiga_audio_vis_state.muteMask &= ~muteBit;
    } else {
        amiga_audio_vis_state.muteMask |= muteBit;
    }
    amiga_audio_vis_applyMuteMask();
    amiga_audio_vis_bodySyncCheckboxes(amiga_audio_vis_state.body, ctx);
}

static void
amiga_audio_vis_spectrumCheckboxChanged(e9ui_component_t *self, e9ui_context_t *ctx, int selected, void *user)
{
    (void)self;
    (void)user;
    if (!amiga_audio_vis_state.body || !amiga_audio_vis_state.body->state) {
        return;
    }

    amiga_audio_vis_body_state_t *st = (amiga_audio_vis_body_state_t *)amiga_audio_vis_state.body->state;
    if (st->suppressMuteCallbacks) {
        return;
    }

    int enabled = selected ? 1 : 0;
    if (amiga_audio_vis_state.spectrumEnabled == enabled) {
        return;
    }

    amiga_audio_vis_state.spectrumEnabled = enabled;
    memset(amiga_audio_vis_state.spectrumLevels, 0, sizeof(amiga_audio_vis_state.spectrumLevels));
    memset(amiga_audio_vis_state.spectrumBrightness, 0, sizeof(amiga_audio_vis_state.spectrumBrightness));
    if (!amiga_audio_vis_state.spectrumEnabled) {
        amiga_audio_vis_destroySpectrumStaticTexture();
    }
    amiga_audio_vis_bodySyncCheckboxes(amiga_audio_vis_state.body, ctx);
}

static e9ui_component_t *
amiga_audio_vis_makeBody(void)
{
    e9ui_component_t *body = (e9ui_component_t *)alloc_calloc(1, sizeof(*body));
    if (!body) {
        return NULL;
    }
    amiga_audio_vis_body_state_t *st = (amiga_audio_vis_body_state_t *)alloc_calloc(1, sizeof(*st));
    if (!st) {
        alloc_free(body);
        return NULL;
    }
    body->name = "amiga_audio_vis_body";
    body->state = st;
    body->layout = amiga_audio_vis_bodyLayout;
    body->render = amiga_audio_vis_bodyRender;
    body->dtor = amiga_audio_vis_bodyDtor;
    for (int rowIndex = 0; rowIndex < AMIGA_AUDIO_VIS_MUTE_ROW_COUNT; rowIndex++) {
        int *rowUser = (int *)alloc_alloc(sizeof(*rowUser));
        if (!rowUser) {
            e9ui_childDestroy(body, &e9ui->ctx);
            return NULL;
        }
        *rowUser = rowIndex;
        st->muteCheckboxes[rowIndex] = e9ui_checkbox_make(NULL, 1, amiga_audio_vis_muteCheckboxChanged, rowUser);
        if (!st->muteCheckboxes[rowIndex]) {
            alloc_free(rowUser);
            e9ui_childDestroy(body, &e9ui->ctx);
            return NULL;
        }
        e9ui_child_add(body, st->muteCheckboxes[rowIndex], rowUser);
    }
    st->spectrumCheckbox = e9ui_checkbox_make(NULL,
                                              amiga_audio_vis_state.spectrumEnabled ? 1 : 0,
                                              amiga_audio_vis_spectrumCheckboxChanged,
                                              NULL);
    if (!st->spectrumCheckbox) {
        e9ui_childDestroy(body, &e9ui->ctx);
        return NULL;
    }
    e9ui_child_add(body, st->spectrumCheckbox, NULL);
    return body;
}

static void
amiga_audio_vis_windowCloseRequested(e9ui_window_t *window, void *user)
{
    (void)window;
    (void)user;
    amiga_audio_vis_toggle();
}

/* The window's own options on the right-click menu (context_menu.c): the channels, as its mute boxes. */
static void
amiga_audio_vis_menuChannel(void *user, int ch)
{
    (void)user;
    amiga_custom_ui_setAudioChannelEnabled(ch, !amiga_custom_ui_getAudioChannelEnabled(ch));
    amiga_audio_vis_readMuteMask();
}

static void
amiga_audio_vis_fillMenu(struct e9ui_menu *menu, void *user)
{
    (void)user;
    e9ui_menu_addHeader(menu, "Channels heard");
    for (int ch = 0; ch < 4; ch++) {
        char label[24];
        snprintf(label, sizeof(label), "Audio %d", ch);
        e9ui_menu_addItem(menu, label, ch == 0 || ch == 3 ? "left" : "right",
                          amiga_custom_ui_getAudioChannelEnabled(ch) ? E9UI_MENU_CHECKED : 0, amiga_audio_vis_menuChannel,
                          NULL, ch);
    }
}

void
amiga_audio_vis_toggle(void)
{
    if (!amiga_audio_vis_state.windowState.open) {
        amiga_audio_vis_state.windowState.windowHost = e9ui_windowCreate(amiga_audio_vis_windowBackend());
        if (!amiga_audio_vis_state.windowState.windowHost) {
            return;
        }
        e9ui_windowSetMinSize(amiga_audio_vis_state.windowState.windowHost,
                              AMIGA_AUDIO_VIS_MIN_WIDTH,
                              AMIGA_AUDIO_VIS_MIN_HEIGHT);
        amiga_audio_vis_state.spectrumEnabled = 1;
        amiga_audio_vis_state.body = amiga_audio_vis_makeBody();
        if (!amiga_audio_vis_state.body) {
            e9ui_windowDestroy(amiga_audio_vis_state.windowState.windowHost);
            amiga_audio_vis_state.windowState.windowHost = NULL;
            return;
        }
        e9ui_rect_t rect = e9ui_windowResolveStateOpenRect(&e9ui->ctx,
                                                           amiga_audio_vis_windowDefaultRect(&e9ui->ctx),
                                                           &amiga_audio_vis_state.windowState);
        e9ui_windowOpen(amiga_audio_vis_state.windowState.windowHost,
                        "AUDIO",
                        rect,
                        amiga_audio_vis_state.body,
                        amiga_audio_vis_windowCloseRequested,
                        NULL,
                        &e9ui->ctx);
        e9ui_windowSetMenuFiller(amiga_audio_vis_state.windowState.windowHost, amiga_audio_vis_fillMenu, NULL);
        amiga_audio_vis_state.windowState.open = 1;
        amiga_audio_vis_readMuteMask();
        amiga_audio_vis_state.hasLastFrame = 0;
        amiga_audio_vis_resetSegmentBrightness();
        libretro_host_amiga_audioUse(LIBRETRO_HOST_AMIGA_AUDIO_USER_WINDOW, 1);
    } else {
        amiga_audio_vis_saveWindowRectIfChanged();
        libretro_host_amiga_audioUse(LIBRETRO_HOST_AMIGA_AUDIO_USER_WINDOW, 0);
        amiga_audio_vis_destroySpectrumStaticTexture();
        if (amiga_audio_vis_state.windowState.windowHost) {
            e9ui_windowDestroy(amiga_audio_vis_state.windowState.windowHost);
            amiga_audio_vis_state.windowState.windowHost = NULL;
        }
        amiga_audio_vis_state.body = NULL;
        amiga_audio_vis_state.windowState.open = 0;
        amiga_audio_vis_state.hasLastFrame = 0;
        amiga_audio_vis_resetSegmentBrightness();
    }
}

int
amiga_audio_vis_isOpen(void)
{
    return amiga_audio_vis_state.windowState.open ? 1 : 0;
}

void
amiga_audio_vis_render(const e9k_debug_ami_audio_frame_t *frame)
{
    if (!amiga_audio_vis_state.windowState.open || !frame) {
        return;
    }
    amiga_audio_vis_saveWindowRectIfChanged();
    if (!amiga_audio_vis_state.hasLastFrame || frame->frameNo != amiga_audio_vis_state.lastFrame.frameNo) {
        amiga_audio_vis_updateVisualStateAll(frame);
    }
    amiga_audio_vis_state.lastFrame = *frame;
    amiga_audio_vis_state.hasLastFrame = 1;
}

void
amiga_audio_vis_persistConfig(FILE *file)
{
    if (!file) {
        return;
    }
    e9ui_windowPersistStateRect(file,
                                "comp.amiga_audio_vis",
                                &amiga_audio_vis_state.windowState,
                                &e9ui->ctx);
}

int
amiga_audio_vis_loadConfigProperty(const char *prop, const char *value)
{
    int intValue = 0;
    if (!prop || !value) {
        return 0;
    }
    if (strcmp(prop, "win_x") == 0) {
        if (!amiga_audio_vis_parseInt(value, &intValue)) {
            return 0;
        }
        amiga_audio_vis_state.windowState.winX = intValue;
        amiga_audio_vis_state.windowState.winHasSaved =
            e9ui_windowHasSavedPosition(amiga_audio_vis_state.windowState.winX,
                                        amiga_audio_vis_state.windowState.winY);
        return 1;
    }
    if (strcmp(prop, "win_y") == 0) {
        if (!amiga_audio_vis_parseInt(value, &intValue)) {
            return 0;
        }
        amiga_audio_vis_state.windowState.winY = intValue;
        amiga_audio_vis_state.windowState.winHasSaved =
            e9ui_windowHasSavedPosition(amiga_audio_vis_state.windowState.winX,
                                        amiga_audio_vis_state.windowState.winY);
        return 1;
    }
    if (strcmp(prop, "win_w") == 0) {
        if (!amiga_audio_vis_parseInt(value, &intValue)) {
            return 0;
        }
        amiga_audio_vis_state.windowState.winW = intValue;
        return 1;
    }
    if (strcmp(prop, "win_h") == 0) {
        if (!amiga_audio_vis_parseInt(value, &intValue)) {
            return 0;
        }
        amiga_audio_vis_state.windowState.winH = intValue;
        return 1;
    }
    return 0;
}

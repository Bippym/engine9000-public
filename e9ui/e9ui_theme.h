/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * See COPYING for license details
 */

#pragma once

#include <stdint.h>
#include <SDL.h>
#include <SDL_ttf.h>

typedef struct e9k_theme_button {
    uint32_t  mask;
    SDL_Color highlight;
    SDL_Color background;
    SDL_Color pressedBackground;
    SDL_Color shadow;
    SDL_Color text;
    int       borderRadius;
    int       fontSize;
    int       padding;
    const char *fontAsset;
    int       fontStyle;
    TTF_Font *font;
} e9k_theme_button_t;

#define E9K_THEME_BUTTON_MASK_HIGHLIGHT        (1u << 0)
#define E9K_THEME_BUTTON_MASK_BACKGROUND       (1u << 1)
#define E9K_THEME_BUTTON_MASK_PRESSED          (1u << 2)
#define E9K_THEME_BUTTON_MASK_SHADOW           (1u << 3)
#define E9K_THEME_BUTTON_MASK_TEXT             (1u << 4)
#define E9K_THEME_BUTTON_MASK_RADIUS           (1u << 5)
#define E9K_THEME_BUTTON_MASK_FONT_SIZE        (1u << 6)
#define E9K_THEME_BUTTON_MASK_PADDING          (1u << 7)
#define E9K_THEME_BUTTON_MASK_FONT_ASSET       (1u << 8)
#define E9K_THEME_BUTTON_MASK_FONT_STYLE       (1u << 9)
#define E9K_THEME_BUTTON_MASK_FONT             (1u << 10)
#define E9K_THEME_BUTTON_MASK_ALL              (0x7FFu)

typedef struct e9k_theme_text {
    int       fontSize;
    const char *fontAsset;
    int       fontStyle;
    TTF_Font *source;
    TTF_Font *console;
    TTF_Font *prompt;
    /* code and hex panels: the same as the text font unless the host sets its own */
    int       codeFontSize;
    const char *codeFontAsset;
    TTF_Font *code;
    /* small text (tooltips, status bar, logs), loaded as ctx.font */
    int       smallFontSize;
    const char *smallFontAsset;
} e9k_theme_text_t;

typedef struct e9k_theme_titlebar {
    SDL_Color background;
    SDL_Color text;
} e9k_theme_titlebar_t;

typedef struct e9k_theme_checkbox {
    int margin;
    int textGap;
} e9k_theme_checkbox_t;

typedef struct e9k_theme_disabled {
    float borderScale;
    float fillScale;
    float textScale;
} e9k_theme_disabled_t;


void
e9ui_theme_loadFonts(void);

void
e9ui_theme_unloadFonts(void);

void
e9ui_theme_reloadFonts(void);

/* Pixels for a font of this logical size (display scale only, not the layout scale below). */
int
e9ui_theme_scaledFontSize(int baseSize);

/* Opens assets/... or an absolute path; NULL (with an error printed) when neither it nor the fallback opens. */
TTF_Font *
e9ui_theme_openFontAsset(const char *asset, const char *fallback, int size, int style);

/* Raised by every font reload, for components that keep a font of their own. */
int
e9ui_theme_fontGeneration(void);

/* Close a font later: at the second reload from now, so pointers cached for a frame stay valid. */
void
e9ui_theme_retireFont(TTF_Font *font);

/* How much larger than the default the interface text is: e9ui_scale_px grows row heights and widths by it.
   1 by default; smaller text keeps the default layout. */
void
e9ui_theme_setLayoutScale(float scale);

float
e9ui_theme_layoutScale(void);

/* A width in pixels worked out when the layout scale was scaleThen, for the scale now. */
int
e9ui_theme_rescaleWidth(int width, float scaleThen);

void
e9ui_theme_ctor(void);

const e9k_theme_button_t *
e9ui_theme_button_preset_red(void);

const e9k_theme_button_t *
e9ui_theme_button_preset_green(void);

const e9k_theme_button_t *
e9ui_theme_button_preset_profile_active(void);




/*
 * COPYRIGHT © 2026 Enable Software Pty Ltd - All Rights Reserved
 *
 * https://github.com/alpine9000/engine9000-public
 *
 * See COPYING for license details
 */

#include "e9ui.h"

static const e9k_theme_button_t kThemeButtonRed = {
    .mask = E9K_THEME_BUTTON_MASK_HIGHLIGHT |
            E9K_THEME_BUTTON_MASK_BACKGROUND |
            E9K_THEME_BUTTON_MASK_PRESSED |
            E9K_THEME_BUTTON_MASK_SHADOW,
    .background = (SDL_Color){0xC6, 0x28, 0x28, 0xFF},
    .pressedBackground = (SDL_Color){0xA6, 0x08, 0x08, 0xFF},
    .highlight = (SDL_Color){0xE6, 0x4C, 0x4C, 0xFF},
    .shadow = (SDL_Color){0x6D, 0x1C, 0x1C, 0xFF}
};

static const e9k_theme_button_t kThemeButtonGreen = {
    .mask = E9K_THEME_BUTTON_MASK_HIGHLIGHT |
            E9K_THEME_BUTTON_MASK_BACKGROUND |
            E9K_THEME_BUTTON_MASK_PRESSED |
            E9K_THEME_BUTTON_MASK_SHADOW,
    .background = (SDL_Color){0x1B, 0x8F, 0x3A, 0xFF},
    .pressedBackground = (SDL_Color){0x13, 0x6F, 0x2D, 0xFF},
    .highlight = (SDL_Color){0x3D, 0xB5, 0x59, 0xFF},
    .shadow = (SDL_Color){0x0D, 0x4F, 0x1F, 0xFF}
};

static const e9k_theme_button_t kThemeButtonProfileActive = {
    .mask = E9K_THEME_BUTTON_MASK_HIGHLIGHT |
            E9K_THEME_BUTTON_MASK_BACKGROUND |
            E9K_THEME_BUTTON_MASK_PRESSED |
            E9K_THEME_BUTTON_MASK_SHADOW,
    .highlight = (SDL_Color){0x71, 0x9E, 0xF2, 0xFF},
    .background = (SDL_Color){0x2C, 0x63, 0xD2, 0xFF},
    .pressedBackground = (SDL_Color){0x1E, 0x47, 0xA8, 0xFF},
    .shadow = (SDL_Color){0x1A, 0x2C, 0x5A, 0xFF}
};

const e9k_theme_button_t *
e9ui_theme_button_preset_red(void)
{
    return &kThemeButtonRed;
}

const e9k_theme_button_t *
e9ui_theme_button_preset_green(void)
{
    return &kThemeButtonGreen;
}

const e9k_theme_button_t *
e9ui_theme_button_preset_profile_active(void)
{
    return &kThemeButtonProfileActive;
}

/* fonts replaced by a reload: [0] the last one's, [1] being collected */
#define E9UI_THEME_RETIRED_MAX 32
static TTF_Font *e9ui_theme_retired[2][E9UI_THEME_RETIRED_MAX];
static int e9ui_theme_retiredCount[2];
static int e9ui_theme_generation = 0;
static float e9ui_theme_layoutScaleValue = 1.0f;

int
e9ui_theme_scaledFontSize(int baseSize)
{
    if (baseSize <= 0) {
        return 1;
    }
    float scale = e9ui->ctx.dpiScale;
    if (scale <= 1.0f) {
        return baseSize;
    }
    int scaled = (int)(baseSize * scale + 0.5f);
    return scaled > 0 ? scaled : 1;
}

static int
e9ui_theme_isAbsolutePath(const char *path)
{
    return path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':');
}

static TTF_Font *
e9ui_theme_openFontPath(const char *asset, int size)
{
    char path[PATH_MAX];
    if (e9ui_theme_isAbsolutePath(asset)) {
        snprintf(path, sizeof(path), "%s", asset);
    } else if (!file_getAssetPath(asset, path, sizeof(path))) {
        debug_error("Theme: could not resolve font path %s", asset);
        return NULL;
    }
    TTF_Font *font = TTF_OpenFont(path, size);
    if (!font) {
        debug_error("Failed to load font at %s", path);
    }
    return font;
}

TTF_Font *
e9ui_theme_openFontAsset(const char *asset, const char *fallback, int size, int style)
{
    const char *useAsset = (asset && *asset) ? asset : fallback;
    if (!useAsset || !*useAsset) {
        return NULL;
    }
    TTF_Font *font = e9ui_theme_openFontPath(useAsset, size);
    if (!font && fallback && *fallback && strcmp(useAsset, fallback) != 0) {
        font = e9ui_theme_openFontPath(fallback, size);
    }
    if (font && style != TTF_STYLE_NORMAL) {
        TTF_SetFontStyle(font, style);
    }
    return font;
}

int
e9ui_theme_fontGeneration(void)
{
    return e9ui_theme_generation;
}

void
e9ui_theme_setLayoutScale(float scale)
{
    e9ui_theme_layoutScaleValue = scale > 1.0f ? scale : 1.0f;
}

float
e9ui_theme_layoutScale(void)
{
    return e9ui_theme_layoutScaleValue;
}

int
e9ui_theme_rescaleWidth(int width, float scaleThen)
{
    if (scaleThen <= 0.0f || scaleThen == e9ui_theme_layoutScaleValue) {
        return width;
    }
    return (int)((float)width * e9ui_theme_layoutScaleValue / scaleThen + 0.5f);
}

static void
e9ui_theme_closeRetired(int slot)
{
    for (int i = 0; i < e9ui_theme_retiredCount[slot]; ++i) {
        TTF_CloseFont(e9ui_theme_retired[slot][i]);
    }
    e9ui_theme_retiredCount[slot] = 0;
}

void
e9ui_theme_retireFont(TTF_Font *font)
{
    if (!font) {
        return;
    }
    if (e9ui_theme_retiredCount[1] >= E9UI_THEME_RETIRED_MAX) {
        TTF_CloseFont(font);
        return;
    }
    e9ui_theme_retired[1][e9ui_theme_retiredCount[1]++] = font;
}

void
e9ui_theme_loadFonts(void)
{
    // Button font
    if (e9ui->theme.button.font) {
        TTF_CloseFont(e9ui->theme.button.font);
        e9ui->theme.button.font = NULL;
    }
    int baseButton = e9ui->theme.button.fontSize > 0 ? e9ui->theme.button.fontSize : 18;
    int bsize = e9ui_theme_scaledFontSize(baseButton);
    e9ui->theme.button.font = e9ui_theme_openFontAsset(e9ui->theme.button.fontAsset,
                                                          E9UI_THEME_BUTTON_FONT_ASSET,
                                                          bsize,
                                                          e9ui->theme.button.fontStyle);
    // Mini button font
    if (e9ui->theme.miniButton.font) {
        TTF_CloseFont(e9ui->theme.miniButton.font);
        e9ui->theme.miniButton.font = NULL;
    }
    int baseMini = e9ui->theme.miniButton.fontSize > 0 ? e9ui->theme.miniButton.fontSize : baseButton;
    int msize = e9ui_theme_scaledFontSize(baseMini);
    const char *miniFallback = e9ui->theme.button.fontAsset ? e9ui->theme.button.fontAsset : E9UI_THEME_MINI_BUTTON_FONT_ASSET;
    e9ui->theme.miniButton.font = e9ui_theme_openFontAsset(e9ui->theme.miniButton.fontAsset,
                                                              miniFallback,
                                                              msize,
                                                              e9ui->theme.miniButton.fontStyle);
    // Micro button font
    if (e9ui->theme.microButton.font) {
        TTF_CloseFont(e9ui->theme.microButton.font);
        e9ui->theme.microButton.font = NULL;
    }
    int baseMicro = e9ui->theme.microButton.fontSize > 0 ? e9ui->theme.microButton.fontSize : baseMini;
    int xsize = e9ui_theme_scaledFontSize(baseMicro);
    const char *microFallback = e9ui->theme.button.fontAsset ? e9ui->theme.button.fontAsset : E9UI_THEME_MICRO_BUTTON_FONT_ASSET;
    e9ui->theme.microButton.font = e9ui_theme_openFontAsset(e9ui->theme.microButton.fontAsset,
                                                               microFallback,
                                                               xsize,
                                                               e9ui->theme.microButton.fontStyle);
    // Nano button font
    if (e9ui->theme.nanoButton.font) {
        TTF_CloseFont(e9ui->theme.nanoButton.font);
        e9ui->theme.nanoButton.font = NULL;
    }
    int baseNano = e9ui->theme.nanoButton.fontSize > 0 ? e9ui->theme.nanoButton.fontSize : baseMicro;
    int nsize = e9ui_theme_scaledFontSize(baseNano);
    const char *nanoFallback = e9ui->theme.button.fontAsset ? e9ui->theme.button.fontAsset : E9UI_THEME_NANO_BUTTON_FONT_ASSET;
    e9ui->theme.nanoButton.font = e9ui_theme_openFontAsset(e9ui->theme.nanoButton.fontAsset,
                                                              nanoFallback,
                                                              nsize,
                                                              e9ui->theme.nanoButton.fontStyle);
    // Text fonts default to button font size if not explicitly set
    int baseText = e9ui->theme.text.fontSize > 0 ? e9ui->theme.text.fontSize : baseButton;
    int tsize = e9ui_theme_scaledFontSize(baseText);
    if (e9ui->theme.text.source) {
        TTF_CloseFont(e9ui->theme.text.source);
        e9ui->theme.text.source = NULL;
    }
    if (e9ui->theme.text.console) {
        TTF_CloseFont(e9ui->theme.text.console);
        e9ui->theme.text.console = NULL;
    }
    if (e9ui->theme.text.prompt) {
        TTF_CloseFont(e9ui->theme.text.prompt);
        e9ui->theme.text.prompt = NULL;
    }
    e9ui->theme.text.source = e9ui_theme_openFontAsset(e9ui->theme.text.fontAsset,
                                                          E9UI_THEME_TEXT_FONT_ASSET,
                                                          tsize,
                                                          e9ui->theme.text.fontStyle);
    e9ui->theme.text.console = e9ui_theme_openFontAsset(e9ui->theme.text.fontAsset,
                                                           E9UI_THEME_TEXT_FONT_ASSET,
                                                           tsize,
                                                           e9ui->theme.text.fontStyle);
    e9ui->theme.text.prompt = e9ui_theme_openFontAsset(e9ui->theme.text.fontAsset,
                                                         E9UI_THEME_TEXT_FONT_ASSET,
                                                         tsize,
                                                         e9ui->theme.text.fontStyle);
    if (e9ui->theme.text.code) {
        TTF_CloseFont(e9ui->theme.text.code);
        e9ui->theme.text.code = NULL;
    }
    int baseCode = e9ui->theme.text.codeFontSize > 0 ? e9ui->theme.text.codeFontSize : baseText;
    const char *codeAsset = e9ui->theme.text.codeFontAsset ? e9ui->theme.text.codeFontAsset
                                                           : e9ui->theme.text.fontAsset;
    e9ui->theme.text.code = e9ui_theme_openFontAsset(codeAsset,
                                                     E9UI_THEME_TEXT_FONT_ASSET,
                                                     e9ui_theme_scaledFontSize(baseCode),
                                                     e9ui->theme.text.fontStyle);
}

void
e9ui_theme_unloadFonts(void)
{
    e9ui_theme_closeRetired(0);
    e9ui_theme_closeRetired(1);
    if (e9ui->theme.text.code) {
        TTF_CloseFont(e9ui->theme.text.code);
        e9ui->theme.text.code = NULL;
    }
    if (e9ui->theme.button.font) {
        TTF_CloseFont(e9ui->theme.button.font);
        e9ui->theme.button.font = NULL;
    }
    if (e9ui->theme.miniButton.font) {
        TTF_CloseFont(e9ui->theme.miniButton.font);
        e9ui->theme.miniButton.font = NULL;
    }
    if (e9ui->theme.microButton.font) {
        TTF_CloseFont(e9ui->theme.microButton.font);
        e9ui->theme.microButton.font = NULL;
    }
    if (e9ui->theme.nanoButton.font) {
        TTF_CloseFont(e9ui->theme.nanoButton.font);
        e9ui->theme.nanoButton.font = NULL;
    }
    if (e9ui->theme.text.source) {
        TTF_CloseFont(e9ui->theme.text.source);
        e9ui->theme.text.source = NULL;
    }
    if (e9ui->theme.text.console) {
        TTF_CloseFont(e9ui->theme.text.console);
        e9ui->theme.text.console = NULL;
    }
    if (e9ui->theme.text.prompt) {
        TTF_CloseFont(e9ui->theme.text.prompt);
        e9ui->theme.text.prompt = NULL;
    }
}

void
e9ui_theme_reloadFonts(void)
{
    TTF_Font **fonts[] = {
        &e9ui->theme.button.font, &e9ui->theme.miniButton.font, &e9ui->theme.microButton.font,
        &e9ui->theme.nanoButton.font, &e9ui->theme.text.source, &e9ui->theme.text.console,
        &e9ui->theme.text.prompt, &e9ui->theme.text.code
    };
    e9ui_theme_closeRetired(0);
    for (size_t i = 0; i < sizeof(fonts) / sizeof(fonts[0]); ++i) {
        e9ui_theme_retireFont(*fonts[i]);
        *fonts[i] = NULL;
    }
    memcpy(e9ui_theme_retired[0], e9ui_theme_retired[1], sizeof(e9ui_theme_retired[0]));
    e9ui_theme_retiredCount[0] = e9ui_theme_retiredCount[1];
    e9ui_theme_retiredCount[1] = 0;
    e9ui_theme_generation++;
    e9ui_theme_loadFonts();
    e9ui_text_cache_clear();
}

void
e9ui_theme_ctor(void)
{
    // Theme defaults
    e9ui->theme.button.mask = 0;
    e9ui->theme.button.highlight = E9UI_THEME_BUTTON_HIGHLIGHT_COLOR;
    e9ui->theme.button.background = E9UI_THEME_BUTTON_BACKGROUND_COLOR;
    e9ui->theme.button.pressedBackground = E9UI_THEME_BUTTON_PRESSED_COLOR;
    e9ui->theme.button.shadow = E9UI_THEME_BUTTON_SHADOW_COLOR;
    e9ui->theme.button.text = E9UI_THEME_BUTTON_TEXT_COLOR;
    e9ui->theme.button.borderRadius = E9UI_THEME_BUTTON_BORDER_RADIUS;
    e9ui->theme.button.fontSize = E9UI_THEME_BUTTON_FONT_SIZE;
    e9ui->theme.button.font = NULL;
    e9ui->theme.button.padding = E9UI_THEME_BUTTON_PADDING;
    e9ui->theme.button.fontAsset = E9UI_THEME_BUTTON_FONT_ASSET;
    e9ui->theme.button.fontStyle = E9UI_THEME_BUTTON_FONT_STYLE;
    e9ui->theme.miniButton.mask = 0;
    e9ui->theme.miniButton.highlight = e9ui->theme.button.highlight;
    e9ui->theme.miniButton.background = e9ui->theme.button.background;
    e9ui->theme.miniButton.pressedBackground = e9ui->theme.button.pressedBackground;
    e9ui->theme.miniButton.shadow = e9ui->theme.button.shadow;
    e9ui->theme.miniButton.text = e9ui->theme.button.text;
    e9ui->theme.miniButton.borderRadius = e9ui->theme.button.borderRadius;
    e9ui->theme.miniButton.fontSize = E9UI_THEME_MINI_BUTTON_FONT_SIZE;
    e9ui->theme.miniButton.padding = E9UI_THEME_MINI_BUTTON_PADDING;
    e9ui->theme.miniButton.font = NULL;
    e9ui->theme.miniButton.fontAsset = E9UI_THEME_MINI_BUTTON_FONT_ASSET;
    e9ui->theme.miniButton.fontStyle = E9UI_THEME_MINI_BUTTON_FONT_STYLE;
    e9ui->theme.microButton.mask = 0;
    e9ui->theme.microButton.highlight = e9ui->theme.button.highlight;
    e9ui->theme.microButton.background = e9ui->theme.button.background;
    e9ui->theme.microButton.pressedBackground = e9ui->theme.button.pressedBackground;
    e9ui->theme.microButton.shadow = e9ui->theme.button.shadow;
    e9ui->theme.microButton.text = e9ui->theme.button.text;
    e9ui->theme.microButton.borderRadius = e9ui->theme.button.borderRadius;
    e9ui->theme.microButton.fontSize = E9UI_THEME_MICRO_BUTTON_FONT_SIZE;
    e9ui->theme.microButton.padding = E9UI_THEME_MICRO_BUTTON_PADDING;
    e9ui->theme.microButton.font = NULL;
    e9ui->theme.microButton.fontAsset = E9UI_THEME_MICRO_BUTTON_FONT_ASSET;
    e9ui->theme.microButton.fontStyle = E9UI_THEME_MICRO_BUTTON_FONT_STYLE;
    e9ui->theme.nanoButton.mask = 0;
    e9ui->theme.nanoButton.highlight = e9ui->theme.button.highlight;
    e9ui->theme.nanoButton.background = e9ui->theme.button.background;
    e9ui->theme.nanoButton.pressedBackground = e9ui->theme.button.pressedBackground;
    e9ui->theme.nanoButton.shadow = e9ui->theme.button.shadow;
    e9ui->theme.nanoButton.text = e9ui->theme.button.text;
    e9ui->theme.nanoButton.borderRadius = e9ui->theme.button.borderRadius;
    e9ui->theme.nanoButton.fontSize = E9UI_THEME_NANO_BUTTON_FONT_SIZE;
    e9ui->theme.nanoButton.padding = E9UI_THEME_NANO_BUTTON_PADDING;
    e9ui->theme.nanoButton.font = NULL;
    e9ui->theme.nanoButton.fontAsset = E9UI_THEME_NANO_BUTTON_FONT_ASSET;
    e9ui->theme.nanoButton.fontStyle = E9UI_THEME_NANO_BUTTON_FONT_STYLE;
    e9ui->theme.titlebar.background = E9UI_THEME_TITLEBAR_BACKGROUND;
    e9ui->theme.titlebar.text = E9UI_THEME_TITLEBAR_TEXT;
    e9ui->theme.text.fontSize = E9UI_THEME_TEXT_FONT_SIZE;
    e9ui->theme.text.fontAsset = E9UI_THEME_TEXT_FONT_ASSET;
    e9ui->theme.text.fontStyle = E9UI_THEME_TEXT_FONT_STYLE;
    e9ui->theme.text.source = NULL;
    e9ui->theme.text.console = NULL;
    e9ui->theme.text.prompt = NULL;
    e9ui->theme.text.codeFontSize = E9UI_THEME_TEXT_FONT_SIZE;
    e9ui->theme.text.codeFontAsset = E9UI_THEME_TEXT_FONT_ASSET;
    e9ui->theme.text.code = NULL;
    e9ui->theme.text.smallFontSize = E9UI_THEME_SMALL_FONT_SIZE;
    e9ui->theme.text.smallFontAsset = E9UI_THEME_SMALL_FONT_ASSET;
    e9ui_theme_setLayoutScale(1.0f);
    e9ui->theme.checkbox.margin = E9UI_THEME_CHECKBOX_MARGIN;
    e9ui->theme.checkbox.textGap = E9UI_THEME_CHECKBOX_TEXT_GAP;
    e9ui->theme.disabled.borderScale = E9UI_THEME_DISABLED_BORDER_SCALE;
    e9ui->theme.disabled.fillScale = E9UI_THEME_DISABLED_FILL_SCALE;
    e9ui->theme.disabled.textScale = E9UI_THEME_DISABLED_TEXT_SCALE;
    // UI layout defaults
    e9ui->layout.splitSrcConsole = E9UI_LAYOUT_SPLIT_SRC_CONSOLE;
    e9ui->layout.splitUpper = E9UI_LAYOUT_SPLIT_UPPER;
    e9ui->layout.splitRight = E9UI_LAYOUT_SPLIT_RIGHT;
    e9ui->layout.splitLr = E9UI_LAYOUT_SPLIT_LR;
    e9ui->layout.winX = E9UI_LAYOUT_WIN_X;
    e9ui->layout.winY = E9UI_LAYOUT_WIN_Y;
    e9ui->layout.winW = E9UI_LAYOUT_WIN_W;
    e9ui->layout.winH = E9UI_LAYOUT_WIN_H;    
}  

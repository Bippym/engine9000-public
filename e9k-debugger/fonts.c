/*
 * Fonts chosen by the user (see fonts.h): the choices, checking, applying to the theme, saving.
 *
 * See COPYING for license details
 */

#include "fonts.h"

#include <stdlib.h>
#include <string.h>

#include "debug.h"
#include "e9ui.h"

typedef struct fonts_entry {
    const char *id;
    const char *label;
    const char *file;   /* assets/... or a file name in one of the system's font folders */
    int uiOnly;         /* characters of different widths: no use for code */
} fonts_entry_t;

static const fonts_entry_t fonts_entries[] = {
    { "", "Roboto Mono SemiBold (default)", E9UI_THEME_TEXT_FONT_ASSET, 0 },
    { "roboto-light", "Roboto Mono Light", "assets/RobotoMono-Light.ttf", 0 },
    { "roboto-regular", "Roboto Mono Regular", "assets/RobotoMono-Regular.ttf", 0 },
    { "roboto-medium", "Roboto Mono Medium", "assets/RobotoMono-Medium.ttf", 0 },
    { "roboto-bold", "Roboto Mono Bold", "assets/RobotoMono-Bold.ttf", 0 },
    { "consolas", "Consolas", "consola.ttf", 0 },
    { "consolas-bold", "Consolas Bold", "consolab.ttf", 0 },
    { "cascadia-mono", "Cascadia Mono", "CascadiaMono.ttf", 0 },
    { "courier-new", "Courier New", "cour.ttf", 0 },
    { "courier-new-bold", "Courier New Bold", "courbd.ttf", 0 },
    { "lucida-console", "Lucida Console", "lucon.ttf", 0 },
    { "menlo", "Menlo", "Menlo.ttc", 0 },
    { "monaco", "Monaco", "Monaco.ttf", 0 },
    { "dejavu-sans-mono", "DejaVu Sans Mono", "DejaVuSansMono.ttf", 0 },
    { "liberation-mono", "Liberation Mono", "LiberationMono-Regular.ttf", 0 },
    { "segoe-ui", "Segoe UI", "segoeui.ttf", 1 },
    { "segoe-ui-semibold", "Segoe UI Semibold", "seguisb.ttf", 1 },
    { "verdana", "Verdana", "verdana.ttf", 1 },
    { "tahoma", "Tahoma", "tahoma.ttf", 1 },
    { "arial", "Arial", "arial.ttf", 1 },
};
#define FONTS_ENTRY_COUNT ((int)(sizeof(fonts_entries) / sizeof(fonts_entries[0])))

static fonts_setting_t fonts_settings[fonts_role_count] = {
    { "", FONTS_SIZE_DEFAULT },
    { "", FONTS_SIZE_DEFAULT }
};

/* the settings the config keeps */
static fonts_setting_t fonts_committed[fonts_role_count] = {
    { "", FONTS_SIZE_DEFAULT },
    { "", FONTS_SIZE_DEFAULT }
};

/* what the theme points at */
static char fonts_assets[fonts_role_count][FONTS_SPEC_MAX];

const char *
fonts_roleName(fonts_role_t role)
{
    return role == fonts_role_code ? "code" : "ui";
}

const fonts_setting_t *
fonts_get(fonts_role_t role)
{
    return &fonts_settings[role == fonts_role_code ? fonts_role_code : fonts_role_ui];
}

static const fonts_entry_t *
fonts_findEntry(const char *id)
{
    for (int i = 0; i < FONTS_ENTRY_COUNT; ++i) {
        if (SDL_strcasecmp(fonts_entries[i].id, id) == 0) {
            return &fonts_entries[i];
        }
    }
    return NULL;
}

int
fonts_isFile(const char *spec)
{
    return spec && *spec && !fonts_findEntry(spec);
}

const char *
fonts_describe(const char *spec)
{
    const fonts_entry_t *entry = fonts_findEntry(spec ? spec : "");
    return entry ? entry->label : spec;
}

static int
fonts_fileExists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return 0;
    }
    fclose(f);
    return 1;
}

static int
fonts_findSystemFont(const char *file, char *out, size_t cap)
{
    static const struct {
        const char *env;
        const char *dir;
    } dirs[] = {
        { "WINDIR", "/Fonts" },
        { "LOCALAPPDATA", "/Microsoft/Windows/Fonts" },
        { "HOME", "/.local/share/fonts" },
        { "HOME", "/Library/Fonts" },
        { NULL, "/System/Library/Fonts" },
        { NULL, "/Library/Fonts" },
        { NULL, "/usr/share/fonts/truetype/dejavu" },
        { NULL, "/usr/share/fonts/truetype/liberation" },
        { NULL, "/usr/share/fonts/TTF" },
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        const char *base = dirs[i].env ? getenv(dirs[i].env) : "";
        if (!base || (dirs[i].env && !*base)) {
            continue;
        }
        int n = snprintf(out, cap, "%s%s/%s", base, dirs[i].dir, file);
        if (n > 0 && (size_t)n < cap && fonts_fileExists(out)) {
            return 1;
        }
    }
    return 0;
}

/* Where the font's file is: assets/... or an absolute path. */
static int
fonts_resolve(const char *spec, char *out, size_t cap)
{
    const fonts_entry_t *entry = fonts_findEntry(spec);
    if (!entry) {
        snprintf(out, cap, "%s", spec);
        return 1;
    }
    if (strncmp(entry->file, "assets/", 7) == 0) {
        snprintf(out, cap, "%s", entry->file);
        return 1;
    }
    return fonts_findSystemFont(entry->file, out, cap);
}

static int
fonts_isAbsolutePath(const char *path)
{
    return path[0] == '/' || path[0] == '\\' || (path[0] && path[1] == ':');
}

/* Resolves the font and checks that the role can use it. */
static int
fonts_check(fonts_role_t role, const char *spec, char *out, size_t cap, char *err, size_t errCap)
{
    if (!fonts_resolve(spec, out, cap)) {
        snprintf(err, errCap, "%s is not installed", fonts_describe(spec));
        return 0;
    }
    if (strncmp(out, "assets/", 7) == 0) {
        return 1;
    }
    if (!fonts_isAbsolutePath(out)) {
        snprintf(err, errCap, "no font called %s, and a file needs its full path", spec);
        return 0;
    }
    if (!fonts_fileExists(out)) {
        snprintf(err, errCap, "cannot open %s", out);
        return 0;
    }
    TTF_Font *font = TTF_OpenFont(out, 32);
    if (!font) {
        snprintf(err, errCap, "%s is not a font file this can read", out);
        return 0;
    }
    int ok = 1;
    if (!TTF_GlyphIsProvided(font, 'A') || !TTF_GlyphIsProvided(font, '0')) {
        snprintf(err, errCap, "%s has no letters or digits", out);
        ok = 0;
    } else if (role == fonts_role_code) {
        int narrow = 0;
        int wide = 0;
        int digit = 0;
        TTF_SizeText(font, "iiiiiiii", &narrow, NULL);
        TTF_SizeText(font, "WWWWWWWW", &wide, NULL);
        TTF_SizeText(font, "00000000", &digit, NULL);
        /* a pixel or two of overhang at the ends is not a different width */
        if (abs(wide - narrow) > 8 || abs(wide - digit) > 8) {
            snprintf(err, errCap, "%s is not monospaced: code needs a font whose characters all have one width",
                     fonts_describe(spec));
            ok = 0;
        }
    }
    TTF_CloseFont(font);
    return ok;
}

static int
fonts_clampSize(int size)
{
    if (size < FONTS_SIZE_MIN) {
        return FONTS_SIZE_MIN;
    }
    return size > FONTS_SIZE_MAX ? FONTS_SIZE_MAX : size;
}

int
fonts_set(fonts_role_t role, const char *spec, int size, char *err, size_t errCap)
{
    char path[FONTS_SPEC_MAX];
    fonts_setting_t *setting = &fonts_settings[role];
    const char *want = spec ? spec : "";
    if (strlen(want) >= sizeof(setting->spec)) {
        snprintf(err, errCap, "the path is too long");
        return 0;
    }
    if (!fonts_check(role, want, path, sizeof(path), err, errCap)) {
        return 0;
    }
    if (want != setting->spec) {
        snprintf(setting->spec, sizeof(setting->spec), "%s", want);
    }
    setting->size = fonts_clampSize(size);
    return 1;
}

void
fonts_commit(void)
{
    memcpy(fonts_committed, fonts_settings, sizeof(fonts_committed));
}

int
fonts_revert(void)
{
    int changed = 0;
    for (int i = 0; i < fonts_role_count; ++i) {
        if (strcmp(fonts_settings[i].spec, fonts_committed[i].spec) != 0 ||
            fonts_settings[i].size != fonts_committed[i].size) {
            fonts_settings[i] = fonts_committed[i];
            changed = 1;
        }
    }
    return changed;
}

/* A theme size (16 for buttons, 14 for small text...) in proportion to the interface size. */
static int
fonts_scaled(int base, int size)
{
    int scaled = (base * size + FONTS_SIZE_DEFAULT / 2) / FONTS_SIZE_DEFAULT;
    return scaled > 0 ? scaled : 1;
}

/* How much wider this font sets text than the default one (1 when it is no wider): fixed widths in the layout are
   worked out for the default font. */
static float
fonts_widthFactor(const char *asset)
{
    static const char sample[] = "ADDRESS Overview Settings 0123456789";
    int width = 0;
    int defaultWidth = 0;
    TTF_Font *font = e9ui_theme_openFontAsset(asset, NULL, 64, TTF_STYLE_NORMAL);
    TTF_Font *defaultFont = e9ui_theme_openFontAsset(E9UI_THEME_TEXT_FONT_ASSET, NULL, 64, TTF_STYLE_NORMAL);
    if (font && defaultFont) {
        TTF_SizeText(font, sample, &width, NULL);
        TTF_SizeText(defaultFont, sample, &defaultWidth, NULL);
    }
    if (font) {
        TTF_CloseFont(font);
    }
    if (defaultFont) {
        TTF_CloseFont(defaultFont);
    }
    return defaultWidth > 0 && width > defaultWidth ? (float)width / (float)defaultWidth : 1.0f;
}

void
fonts_apply(void)
{
    int usable[fonts_role_count];
    for (int i = 0; i < fonts_role_count; ++i) {
        char err[FONTS_SPEC_MAX + 128];
        usable[i] = fonts_settings[i].spec[0] ? 1 : 0;
        if (usable[i] && !fonts_check((fonts_role_t)i, fonts_settings[i].spec, fonts_assets[i],
                                      sizeof(fonts_assets[i]), err, sizeof(err))) {
            debug_error("font: %s; using the default %s font", err, fonts_roleName((fonts_role_t)i));
            usable[i] = 0;
        }
    }
    const char *ui = usable[fonts_role_ui] ? fonts_assets[fonts_role_ui] : NULL;
    int size = fonts_settings[fonts_role_ui].size;
    e9ui->theme.button.fontAsset = ui ? ui : E9UI_THEME_BUTTON_FONT_ASSET;
    e9ui->theme.miniButton.fontAsset = ui ? ui : E9UI_THEME_MINI_BUTTON_FONT_ASSET;
    e9ui->theme.microButton.fontAsset = ui ? ui : E9UI_THEME_MICRO_BUTTON_FONT_ASSET;
    e9ui->theme.nanoButton.fontAsset = ui ? ui : E9UI_THEME_NANO_BUTTON_FONT_ASSET;
    e9ui->theme.text.fontAsset = ui ? ui : E9UI_THEME_TEXT_FONT_ASSET;
    e9ui->theme.text.smallFontAsset = ui ? ui : E9UI_THEME_SMALL_FONT_ASSET;
    e9ui->theme.button.fontSize = fonts_scaled(E9UI_THEME_BUTTON_FONT_SIZE, size);
    e9ui->theme.miniButton.fontSize = fonts_scaled(E9UI_THEME_MINI_BUTTON_FONT_SIZE, size);
    e9ui->theme.microButton.fontSize = fonts_scaled(E9UI_THEME_MICRO_BUTTON_FONT_SIZE, size);
    e9ui->theme.nanoButton.fontSize = fonts_scaled(E9UI_THEME_NANO_BUTTON_FONT_SIZE, size);
    e9ui->theme.text.fontSize = fonts_scaled(E9UI_THEME_TEXT_FONT_SIZE, size);
    e9ui->theme.text.smallFontSize = fonts_scaled(E9UI_THEME_SMALL_FONT_SIZE, size);
    e9ui->theme.text.codeFontAsset =
        usable[fonts_role_code] ? fonts_assets[fonts_role_code] : E9UI_THEME_TEXT_FONT_ASSET;
    e9ui->theme.text.codeFontSize = fonts_settings[fonts_role_code].size;
    float oldScale = e9ui_theme_layoutScale();
    e9ui_theme_setLayoutScale((float)size / (float)FONTS_SIZE_DEFAULT * (ui ? fonts_widthFactor(ui) : 1.0f));
    e9ui_reloadFonts();
    e9ui_windowRescaleAll(&e9ui->ctx, oldScale, e9ui_theme_layoutScale());
}

static int
fonts_isDefault(const fonts_setting_t *setting)
{
    return !setting->spec[0] && setting->size == FONTS_SIZE_DEFAULT;
}

void
fonts_applyConfig(void)
{
    fonts_commit();
    if (!fonts_isDefault(&fonts_settings[fonts_role_ui]) || !fonts_isDefault(&fonts_settings[fonts_role_code])) {
        fonts_apply();
    }
}

int
fonts_listChoices(fonts_role_t role, fonts_choice_t *out, int cap)
{
    int count = 0;
    for (int i = 0; i < FONTS_ENTRY_COUNT && count < cap; ++i) {
        const fonts_entry_t *entry = &fonts_entries[i];
        char path[FONTS_SPEC_MAX];
        if ((entry->uiOnly && role == fonts_role_code) || !fonts_resolve(entry->id, path, sizeof(path))) {
            continue;
        }
        out[count].id = entry->id;
        out[count].label = entry->label;
        count++;
    }
    return count;
}

const char *
fonts_findChoice(fonts_role_t role, const char *name)
{
    fonts_choice_t choices[FONTS_CHOICES_MAX];
    int count = fonts_listChoices(role, choices, FONTS_CHOICES_MAX);
    if (!name || !*name) {
        return NULL;
    }
    if (SDL_strcasecmp(name, "default") == 0) {
        return "";
    }
    for (int i = 0; i < count; ++i) {
        if (SDL_strcasecmp(choices[i].id, name) == 0 || SDL_strcasecmp(choices[i].label, name) == 0) {
            return choices[i].id;
        }
    }
    return NULL;
}

void
fonts_resetConfig(void)
{
    for (int i = 0; i < fonts_role_count; ++i) {
        fonts_settings[i].spec[0] = '\0';
        fonts_settings[i].size = FONTS_SIZE_DEFAULT;
    }
}

void
fonts_persistConfig(FILE *f)
{
    for (int i = 0; i < fonts_role_count; ++i) {
        const char *role = fonts_roleName((fonts_role_t)i);
        if (fonts_committed[i].spec[0]) {
            fprintf(f, "comp.config.font.%s=%s\n", role, fonts_committed[i].spec);
        }
        if (fonts_committed[i].size != FONTS_SIZE_DEFAULT) {
            fprintf(f, "comp.config.font.%s_size=%d\n", role, fonts_committed[i].size);
        }
    }
}

void
fonts_loadConfigProperty(const char *prop, const char *value)
{
    for (int i = 0; i < fonts_role_count; ++i) {
        const char *role = fonts_roleName((fonts_role_t)i);
        size_t len = strlen(role);
        if (strncmp(prop, role, len) != 0) {
            continue;
        }
        if (prop[len] == '\0') {
            snprintf(fonts_settings[i].spec, sizeof(fonts_settings[i].spec), "%s", value);
        } else if (strcmp(prop + len, "_size") == 0) {
            int size = atoi(value);
            fonts_settings[i].size = size > 0 ? fonts_clampSize(size) : FONTS_SIZE_DEFAULT;
        }
    }
}

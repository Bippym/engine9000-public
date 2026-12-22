/*
 * font: show and change the interface and code fonts (Settings > Fonts).
 *
 * See COPYING for license details
 */

#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "console_cmd_internal.h"
#include "debug.h"
#include "fonts.h"
#include "fonts_ui.h"

static void
console_cmd_font_print(fonts_role_t role)
{
    const fonts_setting_t *setting = fonts_get(role);
    debug_printf("font: %-4s %s, size %d", fonts_roleName(role), fonts_describe(setting->spec), setting->size);
}

static void
console_cmd_font_list(fonts_role_t role)
{
    fonts_choice_t choices[FONTS_CHOICES_MAX];
    int count = fonts_listChoices(role, choices, FONTS_CHOICES_MAX);
    debug_printf("font: for %s (or a .ttf/.otf file's full path):", fonts_roleName(role));
    for (int i = 0; i < count; ++i) {
        debug_printf("  %-18s %s", choices[i].id[0] ? choices[i].id : "default", choices[i].label);
    }
}

static int
console_cmd_font_parseSize(const char *text, int *out)
{
    char *end = NULL;
    long value = strtol(text, &end, 10);
    if (end == text || *end) {
        return 0;
    }
    *out = (int)value;
    return 1;
}

int
console_cmd_font_command(int argc, char **argv)
{
    if (argc < 2) {
        console_cmd_font_print(fonts_role_ui);
        console_cmd_font_print(fonts_role_code);
        return 1;
    }
    if (fonts_ui_isOpen()) {
        debug_error("font: the Fonts page is open; save or cancel it first");
        return 0;
    }
    if (strcmp(argv[1], "list") == 0) {
        console_cmd_font_list(fonts_role_ui);
        console_cmd_font_list(fonts_role_code);
        return 1;
    }
    if (strcmp(argv[1], "reset") == 0) {
        fonts_resetConfig();
        fonts_apply();
        fonts_commit();
        config_saveConfig();
        debug_printf("font: back to the defaults");
        return 1;
    }
    fonts_role_t role;
    if (strcmp(argv[1], "ui") == 0) {
        role = fonts_role_ui;
    } else if (strcmp(argv[1], "code") == 0) {
        role = fonts_role_code;
    } else {
        debug_error("font: ui, code, list or reset");
        return 0;
    }
    if (argc < 3) {
        console_cmd_font_print(role);
        return 1;
    }
    const fonts_setting_t *setting = fonts_get(role);
    char name[FONTS_SPEC_MAX] = "";
    int size = setting->size;
    int last = argc;
    if (console_cmd_font_parseSize(argv[argc - 1], &size)) {
        last--;
        if (size < FONTS_SIZE_MIN || size > FONTS_SIZE_MAX) {
            debug_error("font: sizes are %d to %d", FONTS_SIZE_MIN, FONTS_SIZE_MAX);
            return 0;
        }
    }
    /* names and paths may have spaces */
    for (int i = 2; i < last; ++i) {
        size_t len = strlen(name);
        snprintf(name + len, sizeof(name) - len, "%s%s", i > 2 ? " " : "", argv[i]);
    }
    const char *spec = setting->spec;
    if (name[0]) {
        const char *id = fonts_findChoice(role, name);
        spec = id ? id : name;
    }
    char err[FONTS_SPEC_MAX + 128];
    if (!fonts_set(role, spec, size, err, sizeof(err))) {
        debug_error("font: %s", err);
        return 0;
    }
    fonts_apply();
    fonts_commit();
    config_saveConfig();
    console_cmd_font_print(role);
    return 1;
}

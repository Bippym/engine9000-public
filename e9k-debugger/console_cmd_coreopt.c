/*
 * coreopt: show and change the running core's options.
 *
 * Added December 2026 by Mark Green (github.com/Bippym/engine9000-public).
 *
 * See COPYING for license details
 */

#include <string.h>

#include "console_cmd_internal.h"

#include "debug.h"
#include "libretro.h"
#include "libretro_host.h"

static const struct retro_core_option_v2_definition *
console_cmd_coreopt_findDef(const char *key)
{
    size_t count = 0;
    const struct retro_core_option_v2_definition *defs = libretro_host_getCoreOptionDefinitions(&count);
    if (!defs || !key) {
        return NULL;
    }
    for (size_t i = 0; i < count; ++i) {
        if (defs[i].key && strcmp(defs[i].key, key) == 0) {
            return &defs[i];
        }
    }
    return NULL;
}

static int
console_cmd_coreopt_isDefault(const char *value, const char *defValue)
{
    if (!value || !*value) {
        return (!defValue || !*defValue) ? 1 : 0;
    }
    return (defValue && strcmp(value, defValue) == 0) ? 1 : 0;
}

static void
console_cmd_coreopt_printOne(const struct retro_core_option_v2_definition *def, int withValues)
{
    const char *value = libretro_host_getCoreOptionValue(def->key);
    const char *defValue = libretro_host_getCoreOptionDefaultValue(def->key);
    int isDefault = console_cmd_coreopt_isDefault(value, defValue);
    if (isDefault) {
        debug_printf("  %s = %s", def->key, value ? value : "");
    } else {
        debug_printf("  %s = %s  (default %s)", def->key, value ? value : "", defValue ? defValue : "-");
    }
    if (!withValues) {
        return;
    }
    if (def->desc) {
        debug_printf("    %s", def->desc);
    }
    char line[1024];
    size_t used = 0;
    line[0] = '\0';
    for (size_t v = 0; v < RETRO_NUM_CORE_OPTION_VALUES_MAX && def->values[v].value; ++v) {
        int n = snprintf(line + used, sizeof(line) - used, "%s%s", v ? " | " : "    values: ", def->values[v].value);
        if (n < 0 || (size_t)n >= sizeof(line) - used) {
            break;
        }
        used += (size_t)n;
    }
    if (used) {
        debug_printf("%s", line);
    }
}

int
console_cmd_coreopt_command(int argc, char **argv)
{
    size_t count = 0;
    const struct retro_core_option_v2_definition *defs = libretro_host_getCoreOptionDefinitions(&count);
    if (!defs || count == 0) {
        debug_error("coreopt: the core has not reported any options (is it running?)");
        return 0;
    }
    if (argc < 2 || strcmp(argv[1], "all") == 0) {
        int all = (argc >= 2);
        const char *filter = (argc >= 3) ? argv[2] : NULL;
        int shown = 0;
        debug_printf("coreopt: %s", all ? "all options" : "options changed from their defaults ('coreopt all [text]' lists all)");
        for (size_t i = 0; i < count; ++i) {
            if (!defs[i].key) {
                continue;
            }
            if (filter && !strstr(defs[i].key, filter)) {
                continue;
            }
            if (!all) {
                if (console_cmd_coreopt_isDefault(libretro_host_getCoreOptionValue(defs[i].key),
                                                  libretro_host_getCoreOptionDefaultValue(defs[i].key))) {
                    continue;
                }
            }
            console_cmd_coreopt_printOne(&defs[i], 0);
            shown++;
        }
        if (!shown) {
            debug_printf("  (none)");
        }
        return 1;
    }
    const struct retro_core_option_v2_definition *def = console_cmd_coreopt_findDef(argv[1]);
    if (!def) {
        debug_error("coreopt: no option %s ('coreopt all' lists them)", argv[1]);
        return 0;
    }
    if (argc < 3) {
        console_cmd_coreopt_printOne(def, 1);
        return 1;
    }
    const char *value = argv[2];
    if (strcmp(value, "default") == 0) {
        value = NULL;
    } else {
        int known = 0;
        for (size_t v = 0; v < RETRO_NUM_CORE_OPTION_VALUES_MAX && def->values[v].value; ++v) {
            if (strcmp(def->values[v].value, value) == 0) {
                known = 1;
                break;
            }
        }
        if (!known) {
            debug_error("coreopt: %s is not a value of %s", value, def->key);
            console_cmd_coreopt_printOne(def, 1);
            return 0;
        }
    }
    libretro_host_setCoreOption(def->key, value);
    console_cmd_coreopt_printOne(def, 0);
    debug_printf("coreopt: sent to the core (applied on the next frame where the core can; not saved to the config)");
    return 1;
}

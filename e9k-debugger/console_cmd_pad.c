/*
 * pad: the game pad e9k has open, what each button sends, a live button test and, on the
 * Amiga, what the joystick port is.
 *
 * Added December 2026 by Mark Green (github.com/Bippym/engine9000-public).
 *
 * See COPYING for license details
 */

#include <string.h>

#include "console_cmd_internal.h"

#include "debug.h"
#include "debugger.h"
#include "e9ui.h"
#include "libretro.h"
#include "rom_config.h"
#include "target.h"

#define CONSOLE_CMD_PAD_AMIGA_JOYPORT_KEY "e9k_debugger_amiga_port1_device"

typedef struct console_cmd_pad_button {
    int button;
    const char *label;
} console_cmd_pad_button_t;

/* Xbox layout names; other pads use the same positions (SDL's game controller layout). */
static const console_cmd_pad_button_t console_cmd_pad_buttons[] = {
    { SDL_CONTROLLER_BUTTON_A, "A" },
    { SDL_CONTROLLER_BUTTON_B, "B" },
    { SDL_CONTROLLER_BUTTON_X, "X" },
    { SDL_CONTROLLER_BUTTON_Y, "Y" },
    { SDL_CONTROLLER_BUTTON_LEFTSHOULDER, "LB" },
    { SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, "RB" },
    { E9UI_CONTROLLER_BUTTON_TRIGGERLEFT, "LT" },
    { E9UI_CONTROLLER_BUTTON_TRIGGERRIGHT, "RT" },
    { SDL_CONTROLLER_BUTTON_BACK, "Back/View" },
    { SDL_CONTROLLER_BUTTON_START, "Start/Menu" },
    { SDL_CONTROLLER_BUTTON_LEFTSTICK, "Left stick click" },
    { SDL_CONTROLLER_BUTTON_RIGHTSTICK, "Right stick click" },
    { SDL_CONTROLLER_BUTTON_GUIDE, "Guide" },
#if SDL_VERSION_ATLEAST(2, 0, 14)
    { SDL_CONTROLLER_BUTTON_PADDLE1, "Paddle P1 (upper right)" },
    { SDL_CONTROLLER_BUTTON_PADDLE3, "Paddle P2 (lower right)" },
    { SDL_CONTROLLER_BUTTON_PADDLE2, "Paddle P3 (upper left)" },
    { SDL_CONTROLLER_BUTTON_PADDLE4, "Paddle P4 (lower left)" },
    { SDL_CONTROLLER_BUTTON_MISC1, "Share" },
#endif
    { SDL_CONTROLLER_BUTTON_DPAD_UP, "D-pad up" },
    { SDL_CONTROLLER_BUTTON_DPAD_DOWN, "D-pad down" },
    { SDL_CONTROLLER_BUTTON_DPAD_LEFT, "D-pad left" },
    { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, "D-pad right" },
};

static int console_cmd_pad_testOn = 0;

static const char *
console_cmd_pad_buttonLabel(int button)
{
    for (size_t i = 0; i < sizeof(console_cmd_pad_buttons) / sizeof(console_cmd_pad_buttons[0]); ++i) {
        if (console_cmd_pad_buttons[i].button == button) {
            return console_cmd_pad_buttons[i].label;
        }
    }
    return "button";
}

static const char *
console_cmd_pad_retroName(unsigned id)
{
    switch (id) {
    case RETRO_DEVICE_ID_JOYPAD_B: return "B";
    case RETRO_DEVICE_ID_JOYPAD_Y: return "Y";
    case RETRO_DEVICE_ID_JOYPAD_SELECT: return "Select";
    case RETRO_DEVICE_ID_JOYPAD_START: return "Start";
    case RETRO_DEVICE_ID_JOYPAD_UP: return "Up";
    case RETRO_DEVICE_ID_JOYPAD_DOWN: return "Down";
    case RETRO_DEVICE_ID_JOYPAD_LEFT: return "Left";
    case RETRO_DEVICE_ID_JOYPAD_RIGHT: return "Right";
    case RETRO_DEVICE_ID_JOYPAD_A: return "A";
    case RETRO_DEVICE_ID_JOYPAD_X: return "X";
    case RETRO_DEVICE_ID_JOYPAD_L: return "L";
    case RETRO_DEVICE_ID_JOYPAD_R: return "R";
    case RETRO_DEVICE_ID_JOYPAD_L2: return "L2";
    case RETRO_DEVICE_ID_JOYPAD_R2: return "R2";
    case RETRO_DEVICE_ID_JOYPAD_L3: return "L3";
    case RETRO_DEVICE_ID_JOYPAD_R3: return "R3";
    default: return "?";
    }
}

static int
console_cmd_pad_isAmiga(void)
{
    return (target && target == target_amiga()) ? 1 : 0;
}

/* The joystick port's device: automatic, joystick, cd32pad or mouse. */
static const char *
console_cmd_pad_amigaJoyportDevice(void)
{
    const char *value = NULL;
    if (target && target->romConfigGetActiveCustomOptionValue) {
        value = target->romConfigGetActiveCustomOptionValue(CONSOLE_CMD_PAD_AMIGA_JOYPORT_KEY);
    }
    return (value && *value) ? value : "automatic";
}

/* What a RetroPad button does on the Amiga with the joystick port's device (PUAE's mapping,
 * face buttons not rotated). */
static const char *
console_cmd_pad_amigaMeaning(unsigned id, const char *device)
{
    int cd32 = (strcmp(device, "cd32pad") == 0);
    switch (id) {
    case RETRO_DEVICE_ID_JOYPAD_B: return cd32 ? "CD32 Red (fire)" : "fire";
    case RETRO_DEVICE_ID_JOYPAD_A: return cd32 ? "CD32 Blue" : "second fire";
    case RETRO_DEVICE_ID_JOYPAD_Y: return cd32 ? "CD32 Green" : "core mapper (RetroPad > Y)";
    case RETRO_DEVICE_ID_JOYPAD_X: return cd32 ? "CD32 Yellow" : "core mapper (RetroPad > X)";
    case RETRO_DEVICE_ID_JOYPAD_L: return cd32 ? "CD32 Rewind" : "core mapper (RetroPad > L)";
    case RETRO_DEVICE_ID_JOYPAD_R: return cd32 ? "CD32 Fast-forward" : "core mapper (RetroPad > R)";
    case RETRO_DEVICE_ID_JOYPAD_START: return cd32 ? "CD32 Play" : "core mapper (RetroPad > Start)";
    case RETRO_DEVICE_ID_JOYPAD_SELECT: return "on-screen keyboard (RetroPad > Select)";
    case RETRO_DEVICE_ID_JOYPAD_L2: return "left mouse button (RetroPad > L2)";
    case RETRO_DEVICE_ID_JOYPAD_R2: return "right mouse button (RetroPad > R2)";
    case RETRO_DEVICE_ID_JOYPAD_L3: return "core mapper (RetroPad > L3; none by default)";
    case RETRO_DEVICE_ID_JOYPAD_R3: return "core mapper (RetroPad > R3; none by default)";
    case RETRO_DEVICE_ID_JOYPAD_UP: return "up";
    case RETRO_DEVICE_ID_JOYPAD_DOWN: return "down";
    case RETRO_DEVICE_ID_JOYPAD_LEFT: return "left";
    case RETRO_DEVICE_ID_JOYPAD_RIGHT: return "right";
    default: return "";
    }
}

static void
console_cmd_pad_describeButton(char *out, size_t cap, int mapped, unsigned id)
{
    if (!mapped) {
        snprintf(out, cap, "not used");
        return;
    }
    if (console_cmd_pad_isAmiga()) {
        snprintf(out, cap, "RetroPad %s: %s", console_cmd_pad_retroName(id),
                 console_cmd_pad_amigaMeaning(id, console_cmd_pad_amigaJoyportDevice()));
    } else {
        snprintf(out, cap, "RetroPad %s", console_cmd_pad_retroName(id));
    }
}

static void
console_cmd_pad_observer(int button, int pressed, int mapped, unsigned retroId)
{
    char what[160];
    console_cmd_pad_describeButton(what, sizeof(what), mapped, retroId);
    debug_printf("pad: %s %s -> %s", console_cmd_pad_buttonLabel(button), pressed ? "down" : "up", what);
}

static void
console_cmd_pad_printStatus(void)
{
    e9ui_gamepad_info_t active;
    int isGameController = 0;
    if (e9ui_gamepadGetActive(&active, &isGameController)) {
        debug_printf("pad: %s (%s)", active.name,
                     isGameController ? "game controller layout" : "generic joystick: buttons 0-9 only, no triggers");
    } else {
        debug_printf("pad: no game pad open (connect one; Settings > Debugger Options > Controller picks one when there are several)");
    }
    e9ui_gamepad_info_t all[8];
    size_t count = e9ui_gamepadReadAvailable(all, sizeof(all) / sizeof(all[0]));
    if (count > 1) {
        debug_printf("pad: %u connected:", (unsigned)count);
        for (size_t i = 0; i < count && i < sizeof(all) / sizeof(all[0]); ++i) {
            debug_printf("  %s", all[i].name);
        }
    }
    if (console_cmd_pad_isAmiga()) {
        debug_printf("pad: drives the Amiga joystick port (port 2) as: %s ('pad port automatic|joystick|cd32pad|mouse')",
                     console_cmd_pad_amigaJoyportDevice());
    } else {
        debug_printf("pad: drives controller port 1");
    }
    if (!target || !target->controllerMapButton) {
        return;
    }
    for (size_t i = 0; i < sizeof(console_cmd_pad_buttons) / sizeof(console_cmd_pad_buttons[0]); ++i) {
        unsigned id = 0;
        int mapped = target->controllerMapButton((SDL_GameControllerButton)console_cmd_pad_buttons[i].button, &id);
        char what[160];
        console_cmd_pad_describeButton(what, sizeof(what), mapped, id);
        debug_printf("  %-24s %s", console_cmd_pad_buttons[i].label, what);
    }
    debug_printf("  %-24s directions", "Left stick");
    if (console_cmd_pad_isAmiga() && strcmp(console_cmd_pad_amigaJoyportDevice(), "cd32pad") == 0) {
        debug_printf("pad: CD32 Pad > Face Button Options (core options) can rotate the face buttons");
    }
}

int
console_cmd_pad_command(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "test") == 0) {
        int on = !console_cmd_pad_testOn;
        if (argc >= 3) {
            on = (strcmp(argv[2], "on") == 0);
        }
        console_cmd_pad_testOn = on;
        e9ui_gamepadSetButtonObserver(on ? console_cmd_pad_observer : NULL);
        debug_printf("pad: test %s%s", on ? "on" : "off", on ? " (each press prints what it sent; 'pad test off' stops)" : "");
        return 1;
    }
    if (argc >= 2 && strcmp(argv[1], "port") == 0) {
        if (!console_cmd_pad_isAmiga()) {
            debug_error("pad port: Amiga only");
            return 0;
        }
        if (argc < 3) {
            debug_printf("pad: joystick port: %s", console_cmd_pad_amigaJoyportDevice());
            return 1;
        }
        const char *device = argv[2];
        if (strcmp(device, "automatic") != 0 && strcmp(device, "joystick") != 0 &&
            strcmp(device, "cd32pad") != 0 && strcmp(device, "mouse") != 0) {
            debug_error("pad port: automatic, joystick, cd32pad or mouse");
            return 0;
        }
        if (!target->romConfigSetActiveCustomOptionValue || !target->configControllerPorts) {
            debug_error("pad port: not supported");
            return 0;
        }
        if (!rom_config_activeInit) {
            rom_config_syncActiveFromCurrentSystem();
        }
        target->romConfigSetActiveCustomOptionValue(CONSOLE_CMD_PAD_AMIGA_JOYPORT_KEY,
                                                    strcmp(device, "automatic") == 0 ? NULL : device);
        target->configControllerPorts();
        rom_config_saveCurrentRomSettings();
        debug_printf("pad: joystick port is now %s (applied now, saved for this game)", console_cmd_pad_amigaJoyportDevice());
        return 1;
    }
    if (argc >= 2) {
        debug_error("pad: pad | pad test [on|off] | pad port [automatic|joystick|cd32pad|mouse]");
        return 0;
    }
    console_cmd_pad_printStatus();
    return 1;
}

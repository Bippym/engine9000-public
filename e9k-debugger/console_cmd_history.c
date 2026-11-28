/*
 * "history", "seek" and "rewind" console commands (time travel).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "console_cmd_internal.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "debug.h"
#include "debugger.h"
#include "input_journal.h"
#include "libretro_host.h"
#include "state_buffer.h"
#include "time_travel.h"
#include "runtime.h"
#include "step_player.h"
#include "ui.h"

static int
console_cmd_history_parseU64(const char *text, uint64_t *out)
{
    char *end = NULL;
    if (!text || !*text) {
        return 0;
    }
    unsigned long long v = strtoull(text, &end, 0);
    if (!end || *end) {
        return 0;
    }
    *out = (uint64_t)v;
    return 1;
}

static void
console_cmd_history_print(void)
{
    state_buffer_info_t info;
    input_journal_info_t inputs;
    state_buffer_getInfo(&info);
    input_journal_getInfo(&inputs);
    if (info.rollingPaused) {
        debug_printf("history: off (\"history on\" starts it)");
        return;
    }
    if (info.count == 0) {
        debug_printf("history: on, empty; frame %llu", (unsigned long long)debugger.frameCounter);
    } else {
        double fps = libretro_host_getTimingFps();
        if (fps < 1.0) {
            fps = 60.0;
        }
        double exact = (double)(info.newestFrameNo - info.exactOldestFrameNo + 1) / fps;
        debug_printf("history: frames %llu-%llu, every frame from %llu (%.1f s); now at frame %llu",
                     (unsigned long long)info.oldestFrameNo, (unsigned long long)info.newestFrameNo,
                     (unsigned long long)info.exactOldestFrameNo, exact,
                     (unsigned long long)debugger.frameCounter);
        debug_printf("history: %llu states, %.1f of %.1f MB",
                     (unsigned long long)info.count, (double)info.usedBytes / (1024.0 * 1024.0),
                     (double)info.maxBytes / (1024.0 * 1024.0));
    }
    debug_printf("history: %llu inputs logged, %llu to replay, replay %s%s",
                 (unsigned long long)inputs.logged, (unsigned long long)inputs.toReplay,
                 inputs.replay ? "on" : "off", inputs.lostThrough ? " (the oldest inputs were dropped: seeks before them replay inexactly)" : "");
}

/* history [on|off|clear|replay on|off] */
int
console_cmd_history_command(int argc, char **argv)
{
    if (argc >= 2) {
        if (strcmp(argv[1], "on") == 0) {
            time_travel_setHistory(1);
        } else if (strcmp(argv[1], "off") == 0) {
            time_travel_setHistory(0);
        } else if (strcmp(argv[1], "clear") == 0) {
            time_travel_clearHistory();
        } else if (strcmp(argv[1], "replay") == 0 && argc >= 3 &&
                   (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "off") == 0)) {
            input_journal_setReplay(strcmp(argv[2], "on") == 0);
            debugger.config.replayEnabled = input_journal_getReplay();   /* saved with the settings */
        } else {
            debug_error("history: usage: history [on|off|clear|replay on|off]");
            return 0;
        }
    }
    console_cmd_history_print();
    return 1;
}

/* seek <frame> | rewind <frames> */
int
console_cmd_history_seekCommand(int argc, char **argv)
{
    int rewind = strcmp(argv[0], "rewind") == 0;
    uint64_t arg = 0;
    if (argc < 2 || !console_cmd_history_parseU64(argv[1], &arg)) {
        debug_error(rewind ? "rewind: usage: rewind <frames>" : "seek: usage: seek <frame>");
        return 0;
    }
    uint64_t want = arg;
    if (rewind) {
        want = debugger.frameCounter > arg ? debugger.frameCounter - arg : 0;
    }
    uint64_t restored = 0;
    const char *err = time_travel_seek(want, &restored);
    if (err) {
        debug_error("%s: %s", argv[0], err);
        return 0;
    }
    if (restored == want) {
        debug_printf("%s: at frame %llu", argv[0], (unsigned long long)restored);
    } else {
        debug_printf("%s: at frame %llu (frame %llu is no longer kept)", argv[0],
                     (unsigned long long)restored, (unsigned long long)want);
    }
    return 1;
}


/* speed [factor] */
int
console_cmd_history_speedCommand(int argc, char **argv)
{
    if (argc >= 2) {
        char *end = NULL;
        double speed = strtod(argv[1], &end);
        if (end && (*end == 'x' || *end == 'X')) {
            end++;
        }
        if (!end || end == argv[1] || *end != '\0' || speed <= 0.0) {
            debug_error("speed: usage: speed <factor>, e.g. speed 0.25 (0.05 to 8)");
            return 0;
        }
        runtime_setPlaybackSpeed(speed);
        ui_refreshPlaybackSpeedButton();
    }
    double speed = runtime_getPlaybackSpeed();
    debug_printf("speed: %gx%s", speed, speed != 1.0 ? " (sound muted)" : "");
    return 1;
}

/* autostep [<rate> [line|instr|over] | off] */
int
console_cmd_history_autostepCommand(int argc, char **argv)
{
    if (argc >= 2) {
        if (strcmp(argv[1], "off") == 0 || strcmp(argv[1], "stop") == 0) {
            step_player_stop(NULL);
        } else {
            char *end = NULL;
            double rate = strtod(argv[1], &end);
            if (end && *end == '/') {
                end++;
                if (*end == 's') {
                    end++;
                }
            }
            step_player_mode_t mode = step_player_isActive() ? step_player_getMode() : STEP_PLAYER_LINE;
            if (!end || end == argv[1] || *end != '\0' || rate <= 0.0 ||
                (argc >= 3 && !step_player_parseMode(argv[2], &mode))) {
                debug_error("autostep: usage: autostep <steps a second> [line|instr|over] | autostep off");
                return 0;
            }
            step_player_start(rate, mode);
        }
    }
    if (step_player_isActive()) {
        debug_printf("autostep: on, %g %s steps a second", step_player_getRate(),
                     step_player_modeName(step_player_getMode()));
    } else {
        debug_printf("autostep: off (\"autostep 5\" steps five source lines a second)");
    }
    return 1;
}

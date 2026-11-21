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
#include "frame_stats.h"
#include "frame_stats_ui.h"
#include "input_journal.h"
#include "libretro_host.h"
#include "state_buffer.h"
#include "time_travel.h"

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
                 inputs.replay ? "on" : "off", inputs.complete ? "" : " (input log full: replays may differ)");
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

/* stats [on|off|clear|window]: per-frame statistics and their chart window */
int
console_cmd_history_statsCommand(int argc, char **argv)
{
    if (argc >= 2) {
        if (strcmp(argv[1], "on") == 0) {
            frame_stats_setEnabled(1);
            (void)frame_stats_ui_open();
        } else if (strcmp(argv[1], "off") == 0) {
            frame_stats_setEnabled(0);
            frame_stats_ui_close();
        } else if (strcmp(argv[1], "clear") == 0) {
            frame_stats_clear();
        } else if (strcmp(argv[1], "window") == 0) {
            if (frame_stats_ui_isOpen()) {
                frame_stats_ui_close();
            } else if (!frame_stats_ui_open()) {
                debug_error("stats: no window (headless?)");
            }
        } else {
            debug_error("stats: usage: stats [on|off|clear|window]");
            return 0;
        }
    }
    uint64_t lo = 0, hi = 0;
    if (!frame_stats_range(&lo, &hi)) {
        debug_printf("stats: %s, nothing recorded yet%s", frame_stats_isEnabled() ? "on" : "off",
                     frame_stats_isEnabled() ? " (the chart window fills in as frames run)" : "");
        return 1;
    }
    uint64_t frames = 0, flips = 0, slow = 0;
    for (uint64_t f = lo; f <= hi; ++f) {
        const frame_stats_record_t *r = frame_stats_get(f);
        if (r) {
            frames++;
            flips += r->flip;
            slow += r->updateFrames >= 2;
        }
    }
    double fps = libretro_host_getTimingFps();
    if (fps < 1.0) {
        fps = 50.0;
    }
    debug_printf("stats: %s, frames %llu-%llu: %llu game frames (%.1f fps), %llu took 2+ video frames",
                 frame_stats_isEnabled() ? "on" : "off", (unsigned long long)lo, (unsigned long long)hi,
                 (unsigned long long)flips, frames ? (double)flips * fps / (double)frames : 0.0,
                 (unsigned long long)slow);
    return 1;
}

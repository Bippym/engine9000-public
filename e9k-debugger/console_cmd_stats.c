/*
 * "stats" console command (frame statistics).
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
#include "frame_stats.h"
#include "frame_stats_ui.h"
#include "libretro_host.h"

static double
console_cmd_stats_fps(void)
{
    double fps = libretro_host_getTimingFps();
    return fps >= 1.0 ? fps : 50.0;
}

static void
console_cmd_stats_printKeep(void)
{
    size_t frames = frame_stats_getCapacity();
    debug_printf("stats: keeping %zu frames (%.0f s), %.1f MB", frames, (double)frames / console_cmd_stats_fps(),
                 (double)(frames * frame_stats_recordBytes()) / (1024.0 * 1024.0));
}

static void
console_cmd_stats_printSpan(void)
{
    double span = frame_stats_ui_getSpan();
    if (span <= 0.0) {
        debug_printf("stats: chart shows everything recorded");
    } else {
        debug_printf("stats: chart shows %.1f s", span);
    }
}

/* stats [on|off|clear|window|pause|record|span [seconds|all]|keep [seconds]]: per-frame statistics and their chart window */
int
console_cmd_stats_command(int argc, char **argv)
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
        } else if (strcmp(argv[1], "pause") == 0 || strcmp(argv[1], "record") == 0) {
            frame_stats_ui_setPaused(strcmp(argv[1], "pause") == 0);
            debug_printf("stats: %s", frame_stats_isRecording()
                                          ? "recording (statistics and history start here)"
                                          : "recording paused (what was recorded stays; \"stats record\" starts afresh)");
            return 1;
        } else if (strcmp(argv[1], "span") == 0) {
            if (argc >= 3) {
                char *end = NULL;
                double seconds = strcmp(argv[2], "all") == 0 ? 0.0 : strtod(argv[2], &end);
                if (strcmp(argv[2], "all") != 0 && (!end || *end || seconds <= 0.0)) {
                    debug_error("stats: span takes seconds or \"all\"");
                    return 0;
                }
                frame_stats_ui_setSpan(seconds);
            }
            console_cmd_stats_printSpan();
            return 1;
        } else if (strcmp(argv[1], "keep") == 0) {
            if (argc >= 3) {
                char *end = NULL;
                double seconds = strtod(argv[2], &end);
                if (!end || *end || seconds <= 0.0) {
                    debug_error("stats: keep takes seconds");
                    return 0;
                }
                if (!frame_stats_setCapacity((size_t)(seconds * console_cmd_stats_fps() + 0.5))) {
                    debug_error("stats: not enough memory");
                    return 0;
                }
            }
            console_cmd_stats_printKeep();
            return 1;
        } else {
            debug_error("stats: usage: stats [on|off|clear|window|pause|record|span [seconds|all]|keep [seconds]]");
            return 0;
        }
    }
    uint64_t lo = 0, hi = 0;
    if (!frame_stats_range(&lo, &hi)) {
        debug_printf("stats: %s, nothing recorded yet%s", frame_stats_isRecording() ? "on" : (frame_stats_isEnabled() ? "paused" : "off"),
                     frame_stats_isEnabled() ? " (the chart window fills in as frames run)" : "");
        return 1;
    }
    uint64_t frames = 0, flips = 0, slow = 0;
    for (uint64_t f = lo; f <= hi; ++f) {
        const frame_stats_record_t *r = frame_stats_get(f);
        if (r) {
            frames++;
            flips += r->flip;
            slow += r->updateFrames >= 2 && r->updateFrames <= 50;   /* longer is a pause */
        }
    }
    double fps = libretro_host_getTimingFps();
    if (fps < 1.0) {
        fps = 50.0;
    }
    debug_printf("stats: %s, frames %llu-%llu: %llu game frames (%.1f fps), %llu took 2-50 video frames",
                 frame_stats_isRecording() ? "on" : (frame_stats_isEnabled() ? "paused" : "off"), (unsigned long long)lo, (unsigned long long)hi,
                 (unsigned long long)flips, frames ? (double)flips * fps / (double)frames : 0.0,
                 (unsigned long long)slow);
    return 1;
}

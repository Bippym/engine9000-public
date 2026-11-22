/*
 * "stats" console command (frame statistics).
 *
 * Copyright © 2026 Mark Green
 * Part of engine9000 (https://github.com/alpine9000/engine9000-public).
 * GNU General Public License version 2; see COPYING for license details.
 */

#include "console_cmd_internal.h"

#include <stdint.h>
#include <string.h>

#include "debug.h"
#include "frame_stats.h"
#include "frame_stats_ui.h"
#include "libretro_host.h"

/* stats [on|off|clear|window]: per-frame statistics and their chart window */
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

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
#include "frame_stats_episodes.h"
#include "frame_stats_profile.h"
#include "frame_stats_report.h"
#include "frame_stats_profile_ui.h"
#include "e9ui.h"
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

/* Episode `number` (1 = oldest), or 0. */
static int
console_cmd_stats_episode(int number, frame_stats_episode_t *out, int *outTotal)
{
    uint64_t lo = 0, hi = 0;
    if (!frame_stats_range(&lo, &hi)) {
        return 0;
    }
    int total = frame_stats_findEpisodes(lo, hi, 0, NULL, 0);
    if (outTotal) {
        *outTotal = total;
    }
    if (number < 1 || number > total) {
        return 0;
    }
    return frame_stats_getEpisode(lo, hi, number, out) != 0;
}

static void
console_cmd_stats_printEpisodes(int want)
{
    uint64_t lo = 0, hi = 0;
    if (!frame_stats_range(&lo, &hi)) {
        debug_printf("stats: nothing recorded");
        return;
    }
    frame_stats_episode_t eps[50];
    if (want < 1 || want > 50) {
        want = 10;
    }
    int usual = frame_stats_usualUpdate(lo, hi);
    int total = frame_stats_findEpisodes(lo, hi, usual, eps, want);
    double fps = console_cmd_stats_fps();
    debug_printf("stats: %d slowdown episode%s in frames %llu-%llu (usual: a game frame every %d video frame%s, %.1f fps)",
                 total, total == 1 ? "" : "s", (unsigned long long)lo, (unsigned long long)hi, usual,
                 usual == 1 ? "" : "s", fps / (double)usual);
    int shown = total < want ? total : want;
    for (int i = 0; i < shown; ++i) {
        const frame_stats_episode_t *ep = &eps[i];
        char summary[256];
        frame_stats_episodeSummary(ep, summary, sizeof(summary));
        debug_printf("  #%d  frames %llu-%llu (%.1f s)  %.1f fps (around %.1f)  lost %u  worst %u  %s",
                     total - shown + i + 1, (unsigned long long)ep->start, (unsigned long long)ep->end,
                     (double)(ep->end - ep->start + 1) / fps, ep->fps, ep->baseFps, ep->lost, ep->worst, summary);
    }
    if (total > shown) {
        debug_printf("  (the newest %d; \"stats episodes <n>\" lists more, \"stats profile <#>\" profiles one)", shown);
    } else if (total) {
        debug_printf("  (\"stats profile <#>\" replays one with the profiler on)");
    }
}

static int
console_cmd_stats_profile(int number)
{
    if (e9ui && e9ui->ctx.renderer) {
        /* the profiler window: during against around, click to source */
        return frame_stats_profile_ui_openEpisode(number);
    }
    frame_stats_episode_t ep;
    int total = 0;
    if (!console_cmd_stats_episode(number, &ep, &total)) {
        debug_error("stats: no episode #%d (there are %d)", number, total);
        return 0;
    }
    frame_stats_profile_entry_t top[12];
    unsigned long long samples = 0;
    char err[160];
    int n = frame_stats_profileFrames(ep.start, ep.end, top, 12, &samples, err, sizeof(err));
    if (n < 0) {
        debug_error("stats: profile: %s", err);
        return 0;
    }
    debug_printf("stats: episode #%d, frames %llu-%llu: %llu samples%s%s", number, (unsigned long long)ep.start,
                 (unsigned long long)ep.end, samples, err[0] ? ", " : "", err);
    for (int i = 0; i < n; ++i) {
        debug_printf("  %5.1f%%  %s", top[i].pct, top[i].name);
    }
    return 1;
}

/* stats [on|off|clear|window|pause|record|span [seconds|all]|keep [seconds]|episodes [n]|profile <#>|export <file>|
 *        markers [prefix|all]]: per-frame statistics, slowdown episodes and the chart window */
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
        } else if (strcmp(argv[1], "episodes") == 0) {
            console_cmd_stats_printEpisodes(argc >= 3 ? atoi(argv[2]) : 10);
            return 1;
        } else if (strcmp(argv[1], "profile") == 0) {
            if (argc < 3 || atoi(argv[2]) < 1) {
                debug_error("stats: usage: stats profile <episode #>");
                return 0;
            }
            return console_cmd_stats_profile(atoi(argv[2]));
        } else if (strcmp(argv[1], "export") == 0) {
            uint64_t lo = 0, hi = 0;
            if (argc < 3) {
                debug_error("stats: usage: stats export <file.csv>");
                return 0;
            }
            if (!frame_stats_range(&lo, &hi)) {
                debug_error("stats: nothing recorded");
                return 0;
            }
            long rows = frame_stats_exportCsv(argv[2], lo, hi);
            if (rows < 0) {
                debug_error("stats: could not write %s", argv[2]);
                return 0;
            }
            debug_printf("stats: wrote %ld frames to %s", rows, argv[2]);
            return 1;
        } else if (strcmp(argv[1], "slowdowns") == 0) {
            if (frame_stats_profile_ui_isOpen()) {
                frame_stats_profile_ui_close();
            } else if (!frame_stats_profile_ui_open()) {
                debug_error("stats: no window (headless?)");
            }
            return 1;
        } else if (strcmp(argv[1], "report") == 0) {
            frame_stats_report_options_t opt = { 10, 5 };
            const char *path = NULL;
            for (int i = 2; i < argc; ++i) {
                if (strncmp(argv[i], "shots=", 6) == 0) {
                    opt.shots = atoi(argv[i] + 6);
                } else if (strncmp(argv[i], "profile=", 8) == 0) {
                    opt.profile = atoi(argv[i] + 8);
                } else {
                    path = argv[i];
                }
            }
            if (!path) {
                debug_error("stats: usage: stats report <file> [shots=N] [profile=N]");
                return 0;
            }
            char base[PATH_MAX], err[160];
            if (!frame_stats_writeReport(path, &opt, base, sizeof(base), err, sizeof(err))) {
                debug_error("stats: report: %s", err);
                return 0;
            }
            debug_printf("stats: wrote %s.html and %s.json%s%s", base, base, err[0] ? " - " : "", err);
            return 1;
        } else if (strcmp(argv[1], "markers") == 0) {
            if (argc >= 3) {
                frame_stats_setMarkerPrefix(strcmp(argv[2], "all") == 0 ? "" : argv[2]);
            }
            const char *prefix = frame_stats_getMarkerPrefix();
            int count = frame_stats_markerCount();
            debug_printf("stats: %d marker%s from the game's debug text%s%s%s", count, count == 1 ? "" : "s",
                         prefix[0] ? " (lines starting \"" : " (every line)", prefix, prefix[0] ? "\")" : "");
            for (int i = count > 10 ? count - 10 : 0; i < count; ++i) {
                const frame_stats_marker_t *m = frame_stats_markerAt(i);
                if (m) {
                    debug_printf("  frame %llu  %s", (unsigned long long)m->frame, m->text);
                }
            }
            return 1;
        } else {
            debug_error("stats: usage: stats [on|off|clear|window|pause|record|span [seconds|all]|keep [seconds]|"
                        "episodes [n]|profile <#>|export <file>|report <file> [shots=N] [profile=N]|markers [prefix|all]]");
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

#!/usr/bin/env python3
# Copyright © 2026 Mark Green. GNU General Public License version 2; see COPYING.
"""Compare two slowdown reports (the .json that "stats report" writes): before and after a change.

Prints how the game frame rate, slowdown episodes, frames lost, bus use, blits and (where episodes were
profiled) the CPU's busiest functions changed.

Usage: e9k_stats_compare.py before.json after.json
"""

import json
import sys


def _load(path):
    with open(path, encoding="utf-8") as f:
        rep = json.load(f)
    if rep.get("tool") != "e9k-debugger" or "episodes" not in rep:
        raise ValueError(f"{path}: not an e9k slowdown report (stats report <file>)")
    return rep


def _profile(rep):
    """Busiest functions over all profiled episodes, as a share of their samples."""
    totals, all_samples = {}, 0
    for ep in rep["episodes"]:
        prof = ep.get("profile")
        if not prof:
            continue
        samples = ep.get("profile_samples", 0) or sum(p.get("samples", 0) for p in prof)
        all_samples += samples
        for p in prof:
            totals[p["name"]] = totals.get(p["name"], 0) + p.get("samples", 0)
    if not all_samples:
        return {}
    return {name: 100.0 * s / all_samples for name, s in totals.items()}


def _line(name, a, b, fmt="{:.1f}", better="lower"):
    if a is None and b is None:
        return None
    sa = "-" if a is None else fmt.format(a)
    sb = "-" if b is None else fmt.format(b)
    mark = ""
    if a is not None and b is not None and a != b:
        improved = (b < a) if better == "lower" else (b > a)
        mark = "  better" if improved else "  worse"
    return f"  {name:<28} {sa:>10} -> {sb:<10}{mark}"


def compare(before, after):
    """Text comparing two loaded reports."""
    out = []
    out.append(f"before: {before.get('config', '')} ({before.get('created', '')}, {before.get('seconds', 0):.0f} s)")
    out.append(f"after:  {after.get('config', '')} ({after.get('created', '')}, {after.get('seconds', 0):.0f} s)")
    rows = [
        _line("game fps", before.get("game_fps"), after.get("game_fps"), better="higher"),
        _line("slowdown episodes", before.get("episode_count"), after.get("episode_count"), "{:d}"),
        _line("frames lost", before.get("frames_lost"), after.get("frames_lost"), "{:d}"),
        _line("time slowed down %", before.get("time_slowed_pct"), after.get("time_slowed_pct")),
        _line("slow game frames", before.get("slow_game_frames"), after.get("slow_game_frames"), "{:d}"),
        _line("blits a frame", before.get("blits_per_frame"), after.get("blits_per_frame"), "{:.2f}"),
        _line("blit words a frame", before.get("blit_words_per_frame"), after.get("blit_words_per_frame"), "{:.0f}"),
    ]
    da, db = before.get("dma_percent", {}), after.get("dma_percent", {})
    for owner in da.keys() | db.keys():
        if owner == "idle":
            continue
        a, b = da.get(owner), db.get(owner)
        if (a or 0) < 0.5 and (b or 0) < 0.5:
            continue
        rows.append(_line(f"bus: {owner} %", a, b))
    if "idle" in da and "idle" in db:
        rows.append(_line("bus busy %", 100 - da["idle"], 100 - db["idle"]))
    out.append("")
    out += [r for r in rows if r]
    for label, rep in (("before", before), ("after", after)):
        worst = sorted(rep["episodes"], key=lambda e: e.get("rank", 0))[:3]
        if worst:
            out.append(f"\nworst episodes {label}:")
            for e in worst:
                out.append(f"  #{e['number']} frame {e['start']} {e['seconds']:.1f} s, {e['lost']} lost: {e.get('summary', '')}")
    pa, pb = _profile(before), _profile(after)
    if pa or pb:
        out.append("\nCPU time in profiled episodes (% of samples):")
        names = sorted(pa.keys() | pb.keys(), key=lambda n: -max(pa.get(n, 0), pb.get(n, 0)))[:15]
        for n in names:
            out.append(_line(n[:28], pa.get(n), pb.get(n)) or "")
        if not (pa and pb):
            out.append("  (only one report has profiles: run stats report with profile=N on both)")
    return "\n".join(out)


def compare_files(before_path, after_path):
    return compare(_load(before_path), _load(after_path))


def main(argv):
    if len(argv) != 3:
        print(__doc__.strip())
        return 2
    try:
        print(compare_files(argv[1], argv[2]))
    except (OSError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

#!/usr/bin/env python3
# Copyright © 2026 Mark Green. GNU General Public License version 2; see COPYING.
"""Automated test of e9k-debugger's remote-control interface.

Needs only a built debugger and its Mega Drive core: it writes its own BIOS-free test ROMs
(tools/make-md-test-rom.py), runs the debugger headless, and checks every command group:
run control, memory, registers, disassembly, breakpoints, save states, screenshots, input,
the log, symbol modules, the profiler, run-until exception catching, time travel (history,
seek, input replay) and smoke baselines.

With --kickstarts DIR (a folder with a Kickstart 2.0+ ROM, e.g. "Kickstart v2.05 ...A600...rom"),
it also checks source-level debugging and an Amiga address error on tests/amiga/vasm.

Usage:
  python tests/remote_test.py [--port N] [--kickstarts DIR] [--kickstart-file NAME] [--keep]

Exit status 0 when every check passed. Run from anywhere; the debugger is found via
tools/e9k_remote.py (or $E9K_DEBUGGER_EXE).
"""

import argparse
import os
import shutil
import sys
import tempfile
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "tools"))
import e9k_remote  # noqa: E402

import importlib.util  # noqa: E402

_spec = importlib.util.spec_from_file_location("make_md_test_rom", os.path.join(REPO, "tools", "make-md-test-rom.py"))
mdrom = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(mdrom)


class Checker:
    def __init__(self, port):
        self.port = port
        self.passed = 0
        self.failed = []

    def cmd(self, line, timeout=60.0):
        return e9k_remote.command(line, port=self.port, timeout=timeout)

    def check(self, name, cond, detail=""):
        if cond:
            self.passed += 1
            print(f"ok   {name}")
        else:
            self.failed.append(name)
            print(f"FAIL {name}" + (f": {detail}" if detail else ""))
        return cond

    def ok(self, name, line, timeout=60.0):
        """Send a command, check it succeeded, return the reply (or {})."""
        try:
            r = self.cmd(line, timeout=timeout)
        except Exception as exc:  # connection problems count as a failure of this check
            self.check(name, False, str(exc))
            return {}
        self.check(name, r.get("ok") is True, r.get("error", ""))
        return r


def write_rom(path, crash=None):
    with open(path, "wb") as f:
        f.write(mdrom.build(crash))


def test_megadrive(c, work):
    rom = os.path.join(work, "counter.bin")
    write_rom(rom)
    e9k_remote.launch(["--megadrive", "--rom", rom], port=c.port, headless=True)
    try:
        r = c.ok("ping", "ping")
        r = c.ok("status", "status")
        c.check("status: core loaded", r.get("core_loaded") is True)
        c.check("status: 320x224 frame", r.get("width") == 320 and r.get("height") == 224, str(r))

        r = c.ok("frames 20", "frames 20")
        c.check("frames: stopped after the frames", r.get("reason") == "frames" and r.get("paused") is True, str(r))
        a = c.ok("read counter", "read 0xFF0000 4").get("hex")
        c.ok("frames 5", "frames 5")
        b = c.ok("read counter again", "read 0xFF0000 4").get("hex")
        c.check("counter advances while running", a and b and int(b, 16) > int(a, 16), f"{a} -> {b}")

        c.ok("write", "write 0xFF0000 00000000")
        c.check("write then read back", c.ok("read back", "read 0xFF0000 4").get("hex") == "00000000")

        regs = c.ok("regs", "regs")
        names = [p.get("name") for p in regs.get("processors", [])]
        c.check("regs: 68000 and Z80", "M68000" in names and "Z80" in names, str(names))

        lines = c.ok("disasm", "disasm 0x200 3").get("lines", [])
        c.check("disasm: lea / addq / bra", len(lines) == 3 and "addq" in lines[1]["text"] and "bra" in lines[2]["text"],
                str(lines))

        c.ok("break via console", "console break 0x206")
        c.ok("resume", "resume")
        r = c.ok("wait for breakpoint", "wait 5000")
        c.check("stopped at the breakpoint", r.get("pc") == "0x000206" and r.get("stop") == "breakpoint", str(r))
        c.check("breakpoints lists it", any(b.get("addr") == "0x000206" for b in c.ok("breakpoints", "breakpoints")
                                            .get("breakpoints", [])))
        c.check("unbreak all", c.ok("unbreak", "unbreak all").get("removed") == 1)

        state = os.path.join(work, "s.state")
        c.ok("write zero", "write 0xFF0000 00000000")
        c.ok("savestate", f'savestate "{state}"')
        c.ok("run on", "frames 10")
        c.ok("loadstate", f'loadstate "{state}"')
        c.check("loadstate restores RAM", c.ok("read after load", "read 0xFF0000 4").get("hex") == "00000000")

        shot = os.path.join(work, "shot.png")
        r = c.ok("screenshot", f'screenshot "{shot}"')
        c.check("screenshot file written", os.path.isfile(shot) and os.path.getsize(shot) > 0)

        c.ok("press", "press start 2")
        c.ok("key", "key space 2")
        c.ok("mouse move", "mouse move 1 1")
        c.check("log has the listening line",
                any("listening" in l for l in c.ok("log", "log").get("output", [])))

        spaced = os.path.join(work, "folder with spaces")   # quoted paths must survive the protocol
        os.makedirs(spaced, exist_ok=True)
        rom_copy = os.path.join(spaced, "counter.bin")
        shutil.copyfile(rom, rom_copy)
        mapfile = os.path.join(spaced, "counter.map")
        with open(mapfile, "w") as f:
            f.write("$000200 Start\n$000206 Loop\n")
        r = c.ok("module load", f'module load counter "{rom_copy}" "{mapfile}"')
        c.check("module located", any("located" in l for l in r.get("output", [])), str(r.get("output")))
        c.check("where names an address", c.ok("where", "where 0x207").get("sym") == "Loop+$1")
        c.check("read by symbol", c.ok("read by symbol", "read Loop 2").get("hex") == "5290")

        c.ok("profile start", "profile start")
        c.ok("profile frames", "frames 10")
        c.ok("profile stop", "profile stop")
        rep = c.ok("profile report", "profile report 5")
        top = [e.get("name") for e in rep.get("entries", [])]
        c.check("profile names the loop", rep.get("total_samples", 0) > 0 and ("Loop" in top or "Start" in top), str(top))

        c.check("source without debug info is a clear error", c.cmd("source").get("ok") is False)
    finally:
        e9k_remote.stop(c.port)


def test_run_until(c, work):
    for kind, vector, fault in (("illegal", 4, "0x000210"), ("zerodiv", 5, "0x000214")):
        rom = os.path.join(work, f"crash_{kind}.bin")
        write_rom(rom, kind)
        e9k_remote.launch(["--megadrive", "--rom", rom], port=c.port, headless=True)
        try:
            r = c.ok(f"run until crash ({kind})", "run timeout=20000", timeout=60)
            c.check(f"{kind}: exception caught", r.get("stop") == "exception" and r.get("vector") == vector, str(r))
            c.check(f"{kind}: fault pc", r.get("fault_pc") == fault, str(r.get("fault_pc")))
        finally:
            e9k_remote.stop(c.port)
    rom = os.path.join(work, "crash_at.bin")
    write_rom(rom, "illegal")
    e9k_remote.launch(["--megadrive", "--rom", rom], port=c.port, headless=True)
    try:
        r = c.ok("run at=", "run at=0x210 timeout=20000", timeout=60)
        c.check("run at= stops there", r.get("stop") == "location" and r.get("pc") == "0x000210", str(r))
        r = c.ok("run frames=", "run frames=3 nocatch")
        c.check("run frames= stops after them", r.get("reason") == "frames" and r.get("frames_run") == 3, str(r))
    finally:
        e9k_remote.stop(c.port)


def test_smoke(c, work):
    rom = os.path.join(work, "smoke.bin")
    write_rom(rom)
    base = os.path.join(work, "baseline")
    e9k_remote.launch(["--megadrive", "--rom", rom, "--make-smoke", base], port=c.port, headless=True)
    try:
        c.check("smoke: recording", c.ok("smoke status", "smoke").get("mode") == "record")
        c.ok("smoke: frames", "frames 30")
        c.ok("smoke: press", "press start 3")
        c.ok("smoke: mark", "smoke mark")
        c.ok("smoke: last frame", "frames 1")
    finally:
        e9k_remote.stop(c.port)
    r = e9k_remote.smoke_compare(["--megadrive", "--rom", rom], base, timeout=180)
    c.check("smoke: same build passes", r["passed"], str(r.get("messages")))


def test_time_travel(c, work):
    """History, seek/rewind, input replay and re-running to a crash."""
    rom = os.path.join(work, "tt_input.bin")
    with open(rom, "wb") as f:
        f.write(mdrom.build("input"))

    def counter():
        return int(c.cmd("read 0xFF0000 4").get("hex", "0"), 16)

    e9k_remote.launch(["--megadrive", "--rom", rom], port=c.port, headless=True)
    try:
        r = c.ok("history is on after launch", "history")
        c.check("history: enabled", r.get("enabled") is True, str(r))
        c.ok("history off", "history off")
        r = c.cmd("seek 5")
        c.check("seek refuses while history is off", r.get("ok") is False, str(r))
        c.ok("history on", "history on")
        c.ok("frames 30", "frames 30")
        f0 = c.ok("status", "status").get("frame")
        c.ok("press b for 20 frames", "press b 20")
        seen = {}
        for _ in range(40):
            f = c.cmd("frames 1").get("frame")
            seen[f] = counter()
        end = max(seen)
        h = c.ok("history range", "history")
        c.check("history: records every frame", h.get("count", 0) >= 60 and h.get("newest", 0) >= end - 1, str(h))
        c.check("history: reports capacity", h.get("max_bytes", 0) > 0 and h.get("used_bytes", 0) > 0, str(h))

        r = c.ok("seek before the press", f"seek {f0}")
        c.check("seek: exact", r.get("exact") is True and r.get("restored") == f0 and r.get("paused") is True, str(r))
        c.check("seek: machine is back at that moment", counter() == 0, "counter should still be 0")
        h = c.ok("history after seek", "history")
        c.check("seek: the recorded future is kept for the replay", h.get("newest", 0) >= end - 1, str(h.get("newest")))
        mismatches = 0
        for _ in range(end - f0):
            f = c.cmd("frames 1").get("frame")
            if f in seen and counter() != seen[f]:
                mismatches += 1
        c.check("replay: recorded inputs reproduce every frame", mismatches == 0, f"{mismatches} differing frames")

        r = c.ok("run with rewind", f"run rewind={end - f0} frames={end - f0}", timeout=60)
        c.check("run rewind: replays to the same state", r.get("reason") == "frames" and counter() == seen[end],
                f"{r.get('reason')} {counter()} vs {seen[end]}")

        c.ok("seek back again", f"seek {f0}")
        c.ok("press b for 5 frames (a new timeline)", "press b 5")
        c.ok("run on", f"frames {end - f0 - 5}")
        c.check("a new input discards the recorded future", 0 < counter() < seen[end] // 2,
                f"{counter()} vs original {seen[end]}")
        h = c.ok("history after the new timeline", "history")
        c.check("new timeline: history ends at the current frame", h.get("newest", 0) <= h.get("frame", 0), str(h))

        r = c.ok("rewind", "rewind 10")
        c.check("rewind: ten frames back", r.get("exact") is True and r.get("paused") is True, str(r))
        out = c.ok("console history", "console history").get("output", [])
        c.check("console history reports the range", any("history: frames" in l for l in out), str(out))
        out = c.ok("console rewind", "console rewind 5").get("output", [])
        c.check("console rewind restores a frame", any("rewind: at frame" in l for l in out), str(out))
        c.check("console rewind leaves the machine paused", c.ok("status after rewind", "status").get("paused") is True)
        c.ok("history clear", "history clear")
        c.check("history clear empties it", c.ok("history", "history").get("count") == 0)
    finally:
        e9k_remote.stop(c.port)

    crash = os.path.join(work, "tt_crash.bin")
    write_rom(crash, "illegal")
    e9k_remote.launch(["--megadrive", "--rom", crash], port=c.port, headless=True)
    try:
        first = c.ok("run to the crash", "run timeout=60000", timeout=90)
        c.check("crash: illegal instruction", first.get("exception") == "illegal instruction", str(first.get("stop")))
        c.ok("history after the crash", "history")
        r = c.ok("rewind before the crash", "rewind 20")
        c.check("crash: rewound", r.get("frame", 0) < first.get("frame", 0), str(r.get("frame")))
        second = c.ok("run to the crash again", "run timeout=60000", timeout=90)
        c.check("crash: reproduced at the same PC and frame",
                second.get("fault_pc") == first.get("fault_pc") and second.get("frame") == first.get("frame"),
                f"{first.get('fault_pc')}@{first.get('frame')} vs {second.get('fault_pc')}@{second.get('frame')}")
    finally:
        e9k_remote.stop(c.port)


def machine_snapshot(c, base, size):
    """Every byte of RAM at base and every register: what a replay must reproduce."""
    ram = b"".join(bytes.fromhex(c.cmd(f"read {a} 65536")["hex"]) for a in range(base, base + size, 0x10000))
    return ram, repr(c.cmd("regs").get("processors"))


def check_exact_replay(c, name, base, size, record, settle=0, settle_bytes=0):
    """record() drives the machine and returns {frame: snapshot}; seek to its first frame and compare each one.

    settle / settle_bytes: on the Amiga an interrupt can land 2 cycles off for the first frames after a
    restore, leaving another return address below the stack; after `settle` frames it must be exact."""
    seen = record()
    frames = sorted(seen)
    r = c.ok(f"{name}: seek", f"seek {frames[0]}")
    c.check(f"{name}: seek lands on the frame", r.get("restored") == frames[0], str(r))
    c.check(f"{name}: restore is exact (RAM and registers)", machine_snapshot(c, base, size) == seen[frames[0]])
    bad, compared, frame = [], 0, frames[0]
    while frame < frames[-1]:
        frame = c.cmd("frames 1")["frame"]
        if frame in seen:
            compared += 1
            ram, regs = machine_snapshot(c, base, size)
            if (ram, regs) != seen[frame]:
                if frame - frames[0] <= settle and sum(x != y for x, y in zip(ram, seen[frame][0])) <= settle_bytes:
                    continue
                bad.append((frame, sum(x != y for x, y in zip(ram, seen[frame][0])), regs != seen[frame][1]))
    scope = f"from frame {settle + 1}" if settle else "on every frame"
    c.check(f"{name}: replay is exact {scope} (RAM and registers)", not bad and compared == len(frames) - 1,
            f"{len(bad)} of {compared} differ, first (frame, bytes, regs): {bad[:3]}")


def test_replay_megadrive(c, work):
    rom = os.path.join(work, "exact.bin")
    with open(rom, "wb") as f:
        f.write(mdrom.build("input"))
    e9k_remote.launch(["--megadrive", "--rom", rom], port=c.port, headless=True)
    try:
        c.ok("md replay: pause", "pause")
        c.ok("md replay: settle", "frames 20")

        def record():
            seen = {}
            for line in ["frames 1"] * 5 + ["press b 7"] + ["frames 1"] * 10:
                frame = c.cmd(line)["frame"]
                if line.startswith("press"):
                    frame = c.cmd("pause")["frame"]
                seen[frame] = machine_snapshot(c, 0xFF0000, 0x10000)
            return seen
        check_exact_replay(c, "md", 0xFF0000, 0x10000, record)
    finally:
        e9k_remote.stop(c.port)


def test_input_journal(c, work):
    rom = os.path.join(work, "journal.bin")
    with open(rom, "wb") as f:
        f.write(mdrom.build("input"))
    os.environ["E9K_INPUT_JOURNAL_MAX"] = "64"
    try:
        e9k_remote.launch(["--megadrive", "--rom", rom], port=c.port, headless=True)
        try:
            c.ok("journal: pause", "pause")
            c.ok("journal: settle", "frames 10")
            early = c.cmd("status")["frame"]
            c.ok("journal: hold b", "input b 1")
            c.ok("journal: run", "frames 3")
            for _ in range(100):
                c.cmd("mouse move 1 0")
            c.ok("journal: run on", "frames 3")
            late = c.cmd("status")["frame"]
            held = c.cmd("read 0xFF0000 4")["hex"]
            c.ok("journal: run held", "frames 5")
            after = c.cmd("read 0xFF0000 4")["hex"]
            h = c.ok("journal: history", "history")
            c.check("journal: stays within its limit", h.get("inputs_logged", 999) <= 64, str(h.get("inputs_logged")))
            r = c.ok("journal: seek to a moment still logged", f"seek {late}")
            c.check("journal: a full log still replays recent moments exactly", r.get("inputs_exact") is True, str(r))
            c.ok("journal: replay", "frames 5")
            c.check("journal: a button held since a dropped event stays held",
                    held != after and c.cmd("read 0xFF0000 4")["hex"] == after)
            r = c.ok("journal: seek before the log", f"seek {early}")
            c.check("journal: says when the inputs are no longer known", r.get("inputs_exact") is False, str(r))
            c.ok("journal: history clear", "history clear")
            h = c.ok("journal: history after clear", "history")
            c.check("journal: history clear empties it", h.get("inputs_logged") == 0, str(h.get("inputs_logged")))
        finally:
            e9k_remote.stop(c.port)
    finally:
        del os.environ["E9K_INPUT_JOURNAL_MAX"]


def launch_stress_disk(c, work, kickstarts, kickstart_file, extra=(), history=True):
    spec = importlib.util.spec_from_file_location("make_amiga_test_adf", os.path.join(REPO, "tools", "make-amiga-test-adf.py"))
    adfgen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(adfgen)
    adf = os.path.join(work, "stress2.adf")
    with open(adf, "wb") as f:
        f.write(adfgen.build_adf())
    uae = os.path.join(work, "stress2.uae")
    with open(uae, "w") as f:
        f.write("\n".join(["nr_floppies=1", "floppy0=" + adf, "puae_floppy_speed=0", "puae_kickstart=" + kickstart_file,
                           "puae_model=A600", "puae_model_fd=A600", ""]))
    e9k_remote.launch(["--amiga", "--uae", uae, *extra], port=c.port, system_dir=kickstarts, headless=True,
                      history=history)


def test_amiga_exact(c, work, kickstarts, kickstart_file):
    """The stress disk counts its own video frames at $7F000: e9k's frames and restores must agree with it."""
    vblanks = lambda: int(c.cmd("read 0x7F000 4")["hex"], 16)
    launch_stress_disk(c, work, kickstarts, kickstart_file)
    try:
        c.ok("amiga exact: pause", "pause")
        c.ok("amiga exact: boot", "frames 320", timeout=120)
        for n in (1, 1, 2, 7):
            before = vblanks()
            c.cmd(f"frames {n}")
            c.check(f"amiga exact: frames {n} runs {n} video frames", vblanks() - before == n, str(vblanks() - before))

        state = os.path.join(work, "exact.state")
        saved = vblanks()
        c.ok("amiga exact: savestate", f'savestate "{state}"')
        c.ok("amiga exact: run away", "frames 5")
        c.ok("amiga exact: loadstate", f'loadstate "{state}"')
        c.check("amiga exact: loadstate lands on the saved moment", vblanks() == saved, f"{vblanks()} vs {saved}")
        c.cmd("frames 1")
        c.check("amiga exact: one frame after a restore is one frame", vblanks() == saved + 1, f"{vblanks() - saved}")

        c.ok("amiga exact: new history", "history clear")
        c.ok("amiga exact: run", "frames 5")

        def record():
            seen = {}
            for _ in range(20):
                frame = c.cmd("frames 1")["frame"]   # step first: the right side of an assignment runs first
                seen[frame] = machine_snapshot(c, 0, 0x80000)
            return seen
        check_exact_replay(c, "amiga", 0, 0x80000, record, settle=2, settle_bytes=2)

        c.ok("stats seek: on", "stats on")
        c.ok("stats seek: settle", "frames 10")
        start = c.cmd("status")["frame"]
        c.ok("stats seek: record", "frames 40")
        # the first frame after "stats on" has no predecessor, so compare from the settled frame on
        fields = lambda: [(r["frame"], r["flip"], r.get("update_frames"), r["writes"], r["copper_writes"])
                          for r in c.cmd(f"stats frames {start + 1} {start + 38}")["records"]]
        original = fields()
        c.ok("stats seek: seek", f"seek {start}")
        c.ok("stats seek: replay", "frames 40")
        again = fields()
        c.check("stats: a replay records the same frames", original == again,
                str([(a, b) for a, b in zip(original, again) if a != b][:2]))

        c.ok("logger: customlog on", "customlog on")
        c.ok("logger: customlog off", "customlog off")
        mark = c.cmd("status")["frame"]
        c.ok("logger: run", "frames 12")
        recs = c.cmd(f"stats frames {mark + 2} {mark + 11}")["records"]
        c.check("logger: customlog off leaves the statistics their log", sum(r["writes"] for r in recs) > 0, str(recs[:1]))
        c.ok("logger: stats off", "stats off")
        c.check("logger: stats off switches it off", c.cmd("stats").get("custom_logger") is False)
        c.ok("logger: customlog on again", "customlog on")
        c.ok("logger: stats on", "stats on")
        c.ok("logger: stats off again", "stats off")
        c.ok("logger: run on", "frames 2")
        r = c.ok("logger: customlog", "customlog")
        c.check("logger: stats off leaves customlog its log", len(r.get("entries", [])) > 0)
    finally:
        e9k_remote.stop(c.port)


def test_amiga_stats(c, work, kickstarts, kickstart_file):
    """Frame statistics on the synthetic stress disk: four phases with known load and frame rate."""
    spec = importlib.util.spec_from_file_location("make_amiga_test_adf", os.path.join(REPO, "tools", "make-amiga-test-adf.py"))
    adfgen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(adfgen)
    adf = os.path.join(work, "stress.adf")
    with open(adf, "wb") as f:
        f.write(adfgen.build_adf())
    uae = os.path.join(work, "stress.uae")
    with open(uae, "w") as f:
        f.write("\n".join(["nr_floppies=1", "floppy0=" + adf, "puae_floppy_speed=0", "puae_kickstart=" + kickstart_file,
                           "puae_model=A600", "puae_model_fd=A600", ""]))
    e9k_remote.launch(["--amiga", "--uae", uae, "--warp"], port=c.port, system_dir=kickstarts, headless=True,
                      history=False)
    try:
        c.ok("stats: boot the stress disk", "frames 300", timeout=120)
        c.check("stats: on", c.ok("stats on", "stats on").get("enabled") is True)
        c.ok("stats: run all four phases", "frames 1100", timeout=300)
        st = c.ok("stats status", "stats")
        c.check("stats: one record per frame", st.get("frames") == 1100, str(st.get("frames")))
        recs = []
        lo = st.get("oldest", 0)
        while lo <= st.get("newest", -1):
            hi = min(lo + 1999, st["newest"])
            recs += c.cmd(f"stats frames {lo} {hi}").get("records", [])
            lo = hi + 1
        windows = []
        for i in range(0, len(recs) - 49, 50):
            ws = recs[i:i + 50]
            total = sum(r.get("dma", {}).get("total", 0) for r in ws) or 1
            share = lambda k: 100.0 * sum(r.get("dma", {}).get(k, 0) for r in ws) / total
            windows.append({"fps": sum(1 for r in ws if r["flip"]), "blitter": share("blitter"), "copper": share("copper")})
        found = {
            "light (50 fps, no blitter or copper)": any(w["fps"] >= 45 and w["blitter"] < 1 and w["copper"] < 1 for w in windows),
            "blitter-bound (slow, blitter busy)": any(w["fps"] <= 35 and w["blitter"] > 30 for w in windows),
            "copper-heavy (50 fps, copper busy)": any(w["fps"] >= 45 and w["copper"] > 5 for w in windows),
            "CPU-bound (slow, no blitter or copper)": any(w["fps"] <= 35 and w["blitter"] < 1 and w["copper"] < 1 for w in windows),
        }
        for name, ok in found.items():
            c.check("stats: phase " + name, ok, str(windows[:4]))
        c.check("stats: records carry the displayed bitplane address", any("bpl1" in r for r in recs))
        c.check("stats: each game frame says how it was found",
                all(r.get("flip_by") in ("bitplanes", "copper") for r in recs if r["flip"]),
                str([r for r in recs if r["flip"]][:2]))
        out = c.ok("console stats", "console stats").get("output", [])
        c.check("stats: console command reports game frames", any("game frames" in l for l in out), str(out))
        slow = c.ok("stats slow", "stats slow 3").get("slow", [])
        c.check("stats: slow lists long game frames", len(slow) == 3 and slow[0].get("video_frames", 0) >= 2, str(slow[:1]))
        eps = c.ok("stats episodes", "stats episodes")
        summaries = [e.get("summary", "") for e in eps.get("episodes", [])]
        c.check("stats: episodes find the slow phases", eps.get("total", 0) >= 2 and eps.get("usual_update") == 1, str(eps)[:300])
        c.check("stats: a blitter-bound episode says the bus was busier",
                any(s.startswith("bus busier") and "blitter" in s for s in summaries), str(summaries))
        c.check("stats: a CPU-bound episode says the bus was not", any(s.startswith("bus no busier") for s in summaries),
                str(summaries))
        out = c.ok("console stats episodes", "console stats episodes").get("output", [])
        c.check("stats: console lists episodes", any("slowdown episode" in l for l in out), str(out[:2]))
        csv_path = os.path.join(work, "stats.csv")
        r = c.ok("stats export", f"stats export {csv_path}")
        with open(csv_path) as f:
            rows = f.read().splitlines()
        c.check("stats: export writes a row per frame", r.get("rows") == 1100 and len(rows) == 1101 and rows[0].startswith("frame,flip"),
                str(r))
        c.check("stats: markers (none from this disk)", c.ok("stats markers", "stats markers").get("count") == 0)
        c.check("stats: blits are counted", any(int(l.split(",")[18]) > 0 for l in rows[1:]), rows[0])
        import json
        rep = c.ok("stats report", f"stats report {os.path.join(work, 'report')} shots=0 profile=0")
        with open(rep.get("json", "")) as f:
            j = json.load(f)
        c.check("stats: report json has the episodes", j.get("episode_count", 0) >= 2 and len(j.get("episodes", [])) == j["episode_count"],
                str({k: j.get(k) for k in ("episode_count", "frames_lost")}))
        c.check("stats: report ranks by frames lost", sorted(e["rank"] for e in j["episodes"]) == list(range(1, j["episode_count"] + 1)))
        c.check("stats: report html written", os.path.getsize(rep.get("html", "")) > 2000)
        sys.path.insert(0, os.path.join(REPO, "tools"))
        import e9k_stats_compare
        text = e9k_stats_compare.compare_files(rep["json"], rep["json"])
        c.check("stats: compare reads two reports", "frames lost" in text, text[:200])
        st = c.ok("stats keep", "stats keep 1000")
        c.check("stats: keep sets the size and clears", st.get("keep_frames") == 1000 and st.get("frames") == 0, str(st))
        c.ok("stats: overfill the ring", "frames 1500", timeout=300)
        st = c.ok("stats after overfill", "stats")
        c.check("stats: a full ring keeps the newest frames",
                st.get("frames") == 1000 and st.get("newest", 0) - st.get("oldest", 0) == 999, str(st))
        out = c.ok("console stats span", "console stats span 20").get("output", [])
        c.check("stats: console span", any("20.0 s" in l for l in out), str(out))
        out = c.ok("console stats span all", "console stats span all").get("output", [])
        c.check("stats: console span all", any("everything" in l for l in out), str(out))
        st = c.ok("stats pause", "stats pause")
        c.check("stats: pause stops recording", st.get("recording") is False and st.get("enabled") is True, str(st))
        before = st.get("frames")
        c.ok("stats: run while paused", "frames 20")
        c.check("stats: nothing recorded while paused", c.cmd("stats").get("frames") == before)
        c.check("stats: pause gives the DMA recorder back", c.cmd("stats").get("custom_logger") is False)
        c.ok("stats: some history before recording", "frames 30")
        st = c.ok("stats record", "stats record")
        c.check("stats: record starts afresh", st.get("recording") is True and st.get("frames") == 0, str(st))
        c.ok("stats: record some", "frames 10")
        st, h = c.cmd("stats"), c.cmd("history")
        c.check("stats: recording covers only what follows", st.get("frames") == 10 and h.get("count", 0) <= 12,
                str((st.get("frames"), h.get("count"))))
        out = c.ok("console stats pause", "console stats pause").get("output", [])
        c.check("stats: console pause", any("recording paused" in l for l in out), str(out))
        out = c.ok("console stats record", "console stats record").get("output", [])
        c.check("stats: console record", any("recording (statistics" in l for l in out), str(out))
        out = c.ok("console stats keep", "console stats keep 60").get("output", [])
        c.check("stats: console keep reports memory", any("keeping 3000 frames" in l and "MB" in l for l in out), str(out))
    finally:
        e9k_remote.stop(c.port)


def test_amiga_source(c, work, kickstarts, kickstart_file):
    vasm = os.path.join(REPO, "e9k-debugger", "tests", "amiga", "vasm")
    uae = os.path.join(work, "vasm.uae")
    with open(uae, "w") as f:
        f.write("\n".join(["nr_floppies=1", "floppy0=" + os.path.join(vasm, "vasm.adf"), "puae_floppy_speed=0",
                           "puae_kickstart=" + kickstart_file, "puae_model=A600", "puae_model_fd=A600", ""]))
    prefix = os.path.join(".", "system", "v-hunk-")
    e9k_remote.launch(["--amiga", "--uae", uae, "--hunk", os.path.join(vasm, "vasm"), "--source-dir", vasm,
                       "--toolchain-prefix", prefix], port=c.port, system_dir=kickstarts, headless=True)
    try:
        c.ok("amiga: resume", "resume")
        r = c.ok("amiga: wait for load9000's break", "wait 30000", timeout=60)
        c.check("amiga: stopped at main with source", r.get("src_func") in ("main", "_main") and r.get("src_line") == 9,
                str({k: r.get(k) for k in ("pc", "src_func", "src_line")}))
        r = c.ok("amiga: next", "next")
        c.check("amiga: next moves to line 13", r.get("src_line") == 13, str(r.get("src_line")))
        r = c.ok("amiga: source", "source context=1")
        c.check("amiga: source lists lines", len(r.get("lines", [])) == 3)
        c.ok("amiga: step", "step")
        c.ok("amiga: step", "step")
        r = c.ok("amiga: step into u32ToHex", "step")
        c.check("amiga: in u32ToHex", r.get("src_func") == "u32ToHex", str(r.get("src_func")))
        frames = c.ok("amiga: stack", "stack").get("frames", [])
        c.check("amiga: stack has the caller", len(frames) >= 2 and frames[1].get("line") == 16, str(frames[:2]))
        r = c.ok("amiga: finish", "finish")
        c.check("amiga: back in mainLoop", r.get("src_func") == "mainLoop", str(r.get("src_func")))
        r = c.ok("amiga: run until text", "run text=0000000 timeout=20000", timeout=60)
        c.check("amiga: text stop", r.get("reason") == "text", str(r.get("reason")))
        r = c.ok("amiga: trace", "trace n=20")
        steps = r.get("steps", [])
        c.check("amiga: trace gives 20 source steps", len(steps) == 20 and all(s.get("src", "").startswith("vasm.s:") for s in steps),
                str(steps[:2]))
        r = c.ok("amiga: trace until", "trace n=500 mode=over until=vasm.s:22")
        c.check("amiga: trace stops at until", r.get("reason") == "until" and r.get("src_line") == 22,
                str({k: r.get(k) for k in ("reason", "count", "src_line")}))
        r = c.ok("amiga: trace instructions", "trace n=2000 mode=instr", timeout=60)
        c.check("amiga: trace instr count", r.get("count") == 2000 and "asm" in (r.get("steps") or [{}])[0], str(r.get("count")))
        c.ok("amiga: break line 14 for trace", "console break vasm.s:14")
        r = c.ok("amiga: trace to breakpoint", "trace n=500")
        c.check("amiga: trace stops at breakpoint", r.get("reason") == "break" and r.get("src_line") == 14,
                str({k: r.get(k) for k in ("reason", "stop", "src_line")}))
        c.ok("amiga: clear trace breakpoint", "unbreak all")
        pc_before = c.ok("amiga: status before autostep", "status").get("pc")
        c.ok("amiga: autostep on", "console autostep 20")
        time.sleep(1.0)
        r = c.ok("amiga: status during autostep", "status")
        c.check("amiga: autostep moves the PC while paused", r.get("paused") and r.get("pc") != pc_before, str(r.get("pc")))
        r = c.ok("amiga: autostep off", "console autostep off")
        c.check("amiga: autostep reports off", any("autostep: off" in t for t in r.get("output", [])), str(r.get("output")))
        main_loop = c.ok("amiga: find mainLoop", "source vasm.s:13")  # resolvable file:line
        c.check("amiga: file:line source", main_loop.get("line") == 13)
        pc = c.ok("amiga: break line 13", "console break vasm.s:13")
        c.ok("amiga: resume to line 13", "resume")
        r = c.ok("amiga: wait line 13", "wait 10000")
        addr = r.get("pc")
        c.ok("amiga: clear breakpoints", "unbreak all")
        # Step off line 13 before patching it: the 68000 has already prefetched the words at the PC.
        c.ok("amiga: step off line 13", "next")
        c.ok("amiga: patch an address error", f"write {addr} 33C000000001")
        r = c.ok("amiga: run until address error", "run timeout=20000", timeout=60)
        c.check("amiga: address error caught", r.get("exception") == "address error" and r.get("access_addr") == "0x000001",
                str({k: r.get(k) for k in ("stop", "exception", "access_addr")}))
    finally:
        e9k_remote.stop(c.port)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=9123)
    ap.add_argument("--kickstarts", help="folder with Kickstart ROMs: enables the Amiga source-level checks")
    ap.add_argument("--kickstart-file", default="Kickstart v2.05 r37.299 (1991-11)(Commodore)(A600)[!].rom",
                    help="Kickstart 2.0+ file name in that folder")
    ap.add_argument("--keep", action="store_true", help="keep the work folder")
    opts = ap.parse_args()

    work = tempfile.mkdtemp(prefix="e9k-remote-test-")
    c = Checker(opts.port)
    groups = [("Mega Drive commands", lambda: test_megadrive(c, work)),
              ("run until", lambda: test_run_until(c, work)),
              ("time travel", lambda: test_time_travel(c, work)),
              ("exact replay", lambda: test_replay_megadrive(c, work)),
              ("input journal", lambda: test_input_journal(c, work)),
              ("smoke baseline", lambda: test_smoke(c, work))]
    if opts.kickstarts:
        groups.append(("Amiga source level", lambda: test_amiga_source(c, work, opts.kickstarts, opts.kickstart_file)))
        groups.append(("Amiga exact frames and replay", lambda: test_amiga_exact(c, work, opts.kickstarts, opts.kickstart_file)))
        groups.append(("Amiga frame statistics", lambda: test_amiga_stats(c, work, opts.kickstarts, opts.kickstart_file)))
    else:
        print("(Amiga source-level checks skipped: pass --kickstarts DIR)")
    for name, fn in groups:
        print(f"== {name}")
        try:
            fn()
        except Exception:
            c.check(f"{name}: no unexpected error", False, traceback.format_exc())
            e9k_remote.stop(c.port)
    print(f"\n{c.passed} passed, {len(c.failed)} failed")
    for name in c.failed:
        print(f"  failed: {name}")
    if opts.keep:
        print(f"work folder: {work}")
    else:
        shutil.rmtree(work, ignore_errors=True)
    return 0 if not c.failed else 1


if __name__ == "__main__":
    sys.exit(main())

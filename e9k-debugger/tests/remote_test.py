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

        # module watch: found at once when the program is already in memory
        r = c.ok("module watch", f'module watch counter2 "{rom_copy}" "{mapfile}"')
        c.check("module watch finds it", any("found at" in l and "watched" in l for l in r.get("output", [])), str(r.get("output")))
        # a vlink -M map (UTF-16, as PowerShell writes it): sections are the hunks
        hunkfile = os.path.join(work, "two.hunk")
        words = [0x3F3, 0, 2, 0, 1, 2, 1,              # header: 2 hunks, sizes 2 and 1 longwords
                 0x3E9, 2, 0x4E714E71, 0x4E714E75,     # code
                 0x3EA, 1, 0x12345678, 0x3F2]          # data
        code_end = words.index(0x4E714E75) + 1
        words.insert(code_end, 0x3F2)
        with open(hunkfile, "wb") as f:
            f.write(b"".join(w.to_bytes(4, "big") for w in words))
        vmap = os.path.join(work, "two.map")
        text = "\n".join([
            "Files:", "  two.s:  code 0(8), data 0(4) hex", "",
            "Section mapping (numbers in hex):", "------------------------------",
            "  00000000 code  (size 8)", "           00000000 - 00000008 two.s(code)",
            "  00000000 data  (size 4)", "           00000000 - 00000004 two.s(data)", "",
            "Symbols of code:", "  0x00000000 start: global reloc, size 0", "  0x00000006 done: local reloc, size 0", "",
            "Symbols of data:", "  0x00000000 counter: local reloc, size 0", "", "Linker symbols:", ""])
        with open(vmap, "wb") as f:
            f.write(b"\xff\xfe" + text.encode("utf-16-le"))
        r = c.ok("module load two (vlink map)", f'module load two "{hunkfile}" "{vmap}"')
        c.check("vlink map read", any("3 symbol(s)" in l and "vlink map" in l for l in r.get("output", [])), str(r.get("output")))
        c.ok("module base two hunk 0", "module base two 0x100000 0")
        c.ok("module base two hunk 1", "module base two 0x200000 1")
        syms = {x["name"]: x["addr"] for x in c.ok("syms two", "syms * 500").get("symbols", []) if x.get("module") == "two"}
        c.check("vlink map: code and data symbols in their hunks",
                syms.get("done") == "0x100006" and syms.get("counter") == "0x200000", str(syms))
        c.ok("module unload two", "module unload two")
        # module range: a named address range, by address or by a pointer stored in memory
        c.ok("module range by address", "module range work $FF0000 100 10")
        c.check("range names an address by offset", c.ok("where in range", "where 0xFF0020").get("sym") == "work+$30")
        c.ok("write a pointer", "write 0xFF0F00 00FF0400")
        c.ok("module range by pointer", "module range buf [$FF0F00] 40")
        c.check("pointer range placed", c.ok("where in pointer range", "where 0xFF0408").get("sym") == "buf+$8")
        c.ok("move the pointer", "write 0xFF0F00 00FF0800")
        c.ok("frames for the watch", "frames 110")
        c.check("pointer range follows the pointer", c.ok("where after move", "where 0xFF0808").get("sym") == "buf+$8")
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


def launch_stress_disk(c, work, kickstarts, kickstart_file, extra=(), history=True, calls=True, audio=False):
    spec = importlib.util.spec_from_file_location("make_amiga_test_adf", os.path.join(REPO, "tools", "make-amiga-test-adf.py"))
    adfgen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(adfgen)
    adf = os.path.join(work, "stress2.adf")
    with open(adf, "wb") as f:
        f.write(adfgen.build_adf(calls=calls, audio=audio))
    uae = os.path.join(work, "stress2.uae")
    with open(uae, "w") as f:
        f.write("\n".join(["nr_floppies=1", "floppy0=" + adf, "puae_floppy_speed=0", "puae_kickstart=" + kickstart_file,
                           "puae_model=A600", "puae_model_fd=A600", ""]))
    e9k_remote.launch(["--amiga", "--uae", uae, *extra], port=c.port, system_dir=kickstarts, headless=True,
                      history=history)


def test_amiga_exact(c, work, kickstarts, kickstart_file):
    """The stress disk counts its own video frames at $7F000: e9k's frames and restores must agree with it."""
    vblanks = lambda: int(c.cmd("read 0x7F000 4")["hex"], 16)
    # without the tick call chain: a replay can end a frame a few cycles (one tight-loop pass) later, which tick's
    # loop counter would show in D2; the waiting loop leaves no trace of it
    launch_stress_disk(c, work, kickstarts, kickstart_file, calls=False)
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

        # the chart window as a dock panel (tool windows are w_<title>)
        def stats_panel():
            return next((p for p in c.cmd("layout").get("panels", []) if p.get("id") == "w_frame_statistics"), {})
        c.ok("stats window", "console stats window")
        p = stats_panel()
        c.check("layout: the stats window is a tool panel", p.get("tool") is True and p.get("where") == "window", str(p))
        r = c.ok("layout dock w_frame_statistics", "layout dock w_frame_statistics")
        c.check("layout: the stats window docked", stats_panel().get("where") == "docked" and
                "w_frame_statistics" in r.get("layout", ""), r.get("layout"))
        c.ok("layout float w_frame_statistics", "layout float w_frame_statistics")
        c.check("layout: the stats window undocked", stats_panel().get("where") == "window", str(stats_panel()))
    finally:
        e9k_remote.stop(c.port)


def test_amiga_audio(c, work, kickstarts, kickstart_file):
    """The stress disk's --audio square wave on channel 0 (period 428, volume 64, 8-word sample at $20000) as the
    remote `audio` command (and the AUDIO window) report it; muting a channel through it."""
    launch_stress_disk(c, work, kickstarts, kickstart_file, history=False, audio=True)
    try:
        c.ok("audio: pause", "pause")
        r = c.cmd("audio")
        c.check("audio: off until asked for", r.get("ok") is False and "audio on" in r.get("error", ""), str(r))
        c.ok("audio: on", "audio on")
        c.ok("audio: boot", "frames 320", timeout=120)

        # hardware register names in disassembly (remote `hw` field, console hwnames)
        # move.w #$0f00,$dff180; bset #1,$bfe001; lea $dff000,a4; move.w #$7fff,$9a(a4); rts; move.w #$7fff,$9a(a4)
        c.ok("hwnames: write test code", "write 0x7F000 33FC0F0000DFF18008F9000100BFE00149F900DFF000397C7FFF009A4E75397C7FFF009A")
        lines = c.ok("hwnames: disasm", "disasm 0x7F000 6").get("lines", [])
        hw = [l.get("hw", "") for l in lines] + [""] * 6
        c.check("hwnames: colour write named and decoded", hw[0] == "COLOR00 = red ($F00)", str(lines[:1]))
        c.check("hwnames: CIA bit set named", hw[1].startswith("CIAA PRA: set /LED"), str(lines[1:2]))
        c.check("hwnames: base register from lea", hw[2] == "CUSTOM chip base" and hw[3] == "INTENA: clear all",
                str(hw[2:4]))
        c.check("hwnames: base register forgotten after rts", not hw[5].startswith("INTENA"), str(lines[5:6]))
        out = c.ok("hwnames: console", "console hwnames move.w #$8020,$dff096").get("output", [])
        c.check("hwnames: console decodes DMACON", any("DMACON: set SPREN" in l for l in out), str(out))
        out = c.ok("hwnames: off by default", "console hwnames").get("output", [])
        c.check("hwnames: off by default", any("hwnames: off" in l for l in out), str(out))

        # library calls in disassembly (remote `lib` field, console libnames)
        # movea.l 4.w,a6; jsr -198(a6); lea dosname,a1; moveq #0,d0; jsr -552(a6); movea.l d0,a6; jsr -30(a6);
        # movea.l a6,a5; jsr -36(a5); rts; jsr -30(a6)
        c.ok("libnames: write test code", "write 0x7F100 2C7800044EAEFF3A43F90007F18070004EAEFDD82C404EAEFFE2"
                                          "2A4E4EADFFDC4E754EAEFFE2")
        c.ok("libnames: write library name", "write 0x7F180 " + b"dos.library\0".hex())
        lines = c.ok("libnames: disasm", "disasm 0x7F100 11").get("lines", [])
        lib = [l.get("lib", "") for l in lines] + [""] * 11
        c.check("libnames: exec from move.l 4.w", lib[1] == "exec AllocMem(byteSize/d0, requirements/d1)", str(lib[1]))
        c.check("libnames: OpenLibrary", lib[4].startswith("exec OpenLibrary("), str(lib[4]))
        c.check("libnames: dos from OpenLibrary's d0", lib[6] == "dos Open(name/d1, accessMode/d2)", str(lib[6]))
        c.check("libnames: base copied to a5", lib[8] == "dos Close(file/d1)", str(lib[8]))
        c.check("libnames: forgotten after rts", lib[10].startswith("exec? "), str(lib[10]))
        # arguments as the lines before set them: movea.l 4.w,a6; move.l #$400,d0; move.l #$10002,d1; jsr -198(a6);
        # lea dosname,a1; moveq #33,d0; jsr -552(a6); rts
        c.ok("libnames: write argument code", "write 0x7F200 2C780004203C00000400223C000100024EAEFF3A43F90007F180"
                                              "70214EAEFDD84E75")
        lines = c.ok("libnames: disasm arguments", "disasm 0x7F200 8").get("lines", [])
        lib = [l.get("lib", "") for l in lines] + [""] * 8
        call = [l.get("call", "") for l in lines] + [""] * 8
        c.check("libnames: arguments decoded",
                lib[3] == "exec AllocMem(byteSize=#$400, requirements=#MEMF_CHIP|MEMF_CLEAR)", str(lib[3]))
        c.check("libnames: string argument", lib[6] == 'exec OpenLibrary(libName="dos.library", version=#33)',
                str(lib[6]))
        c.check("libnames: call line has the name", call[3].endswith("jsr (a6,AllocMem)"), str(call[3]))
        out = c.ok("libnames: off by default", "console libnames").get("output", [])
        c.check("libnames: off by default", any("libnames: off, inline off" in l for l in out), str(out))

        c.ok("audio: start afresh", "audio")
        c.ok("audio: run", "frames 50")
        r = c.ok("audio: read", "audio")
        ch = r.get("channels") or [{}] * 4
        a = ch[0]
        c.check("audio: frames since the last call", r.get("frames") == 50, str(r.get("frames")))
        c.check("audio: channel 0 registers", a.get("period") == 428 and a.get("volume") == 64 and
                a.get("sample") == "0x020000" and a.get("length_words") == 8 and a.get("dma") is True,
                str({k: a.get(k) for k in ("period", "volume", "sample", "length_words", "dma")}))
        c.check("audio: channel 0 rate and note", abs(a.get("hz", 0) - 3546895 / 428) < 0.2 and a.get("note") == "C-2",
                str((a.get("hz"), a.get("note"), r.get("chipset_clock"))))
        c.check("audio: channel 0 at full level", a.get("peak", 0) > 30000, str(a.get("peak")))
        # 16 samples a loop at 8287 Hz: 518 loops a second, 10.4 a PAL frame
        c.check("audio: channel 0 loops", 480 <= a.get("loops", 0) <= 560, str(a.get("loops")))
        c.check("audio: channels 1-3 silent and off", all(x.get("peak") == 0 and x.get("dma") is False for x in ch[1:]),
                str([(x.get("peak"), x.get("dma")) for x in ch[1:]]))
        c.check("audio: channel 0 is on the left", r.get("peak_l", 0) > 4 * r.get("peak_r", 0) and r.get("peak_l", 0) > 5000,
                str((r.get("peak_l"), r.get("peak_r"))))
        loud = r.get("peak_l", 0)
        r = c.ok("audio: mute channel 0", "audio mute 0 on")
        c.check("audio: mute reports muted", r.get("muted") is True, str(r))
        c.ok("audio: run muted", "frames 5")
        c.ok("audio: start afresh muted", "audio")
        c.ok("audio: run muted more", "frames 10")
        r = c.ok("audio: read muted", "audio")
        a = (r.get("channels") or [{}])[0]
        c.check("audio: a muted channel is silent", a.get("peak") == 0 and a.get("muted") is True and a.get("dma") is True,
                str({k: a.get(k) for k in ("peak", "muted", "dma")}))
        c.check("audio: muting lowers the output", r.get("peak_l", 0) < loud / 4, str((r.get("peak_l"), loud)))
        r = c.ok("audio: unmute channel 0", "audio mute 0 off")
        c.check("audio: unmute reports audible", r.get("muted") is False, str(r))
        c.ok("audio: off", "audio off")
        r = c.cmd("audio")
        c.check("audio: off again", r.get("ok") is False, str(r))
    finally:
        e9k_remote.stop(c.port)


def test_amiga_module_watch(c, work, kickstarts, kickstart_file):
    """--module finds the stress disk's program by itself once it has booted and copied itself to $78000."""
    spec = importlib.util.spec_from_file_location("make_amiga_test_adf", os.path.join(REPO, "tools", "make-amiga-test-adf.py"))
    adfgen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(adfgen)
    prog = os.path.join(work, "stress_prog.bin")
    with open(prog, "wb") as f:
        f.write(adfgen.program())
    pmap = os.path.join(work, "stress_prog.map")
    with open(pmap, "w") as f:
        for n, o in adfgen.program.labels.items():
            f.write(f"${o:X} {n}"+chr(10))
    launch_stress_disk(c, work, kickstarts, kickstart_file, extra=("--module", f"stress={prog},{pmap}"), history=False)
    try:
        found = False
        for _ in range(12):
            r = c.ok("module watch: run", "frames 100", timeout=120)
            if any("stress found at $078000" in l for l in r.get("output", [])):
                found = True
                break
        c.check("module watch: found by itself after boot", found)
        c.check("module watch: names the loop", c.ok("where loop", "where 0x780AA").get("sym") == "loop")
    finally:
        e9k_remote.stop(c.port)


def test_amiga_video_standards(c, work, kickstarts, kickstart_file):
    """The per-frame tools on an NTSC A600 and on a PAL A600 switched to 60 Hz through BEAMCON0 (the stress disk's
    --60hz): timing from the core, blit cycles, waterfall lines against 262/263-line frames, call-tree times."""
    spec = importlib.util.spec_from_file_location("make_amiga_test_adf", os.path.join(REPO, "tools", "make-amiga-test-adf.py"))
    adfgen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(adfgen)
    for label, beam60, extra_cfg in (("NTSC", False, ["puae_video_standard=NTSC"]), ("PAL at 60 Hz", True, [])):
        adf = os.path.join(work, f"stress_{int(beam60)}.adf")
        with open(adf, "wb") as f:
            f.write(adfgen.build_adf(beam60))
        prog, pmap = os.path.join(work, f"vs_{int(beam60)}.bin"), os.path.join(work, f"vs_{int(beam60)}.map")
        with open(prog, "wb") as f:
            f.write(adfgen.program(beam60))
        with open(pmap, "w") as f:
            for n, o in adfgen.program.labels.items():
                f.write(f"${o:X} {n}" + chr(10))
        uae = os.path.join(work, f"stress_{int(beam60)}.uae")
        with open(uae, "w") as f:
            f.write(chr(10).join(["nr_floppies=1", "floppy0=" + adf, "puae_floppy_speed=0", "puae_kickstart=" + kickstart_file,
                                  "puae_model=A600", "puae_model_fd=A600"] + extra_cfg + [""]))
        e9k_remote.launch(["--amiga", "--uae", uae, "--module", f"stress={prog},{pmap}"], port=c.port, system_dir=kickstarts,
                          headless=True, history=True)
        try:
            c.ok(f"{label}: boot", "frames 800", timeout=300)
            c.ok(f"{label}: stats on", "stats on")
            c.ok(f"{label}: run the phases", "frames 1200", timeout=600)
            video = c.ok(f"{label}: stats status", "stats").get("video", {})
            c.check(f"{label}: the core reports NTSC timing",
                    video.get("standard") == "NTSC" and video.get("lines_per_frame") in (262, 263) and video.get("from_core") is True
                    and abs(video.get("clocks_per_line", 0) - 227.5) < 0.01 and abs(video.get("fps", 0) - 59.94) < 0.2, str(video))
            eps = c.ok(f"{label}: episodes", "stats episodes").get("episodes", [])
            blit = [e for e in eps if "blitter" in e.get("summary", "")]
            c.check(f"{label}: episodes compare against 60 fps", bool(blit) and abs(blit[-1].get("base_fps", 0) - 60) < 1.5,
                    str([(e.get("number"), e.get("base_fps")) for e in eps]))
            if not blit:
                continue
            b = c.ok(f"{label}: blits", f"stats blits #{blit[-1]['number']}", timeout=300)
            c.check(f"{label}: the clear used one DMA cycle per word",
                    any(x.get("dma_cycles") == 64 * 896 and x.get("finished") and not x.get("carried") for x in b.get("blits", [])),
                    str([(x.get("width"), x.get("dma_cycles")) for x in b.get("blits", [])][:4]))
            for i, n in ((1, "loop"), (2, "work"), (3, "wait"), (4, "swap")):
                c.cmd(f"stats phases name {i} {n}")
            w = c.ok(f"{label}: waterfall", f"stats waterfall #{blit[-1]['number']} start=loop", timeout=300)
            c.check(f"{label}: waterfall counts 262/263-line frames",
                    w.get("lines_per_frame") in (262, 263) and w.get("video_frames", 0) > 1.0
                    and abs(w.get("ms", 0) - w.get("lines", 0) * 227.5 * 1000.0 / 3579545.0) < 0.5, str(w)[:300])
            f0 = b.get("from", 0)
            k = c.ok(f"{label}: calls", f"stats calls {f0}-{f0 + 1}", timeout=300)
            fns = {fn.get("name"): fn for fn in k.get("functions", [])}
            t, ti = fns.get("tick", {}), fns.get("tick_inner", {})
            c.check(f"{label}: two frames last 2/59.94 s", abs(k.get("ms", 0) - 2000.0 / 59.94) < 0.5, str(k.get("ms")))
            c.check(f"{label}: tick_inner's own time is twice tick's",
                    t.get("self_ms") and 1.8 <= ti.get("self_ms", 0) / t["self_ms"] <= 2.2, str((t, ti)))
        finally:
            e9k_remote.stop(c.port)


def adfgen_label(name):
    spec = importlib.util.spec_from_file_location("make_amiga_test_adf", os.path.join(REPO, "tools", "make-amiga-test-adf.py"))
    adfgen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(adfgen)
    return adfgen.label_address(name)


def test_amiga_blits(c, work, kickstarts, kickstart_file):
    """Blit lists and the phase waterfall on the stress disk: its blitter phase clears 64x896 words (D only) once
    per game frame, and it writes phase markers to $DFF1FE."""
    spec = importlib.util.spec_from_file_location("make_amiga_test_adf", os.path.join(REPO, "tools", "make-amiga-test-adf.py"))
    adfgen = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(adfgen)
    prog, pmap = os.path.join(work, "stress_calls.bin"), os.path.join(work, "stress_calls.map")
    with open(prog, "wb") as f:
        f.write(adfgen.program())
    with open(pmap, "w") as f:
        for n, o in adfgen.program.labels.items():
            f.write(f"${o:X} {n}" + chr(10))
    launch_stress_disk(c, work, kickstarts, kickstart_file, extra=("--module", f"stress={prog},{pmap}"))
    try:
        c.ok("blits: boot the stress disk", "frames 300", timeout=120)
        c.ok("blits: stats on", "stats on")
        c.ok("blits: run into the blitter phase", "frames 650", timeout=300)
        eps = c.ok("blits: episodes", "stats episodes").get("episodes", [])
        blit_eps = [e for e in eps if "blitter" in e.get("summary", "")]
        c.check("blits: a blitter-bound episode", bool(blit_eps), str([e.get("summary") for e in eps]))
        if not blit_eps:
            return
        r = c.ok("blits: stats blits #episode", f"stats blits #{blit_eps[-1]['number']}", timeout=120)
        clears = [b for b in r.get("blits", []) if b.get("width") == 64 and b.get("height") == 896]
        c.check("blits: the 64x896 clear is listed", bool(clears) and all(b.get("channels") == "---D" for b in clears),
                str(r.get("blits", [])[:2]))
        done = [b for b in clears if b.get("finished") and not b.get("carried")]
        c.check("blits: a finished clear used one DMA cycle per word", any(b.get("dma_cycles") == 64 * 896 for b in done),
                str([(b.get("dma_cycles"), b.get("finished")) for b in clears]))
        c.check("blits: cycles measured, not estimated", r.get("estimated") is False and r.get("dma_frames", 0) >= 1, str(r)[:300])
        c.check("blits: grouped by who started them", r.get("groups") and r["groups"][0].get("count", 0) >= 1, str(r.get("groups")))
        c.check("blits: same clear for each picture is not a repeat", r.get("repeats") == 0, str(r.get("repeats")))
        f0 = r.get("from", 0)
        rr = c.ok("blits: a frame range", f"stats blits {f0}-{f0 + 1} max=1")
        c.check("blits: range and max", rr.get("from") == f0 and rr.get("to") == f0 + 1 and len(rr.get("blits", [])) <= 1, str(rr)[:200])
        c.check("blits: a bad frame spec is refused", c.cmd("stats blits nonsense").get("ok") is False)
        out = c.ok("blits: console", f"console stats blits #{blit_eps[-1]['number']}", timeout=120).get("output", [])
        c.check("blits: console lists them", any("blits in frames" in l for l in out) and any("---D" in l for l in out), str(out[:3]))
        import json
        rep = c.ok("blits: report with blit lists", f"stats report {os.path.join(work, 'blitreport')} shots=0 profile=0 blits=2",
                   timeout=300)
        with open(rep.get("json", "")) as f:
            j = json.load(f)
        c.check("blits: report json has an episode's blits", any("blits" in e for e in j.get("episodes", [])),
                str([list(e.keys()) for e in j.get("episodes", [])][:1]))
        with open(rep.get("html", ""), encoding="utf-8") as f:
            html = f.read()
        c.check("blits: report html shows them", "blits started by" in html)
        c.check("phases: report has the waterfall (the disk writes markers)",
                any("waterfall" in e for e in j.get("episodes", [])) and "phases of the longest pass" in html)
        # phase waterfall: the disk writes 1 loop, 2 work, 3 wait, 4 swap to $DFF1FE every game frame
        for i, n in ((1, "loop"), (2, "work"), (3, "wait_vbl"), (4, "swap")):
            c.ok(f"phases: name marker {i}", f"stats phases name {i} {n}")
        swap_pc = adfgen_label("swap")
        ph = c.ok("phases: add a PC marker", f"stats phases add ${swap_pc:X} pc_swap")
        c.check("phases: the PC marker is listed", any(m.get("name") == "pc_swap" for m in ph.get("pc_markers", [])), str(ph))
        wf = c.ok("phases: waterfall of the blitter episode", f"stats waterfall #{blit_eps[-1]['number']} start=loop", timeout=300)
        phases = {p.get("name"): p for p in wf.get("phases", [])}
        work = phases.get("work", {})
        c.check("phases: loop pass longer than a frame", wf.get("lines", 0) > wf.get("lines_per_frame", 999) and wf.get("loop") == "loop",
                str({k: wf.get(k) for k in ("loop", "lines", "lines_per_frame", "passes")}))
        c.check("phases: the work phase holds the clear and crossed VBL",
                work.get("blit_dma_cycles") == 64 * 896 and work.get("crossed_vbl") is True, str(work))
        c.check("phases: every marker is in the pass", all(n in phases for n in ("loop", "work", "wait_vbl", "swap", "pc_swap")),
                str(list(phases)))
        if "swap" in phases and "pc_swap" in phases:
            c.check("phases: the PC marker sits on its write marker (exact, within a line)",
                    phases["pc_swap"].get("exact") is True and abs(phases["pc_swap"]["start"] - phases["swap"]["start"]) < 1.0,
                    str((phases["pc_swap"], phases["swap"])))
        out = c.ok("phases: console waterfall", f"console stats waterfall #{blit_eps[-1]['number']}", timeout=300).get("output", [])
        c.check("phases: console shows the phases", any("crossed VBL" in l for l in out), str(out[:4]))
        bad = c.cmd(f"stats waterfall #{blit_eps[-1]['number']} start=nonesuch", timeout=300)
        c.check("phases: an unknown start marker is refused", bad.get("ok") is False and "nonesuch" in bad.get("error", ""), str(bad))
        # per-frame call tree: the disk calls tick (200 dbf passes), which calls tick_inner (400 passes)
        calls = c.ok("calls: a call tree", f"stats calls {f0}-{f0 + 1} max=50", timeout=300)
        fns = {fn.get("name"): fn for fn in calls.get("functions", [])}
        tick, inner = fns.get("tick", {}), fns.get("tick_inner", {})
        c.check("calls: both routines with their calls", tick.get("calls", 0) >= 1 and inner.get("calls") == tick.get("calls"),
                str(list(fns))[:300])
        ratio = inner.get("self_ms", 0) / tick.get("self_ms", 1) if tick.get("self_ms") else 0
        c.check("calls: tick_inner's own time is twice tick's", 1.8 <= ratio <= 2.2, f"{ratio:.2f} {tick} {inner}")
        c.check("calls: inclusive = self + callee",
                abs(tick.get("incl_ms", 0) - (tick.get("self_ms", 0) + inner.get("incl_ms", 0))) < 0.02, str((tick, inner)))
        c.check("calls: the vertical blank interrupt is its own entry",
                any(fn.get("kind") == "exception" for fn in calls.get("functions", [])), str(list(fns))[:300])
        c.check("calls: covers the frames", abs(calls.get("ms", 0) - 2 * 1000.0 / 50.0) < 1.0, str(calls.get("ms")))
        d = c.ok("calls: diff against a normal frame", f"stats calls #{blit_eps[-1]['number']} diff", timeout=600)
        c.check("calls: diff gives normal figures", "normal_ms" in d and all("change_ms" in fn for fn in d.get("functions", [])),
                str({k: d.get(k) for k in ("normal_ms", "normal_note", "from", "to")}))
        out = c.ok("calls: console", f"console stats calls {f0}-{f0 + 1}", timeout=300).get("output", [])
        c.check("calls: console tree shows the chain", any("tick_inner" in l for l in out), str(out[:5]))
        c.ok("phases: clear", "stats phases clear")
        c.check("phases: cleared", c.cmd("stats phases").get("pc_markers") == [])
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


def test_layout(c, work):
    """The window layout (dock) through the remote layout command."""
    rom = os.path.join(work, "counter.bin")
    write_rom(rom)
    e9k_remote.launch(["--megadrive", "--rom", rom], port=c.port, headless=True)
    try:
        def where(r, pid):
            return next((p.get("where") for p in r.get("panels", []) if p.get("id") == pid), None)

        # the SOURCE panel's two panes or one
        out = c.ok("srcpanes: default", "console srcpanes").get("output", [])
        c.check("srcpanes: two by default", any("srcpanes: 2" in l for l in out), str(out))
        out = c.ok("srcpanes 1", "console srcpanes 1").get("output", [])
        c.check("srcpanes: one", any("srcpanes: 1" in l for l in out), str(out))
        out = c.ok("srcpanes 2", "console srcpanes 2").get("output", [])
        c.check("srcpanes: two again", any("srcpanes: 2" in l for l in out), str(out))

        r = c.ok("layout", "layout")
        default = r.get("layout", "")
        ids = [p.get("id") for p in r.get("panels", [])]
        c.check("layout: the default panels", all(i in ids for i in
                ("reg", "src", "con", "emu", "stk", "mem", "brk", "hot", "chk", "trn")), str(ids))
        c.check("layout: emulator fixed and docked", any(p.get("id") == "emu" and p.get("fixed") and
                p.get("where") == "docked" for p in r.get("panels", [])), str(r.get("panels")))
        c.check("layout: text names every docked panel", all(i in default for i in ("reg", "emu", "T0(hot,chk,trn)")),
                default)

        r = c.ok("layout hide mem", "layout hide mem")
        c.check("hide: mem hidden, saved after /", where(r, "mem") == "hidden" and "/mem" in r.get("layout", ""),
                r.get("layout"))
        r = c.ok("layout show mem", "layout show mem")
        c.check("show: mem docked again", where(r, "mem") == "docked" and "/" not in r.get("layout", ""),
                r.get("layout"))

        r = c.ok("layout float stk", "layout float stk")
        c.check("float: stk in its own window", where(r, "stk") == "floating" and "|stk:" in r.get("layout", ""),
                r.get("layout"))
        r = c.ok("layout dock stk", "layout dock stk")
        c.check("dock: stk docked again", where(r, "stk") == "docked" and "|" not in r.get("layout", ""),
                r.get("layout"))

        text = "H(500:V(500:emu,500:con),500:T1(reg,src,stk,mem,brk,hot,chk,trn))"
        r = c.ok("layout set", f"layout set {text}")
        c.check("set: the layout as given", r.get("layout") == text, r.get("layout"))

        c.check("set: bad text refused", c.cmd("layout set H(500:reg").get("ok") is False)
        c.check("set: leaving out the emulator refused", c.cmd("layout set V(500:reg,500:src)").get("ok") is False)
        c.check("hide: the emulator refused", c.cmd("layout hide emu").get("ok") is False)
        c.check("show: unknown id refused", c.cmd("layout show nosuchpanel").get("ok") is False)
        c.check("layout: unknown action refused", c.cmd("layout sideways").get("ok") is False)
        c.check("layout: unchanged by refusals", c.ok("layout again", "layout").get("layout") == text)

        r = c.ok("console layout", "console layout")
        c.check("console layout prints it", any(text in line for line in r.get("output", [])), str(r.get("output")))

        r = c.ok("layout reset", "layout reset")
        c.check("reset: the default layout", r.get("layout") == default, r.get("layout"))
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
              ("smoke baseline", lambda: test_smoke(c, work)),
              ("window layout", lambda: test_layout(c, work))]
    if opts.kickstarts:
        groups.append(("Amiga source level", lambda: test_amiga_source(c, work, opts.kickstarts, opts.kickstart_file)))
        groups.append(("Amiga exact frames and replay", lambda: test_amiga_exact(c, work, opts.kickstarts, opts.kickstart_file)))
        groups.append(("Amiga frame statistics", lambda: test_amiga_stats(c, work, opts.kickstarts, opts.kickstart_file)))
        groups.append(("Amiga NTSC and 60 Hz", lambda: test_amiga_video_standards(c, work, opts.kickstarts, opts.kickstart_file)))
        groups.append(("Amiga module watch", lambda: test_amiga_module_watch(c, work, opts.kickstarts, opts.kickstart_file)))
        groups.append(("Amiga audio", lambda: test_amiga_audio(c, work, opts.kickstarts, opts.kickstart_file)))
        groups.append(("Amiga blit lists and phases", lambda: test_amiga_blits(c, work, opts.kickstarts, opts.kickstart_file)))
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

#!/usr/bin/env python3
# Copyright © 2026 Mark Green. GNU General Public License version 2; see COPYING.
"""MCP server for e9k-debugger (Amiga / Neo Geo / Mega Drive 68k debugger with built-in emulators).

Exposes the debugger's remote-control port as MCP tools: launch a game, run frames, take
screenshots (returned as images), click/press keys, read/write memory, registers,
disassembly, breakpoints, save states, and any debugger console command.

Standard library only. Speaks MCP over stdio (newline-delimited JSON-RPC 2.0).
Register with:  claude mcp add --scope user e9k -- python <path>/tools/e9k_mcp.py

Environment:
  E9K_REMOTE_PORT  default port (9000)
  E9K_SYSTEM_DIR   default BIOS/Kickstart folder for e9k_launch
"""

import base64
import json
import os
import sys
import time
import traceback

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import e9k_remote  # noqa: E402

SERVER_INFO = {"name": "e9k", "version": "1.0.0"}
SUPPORTED_PROTOCOLS = ["2025-06-18", "2025-03-26", "2024-11-05"]

PORT_PROP = {"type": "integer", "description": "Remote-control port (default 9000)."}
ADDR_DESC = ("Address: decimal, 0x hex, $ hex, or a symbol of a located module "
             "(Name, Name+0x10, module:Name - see e9k_module).")


def _tool(name, description, properties=None, required=None):
    props = dict(properties or {})
    props["port"] = PORT_PROP
    return {"name": name, "description": description,
            "inputSchema": {"type": "object", "properties": props, "required": required or []}}


TOOLS = [
    _tool("e9k_launch",
          "Start e9k-debugger with a game and wait until it is ready. Runs in the background with "
          "its own settings file (the user's e9k config is untouched) and, for Amiga, from copies of "
          "the floppy images named in the .uae config. Hard drives (folders, HDFs) run in place and "
          "are listed in live_hard_drives: tell the user if the game may write to them. Amiga: pass uae (a .uae config naming "
          "puae_kickstart and floppy0/floppy1) and optionally hunk; Neo Geo: rom (+ elf, source_dir); "
          "Mega Drive: rom. Emulation starts running; use e9k_run to control it.",
          {"system": {"type": "string", "enum": ["amiga", "neogeo", "megadrive"]},
           "uae": {"type": "string", "description": "Amiga .uae config path."},
           "rom": {"type": "string", "description": "ROM path (Neo Geo .neo/.zip, Mega Drive .bin/.md)."},
           "hunk": {"type": "string", "description": "Amiga hunk executable with debug info (optional)."},
           "elf": {"type": "string", "description": "ELF with DWARF info for source debugging (optional)."},
           "source_dir": {"type": "string", "description": "Source folder for source-level debugging."},
           "toolchain_prefix": {"type": "string", "description": "Toolchain for debug info lookups: e9k's own tools for vasm hunks are .\\system\\v-hunk- (./system/v-hunk- off Windows); gcc builds e.g. m68k-amigaos-, m68k-elf-, m68k-neogeo-elf- (on PATH)."},
           "system_dir": {"type": "string", "description": "BIOS/Kickstart folder (default $E9K_SYSTEM_DIR)."},
           "headless": {"type": "boolean", "description": "Hide the window (default false)."},
           "extra_args": {"type": "array", "items": {"type": "string"},
                          "description": "More e9k-debugger command-line arguments, e.g. [\"--warp\"]."},
           "modules": {"type": "array", "items": {"type": "string"},
                       "description": "Amiga symbol modules to watch for: \"name=program-file[,mapfile]\" each (hunk exe or raw binary; map: vlink -M or OFFSET NAME lines). Each is found in RAM once loaded and again if it moves, so profiles, reports, breakpoints and replies use its symbol names."},
           "shared_config": {"type": "boolean", "description": "Use the user's real e9k settings file (default false)."},
           "original_disks": {"type": "boolean", "description": "Run from the original disk images, not copies (default false)."},
           "copy_hdfs": {"type": "boolean", "description": "Also copy HDF hard drive images (default false). "
                         "Hard drive folders are never copied: the result lists them in live_hard_drives."},
           "history": {"type": "boolean", "description": "Keep the rolling state history on, for e9k_time_travel "
                         "(default true). Costs memory (see history_mb) and speed (an AGA game can drop to half of real time); false for the fastest runs."},
           "history_mb": {"type": "integer", "description": "History size in MB (default 1024: about 70 seconds of "
                           "every Amiga frame, much longer on the Mega Drive / Neo Geo; older frames are thinned)."},
           "audio": {"type": "boolean", "description": "Play sound, for a person playing in the window (default false: runs are silent)."}},
          ["system"]),
    _tool("e9k_stop", "Quit the debugger (kills it if it does not exit)."),
    _tool("e9k_status", "Current state: whether a game is loaded, paused, frame number, PC, ROM/config, screen size."),
    _tool("e9k_screenshot",
          "Capture the current emulated frame and return it as an image. Run frames first if "
          "emulation is paused and you expect the picture to have changed.",
          {"path": {"type": "string", "description": "Also keep the PNG at this path (optional)."}}),
    _tool("e9k_run",
          "Control emulation. action=frames runs N frames then pauses (stops early at a breakpoint: "
          "reason 'break'). action=wait blocks until emulation pauses (after a breakpoint, step or "
          "continue). pause/resume as named. Replies include console output printed meanwhile.",
          {"action": {"type": "string", "enum": ["frames", "wait", "pause", "resume"]},
           "frames": {"type": "integer", "description": "For action=frames (50 = 1 second on a PAL Amiga, 60 on NTSC)."},
           "timeout_ms": {"type": "integer", "description": "For frames/wait (default 60000/10000)."}},
          ["action"]),
    _tool("e9k_input",
          "Send input to the game. type=click (mouse button for N frames), mouse_move (relative "
          "dx/dy), mouse_button (hold/release), key (a-z 0-9 f1-f12 space return escape tab "
          "backspace del help up down left right kp0-kp9 kpenter lshift rshift ctrl lalt ralt "
          "lamiga ramiga), joypad (RetroPad: up down left right a b x y l r start select). "
          "click/key/joypad hold for `frames` then release, resuming emulation if paused.",
          {"type": {"type": "string", "enum": ["click", "mouse_move", "mouse_button", "key", "joypad"]},
           "button": {"type": "string", "description": "Mouse: left/right/middle. Joypad: RetroPad name."},
           "key": {"type": "string", "description": "Key name for type=key."},
           "frames": {"type": "integer", "description": "How long to hold (click 3, key 3, joypad 6 by default)."},
           "dx": {"type": "integer"}, "dy": {"type": "integer"},
           "pressed": {"type": "boolean", "description": "For mouse_button: true = hold, false = release."},
           "joypad_port": {"type": "integer", "description": "Joypad port (default 0)."}},
          ["type"]),
    _tool("e9k_read",
          "Read memory and return a hex dump (16 bytes a row, with ASCII).",
          {"addr": {"type": "string", "description": ADDR_DESC},
           "length": {"type": "integer", "description": "Bytes, 1..65536 (default 64)."}},
          ["addr"]),
    _tool("e9k_write",
          "Write bytes to memory.",
          {"addr": {"type": "string", "description": ADDR_DESC},
           "hex": {"type": "string", "description": "Bytes as hex digits, e.g. 0000002A."}},
          ["addr", "hex"]),
    _tool("e9k_regs", "CPU registers for every processor (68000, and Z80 where present)."),
    _tool("e9k_disasm",
          "Disassemble instructions (from the current PC if addr is omitted). On the Amiga, lines that use a "
          "custom chip or CIA register end with '; NAME' and what a write does (COLOR00 = red ($F00), "
          "DMACON: set SPREN), and library calls with the library and function (exec AllocMem(byteSize/d0, "
          "requirements/d1); 'exec?' when the base register's library is not known).",
          {"addr": {"type": "string", "description": ADDR_DESC},
           "count": {"type": "integer", "description": "Instructions, default 16."}}),
    _tool("e9k_breakpoint",
          "Manage breakpoints. add takes an address, symbol or file:line (symbols need debug info). "
          "After adding, resume with e9k_run action=resume and then action=wait.",
          {"action": {"type": "string", "enum": ["add", "remove", "list", "clear"]},
           "location": {"type": "string", "description": "For add/remove: address (or symbol/file:line for add)."}},
          ["action"]),
    _tool("e9k_module",
          "Symbols for code that loads at different addresses (Amiga hunk executables, raw binaries). "
          "action=load reads a program file (hunk exe or raw binary; its HUNK_SYMBOL labels if any) plus "
          "an optional map file (lines 'OFFSET NAME', offsets from the start of the code), then searches "
          "RAM for the code. If the program isn't in memory yet (still loading, packed on disk), run "
          "frames and use action=locate later. Once located, symbol names work in e9k_breakpoint, "
          "e9k_read, e9k_disasm, e9k_write, and replies show pc_sym. action=base sets an address by hand; "
          "syms lists symbols with current addresses; where names an address. "
          "action=watch is load that keeps finding it: now if it is in memory, else every 100 frames, and again when it "
          "moves (best for programs loaded from disk later; e9k_launch modules does the same from the start). "
          "action=range names an address range with no file, e.g. a buffer holding an arcade ROM copy: start is an "
          "address, a symbol or [symbol] (the pointer stored there, followed as it changes), length and offset in hex; "
          "addresses in it show as name+$offset (or by its map's symbols) in profiles and reports. Map files: vlink -M "
          "output (sections = hunks; UTF-16 files are fine) or 'OFFSET NAME' lines.",
          {"action": {"type": "string", "enum": ["load", "watch", "range", "locate", "base", "list", "unload", "syms", "where"]},
           "name": {"type": "string", "description": "Module name, e.g. game."},
           "file": {"type": "string", "description": "For load: program file (hunk exe or raw binary)."},
           "map": {"type": "string", "description": "For load: optional symbol map file."},
           "addr": {"type": "string", "description": "For base: load address. For where: address or symbol."},
           "hunk": {"type": "integer", "description": "For base: hunk number (default 0)."},
           "length": {"type": "string", "description": "For range: its length (hex)."},
           "offset": {"type": "string", "description": "For range: what its first byte is called (hex, default 0)."},
           "start": {"type": "string", "description": "For locate: optional search start address. For range: its start (address, symbol or [symbol])."},
           "end": {"type": "string", "description": "For locate: optional search end address."},
           "filter": {"type": "string", "description": "For syms: substring to match (default all)."},
           "limit": {"type": "integer", "description": "For syms: maximum results (default 200)."}},
          ["action"]),
    _tool("e9k_regression",
          "Prove a code change didn't change anything else, with e9k's smoke tester. action=record "
          "launches the game recording a baseline into `baseline` (every frame as PNG, the inputs and the "
          "audio); drive it with e9k_run/e9k_input, then action=finish. After changing and rebuilding the "
          "game, action=compare replays the recorded inputs against the new build (about 10x speed, "
          "headless) and reports PASSED, or the first frame that differs with both images (baseline, then "
          "this build), or an audio difference. Takes the same game arguments as e9k_launch.",
          {"action": {"type": "string", "enum": ["record", "finish", "compare"]},
           "baseline": {"type": "string", "description": "Folder for the baseline (created by record)."},
           "system": {"type": "string", "enum": ["amiga", "neogeo", "megadrive"]},
           "uae": {"type": "string"}, "rom": {"type": "string"}, "hunk": {"type": "string"},
           "elf": {"type": "string"}, "source_dir": {"type": "string"}, "toolchain_prefix": {"type": "string"},
           "system_dir": {"type": "string", "description": "BIOS/Kickstart folder (default $E9K_SYSTEM_DIR)."},
           "extra_args": {"type": "array", "items": {"type": "string"}},
           "headless": {"type": "boolean", "description": "For record: no window (default false)."},
           "no_audio": {"type": "boolean", "description": "For compare: check frames only."},
           "timeout_s": {"type": "number", "description": "For compare: give up after this long (default 600)."},
           "copy_hdfs": {"type": "boolean"}},
          ["action"]),
    _tool("e9k_run_until",
          "Resume the program and stop when something happens, saying what: a CPU exception (bus/address "
          "error, illegal instruction, divide by zero, CHK, TRAPV, privilege violation, line-A/F, format "
          "error; caught by default, with the faulting PC, its source line and the accessed address, plus "
          "the call stack and registers), a breakpoint or watchpoint, reaching `at` (address, symbol or "
          "file:line), the program printing `text` to e9k's debug console, `frames` frames passing, or the "
          "timeout. The answer to 'run it until it crashes / until X and tell me why it stopped'. "
          "Note: the Mega Drive core does not emulate address errors; Kickstart's own privilege violations "
          "(Supervisor()) are passed over.",
          {"at": {"type": "string", "description": "Stop when execution reaches this address, symbol or file:line."},
           "text": {"type": "string", "description": "Stop when the program prints a line containing this (debug console)."},
           "frames": {"type": "integer", "description": "Stop after this many frames."},
           "rewind": {"type": "integer", "description": "First go back this many frames (needs history), then run "
                       "on: recorded inputs replay, so a crash can be re-run with new breakpoints or watchpoints set."},
           "timeout_ms": {"type": "integer", "description": "Give up after this long (default 60000)."},
           "catch_exceptions": {"type": "boolean", "description": "Stop on CPU exceptions (default true)."},
           "traps": {"type": "boolean", "description": "Also stop on TRAP #0-15 (default false)."},
           "vbr": {"type": "string", "description": "Vector base if the program moved it (68010+), default 0."}}),
    _tool("e9k_time_travel",
          "Go back in time. e9k keeps a rolling history of the machine state (on by default after e9k_launch). "
          "action=history: the recorded range (oldest/newest frame; exact_from = every frame is kept from there, "
          "older frames are thinned), capacity and seconds of exact history; history_on/history_off/history_clear. "
          "action=seek frame=N: pause and restore frame N (the nearest older one if thinned: exact=false). "
          "action=rewind frames=N: go N frames back from now. After a seek, reads/registers/screenshots show that "
          "moment; the frames after it stay, so you can seek forward again. Resuming (e9k_run, "
          "e9k_run_until) re-runs the program and replays the inputs sent through this interface, so it behaves as "
          "it did. Typical use: e9k_run_until stops at a crash; rewind 100 frames; set a watchpoint or breakpoint "
          "(e9k_console / e9k_breakpoint); e9k_run_until again to see what caused it.",
          {"action": {"type": "string", "enum": ["history", "history_on", "history_off", "history_clear", "seek", "rewind"]},
           "frame": {"type": "integer", "description": "seek: the frame number."},
           "frames": {"type": "integer", "description": "rewind: how many frames back."}},
          ["action"]),
    _tool("e9k_stats",
          "Find slowdown. Per-frame statistics: Amiga DMA load by owner (CPU, copper, blitter, bitplane, sprite, "
          "audio, disk) and the game's own frame rate (a 'game frame' ends when the display buffer changes). "
          "action=on starts collecting (switches on the core's DMA recorder: a third to half slower), then run frames; "
          "status gives game_fps, the Amiga video timing (video: PAL/NTSC, fps, lines per frame; blits, waterfall and calls convert lines and cycles to ms with it, so NTSC machines and PAL machines switched to 60 Hz read right) and how many game frames took from 2 video frames up to a second (longer is a pause); slow lists the longest game frames "
          "with their DMA mix (an unchanged picture is not a new frame, so measure while it moves; idle bus = CPU work in fast RAM or a wait, e9k_profile tells which); "
          "pause stops recording (keeps what was recorded, full speed again); record starts a fresh recording (clears the stats and the time-travel history, so both cover only what follows: start it when the part to test begins); "
          "episodes lists the slowdowns (stretches slower than usual, newest last) each against the frames around it: bus busier "
          "(DMA starves the CPU) or not (more CPU work), the owners and register writes that changed, and game debug-text markers; "
          "profile replays episode `number` (and the normal frames before it) from the time-travel history with the profiler on and returns its busiest functions with pct, base_pct and change (sort by change: what grew is usually the cause); "
          "blits replays a few frames and lists every blit started in them: who started it (pc, symbol, or copper), WxH words, channels, minterm, BLTCON0/1, masks, pointers, modulos, start and end raster position and the blitter DMA cycles it really used, grouped by who started them, plus repeat_of (the same D/size/BLTCON blit twice for one picture) and the buffer-swap lines; "
          "give number (episode: its slowest game frame), or from (the game frame shown at or after it) and optionally to (exact video frames, at most 50); count caps the blits listed (default 200); "
          "waterfall (same number/from/to) cuts the longest pass of the game loop in those frames into phases at phase markers: lines, ms, blits/words/blit DMA cycles and interrupts per phase, which phase crossed the vertical blank, and lines_over_one_frame (start names the marker a pass begins at); "
          "calls (same number/from/to) replays that game frame with the core's call log on and gives the time in each routine: incl_ms (with what it called), self_ms, calls, pct of the frame, entry address, plus the call tree (nodes over 0.5%); diff=true also replays a normal game frame near the episode and adds normal_ms/change_ms per routine (sort by change_ms: what grew made it slow); interrupts are their own entries, returns are matched by stack pointer; names come from symbol modules (e9k_module watch); "
          "markers are CPU writes of an id to $DFF1FE (move.w #id,$dff1fe in the game: a no-op register) and PCs added with phases (add = symbol/file:line/address, name = a label; remove = name or address; id + name labels a $DFF1FE id; clear); "
          "export writes every frame to a CSV file (path); report writes the whole log as path.html (summary, chart, each episode "
          "ranked by frames lost with its bus table, blits, interrupts, swap line, a picture of its slowest frame and a profile) "
          "and path.json (shots/profile: how many of the worst episodes get a picture / a profile, default 10 / 5); "
          "compare takes two report .json files (before, after) and says what got better or worse; markers lists the game's debug-text lines noted while recording "
          "(prefix keeps only lines starting with it; 'all' takes every line again); "
          "frames from/to gives the raw per-frame records; keep sets how many frames are kept (clears them; status shows keep_frames/keep_bytes, 112 bytes a frame). Seek there with e9k_time_travel to inspect the chipset "
          "(e9k_chipset) at that moment.",
          {"action": {"type": "string", "enum": ["on", "off", "clear", "pause", "record", "status", "slow", "frames", "keep",
                                                 "episodes", "profile", "blits", "waterfall", "calls", "phases", "export", "markers", "report", "compare"]},
           "before": {"type": "string", "description": "compare: the earlier report .json."},
           "add": {"type": "string", "description": "phases: a PC marker location (symbol, file:line or address)."},
           "remove": {"type": "string", "description": "phases: remove the PC marker with this name or address."},
           "name": {"type": "string", "description": "phases: a name for the PC marker being added, or for marker id `id`."},
           "id": {"type": "integer", "description": "phases: a $DFF1FE marker id to name."},
           "clear": {"type": "boolean", "description": "phases: forget all PC markers and names."},
           "start": {"type": "string", "description": "waterfall: the marker each loop pass starts at (name or id)."},
           "diff": {"type": "boolean", "description": "calls: also replay a normal game frame and give each routine's change."},
           "after": {"type": "string", "description": "compare: the later report .json."},
           "shots": {"type": "integer", "description": "report: pictures of this many of the worst episodes (default 10)."},
           "number": {"type": "integer", "description": "profile, blits: the episode number (from episodes). report: how many of the worst episodes to profile (default 5)."},
           "path": {"type": "string", "description": "export: the CSV file to write."},
           "prefix": {"type": "string", "description": "markers: only note debug-text lines starting with this ('all': every line)."},
           "frames": {"type": "integer", "description": "keep: frames to keep (default 32768: about 11 minutes PAL, 9 NTSC)."},
           "count": {"type": "integer", "description": "slow: how many (default 10). blits: most blits listed (default 200). calls: most routines listed (default 60)."},
           "from": {"type": "integer", "description": "frames, blits: first frame."},
           "to": {"type": "integer", "description": "frames: last frame (at most 2000 frames). blits: last frame (at most 50)."}},
          ["action"]),
    _tool("e9k_source",
          "Source-level view of the developer's program (needs a debug build: --elf with DWARF for Neo Geo / "
          "Mega Drive, --hunk with line debug for Amiga, plus source_dir and toolchain_prefix at launch). "
          "action=show: the source around the PC, an address, a symbol or file:line, with file, line and "
          "function. action=stack: the call stack, each frame with function, file, line and source text. "
          "action=eval: evaluate a C expression (globals, locals in scope, struct members, pointers). "
          "Paused replies from other tools also carry src_file/src_line/src_func/src_text.",
          {"action": {"type": "string", "enum": ["show", "stack", "eval"]},
           "where": {"type": "string", "description": "For show: address, symbol or file:line (default the PC)."},
           "context": {"type": "integer", "description": "For show: lines either side (default 8)."},
           "expr": {"type": "string", "description": "For eval: the expression."},
           "max": {"type": "integer", "description": "For stack: maximum frames (default 32)."}},
          ["action"]),
    _tool("e9k_step",
          "Step the program and return where it stopped (PC, file, line, function, source text). "
          "kind=step: next source line, into calls; next: next line, over calls; finish: out of the "
          "current function; stepi: one instruction. count repeats it. Set breakpoints by file:line with "
          "e9k_breakpoint, then e9k_run action=resume and action=wait.",
          {"kind": {"type": "string", "enum": ["step", "next", "finish", "stepi"]},
           "count": {"type": "integer", "description": "Repeat this many times (default 1, max 100)."},
           "timeout_ms": {"type": "integer", "description": "Per step (default 5000)."}},
          ["kind"]),
    _tool("e9k_trace",
          "Run many steps in one call and get them back as a compact log: each step's PC, frame, "
          "source line (or instruction) and the registers it changed. Far faster than repeated "
          "e9k_step. mode=line (default with debug info: code without source runs through), instr, "
          "or over (calls run through). Stops early at a breakpoint/watchpoint or at `until` "
          "(address, symbol or file:line). After e9k_time_travel seek, it walks the recorded run "
          "with the recorded inputs replaying.",
          {"n": {"type": "integer", "description": "Steps (default 20, max 10000)."},
           "mode": {"type": "string", "enum": ["line", "instr", "over"]},
           "until": {"type": "string", "description": "Stop when the PC reaches this place."},
           "timeout_ms": {"type": "integer", "description": "For the whole trace (default 10000)."}},
          []),
    _tool("e9k_profile",
          "Sampling profiler: where the CPU spends its time, named by located module symbols "
          "(see e9k_module). action=run profiles the next `frames` frames and returns the report "
          "(it resets, starts, runs, stops). start/stop/reset/report control it by hand. report "
          "groups samples by function (default; Name.local folded into Name), label, or pc, and "
          "`skip` folds labels with a prefix (e.g. 'L_' for auto-generated ones) into the nearest "
          "named routine. Percentages are of CPU cycles (or samples if the core gives no cycles).",
          {"action": {"type": "string", "enum": ["run", "start", "stop", "reset", "report", "status"]},
           "frames": {"type": "integer", "description": "For run: frames to profile (default 250: 5 s PAL, 4.2 s NTSC)."},
           "top": {"type": "integer", "description": "Entries to return (default 25)."},
           "group": {"type": "string", "enum": ["function", "label", "pc"]},
           "skip": {"type": "string", "description": "Fold symbols starting with this prefix into the nearest other one, e.g. L_."},
           "by_samples": {"type": "boolean", "description": "Sort by samples instead of cycles."}},
          ["action"]),
    _tool("e9k_chipset",
          "Amiga custom chips. action=registers: last value written to each custom register, and "
          "whether the copper or CPU wrote it (with source address/symbol); filter by names like "
          "'BPL,COLOR00,DMACON'. copper_list: decode the copper list in memory (default COP1LC). "
          "copper_frame: the copper instructions actually executed in a frame, with beam positions "
          "(records one frame: emulation advances 2 frames). write_log: every custom register write "
          "in a frame, with beam position and copper/CPU source (also advances 2 frames). "
          "checkpoints: checkpoint profiler segments (cycles and scanlines), action=checkpoints_reset clears them. "
          "audio: Paula over `frames` frames (default 50; emulation advances): per channel peak level, volume, period, "
          "rate in Hz, ProTracker note, DMA or CPU-fed, loops, sample address/symbol and length; output L/R peaks. "
          "audio_mute: mute or unmute `channel` (0-3), the same switch as the custom chip window's Audio boxes. "
          "sprites: every hardware sprite the last frame showed (runs 2 frames): channel, x/y, height, POS/CTL, "
          "width, attached, colours, and whether DMA, the copper or the CPU set its control words and data (with "
          "address/symbol), lines written by more than one source; a channel reused down the screen shows once per use. "
          "sprite_hide: hide (hidden=true, default) or show sprite `channel` (0-7) in the picture, or solo=true to show only "
          "it, or channel=-1 to show all; the same switch as the custom chip window's Sprite boxes and the SPRITES window. "
          "planes: the bitplanes as the last frame fetched them: BPLCON0-4 decoded (planes, resolution, HAM/EHB/dual "
          "playfield, scroll), modulos, DDF, DIW, and per plane its pointer (symbol), bytes a line, lines fetched and the "
          "lines where the pointer jumped (split screens). plane_hide: hide (hidden=true, default) or show bitplane "
          "`channel` (1-8), solo=true for only it, channel=-1 for all (the custom chip window's Bitplane boxes). "
          "blits: the blits whose results showed in the frame grouped by caller (blits, words, channels, minterm, area; "
          "turns the Blitter Visualiser on and runs 2 frames when it is off).",
          {"action": {"type": "string", "enum": ["registers", "copper_list", "copper_frame", "write_log",
                                                  "checkpoints", "checkpoints_reset", "audio", "audio_mute",
                                                  "sprites", "sprite_hide", "planes", "plane_hide", "blits"]},
           "frames": {"type": "integer", "description": "For audio: frames to gather over (default 50)."},
           "channel": {"type": "integer", "description": "For audio_mute: Paula channel 0-3. For sprite_hide: 0-7, -1 all. "
                                                         "For plane_hide: bitplane 1-8, -1 all."},
           "hidden": {"type": "boolean", "description": "For sprite_hide: true hides, false shows (default true)."},
           "solo": {"type": "boolean", "description": "For sprite_hide: show only this channel."},
           "muted": {"type": "boolean", "description": "For audio_mute: true mutes, false unmutes (default true)."},
           "filter": {"type": "string", "description": "Register names, comma-separated substrings (e.g. BPL,COLOR)."},
           "source": {"type": "string", "enum": ["copper", "cpu"], "description": "For write_log: only one source."},
           "addr": {"type": "string", "description": "For copper_list: list address (default COP1LC). " + ADDR_DESC},
           "max": {"type": "integer", "description": "Maximum entries (default 256 list, 512 frame, 500 log)."},
           "all": {"type": "boolean", "description": "For registers: include never-written registers."}},
          ["action"]),
    _tool("e9k_state",
          "Save or load the full emulator state to a file.",
          {"action": {"type": "string", "enum": ["save", "load"]},
           "path": {"type": "string"}},
          ["action", "path"]),
    _tool("e9k_video",
          "Export recorded frames (the time-travel history) as a video: they are replayed exactly with their "
          "sound and written to `path`, whose type picks the output: .mp4 .mkv .mov .webm .gif (need ffmpeg), "
          ".wav (sound only), or a folder (frame_000000.png... + audio.wav). action=export with from/to "
          "(or loop=true: the stats chart's loop range); action=status (default) says which ffmpeg is used. "
          "e9k goes back to the frame it was on afterwards, paused. action=record_start records live from now on: "
          "every emulated frame with its sound until record_stop (paused: nothing; path optional: videos/"
          "<game>-<date>-<time>.mp4 beside the saves folder); record_status says how far it is (frames, held = "
          "pictures the encoder was too slow for, shown again). Run frames between start and stop. export waits until "
          "the file is written; wait=false starts it as a job instead (the GUI shows a progress window; nothing else "
          "may run the machine meanwhile): export_status follows it (done/total, eta, and the last export's outcome), "
          "export_cancel stops it (nothing kept, back to the frame it was on).",
          {"action": {"type": "string", "enum": ["status", "export", "export_status", "export_cancel", "record_start",
                                                 "record_stop", "record_status"]},
           "wait": {"type": "boolean", "description": "export: wait for the file (default true); false: start a job."},
           "from": {"type": "integer", "description": "export: first frame."},
           "to": {"type": "integer", "description": "export: last frame (at most 30000 frames)."},
           "loop": {"type": "boolean", "description": "export: use the stats chart's loop range instead of from/to."},
           "path": {"type": "string", "description": "export/record_start: the file or folder to write."},
           "scale": {"type": "integer", "description": "export/record_start: enlarge video pixels 1-8 (default: the smallest giving 540 lines or more)."},
           "ffmpeg": {"type": "string", "description": "status: use this ffmpeg ('auto': look again)."}}),
    _tool("e9k_layout",
          "The debugger window's layout (its dock of panels). action=get (default) returns the layout text and every "
          "panel: id, title, where (docked, floating, hidden, window, closed), fixed, tool. show/hide/float/dock take a "
          "panel id (reg, src, con, emu, stk, mem, brk, hot, chk, trn, or w_<title> for a tool window such as "
          "w_frame_statistics; dock puts a window in the last tab group, float undocks it); set takes a layout text "
          "(grammar in e9ui/e9ui_dock.h); reset restores the default. Saved per system in the run's settings file.",
          {"action": {"type": "string", "enum": ["get", "show", "hide", "float", "dock", "set", "reset"]},
           "id": {"type": "string", "description": "Panel id for show/hide/float/dock."},
           "text": {"type": "string", "description": "Layout text for set (no spaces)."}}),
    _tool("e9k_system",
          "The Amiga as a system, like a task manager. part=all (default) | machine (model, CPU, chipset, Kickstart with "
          "checksum, RAM sizes, VBR/USP/SSP, INTENA/DMACON, the core's memory map) | memory (exec's memory regions: range, "
          "MEMF attributes, free, largest chunk) | tasks (name, CLI command, state, priority, stack range and SP, signals, "
          "program segments) | libs (libraries, devices, resources with versions) | interrupts (CPU vectors at VBR, exec's "
          "servers) | owners (what uses memory in [start, end): free chunks, task stacks and code, libraries, bitplanes, "
          "copper and sprite lists, audio samples, disk DMA, the last blit, interrupt handlers, located modules). Every "
          "reply says whether the OS still runs (os: running, forbid, disabled, vectors = the game's own interrupt "
          "vectors, gone) and taken_over (frame, PC, why); once a game has taken over, exec is shown as it last was "
          "(from_snapshot). action=track/break with on=true|false follows the OS from now on / pauses the moment it stops "
          "running (turn track on right after launch to catch a game's takeover); action=reset forgets it.",
          {"part": {"type": "string", "enum": ["all", "machine", "memory", "tasks", "libs", "interrupts", "owners"]},
           "action": {"type": "string", "enum": ["get", "track", "break", "reset"]},
           "on": {"type": "boolean"},
           "start": {"type": "string", "description": "owners: first address (default 0)."},
           "end": {"type": "string", "description": "owners: end address (default all)."}}),
    _tool("e9k_console",
          "Run a debugger console command and return its output. Commands: break, step, next, "
          "finish, stepi, continue, print <expr>, watch, protect, write, symbols, base, train, "
          "diff, loop, help.",
          {"command": {"type": "string"}},
          ["command"]),
    _tool("e9k_log", "Debugger console output since the last e9k_log call (including the game's debug-port output)."),
    _tool("e9k_command",
          "Send a raw remote-control protocol line (see e9k-debugger/docs/remote-control.md) and "
          "return the JSON reply. For anything the other tools don't cover.",
          {"line": {"type": "string"}},
          ["line"]),
]


# --------------------------------------------------------------------------
# Tool implementations
# --------------------------------------------------------------------------

def _q(value):
    return e9k_remote.quote_arg(str(value))


def _cmd(line, port, timeout=120.0):
    reply = e9k_remote.command(line, port=port, timeout=timeout)
    if not reply.get("ok", False):
        raise ToolError(reply.get("error", "command failed"))
    return reply


class ToolError(Exception):
    pass


def _text(obj):
    if isinstance(obj, str):
        return [{"type": "text", "text": obj}]
    return [{"type": "text", "text": json.dumps(obj, indent=1)}]


def _hexdump(addr, data):
    rows = []
    for off in range(0, len(data), 16):
        chunk = data[off:off + 16]
        hexpart = " ".join(f"{b:02X}" for b in chunk)
        asc = "".join(chr(b) if 32 <= b < 127 else "." for b in chunk)
        rows.append(f"{addr + off:08X}  {hexpart:<47}  {asc}")
    return "\n".join(rows)


def _parse_addr(text):
    text = str(text).strip()
    if text.startswith("$"):
        return int(text[1:], 16)
    return int(text, 0)


def _game_args(a):
    """Debugger arguments for the game described by launch-style tool arguments."""
    if not a.get("system"):
        raise ToolError("system is required (amiga, neogeo or megadrive)")
    args = ["--" + a["system"]]
    for key, flag in (("uae", "--uae"), ("rom", "--rom"), ("hunk", "--hunk"),
                      ("elf", "--elf"), ("source_dir", "--source-dir"),
                      ("toolchain_prefix", "--toolchain-prefix")):
        if a.get(key):
            args += [flag, a[key]]
    for spec in a.get("modules") or []:
        args += ["--module", spec]
    return args + list(a.get("extra_args") or [])


def t_launch(a, port):
    args = _game_args(a)
    info = e9k_remote.launch(args, port=port,
                             isolate_config=not a.get("shared_config", False),
                             isolate_disks=not a.get("original_disks", False),
                             system_dir=a.get("system_dir"),
                             headless=bool(a.get("headless", False)),
                             copy_hdfs=bool(a.get("copy_hdfs", False)),
                             history=a.get("history", True) is not False,
                             history_mb=int(a.get("history_mb") or 1024),
                             audio=bool(a.get("audio", False)))
    return _text(info)


def t_stop(a, port):
    return _text(e9k_remote.stop(port))


def t_status(a, port):
    return _text(_cmd("status", port))


def t_screenshot(a, port):
    path = a.get("path")
    keep = bool(path)
    if not path:
        shots = os.path.join(e9k_remote.SESSIONS_DIR, str(port), "shots")
        os.makedirs(shots, exist_ok=True)
        path = os.path.join(shots, f"shot_{int(time.time() * 1000)}.png")
    reply = _cmd(f"screenshot {_q(os.path.abspath(path))}", port)
    with open(path, "rb") as f:
        data = base64.b64encode(f.read()).decode("ascii")
    note = f"frame {reply.get('frame')}, {reply.get('width')}x{reply.get('height')}"
    note += f", saved to {path}" if keep else f" (temp file {path})"
    return [{"type": "image", "data": data, "mimeType": "image/png"}, {"type": "text", "text": note}]


def t_run(a, port):
    action = a["action"]
    if action == "frames":
        n = int(a.get("frames") or 1)
        timeout_ms = int(a.get("timeout_ms") or max(60000, n * 40))
        return _text(_cmd(f"frames {n} {timeout_ms}", port, timeout=timeout_ms / 1000 + 30))
    if action == "wait":
        timeout_ms = int(a.get("timeout_ms") or 10000)
        return _text(_cmd(f"wait {timeout_ms}", port, timeout=timeout_ms / 1000 + 30))
    if action in ("pause", "resume"):
        return _text(_cmd(action, port))
    raise ToolError(f"unknown action {action}")


def t_input(a, port):
    kind = a["type"]
    frames = a.get("frames")
    if kind == "click":
        line = f"click {a.get('button') or 'left'}" + (f" {int(frames)}" if frames else "")
    elif kind == "mouse_move":
        line = f"mouse move {int(a.get('dx', 0))} {int(a.get('dy', 0))}"
    elif kind == "mouse_button":
        line = f"mouse {a.get('button') or 'left'} {1 if a.get('pressed', True) else 0}"
    elif kind == "key":
        if not a.get("key"):
            raise ToolError("type=key needs key")
        line = f"key {a['key']}" + (f" {int(frames)}" if frames else "")
    elif kind == "joypad":
        if not a.get("button"):
            raise ToolError("type=joypad needs button")
        line = f"press {a['button']} {int(frames or 6)} {int(a.get('joypad_port') or 0)}"
    else:
        raise ToolError(f"unknown input type {kind}")
    return _text(_cmd(line, port))


def t_read(a, port):
    length = int(a.get("length") or 64)
    reply = _cmd(f"read {a['addr']} {length}", port)
    data = bytes.fromhex(reply["hex"])
    return _text(_hexdump(int(reply["addr"], 16), data))


def t_write(a, port):
    return _text(_cmd(f"write {a['addr']} {a['hex']}", port))


def t_regs(a, port):
    reply = _cmd("regs", port)
    lines = []
    for p in reply.get("processors", []):
        regs = p.get("regs", {})
        lines.append(f"{p.get('name')} ({p.get('role')}):")
        items = [f"{k}={v}" for k, v in regs.items()]
        for i in range(0, len(items), 6):
            lines.append("  " + "  ".join(items[i:i + 6]))
    return _text("\n".join(lines))


def t_disasm(a, port):
    addr = a.get("addr")
    if not addr:
        addr = _cmd("status", port).get("pc")
        if not addr:
            raise ToolError("no PC available; pass addr")
    count = int(a.get("count") or 16)
    reply = _cmd(f"disasm {addr} {count}", port)
    out = []
    for l in reply.get("lines", []):
        if l.get("label"):
            out.append(f"{l['label']}:")
        line = f"{l['addr']}  {l['text']}"
        if l.get("hw"):
            line += f"    ; {l['hw']}"
        elif l.get("lib"):
            line += f"    ; {l['lib']}"
        out.append(line)
    return _text("\n".join(out))


def t_breakpoint(a, port):
    action = a["action"]
    loc = a.get("location")
    if action == "add":
        if not loc:
            raise ToolError("add needs location")
        return _text(_cmd(f"console break {loc}", port))
    if action == "remove":
        if not loc:
            raise ToolError("remove needs location (an address)")
        return _text(_cmd(f"unbreak {loc}", port))
    if action == "clear":
        return _text(_cmd("unbreak all", port))
    return _text(_cmd("breakpoints", port))


def _console_text(reply):
    lines = list(reply.get("output", [])) + [f"error: {e}" for e in reply.get("errors", [])]
    return "\n".join(lines) if lines else json.dumps(reply)


def _module_cmd(line, port):
    reply = e9k_remote.command(line, port=port)
    if not reply.get("ok"):
        raise ToolError(_console_text(reply))
    return reply


def t_module(a, port):
    action = a["action"]
    name = a.get("name")
    if action in ("load", "watch", "range", "locate", "base", "unload") and not name:
        raise ToolError(f"action={action} needs name")
    if action == "load":
        if not a.get("file"):
            raise ToolError("load needs file")
        line = f"module load {name} {_q(os.path.abspath(a['file']))}"
        if a.get("map"):
            line += f" {_q(os.path.abspath(a['map']))}"
        reply = _module_cmd(line, port)
        return _text(_console_text(reply))
    if action == "watch":
        if not a.get("file"):
            raise ToolError("watch needs file")
        line = f"module watch {name} {_q(os.path.abspath(a['file']))}"
        if a.get("map"):
            line += f" {_q(os.path.abspath(a['map']))}"
        return _text(_console_text(_module_cmd(line, port)))
    if action == "range":
        if not a.get("start") or not a.get("length"):
            raise ToolError("range needs start and length")
        line = f"module range {name} {_q(a['start'])} {a['length']} {a.get('offset') or '0'}"
        if a.get("map"):
            line += f" {_q(os.path.abspath(a['map']))}"
        return _text(_console_text(_module_cmd(line, port)))
    if action == "locate":
        line = f"module locate {name}"
        if a.get("start") and a.get("end"):
            line += f" {a['start']} {a['end']}"
        reply = _module_cmd(line, port)
        return _text(_console_text(reply))
    if action == "base":
        if not a.get("addr"):
            raise ToolError("base needs addr")
        reply = _module_cmd(f"module base {name} {a['addr']} {int(a.get('hunk') or 0)}", port)
        return _text(_console_text(reply))
    if action == "unload":
        reply = _module_cmd(f"module unload {name}", port)
        return _text(_console_text(reply))
    if action == "syms":
        filt = a.get("filter") or "*"
        reply = _cmd(f"syms {_q(filt)} {int(a.get('limit') or 200)}", port)
        lines = [f"{s['addr']}  {s['module']}:{s['name']}" for s in reply.get("symbols", [])]
        if reply.get("truncated"):
            lines.append("(more: raise limit or narrow filter)")
        return _text("\n".join(lines) if lines else "no matching symbols in located modules")
    if action == "where":
        if not a.get("addr"):
            raise ToolError("where needs addr")
        return _text(_cmd(f"where {a['addr']}", port))
    return _text(_cmd("modules", port))


def _where_text(r):
    """One line describing where execution is, from a state reply."""
    parts = [r.get("pc", "?")]
    if r.get("src_file"):
        loc = f"{os.path.basename(r['src_file'].replace(chr(92), '/'))}:{r.get('src_line')}"
        if r.get("src_func"):
            loc = f"{r['src_func']} {loc}"
        parts.append(loc)
        if r.get("src_text") is not None:
            parts.append("| " + r["src_text"].strip())
    elif r.get("pc_sym"):
        parts.append(r["pc_sym"])
    return "  ".join(parts)


def _image(path):
    with open(path, "rb") as f:
        return {"type": "image", "data": base64.b64encode(f.read()).decode("ascii"), "mimeType": "image/png"}


def t_regression(a, port):
    action = a["action"]
    baseline = a.get("baseline")
    if action in ("record", "compare") and not baseline:
        raise ToolError("baseline (a folder path) is required")
    if action == "record":
        args = _game_args(a) + ["--make-smoke", os.path.abspath(baseline)]
        info = e9k_remote.launch(args, port=port, system_dir=a.get("system_dir"),
                                 headless=bool(a.get("headless", False)),
                                 copy_hdfs=bool(a.get("copy_hdfs", False)))
        msg = (f"recording a baseline into {os.path.abspath(baseline)} (every frame, inputs and audio).\n"
               "Drive the game now with e9k_run / e9k_input; everything from the boot onwards is recorded. "
               "Then call e9k_regression action=finish.")
        if info.get("hard_drive_note"):
            msg += "\nnote: " + info["hard_drive_note"]
        return _text(msg)
    if action == "finish":
        status = _cmd("smoke", port)
        if status.get("mode") != "record":
            raise ToolError("the running debugger is not recording a baseline (use action=record)")
        folder = status.get("folder", "")
        mark = _cmd("smoke mark", port)
        _cmd("frames 1", port)
        e9k_remote.stop(port)
        frames = len([n for n in os.listdir(folder) if n[:-4].isdigit() and n.endswith(".png")]) if os.path.isdir(folder) else 0
        return _text(f"baseline saved: {folder}\n{frames} frames up to frame {mark.get('marked_frame')}, with inputs and audio. "
                     "Compare a later build with e9k_regression action=compare.")
    if action == "compare":
        args = _game_args(a)
        kw = dict(system_dir=a.get("system_dir"), timeout=float(a.get("timeout_s") or 600),
                  copy_hdfs=bool(a.get("copy_hdfs", False)))
        r = e9k_remote.smoke_compare(args, baseline, no_audio=bool(a.get("no_audio", False)), **kw)
        notes = []
        if not r["passed"] and not r["mismatches"] and r.get("audio_mismatch_byte") is not None and not a.get("no_audio"):
            notes.append(f"the audio differs from byte {r['audio_mismatch_byte']}, which ends e9k's compare before the "
                         "screens; comparing again without audio to find the first differing frame")
            r2 = e9k_remote.smoke_compare(args, baseline, no_audio=True, **kw)
            r2["audio_mismatch_byte"] = r["audio_mismatch_byte"]
            r = r2
        if r.get("error"):
            raise ToolError(r["error"] + "\n" + "\n".join(r["messages"]))
        if r["passed"] and r.get("audio_mismatch_byte") is None:
            text = f"PASSED: every frame{' and the audio' if r['audio_checked'] else ''} matches the baseline {baseline}."
            return _text("\n".join(notes + [text]))
        out = notes + [f"FAILED against the baseline {baseline}."]
        if r.get("audio_mismatch_byte") is not None:
            out.append(f"audio differs from byte {r['audio_mismatch_byte']}.")
        content = []
        if r["mismatches"]:
            m = r["mismatches"][0]
            out.append(f"first differing frame: {m['frame']} (images: the baseline's, then this build's)")
            content = [_image(p) for p in (m["reference"], m["current"]) if os.path.isfile(p)]
        elif r.get("audio_mismatch_byte") is not None:
            out.append("the screens match; only the audio differs.")
        out += [l for l in r["messages"][-4:]]
        return [{"type": "text", "text": "\n".join(out)}] + content
    raise ToolError(f"unknown action {action}")


def t_stats(a, port):
    action = a["action"]
    if action == "status":
        return _text(_cmd("stats", port))
    if action in ("on", "off", "clear", "pause", "record"):
        return _text(_cmd("stats " + action, port))
    if action == "keep":
        if a.get("frames") is None:
            raise ToolError("keep needs frames")
        return _text(_cmd(f"stats keep {int(a['frames'])}", port))
    if action == "slow":
        return _text(_cmd(f"stats slow {int(a.get('count') or 10)}", port))
    if action == "episodes":
        return _text(_cmd(f"stats episodes {int(a.get('count') or 20)}", port))
    if action == "profile":
        if a.get("number") is None:
            raise ToolError("profile needs number (from episodes)")
        return _text(_cmd(f"stats profile {int(a['number'])}", port, timeout=600))
    if action == "phases":
        if a.get("clear"):
            line = "stats phases clear"
        elif a.get("add"):
            line = f"stats phases add {_q(a['add'])}" + (f" {_q(a['name'])}" if a.get("name") else "")
        elif a.get("remove"):
            line = f"stats phases del {_q(a['remove'])}"
        elif a.get("id") is not None:
            line = f"stats phases name {int(a['id'])}" + (f" {_q(a['name'])}" if a.get("name") else "")
        else:
            line = "stats phases"
        return _text(_cmd(line, port))
    if action == "calls":
        if a.get("number") is not None:
            spec = f"#{int(a['number'])}"
        elif a.get("from") is not None:
            spec = str(int(a["from"])) + (f"-{int(a['to'])}" if a.get("to") is not None else "")
        else:
            raise ToolError("calls needs number (an episode) or from (and to)")
        line = f"stats calls {spec} max={int(a.get('count') or 60)}" + (" diff" if a.get("diff") else "")
        return _text(_cmd(line, port, timeout=900))
    if action == "waterfall":
        if a.get("number") is not None:
            spec = f"#{int(a['number'])}"
        elif a.get("from") is not None:
            spec = str(int(a["from"])) + (f"-{int(a['to'])}" if a.get("to") is not None else "")
        else:
            raise ToolError("waterfall needs number (an episode) or from (and to)")
        line = f"stats waterfall {spec}" + (f" start={_q(a['start'])}" if a.get("start") else "")
        return _text(_cmd(line, port, timeout=600))
    if action == "blits":
        if a.get("number") is not None:
            spec = f"#{int(a['number'])}"
        elif a.get("from") is not None:
            spec = str(int(a["from"]))
            if a.get("to") is not None:
                spec += f"-{int(a['to'])}"
        else:
            raise ToolError("blits needs number (an episode) or from (and to)")
        line = f"stats blits {spec} max={int(a.get('count') or 200)}"
        return _text(_cmd(line, port, timeout=600))
    if action == "export":
        if not a.get("path"):
            raise ToolError("export needs path")
        return _text(_cmd(f"stats export {_q(a['path'])}", port))
    if action == "report":
        if not a.get("path"):
            raise ToolError("report needs path")
        line = f"stats report {_q(a['path'])}"
        if a.get("shots") is not None:
            line += f" shots={int(a['shots'])}"
        if a.get("number") is not None:
            line += f" profile={int(a['number'])}"
        return _text(_cmd(line, port, timeout=1800))
    if action == "compare":
        if not a.get("before") or not a.get("after"):
            raise ToolError("compare needs before and after (report .json files)")
        import e9k_stats_compare
        try:
            return _text(e9k_stats_compare.compare_files(a["before"], a["after"]))
        except (OSError, ValueError) as exc:
            raise ToolError(str(exc))
    if action == "markers":
        return _text(_cmd("stats markers" + (f" {_q(a['prefix'])}" if a.get("prefix") else ""), port))
    if a.get("from") is None:
        raise ToolError("frames needs from (and to)")
    frm = int(a["from"])
    to = int(a.get("to") if a.get("to") is not None else frm)
    return _text(_cmd(f"stats frames {frm} {to}", port))


def t_time_travel(a, port):
    action = a["action"]
    if action in ("history", "history_on", "history_off", "history_clear"):
        sub = {"history": "", "history_on": " on", "history_off": " off", "history_clear": " clear"}[action]
        return _text(_cmd("history" + sub, port))
    if action == "seek":
        if a.get("frame") is None:
            raise ToolError("seek needs frame")
        return _text(_cmd(f"seek {int(a['frame'])}", port))
    if a.get("frames") is None:
        raise ToolError("rewind needs frames")
    return _text(_cmd(f"rewind {int(a['frames'])}", port))


def t_run_until(a, port):
    line = "run"
    if a.get("at"):
        line += f" at {_q(a['at'])}"
    if a.get("text"):
        line += f" text {_q(a['text'])}"
    if a.get("frames"):
        line += f" frames={int(a['frames'])}"
    if a.get("rewind"):
        line += f" rewind={int(a['rewind'])}"
    timeout = int(a.get("timeout_ms") or 60000)
    line += f" timeout={timeout}"
    if a.get("catch_exceptions") is False:
        line += " nocatch"
    if a.get("traps"):
        line += " traps"
    if a.get("vbr"):
        line += f" vbr={a['vbr']}"
    reply = _cmd(line, port, timeout=timeout / 1000 + 60)
    stop = reply.get("stop") or reply.get("reason")
    out = []
    if reply.get("reason") == "text":
        out.append(f"stopped: the program printed {reply.get('text_line')!r}")
    elif reply.get("reason") in ("frames", "timeout"):
        out.append(f"stopped: {reply['reason']} after {reply.get('frames_run')} frames (nothing else happened)")
    elif stop == "exception":
        out.append(f"stopped: {reply.get('exception', 'exception').upper()} (vector {reply.get('vector')})")
        fault = reply.get("fault_pc", "?")
        if reply.get("fault_file"):
            where = f"{reply.get('fault_func', '')} {os.path.basename(reply['fault_file'].replace(chr(92), '/'))}:{reply.get('fault_line')}"
            fault += f"  {where.strip()}"
            if reply.get("fault_text") is not None:
                fault += f"  | {reply['fault_text'].strip()}"
        elif reply.get("fault_sym"):
            fault += f"  {reply['fault_sym']}"
        out.append(f"fault at {fault}")
        if reply.get("access_addr"):
            out.append(f"accessed address {reply['access_addr']}")
        if reply.get("note"):
            out.append(f"note: {reply['note']}")
        out.append(f"(now in the handler at {reply.get('handler')}, after {reply.get('frames_run')} frames)")
        try:
            out.append(t_source({"action": "stack", "max": 8}, port)[0]["text"])
            out.append(t_regs({}, port)[0]["text"])
        except (ToolError, e9k_remote.RemoteError):
            pass
    else:
        out.append(f"stopped: {stop} at {_where_text(reply)} after {reply.get('frames_run')} frames")
        if reply.get("watch"):
            out.append(reply["watch"])
    if reply.get("os_exceptions_passed"):
        out.append(f"({reply['os_exceptions_passed']} OS-internal exceptions passed over)")
    lines = [l for l in reply.get("output", []) if not l.startswith("remote:")]
    if lines:
        out.append("program/console output: " + " / ".join(lines[-8:]))
    return _text("\n".join(out))


def t_source(a, port):
    action = a["action"]
    if action == "eval":
        if not a.get("expr"):
            raise ToolError("eval needs expr")
        reply = e9k_remote.command(f"eval {a['expr']}", port=port)
        if not reply.get("ok"):
            raise ToolError(reply.get("error", "could not evaluate"))
        return _text(reply.get("value", ""))
    if action == "stack":
        reply = _cmd(f"stack {int(a.get('max') or 32)}", port)
        out = [f"call stack ({reply.get('depth')} frames):"]
        for f in reply.get("frames", []):
            loc = ""
            if f.get("file"):
                loc = f"{os.path.basename(f['file'].replace(chr(92), '/'))}:{f.get('line')}"
            name = f.get("func") or f.get("sym") or ""
            text = f"  | {f['text'].strip()}" if f.get("text") else ""
            out.append(f"#{f['level']} {f['addr']} {name} {loc}{text}".rstrip())
        return _text("\n".join(out))
    line = "source"
    if a.get("where"):
        line += f" {_q(a['where'])}"
    line += f" context={int(a.get('context') or 8)}"
    reply = _cmd(line, port)
    head = f"{reply.get('file')}:{reply.get('line')}"
    if reply.get("func"):
        head = f"{reply['func']} at {head}"
    if reply.get("addr"):
        head = f"{reply['addr']} {head}"
    out = [head]
    if reply.get("source_found") is False:
        out.append("(source file not found: pass source_dir at launch)")
    for l in reply.get("lines", []):
        out.append(f"{'=>' if l.get('current') else '  '} {l['n']:>5}  {l['text']}")
    return _text("\n".join(out))


def t_step(a, port):
    kind = a["kind"]
    count = max(1, min(int(a.get("count") or 1), 100))
    timeout = int(a.get("timeout_ms") or 5000)
    out = []
    reply = {}
    for i in range(count):
        reply = _cmd(f"{kind} {timeout}", port, timeout=timeout / 1000 + 30)
        if count > 1:
            out.append(f"{i + 1}: {_where_text(reply)}")
        if reply.get("reason") != "paused":
            out.append(f"stopped stepping: {reply.get('reason')}")
            break
    if count == 1:
        out.append(_where_text(reply))
    lines = reply.get("output", []) + [f"error: {e}" for e in reply.get("errors", [])]
    if lines:
        out.append("console: " + " / ".join(lines[-5:]))
    return _text("\n".join(out))


def t_trace(a, port):
    parts = ["trace", f"n={max(1, min(int(a.get('n') or 20), 10000))}"]
    if a.get("mode"):
        parts.append(f"mode={a['mode']}")
    if a.get("until"):
        parts.append(f"until={a['until']}")
    timeout = int(a.get("timeout_ms") or 10000)
    parts.append(f"timeout={timeout}")
    reply = _cmd(" ".join(parts), port, timeout=timeout / 1000 + 60)
    out = [f"trace: {reply.get('count', 0)} {reply.get('mode')} steps, {reply.get('frames_run', 0)} frames, "
           f"ended by {reply.get('reason')}" + (f" ({reply['stop']})" if reply.get("stop") not in (None, "paused") else "")]
    for st in reply.get("steps", []):
        where = st.get("src") or st.get("sym") or ""
        what = st.get("text", st.get("asm", "")).strip()
        regs = " ".join(f"{k}={v}" for k, v in (st.get("regs") or {}).items())
        out.append(f"f{st.get('frame')} {st.get('pc')} {where}  {what}" + (f"  | {regs}" if regs else ""))
    lines = reply.get("output", []) + [f"error: {e}" for e in reply.get("errors", [])]
    if lines:
        out.append("console: " + " / ".join(lines[-5:]))
    return _text("\n".join(out))


def _profile_report_text(reply):
    lines = [f"profile: {reply.get('total_samples', 0)} samples, {reply.get('total_cycles', 0)} cycles, "
             f"{reply.get('distinct_pcs', 0)} PCs in {reply.get('groups', 0)} groups (sorted by {reply.get('sorted_by')})"]
    for e in reply.get("entries", []):
        lines.append(f"{e['pct_cycles']:6.2f}% cycles {e['pct_samples']:6.2f}% samples  {e['name']}"
                     f"  (from {e['first_pc']}, {e['pcs']} PCs)")
    return "\n".join(lines)


def t_profile(a, port):
    action = a["action"]
    report_args = f"{int(a.get('top') or 25)} group={a.get('group') or 'function'}"
    if a.get("skip"):
        report_args += f" skip={a['skip']}"
    if a.get("by_samples"):
        report_args += " by=samples"
    if action == "run":
        frames = int(a.get("frames") or 250)
        _cmd("profile stop", port)
        _cmd("profile reset", port)
        _cmd("profile start", port)
        try:
            run = _cmd(f"frames {frames} {max(60000, frames * 40)}", port, timeout=frames * 0.04 + 60)
        finally:
            _cmd("profile stop", port)
        text = _profile_report_text(_cmd(f"profile report {report_args}", port))
        if run.get("reason") != "frames":
            text = f"(stopped early: {run.get('reason')} at {run.get('pc_sym') or run.get('pc')})\n" + text
        return _text(text)
    if action == "report":
        return _text(_profile_report_text(_cmd(f"profile report {report_args}", port)))
    return _text(_cmd(f"profile {action}", port))


def _registers_text(reply):
    out = []
    for r in reply.get("registers", []):
        src = f"  {r['source']} {r['source_addr']}" if r.get("source") else ""
        if r.get("source_sym"):
            src += f" ({r['source_sym']})"
        out.append(f"{r['name']:<10} {r['offset']} = {r['value']}{src}")
    return "\n".join(out) if out else "no matching registers"


def _copper_line(i, executed=False):
    head = f"{i['addr']}  {i['words']}  "
    if executed:
        head = f"{i['addr']}  v{i['at_vpos']:>3} h{i['at_hpos']:>3}  {i['words']}  "
    op = i.get("op")
    if op == "MOVE":
        return head + f"MOVE {i['value']} -> {i['reg']}"
    if op in ("WAIT", "SKIP"):
        extra = ""
        if i.get("vmask") or i.get("hmask"):
            extra += f" mask v{i.get('vmask', '7F')} h{i.get('hmask', 'FE')}"
        if i.get("blitter_wait"):
            extra += " (and blitter)"
        return head + f"{op} vpos {i['vpos']} hpos {i['hpos']}{extra}"
    return head + (op or "?")


def t_chipset(a, port):
    action = a["action"]
    filt = a.get("filter")
    if action == "registers":
        line = f"custom {_q(filt or '*')}" + (" all" if a.get("all") else "")
        return _text(_registers_text(_cmd(line, port)))
    if action == "copper_list":
        line = "copper list" + (f" {a['addr']}" if a.get("addr") else "") + f" max={int(a.get('max') or 256)}"
        reply = _cmd(line, port)
        head = f"copper list at {reply['addr']}" + (f" ({reply['source_sym']})" if reply.get("source_sym") else "")
        head += f": {reply['count']} instructions" + ("" if reply.get("ended") else " (no END within max)")
        return _text("\n".join([head] + [_copper_line(i) for i in reply.get("instructions", [])]))
    if action == "copper_frame":
        was_on = _cmd("copper debug", port).get("copper_debug")
        if not was_on:
            _cmd("copper debug on", port)
        try:
            _cmd("frames 2", port)
            line = f"copper frame max={int(a.get('max') or 512)}" + (f" {_q(filt)}" if filt else "")
            reply = _cmd(line, port)
        finally:
            if not was_on:
                _cmd("copper debug off", port)
        head = f"frame {reply.get('frame')}: {reply.get('recorded')} copper instructions executed, {reply.get('shown')} shown"
        return _text("\n".join([head] + [_copper_line(i, executed=True) for i in reply.get("instructions", [])]))
    if action == "write_log":
        _cmd("customlog on", port)
        try:
            _cmd("frames 2", port)
            line = "customlog" + (f" {_q(filt)}" if filt else "") + \
                   (f" source={a['source']}" if a.get("source") else "") + f" max={int(a.get('max') or 500)}"
            reply = _cmd(line, port)
        finally:
            _cmd("customlog off", port)
        out = [f"frame {reply.get('frame')}: {reply.get('writes')} custom register writes"
               f" ({reply.get('dropped')} dropped), {reply.get('shown')} shown"]
        for e in reply.get("entries", []):
            sym = f" ({e['source_sym']})" if e.get("source_sym") else ""
            out.append(f"v{e['vpos']:>3} h{e['hpos']:>3}  {e['reg']:<10} = {e['value']}  {e['source']} {e['source_addr']}{sym}")
        return _text("\n".join(out))
    if action == "checkpoints":
        reply = _cmd("checkpoints", port)
        cps = reply.get("checkpoints", [])
        if not cps:
            return _text("no checkpoints recorded (the game writes them to the debug checkpoint register)")
        out = ["idx name                      count   cycles avg/min/max            scanline avg/min/max"]
        for c in cps:
            out.append(f"{c['index']:>3} {c['name'][:24]:<24} {c['count']:>7}   {c['cycles_avg']}/{c['cycles_min']}/{c['cycles_max']}"
                       f"   {c['scanline_avg']}/{c['scanline_min']}/{c['scanline_max']}")
        return _text("\n".join(out))
    if action == "checkpoints_reset":
        return _text(_cmd("checkpoints reset", port))
    if action == "audio_mute":
        if a.get("channel") is None:
            raise ToolError("audio_mute needs channel (0-3)")
        muted = a.get("muted", True)
        return _text(_cmd(f"audio mute {int(a['channel'])} {'on' if muted else 'off'}", port))
    if action == "audio":
        frames = max(1, int(a.get("frames") or 50))
        _cmd("audio on", port)
        try:
            _cmd("frames 1", port)
            _cmd("audio", port)                       # start afresh
            _cmd(f"frames {frames}", port, timeout=max(60.0, frames / 10.0))
            reply = _cmd("audio", port)
        finally:
            _cmd("audio off", port)
        out = [f"{reply.get('frames')} frames, output peak L {reply.get('peak_l')} R {reply.get('peak_r')} (of 32767), "
               f"{reply.get('sample_rate')} Hz output, chipset clock {reply.get('chipset_clock')}"]
        out.append("ch side  peak  vol period       Hz note feed loops sample            words")
        for c in reply.get("channels", []):
            feed = "DMA" if c.get("dma") else ("CPU" if c.get("cpu_writes") else "off")
            sym = f" ({c['sample_sym']})" if c.get("sample_sym") else ""
            flags = (" muted" if c.get("muted") else "") + (" modulates next" if c.get("modulates_next") else "")
            out.append(f"{c['channel']:>2} {c['side']:<5} {c['peak']:>5} {c['volume']:>4} {c['period']:>6} {c['hz']:>8.1f} "
                       f"{c['note']:<4} {feed:<4} {c['loops']:>5} {c['sample']}{sym} {c['length_words']}{flags}")
        return _text("\n".join(out))
    if action == "plane_hide":
        ch = a.get("channel")
        if ch is None:
            raise ToolError("plane_hide needs channel (1-8, or -1 for all)")
        ch = int(ch)
        if ch < 0:
            line = "planes all"
        elif a.get("solo"):
            line = f"planes solo {ch}"
        else:
            line = f"planes {'hide' if a.get('hidden', True) else 'show'} {ch}"
        reply = _cmd(line, port)
        on = reply.get("planes_enabled", [])
        return _text("drawn: " + " ".join(f"{i + 1}:{'on' if v else 'off'}" for i, v in enumerate(on)))
    if action == "planes":
        r = _cmd("planes", port)
        out = [f"frame {r.get('frame_no')}: {r.get('mode')}  BPLCON0 {r.get('bplcon0')} BPLCON1 {r.get('bplcon1')} "
               f"(scroll {r.get('pf1_scroll')}/{r.get('pf2_scroll')}) BPLCON2 {r.get('bplcon2')}"
               + (f" BPLCON3 {r.get('bplcon3')} BPLCON4 {r.get('bplcon4')} FMODE {r.get('fmode')}" if r.get("aga") else ""),
               f"BPL1MOD {r.get('bpl1mod')} BPL2MOD {r.get('bpl2mod')}  DDF {r.get('ddfstrt')}-{r.get('ddfstop')}  "
               f"DIW {r.get('diwstrt')}-{r.get('diwstop')} (x {r['diw']['x0']:#x}-{r['diw']['x1']:#x}, "
               f"y {r['diw']['y0']:#x}-{r['diw']['y1']:#x})  fetched lines {r.get('fetch_first')}-{r.get('fetch_last')}"]
        hidden = [str(i + 1) for i, v in enumerate(r.get("planes_enabled", [])) if not v]
        if hidden:
            out.append("hidden planes: " + ",".join(hidden))
        out.append("plane ptr      symbol               bytes  mod  lines      jumps")
        for p in r.get("planes", []):
            jumps = " ".join(str(j["line"]) for j in p.get("jumps", []))
            if p.get("jump_count", 0) > len(p.get("jumps", [])):
                jumps += f" ... ({p['jump_count']})"
            out.append(f"BPL{p['plane']}  {p['ptr']} {p.get('ptr_sym', ''):<20} {p['bytes_per_line']:>5} {p['modulo']:>4}  "
                       f"{p['first_line']}-{p['last_line']:<6} {jumps}")
        return _text(chr(10).join(out))
    if action == "blits":
        r = _cmd("blits", port)
        if not r.get("ok"):
            _cmd("blits on", port)
            _cmd("frames 2", port)
            r = _cmd("blits", port)
        out = [f"frame {r.get('frame_no')}: {r.get('blit_count')} blits showed in the picture"
               + (f" ({r['dropped']} dropped)" if r.get("dropped") else "")]
        out.append("caller                         blits   words  ch   mint  area")
        for c in r.get("callers", []):
            who = f"copper {c['addr']}" if c.get("copper") else (f"{c.get('sym')} ({c['addr']})" if c.get("sym") else c["addr"])
            ar = c.get("area", {})
            out.append(f"{who:<30} {c['blits']:>5} {c['words']:>7}  {c['channels']} {c['minterm']}{'+' if c.get('mixed') else ' '} "
                       f"{ar.get('x')},{ar.get('y')} {ar.get('w')}x{ar.get('h')}")
        return _text(chr(10).join(out))
    if action == "sprite_hide":
        ch = a.get("channel")
        if ch is None:
            raise ToolError("sprite_hide needs channel (0-7, or -1 for all)")
        ch = int(ch)
        if ch < 0:
            line = "sprites all"
        elif a.get("solo"):
            line = f"sprites solo {ch}"
        else:
            line = f"sprites {'hide' if a.get('hidden', True) else 'show'} {ch}"
        reply = _cmd(line, port)
        on = reply.get("channels_enabled", [])
        return _text("drawn: " + " ".join(f"{i}:{'on' if v else 'off'}" for i, v in enumerate(on)))
    if action == "sprites":
        _cmd("sprites on", port)
        try:
            _cmd("frames 2", port)
            reply = _cmd("sprites", port)
        finally:
            _cmd("sprites off", port)
        out = [f"frame {reply.get('frame_no')}: {reply.get('count')} sprites, sprite DMA "
               f"{'on' if reply.get('sprite_dma') else 'off'}"
               + (f", AGA FMODE {reply.get('fmode')} BPLCON4 {reply.get('bplcon4')}" if reply.get('aga') else "")
               + (f", {reply['dropped']} dropped" if reply.get('dropped') else "")]
        hidden = [str(i) for i, v in enumerate(reply.get("channels_enabled", [])) if not v]
        if hidden:
            out[0] += ", hidden channels " + ",".join(hidden)
        out.append("ch    x    y  h  POS  CTL  w att source  set by          data from       colours")
        for e in reply.get("sprites", []):
            ctl = e.get("ctl_addr", "")
            if e.get("ctl_addr_sym"):
                ctl += f" ({e['ctl_addr_sym']})"
            dat = e.get("data_addr", "")
            if e.get("data_addr_sym"):
                dat += f" ({e['data_addr_sym']})"
            cols = " ".join(e.get("colors", []))
            out.append(f"{e['channel']:>2} {e['x']:>4} {e['y']:>4} {e['lines']:>2} {e['pos']} {e['ctl']} "
                       f"{e['width']:>2} {'yes' if e.get('attached') else ' no'} {e['source']:<6}  {ctl:<15} "
                       f"{e.get('data_source', '')} {dat:<10} {cols}")
            srcs = e.get("line_sources", [])
            if len(set(srcs)) > 1:
                out.append("     lines: " + " ".join(srcs))
        return _text("\n".join(out))
    raise ToolError(f"unknown action {action}")


def t_state(a, port):
    verb = "savestate" if a["action"] == "save" else "loadstate"
    return _text(_cmd(f"{verb} {_q(os.path.abspath(a['path']))}", port))


def t_video(a, port):
    action = a.get("action") or "status"
    if action == "status":
        line = "video"
        if a.get("ffmpeg"):
            line = f"video ffmpeg {_q(a['ffmpeg'])}"
        return _text(_cmd(line, port))
    if action == "record_start":
        line = "video record on"
        if a.get("path"):
            path = os.path.abspath(a["path"])
            if a["path"].endswith(("/", "\\")):
                path += os.sep
            line += " " + _q(path)
        if a.get("scale"):
            line += f" scale={int(a['scale'])}"
        return _text(_cmd(line, port))
    if action == "record_stop":
        return _text(_cmd("video record off", port, timeout=600.0))
    if action == "record_status":
        return _text(_cmd("video record status", port))
    if action == "export_status":
        return _text(_cmd("video export status", port))
    if action == "export_cancel":
        return _text(_cmd("video export cancel", port))
    if not a.get("path"):
        raise ToolError("export needs path")
    path = os.path.abspath(a["path"])
    if a["path"].endswith(("/", "\\")):
        path += os.sep
    if a.get("loop"):
        rng = "loop"
    elif a.get("from") is not None and a.get("to") is not None:
        rng = f"{int(a['from'])} {int(a['to'])}"
    else:
        raise ToolError("export needs from and to, or loop=true")
    line = f"video export {rng} {_q(path)}"
    if a.get("scale"):
        line += f" scale={int(a['scale'])}"
    if a.get("wait") is False:
        return _text(_cmd(line + " wait=0", port))
    return _text(_cmd(line, port, timeout=1800.0))


def t_layout(a, port):
    action = a.get("action") or "get"
    if action == "get":
        return _text(_cmd("layout", port))
    if action == "reset":
        return _text(_cmd("layout reset", port))
    if action == "set":
        if not a.get("text"):
            raise ToolError("set needs text")
        return _text(_cmd(f"layout set {a['text']}", port))
    if not a.get("id"):
        raise ToolError(f"{action} needs id")
    return _text(_cmd(f"layout {action} {a['id']}", port))


def t_system(a, port):
    action = a.get("action") or "get"
    if action in ("track", "break"):
        return _text(_cmd(f"system {action} {'on' if a.get('on', True) else 'off'}", port))
    if action == "reset":
        return _text(_cmd("system reset", port))
    part = a.get("part") or "all"
    if part == "owners" and (a.get("start") or a.get("end")):
        return _text(_cmd(f"system owners {a.get('start') or '0'} {a.get('end') or '0xffffffff'}", port))
    return _text(_cmd(f"system {part}", port))


def t_console(a, port):
    return _text(_cmd(f"console {a['command']}", port))


def t_log(a, port):
    return _text(_cmd("log", port))


def t_command(a, port):
    return _text(e9k_remote.command(a["line"], port=port))


HANDLERS = {
    "e9k_launch": t_launch, "e9k_stop": t_stop, "e9k_status": t_status,
    "e9k_screenshot": t_screenshot, "e9k_run": t_run, "e9k_input": t_input,
    "e9k_read": t_read, "e9k_write": t_write, "e9k_regs": t_regs, "e9k_disasm": t_disasm,
    "e9k_breakpoint": t_breakpoint, "e9k_module": t_module, "e9k_profile": t_profile,
    "e9k_chipset": t_chipset, "e9k_source": t_source, "e9k_step": t_step, "e9k_trace": t_trace,"e9k_run_until": t_run_until, "e9k_time_travel": t_time_travel, "e9k_stats": t_stats, "e9k_regression": t_regression, "e9k_state": t_state, "e9k_console": t_console, "e9k_layout": t_layout, "e9k_video": t_video, "e9k_system": t_system,
    "e9k_log": t_log, "e9k_command": t_command,
}


# --------------------------------------------------------------------------
# MCP / JSON-RPC plumbing
# --------------------------------------------------------------------------

def _write(msg):
    sys.stdout.write(json.dumps(msg) + "\n")
    sys.stdout.flush()


def _result(req_id, result):
    _write({"jsonrpc": "2.0", "id": req_id, "result": result})


def _error(req_id, code, message):
    _write({"jsonrpc": "2.0", "id": req_id, "error": {"code": code, "message": message}})


def handle(msg):
    method = msg.get("method")
    req_id = msg.get("id")
    params = msg.get("params") or {}
    is_request = "id" in msg

    if method == "initialize":
        wanted = params.get("protocolVersion")
        version = wanted if wanted in SUPPORTED_PROTOCOLS else SUPPORTED_PROTOCOLS[0]
        _result(req_id, {"protocolVersion": version,
                         "capabilities": {"tools": {"listChanged": False}},
                         "serverInfo": SERVER_INFO,
                         "instructions": "Drive e9k-debugger: e9k_launch a game (with hunk/elf, source_dir and "
                                         "toolchain_prefix for source-level debugging), e9k_run frames, e9k_screenshot "
                                         "to look, e9k_input to play, e9k_run_until to run until a crash or condition, "
                                         "e9k_regression to check a change against a recorded baseline, "
                                         "e9k_source/e9k_step/e9k_breakpoint to debug at "
                                         "source level, e9k_read/e9k_regs/e9k_disasm for raw state, e9k_profile/"
                                         "e9k_chipset for performance and hardware, e9k_stop when done."})
    elif method == "ping":
        _result(req_id, {})
    elif method == "tools/list":
        _result(req_id, {"tools": TOOLS})
    elif method == "tools/call":
        name = params.get("name")
        args = params.get("arguments") or {}
        handler = HANDLERS.get(name)
        if not handler:
            _error(req_id, -32602, f"unknown tool {name}")
            return
        port = int(args.get("port") or e9k_remote.DEFAULT_PORT)
        try:
            content = handler(args, port)
            _result(req_id, {"content": content, "isError": False})
        except (ToolError, e9k_remote.RemoteError, KeyError, ValueError, OSError) as exc:
            msg_text = str(exc) if not isinstance(exc, KeyError) else f"missing argument {exc}"
            _result(req_id, {"content": _text(msg_text), "isError": True})
        except Exception:  # keep the server alive
            _result(req_id, {"content": _text(traceback.format_exc()), "isError": True})
    elif is_request:
        _error(req_id, -32601, f"method not found: {method}")
    # notifications (initialized, cancelled, ...) need no reply


def main():
    for raw in sys.stdin.buffer:
        line = raw.decode("utf-8", errors="replace").strip()
        if not line:
            continue
        try:
            msg = json.loads(line)
        except json.JSONDecodeError:
            _error(None, -32700, "parse error")
            continue
        try:
            handle(msg)
        except Exception:
            if "id" in msg:
                _error(msg.get("id"), -32603, traceback.format_exc())


if __name__ == "__main__":
    main()

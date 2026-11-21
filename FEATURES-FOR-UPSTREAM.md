# engine9000: new features in the Bippym fork

Branch `feature/remote-control` of [Bippym/engine9000-public](https://github.com/Bippym/engine9000-public) adds
14 commits on top of upstream `77a20a1` (still the current `main`). The work makes e9k-debugger drivable by
other programs, including AI coding assistants, and adds time-travel debugging and a slowdown chart to the GUI.

Most of it is new files: about 9,500 new lines. Changes to existing files come to 275 added and 23 removed
lines across 18 files, almost all small hooks and GPLv2 change notices. The features come apart cleanly, so
parts 1, 2 and 3 can each be taken on their own.

| Part | What it gives | Depends on | Touches upstream files |
| --- | --- | --- | --- |
| 1. Time travel | Rewind and replay in the GUI, with your inputs replayed | nothing | `state_buffer.c/.h` (new functions), `libretro_host.c`, `runtime.c`, `emu.c`, console table |
| 2. Symbol modules | Symbol names for relocated Amiga code (`module` console command) | nothing | `console_cmd_break.c`, console table |
| 3. Remote control | Localhost TCP control of the debugger, a CLI client and an MCP server | parts 1 and 2 for their commands | `cli.c`, `debugger.c`, `runtime.c`, `debug.c`, `profile.c`, `emu_ami.c`, `Makefile` |
| 4. Tests and CI | Automated test of the remote interface, Ubuntu workflow | part 3 | none |
| 5. Frame statistics | Per-frame bus use by owner and the game's frame rate, in a chart window; finds slowdown | part 1 (recording hook, seeking from the chart) | `emu_ami.c` (one line), console table |

---

## 1. Time travel (GUI, console and remote)

Built on e9k's existing rolling state buffer (`state_buffer.c`) and seek bar.

**What changes in the GUI**
- **Your inputs are replayed.** Every input that reaches the core (window keyboard, mouse, gamepad, console,
  remote) is logged with the frame it took effect on. Drag the seek bar back and press play: the game replays
  exactly what you did. Touch an input during the replay and a new timeline starts from there.
- **The seek bar stays where you drop it** and moves right as the replay runs, instead of trimming the future
  and jumping to the end. Recording carries on normally once the replay passes the old end.
- **Frame step back** replays the same way, and the seek bar shows where you are.
- `history replay off` restores the original behaviour (release drops the future).

**New console commands**

| Command | Does |
| --- | --- |
| `history` | Recorded range, how much is kept exactly, memory used, inputs logged |
| `history on\|off\|clear` | Start, stop or empty the rolling history |
| `history replay on\|off` | Whether a rewind replays the recorded inputs |
| `seek <frame>` | Pause and restore that frame (screen, registers, memory) |
| `rewind <n>` | Go back n frames |

**How it is built**
- `input_journal.c` (new): the input log. Hooked with one line beside each existing `input_record_record*` call
  in `libretro_host.c`'s input setters. It restores held buttons on a seek and drops the recorded future when a
  new input arrives.
- `time_travel.c` (new): seek, rewind and the replay window. Hooked in `runtime.c` (before each frame, and on
  frame step back) and in `emu.c` (seek-bar release, and drawing the bar at the current frame).
- `console_cmd_history.c` (new): the console commands.
- `state_buffer.c`: three functions appended (`state_buffer_getInfo`, `state_buffer_findNearestFrameNo`,
  `state_buffer_setReplayUntil`), plus a three-line check in `state_buffer_capture` so frames already stored
  are not captured again during a replay.

**Measured**
- History cost: about 6 KB per frame on a Mega Drive test ROM, 60-130 KB per frame on an AGA Amiga game.
  512 MB (e9k's default) keeps every AGA frame for roughly 30-60 seconds; older history is thinned as before.
- Mega Drive replays are bit-exact (checked frame by frame).
- On the Amiga (Captive AGA): rewinding from the briefcase screen to the title screen and replaying two
  logged clicks reached the briefcase again with a byte-identical frame. Over longer stretches, a restore
  is close but not cycle-exact: after 150 frames one register and some chip RAM differed from the original
  run, although two replays from the same frame agree. This comes from the core's save-state restore.

## 2. Symbol modules (relocated Amiga code)

A new `module` console command gives relocated code its symbol names wherever it was loaded: floppy, hard
drive, WHDLoad, chip or fast RAM.

```
module load game build/game build/game.map
```

1. Reads the program: an AmigaDOS hunk executable (code, data and bss hunks; RELOC32, RELOC32SHORT and
   DREL32; HUNK_SYMBOL labels) or a raw binary, plus an optional map file of `OFFSET NAME` lines.
2. Searches chip, Zorro II fast and slow RAM for the code's bytes, skipping relocated longwords. 90% of
   bytes matching is enough, so changed variables and WHDLoad patches don't stop it. Other hunks are found by
   following relocations.
3. With several matches (a loader's image and the live copy), it prefers the one holding the PC, then the
   lowest address. `module base` sets an address by hand.

Once located, `break Name`, `break Name+0x10` and `break module:Name` work. `console_cmd_break.c`'s location
lookup moved into a shared `console_cmd_break_resolveLocation()` (19 lines moved, module symbols checked
first). Files: `module.c/.h`, `console_cmd_module.c`.

## 3. Remote control

`--remote-port PORT` opens a TCP server on 127.0.0.1 only. One line of text in, one line of JSON out. It is
polled once per main-loop pass (`remote_poll()` in `runtime.c`), so the UI never blocks; nothing changes unless
the option is given. Full reference: `e9k-debugger/docs/remote-control.md`.

| Group | Commands |
| --- | --- |
| Run control | `pause`, `resume`, `frames N`, `wait`, `status` |
| Any console command | `console <line>`, with its output returned |
| CPU and memory | `regs`, `read`, `write`, `disasm` |
| Breakpoints | `breakpoints`, `unbreak <addr\|all>` |
| Screen and input | `screenshot <png>`, `press` (joypad), `click`, `mouse`, `key` |
| State and output | `savestate`, `loadstate`, `log`, `quit` |
| Source level | `source`, `stack`, `eval`, `step`/`next`/`finish`/`stepi` (with debug info: `--elf` / `--hunk`) |
| Run until | `run [at=] [text=] [frames=] [rewind=N]`: stops on a CPU exception (bus/address error, illegal, divide by zero, CHK, TRAPV, privilege, line-A/F, format; caught with one-shot breakpoints on the vector table's handlers, exception frame decoded), a breakpoint/watchpoint, a location, debug-console text, frames or timeout, and says why |
| Profiler and chipset | `profile` (hotspots by module symbol), `checkpoints`, Amiga `custom`, `copper list\|frame`, `customlog` |
| Symbols | `module`, `modules`, `syms`, `where` |
| Time travel | `history`, `seek`, `rewind` |
| Regression | `smoke [status\|mark]` (with e9k's existing smoke tester) |

Paused replies carry `pc_sym` (module symbol) and, with debug info, `src_file` / `src_line` / `src_text`.

**Tools** (`tools/`, Python standard library only)
- `e9k_remote.py`: shared library. `launch` starts the debugger with its own settings file (the user's
  `e9k-debugger.cfg` is never touched) and copies of the floppies; hard drives run in place and are reported.
- `e9k-ctl.py`: command-line client, e.g. `e9k-ctl.py frames 250`, `e9k-ctl.py screenshot out.png`.
- `e9k_mcp.py`: an MCP server, so Claude Code and other MCP clients get the features as tools
  (`e9k_launch`, `e9k_run_until`, `e9k_time_travel`, `e9k_screenshot`, `e9k_source`, `e9k_profile`, ...).
- `make-md-test-rom.py`: tiny BIOS-free Mega Drive ROMs for testing (a counter, `--crash`, `--input`).

**Hooks in upstream files**: `cli.c` / `debugger.h` (the option), `debugger.c` (start and stop the server),
`runtime.c` (poll), `debug.c` (forward console output), `profile.c/.h` (`profile_drainAll()`), `emu_ami.c` (pass
each frame's custom-register log), `Makefile` (sources, `-lws2_32` on Windows).

## 4. Tests and CI

- `e9k-debugger/tests/remote_test.py` checks every command group against generated Mega Drive ROMs: 110
  checks, including time travel (exact replay, diverging timelines, re-running to a crash at the same PC and
  frame) and a smoke-baseline round trip. `--kickstarts DIR` adds 41 Amiga checks: source-level debugging on
  `tests/amiga/vasm` and the frame statistics on the stress-test disk (151 in all).
- `.github/workflows/remote-control.yml` builds the debugger and the Mega Drive core on Ubuntu 24.04 and runs
  the test on every push. It passes; this also builds and runs the POSIX socket code.

## 5. Frame statistics (finding slowdown)

`stats on` (console, remote or MCP `e9k_stats`) records a small summary of every frame (`frame_stats.c`):

- **Bus use by owner** (Amiga): DMA slots used by the CPU, copper, blitter, bitplanes, sprites, audio and disk,
  counted from the core's existing DMA recorder, which recording switches on (it roughly halves emulation
  speed, still well above real time in warp mode).
- **Game frames**: a game frame ends when what is displayed changes, measured as a hash of every copper write
  in the frame plus the bitplane pointers and copper list the CPU set. That covers double-buffered games and
  copper-chunky 3D engines alike, and says how many video frames each game frame took.

**In the GUI**, `stats on` opens a floating, resizable FRAME STATISTICS window (an e9ui overlay window, like the
memory tracker): one line per bus owner on a 0-100% axis and the game frame rate (half-second rolling average)
on a second axis, over the rolling history's time scale. Legend entries show or hide their line; hovering
shows a frame's numbers; clicking or dragging seeks there, so the custom-chip and DMA viewers show that moment.
It needs no `emu.c` changes (`frame_stats_ui.c`).

**Remote**: `stats` (game frame rate, slow game frames), `stats frames <from> <to>` (raw records) and
`stats slow [n]` (the longest game frames with their DMA mix).

**Test disk**: `tools/make-amiga-test-adf.py` writes a bootable ADF whose boot block (assembled from
hand-checked 68000 opcodes, so no assembler is needed) runs four phases of known load. The statistics read
them back as expected:

| Phase | Game fps | Bus |
| --- | --- | --- |
| light | 50 | nothing busy |
| blitter-bound | 28 | blitter 45% |
| copper-heavy | 50 | copper 12% |
| CPU-bound | 25 | no blitter or copper |

**On real games** (WHDLoad, drives mounted read-only): Stunt Car Racer runs at 8 game fps, every game frame
taking exactly 6 video frames with the bus half idle; the profiler shows the CPU spinning on a flag, so it is
frame-capped, not overloaded. Alien Breed 3D AGA runs at about 9 game fps (4-6 video frames per game frame,
spikes up to 20) with the copper drawing the 3D view (25% of the bus), no blitter and the bus half idle, so it
is CPU-bound: its code runs from fast RAM, which the bus figures do not show.

## Small fixes found along the way

- `Makefile`: `mkdir -p` before copying the exe; `make w64` failed on a fresh checkout without it.
- The game's debug-console text now also reaches the remote log (`runtime.c`); it bypassed `debug_printf`.
- A client that disconnects can't kill the debugger with SIGPIPE (`MSG_NOSIGNAL` / `SO_NOSIGPIPE`).

## Known limits

- The Mega Drive core (picodrive) doesn't emulate address errors, so `run` can't catch those there.
- `run` reads the vector table from address 0 (the cores don't report VBR); `vbr=` overrides.
- C programs with gcc debug info (locals through `eval`) are untested: no gcc 68k toolchain was available.
- Symbol modules under WHDLoad are untested live (the search doesn't depend on the loader).
- Only Windows (MSYS2) and Linux (CI) have been built; macOS has not.
- Frame statistics: bus figures are Amiga-only; CPU work from fast RAM does not show in them (use the
  profiler); games that draw straight into the visible screen show no game frames, and copper colour cycling
  on a static screen reads as full rate. The chart window does not remember its size and position yet.
- Amiga save-state restores are close but not cycle-exact, so a long replay can drift in timing-dependent
  values; Mega Drive replays are exact.

## Also in the branch

- `CLAUDE.md`: notes for AI assistants working in the repository (build, run, remote control). Optional.
- `.gitignore`: `CLAUDE.local.md` (machine-specific notes) and `__pycache__/`.
- Licensing: new files carry their author's copyright and the project's GPLv2; upstream files that were changed
  keep Enable Software's copyright and gain a short "Modified ... by" notice (GPLv2 section 2a).

Any part can be sent as patches, or taken straight from the branch.

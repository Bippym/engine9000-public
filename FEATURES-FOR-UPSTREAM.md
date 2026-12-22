# engine9000: new features in the Bippym fork

Branch `feature/remote-control` of [Bippym/engine9000-public](https://github.com/Bippym/engine9000-public), now
merged with upstream `ce1405c` (Amiga frame timing trace, palette tools, opt-in repack; see "Merging upstream
`ce1405c`" below). The work makes e9k-debugger drivable by other programs, including AI coding
assistants, and adds time-travel debugging and a slowdown chart to the GUI.

Most of it is new files: about 10,000 lines. Changes to existing debugger files come to about 300 added and 26
removed lines in 19 files; the Amiga core gets about 45 lines in 6 files. Part 7 (the Amiga AUDIO window) adds
about 2,000 lines of new files, about 120 lines in 9 existing debugger files and about 55 in 3 core files. Part 8
(docking) is a new e9ui file of about 3,000 lines, about 25 lines added to `e9ui_box.c/.h`, about 85 to
`e9ui_window.c/.h`, and about 110 changed lines in `ui.c`, `console_cmd.c`, `e9ui.c/.h` and the Makefile.

**What changes without opting in:** inputs are always logged in memory, and the core fixes change how pauses,
breakpoint stops and state loads count frames. Part 6 (real-time pacing) is a fix and is always on: the
emulation keeps real time when the UI is slow, and the sound no longer drops out. Replay (seek bar keeps and replays the recorded frames), remote
control and frame statistics do nothing until switched on.

| Part | What it gives | Depends on | Touches upstream files |
| --- | --- | --- | --- |
| 0. Amiga core fixes | Pauses and steps don't count phantom frames; a state load lands on the saved moment | nothing | `ami9000`: 6 files |
| 1. Time travel | Rewind and replay in the GUI, with your inputs replayed | nothing to build; part 0 to be accurate on the Amiga | `state_buffer.c/.h`, `libretro_host.c`, `runtime.c`, `emu.c`, console table |
| 2. Symbol modules | Symbol names for relocated Amiga code (`module` console command), kept up to date as it loads and moves; named buffers | nothing | `console_cmd_break.c`, `cli.c`, console table |
| 3. Remote control | Localhost TCP control of the debugger, a CLI client and an MCP server | parts 1, 2 and 5 | `cli.c`, `debugger.c`, `runtime.c`, `debug.c`, `profile.c`, `emu_ami.c`, `Makefile` |
| 4. Tests and CI | Automated test of the remote interface, Ubuntu workflow | part 3 | none |
| 5. Frame statistics | Per-frame bus use by owner and the rate the picture changes, in a chart window; slowdown log, blit lists, phase waterfall, per-frame call trees; PAL and NTSC | part 1 | `emu_ami.c`, `amiga_custom_log.c`, `libretro_host.c`, console table; `ami9000`: `newcpu.c` (one hook), `e9k_debug.c` |
| 6. Real-time pacing | No slowdown or audio dropouts while the UI is busy; `looptime` console command | nothing (`remote.h` hook when part 3 is present) | `runtime.c`, `libretro_host.c`, `e9ui.c/.h`, console table |
| 7. Amiga AUDIO window | The Neo Geo AUDIO window for Paula: channel meters with volume, period, Hz, note, DMA and sample address; output levels and spectrum; channel mutes; remote `audio` | nothing (remote command when part 3 is present) | `emu_ami.c`, `target_amiga.c`, `target_amiga_stub.c`, `amiga_custom_ui_audio.c/.h`, `config.c`, `debugger.c`, `Makefile`, `e9k-lib.h`; `ami9000`: `audio.c`, `libretro-core.c`, `Makefile.common` |
| 8. Docking | The panes between the toolbar and the status bar become a dock: splits with grips and tab groups; drag panels by titlebar or tab, float them in overlay windows, hide, show, reset; tool windows dock as panels too; saved per system; `layout` console and remote command | nothing (the remote command when part 3 is present) | `ui.c`, `console_cmd.c`, `e9ui.c/.h`, `e9ui_box.c/.h`, `e9ui_window.c/.h`, `Makefile` |
| 9. Amiga hardware register names | Custom chip and CIA registers named in colour in the disassembly, with what a write does (`COLOR00 = red`, `DMACON: set SPREN`); off by default | nothing (`hw` in remote `disasm` when part 3 is present) | `source_pane.c`, `source_pane_asm_view.c`, `config.c`, `hotkeys.c`, `console_cmd.c`, `Makefile` (a few lines each) |
| 10. Amiga library calls | `jsr -198(a6)` named `exec AllocMem(byteSize/d0, requirements/d1)` in the disassembly, following which library each register holds; a built-in table from the 3.9 NDK and a folder of `.fd` files at run time; off by default | part 9 (shares its drawing and hover) | `config.c`, `hotkeys.c`, `console_cmd.c`, `Makefile` (a few lines each) |

Parts 1, 2, and 1 with 5 were each built on a clean upstream `77a20a1` (build only; they are tested together).

## 0. Amiga core fixes

Found while testing replay, with the unmodified upstream core:

- **Pause then resume counted a frame that never ran.** `e9k_debug_requestBreak` left `libretro_frame_end` set,
  so running "1 frame" from a pause ran none.
- **Breakpoint stops counted as video frames**, because `e9k_vblank_notify` ran after every `retro_run`.
- **Loading a state landed about two frames after the saved moment**: `retro_unserialize` emulated on to
  complete the restore. It now restores at once and returns.
- **The first frame after a load was wrong**: a reset put the beam back on line 0, raising the vblank interrupt
  again and ending the frame twice. It now resumes on the line frame-end states are saved on.
- **DMA recording cost 3-4 ms a frame** (`debug.c`): every frame it rewrote all 1000 lines × 288 slots of
  records (about 25 MB) field by field. It now clears only the lines that frame touched, copying a blank row.
  Frame statistics went from about 4.8 to 1.1 ms a frame; the DMA overlay gains the same.
- **Every save allocated, zero-filled and freed a ~3 MB buffer** (`retro_serialize`): the rolling history saves
  every frame. The memory file is now kept between saves (`save_state_to_zfile` in `savestate.c`).

Input recordings and smoke baselines made across pauses, steps or state loads with the old core may need
re-recording. Uninterrupted runs are unchanged: pristine upstream reproduced four recordings made with this
branch (frames and audio; a Mega Drive ROM, the stress disk, and upstream's `smoke` and `custom` test disks).

---

## 1. Time travel (GUI, console and remote)

Built on e9k's existing rolling state buffer (`state_buffer.c`) and seek bar.

**What changes in the GUI**
- **Your inputs are replayed.** Every input that reaches the core (window keyboard, mouse, gamepad,
  remote) is logged with the frame it took effect on. Drag the seek bar back and press play: the game replays
  what you did. Touch an input during the replay and a new timeline starts from there.
- **The seek bar stays where you drop it** and moves right as the replay runs, instead of trimming the future
  and jumping to the end. Recording carries on normally once the replay passes the old end.
- **Frame step back** replays the same way, and the seek bar shows where you are.
- Replay is **off by default**: the seek bar behaves as upstream (release drops the future, the bar jumps to the
  end) and none of the replay changes above apply. A "Replay" toolbar button (or `history replay on`) turns it
  on; the choice is saved in the debugger settings (`comp.config.replay_enabled`).
- **No more stalls when the history fills** (`state_buffer.c`, applies with replay off too): thinning old history
  ran several steps in one frame, each rebuilding a fresh multi-megabyte keyframe, so single frames took
  20-30 ms once the buffer was full and sound broke up. Now one step per tier per frame (a tier may run up to
  1/8 over its share meanwhile), and the dropped keyframe's buffer is reused: worst frame about 7-11 ms.

**New console commands**

| Command | Does |
| --- | --- |
| `history` | Recorded range, how much is kept exactly, memory used, inputs logged |
| `history on\|off\|clear` | Start, stop or empty the rolling history |
| `history replay on\|off` | Whether a rewind replays the recorded inputs |
| `seek <frame>` | Pause and restore that frame (screen, registers, memory) |
| `rewind <n>` | Go back n frames |
| `speed [factor]` | Playback speed, 0.05-8 (1 = real time); also the toolbar speed button (1x, 0.5x, 0.25x, 0.1x, 2x, 4x; Shift+click steps back). Sound is muted away from 1x; above 1x it runs as fast as the PC manages |
| `autostep <rate> [line\|instr\|over]` / `autostep off` | Step player: steps by itself at that many steps a second (source lines by default; code without source runs through), refreshing code, registers and memory. Seek back first and it walks the recorded run with its inputs. Toolbar **Autostep** (click faster, Shift+click slower, Ctrl+click step kind). Breakpoints, watchpoints and Continue stop it. `step_player.c` (new), two hooks in `runtime_runLoop`. Remote `trace` (N steps in one reply) uses the same step |

**How it is built**
- `input_journal.c` (new): the input log. Hooked with one line beside each existing `input_record_record*` call
  in `libretro_host.c`'s input setters. It restores held buttons on a seek and drops the recorded future when a
  new input arrives.
- `time_travel.c` (new): seek, rewind and the replay window. Hooked in `runtime.c` (before each frame, and on
  frame step back) and in `emu.c` (seek-bar release, and drawing the bar at the current frame).
- `console_cmd_history.c` (new): the console commands.
- `state_buffer.c`: three functions appended (`state_buffer_getInfo`, `state_buffer_findNearestFrameNo`,
  `state_buffer_setReplayUntil`), plus a check in `state_buffer_capture`: frames already stored are still
  serialized during a replay (saving settles the core's pending events) but not stored again.

**Measured**
- History: about 6 KB per frame on a Mega Drive test ROM, 60-155 KB on an AGA Amiga game. At 155 KB, e9k's
  default 512 MB keeps every frame for 35 seconds. It costs speed: Alien Breed 3D AGA fell from 60-73 to 24
  video frames a second with history on.
- Mega Drive test ROM: replays with identical 68000 RAM and registers on every frame.
- Amiga stress disk (A500, cycle-exact A500, A600, A1200): exact restores, and identical chip RAM on replay
  apart from a possible 2-cycle interrupt jitter in the first two frames (one stale stack byte).
- Captive AGA, 810 frames with two clicks: the same screen, 475 bytes of 2 MB different. The same run without
  the clicks differs by 288,635 bytes.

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

**Following a program as it loads** (`module watch`, or `--module name=file[,map]` on the command line): the search
re-runs from the main loop (`module_poll`) until the program turns up, and again when its code moves or is
overwritten, so a game that loads from floppy, or reloads overlays, keeps its names without retyping. **Named
buffers**: `module range <name> <start|sym|[sym]> <len> [offset] [map]` names a block of memory that is not a hunk,
such as an arcade ROM copy, so addresses print as `rom+$1234`. **Map files**: vlink's `-M` output is read directly
(also UTF-16, as some Windows tools write it), as well as `OFFSET NAME` lines.

## 3. Remote control

`--remote-port PORT` opens a TCP server on 127.0.0.1 only. One line of text in, one line of JSON out. It is
polled once per main-loop pass (`remote_poll()` in `runtime.c`), so the UI never blocks; the server runs only when
the option is given or the user turns it on with the **Remote** toolbar button (`remote_ui.c`: asks for the port,
remembers the choice, pops up a reminder at the next start while it is on). Full reference:
`e9k-debugger/docs/remote-control.md`.

It sits behind a compile guard: `make E9K_ENABLE_REMOTE=1` builds `remote.c`; without it (like `E9K_ENABLE_AMIGA=0`) it is left out of the
build. `remote.h` then turns the five hooks (`remote_init`, `remote_poll`, `remote_shutdown`,
`remote_onDebugOutput`, `remote_onCustomLogFrame`) into empty inline functions, so the call sites in
`debugger.c`, `runtime.c`, `debug.c` and `emu_ami.c` need no `#if`, and `--remote-port` reports that remote
control is not in the build. The default is off, so a plain build is unchanged; the CI workflow builds with 1.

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

- `e9k-debugger/tests/remote_test.py` checks every command group against generated Mega Drive ROMs, including
  replay compared on all of RAM and the registers, the input log's limit, and re-running to a crash.
  `--kickstarts DIR` adds the Amiga checks (367 in all): source level, exact frames, restores and replay, the
  statistics after a seek, the stress-test disk's phases, blits, waterfall and call tree, module watch, and an NTSC
  and 60 Hz group (A600).
- Upstream's three C unit tests pass (`smoke_prefetch` needed a relative temp path on Windows). Upstream's
  recorded end-to-end tests could not be run: their baselines (`tests/results`) are not in the repository.
- `.github/workflows/remote-control.yml` builds the debugger and the Mega Drive core on Ubuntu 24.04 and runs
  the test on every push, which also builds and runs the POSIX socket code. It does not build the Amiga core.

## 5. Frame statistics (finding slowdown)

`stats on` (console, remote or MCP `e9k_stats`) records a small summary of every frame (`frame_stats.c`):

- **Bus use by owner** (Amiga): DMA slots used by the CPU, copper, blitter, bitplanes, sprites, audio and disk,
  counted from the core's existing DMA recorder, which recording switches on (a third to a half
  slower: Alien Breed 3D AGA ran at 49 instead of 73 video frames a second, 18 with history on too).
- **Game frames**: a game frame ends when the displayed bitplane buffer changes (the address the display
  fetches bitplane 1 from jumps by a buffer, from the DMA recorder), or, for games that never swap bitplanes
  such as copper-chunky 3D engines, when a hash of the copper's writes and the CPU-set display pointers changes.
  It says how many video frames each game frame took.

**In the GUI**, `stats on` opens a floating, resizable FRAME STATISTICS window (an e9ui overlay window, like the
memory tracker): the bus owners as stacked bands adding up to the whole bus, with a "bus busy" line (or one
line per owner), and the game frame rate on a second axis, on the same frame numbers as the rolling history.
Game frames slower than usual are marked in red. Legend entries show or hide a series; hovering shows a frame's
numbers; clicking or dragging seeks there, so the custom-chip and DMA viewers show that moment. The chart shows
a fixed span that scrolls with the newest frame (10 s by default; `-`/`+`/`All`/`Live` buttons, `stats span`);
the wheel zooms around the pointer and Shift+wheel pans; an overview strip below shows the whole recording with
a draggable box for the part on the chart. `Pause`/`Record` (`stats pause|record`) stops recording or starts a
fresh one (statistics and history cover only what follows). `stats keep <seconds>` sets how much is kept
(112 bytes a frame; the default 11 minutes is 3.5 MB). The window is all in `frame_stats_ui.c`.
**Glass** (header button, `stats glass on|off|<10-90>`; off by default, saved): while the floating window sits over
the game picture, the part over it is see-through (the number is how much of the picture shows through, 60 by
default) and the rest stays solid; under the mouse, or while dragging, the window is solid. Two small hooks:
`e9ui_windowSetBackgroundAlpha` / `e9ui_windowFillSeeThrough` in `e9ui_window.c` (no change for other windows) and
`emu_getVisibleVideoRect` in `emu.c`.

**Slowdown log** (`frame_stats_episodes.c`, `frame_stats_profile.c`): `stats episodes` and the chart's Episodes
list find the stretches where the game ran slower than usual and compare each with the normal frames around it:
whether the bus got busier (DMA starving the CPU) or not (more CPU work), which owners and register writes
changed, and the game's debug-text lines at the time (markers, also drawn on the chart). Click an episode to go
there; right-click (or `stats profile <#>`) replays it and the normal frames before it from the time-travel history
with the profiler on, in the MORE DETAIL window (the chart's More detail button, or right-click on the chart): a
details pane for the selected episode, and under it one row per function (or label, line, address) with its share during,
around and the change (sorted by change: what grew is usually the cause), rows that open to their hottest source lines,
click to show it in the source pane, right-click for disassembly, a breakpoint, copying the address, or seeking or
autostepping from the episode's start. `stats export` writes every frame to CSV. `stats report` (the chart's Export button) writes the
whole log as an HTML page and JSON: summary, chart, the episodes ranked by frames lost, each with a table of figures
around against during (bus by owner, blits and their size, register writes, interrupts, the line of the buffer swap),
a picture of its slowest frame and a profile; `tools/e9k_stats_compare.py` compares two reports (before and after a
change).

**Blit list** (`frame_stats_blits.c`): `stats blits <frame|from-to|#episode> [all]` replays a game frame from the
history with the custom-register log and DMA recorder on and lists each blit: which code wrote BLTSIZE, width x height,
channels, minterm, pointers, the raster position it started and ended at and the blitter DMA cycles it used (estimated as
words x channels when the blitter is not cycle-exact), grouped by caller, with repeated blits flagged. Episode replays
share one helper, `frame_stats_replayFrames` (`frame_stats_profile.c`).

**Phase waterfall** (`frame_stats_phases.c`): `stats waterfall <frame|from-to|#episode>` cuts the longest pass of the
game loop in those frames into phases at markers: the game's own `move.w #id,$dff1fe` writes (a free custom register,
so it costs one instruction and does nothing on real hardware), or PCs given with `stats phases add <symbol> [name]`,
caught with breakpoints during the replay only. Each phase gets its raster lines, ms, blits, blit DMA and interrupts,
and the phases that crossed a vertical blank are flagged. Also in the report and the MORE DETAIL window.

**Time per routine** (`frame_stats_calls.c`, `frame_stats_calls_ui.c`, core `e9k_calllog.c`): `stats calls
<frame|from-to|#episode> [diff]` replays a game frame with the core's call log on. The log (in the Amiga core, off
unless asked for) records every call, return and exception with the cycle count and A7; it needs one hook in
`newcpu.c`'s `ExceptionX` besides the opcode handlers it already had via `e9k_debug.c`. The host builds the call tree
(returns matched by stack pointer, so `addq #4,sp`/jump tails stay right; interrupts appear as entries of their own):
inclusive and self ms and call counts per routine, and with `diff`, against a normal game frame. In the GUI it opens
the FRAME CALLS window: a flame chart laid on the raster, the tree, and a by-routine table; also from MORE DETAIL's
"Calls" button.

**PAL and NTSC**: the per-frame tools take lines a frame, colour clocks a line and the chipset clock from the core
(`e9k_debug_amiga_read_timing` in `e9k_calllog.c`, `amiga_timing.c` on the host), instead of PAL constants. NTSC
machines and PAL ECS/AGA machines that a game switches to 60 Hz (BEAMCON0; PUAE then runs the NTSC clock) read
right, and "a pause" (left out of slowdown figures) is now a game frame of a second or more rather than a frame count.
`stats status` reports the video timing. `make-amiga-test-adf.py --60hz` writes a disk that switches to 60 Hz.

**Remote**: `stats` (game frame rate, slow game frames), `stats keep <frames>`, `stats frames <from> <to>` (raw records) and
`stats slow [n]` (the longest game frames with their DMA mix), and every console `stats` subcommand above (MCP
`e9k_stats` actions `blits`, `waterfall`, `calls`, `compare`).

**Test disk**: `tools/make-amiga-test-adf.py` writes a bootable ADF whose boot block (assembled from
hand-checked 68000 opcodes, so no assembler is needed) runs four phases of known load. The statistics read
them back as expected:

| Phase | Game fps | Bus |
| --- | --- | --- |
| light | 50 | nothing busy |
| blitter-bound | 28 | blitter 45% |
| copper-heavy | 50 | copper 12% |
| CPU-bound | 25 | no blitter or copper |

The disk also writes phase markers 1-4 (loop, work, wait, swap) and calls `tick` (200 `dbf` passes), which calls
`tick_inner` (400), so the waterfall and the call tree have known answers: `tick_inner`'s self time is twice `tick`'s.

**On Alien Breed 3D AGA** (WHDLoad, drives read-only): while turning or walking, the picture changed every 3-5
video frames (median 4, about 12 fps). The profiler's hottest addresses were mostly the renderer's pixel
loops, with about 11% of sampled cycles in one poll of INTREQ, so it is mostly CPU work. Standing still reads
as 0 fps, because an unchanged picture is not counted as a new frame.

## 6. Real-time pacing (no slowdown while the UI is busy)

**The problem:** the main loop ran at most one emulated frame per pass, and each pass draws the UI and waits for
vsync. When emulation plus drawing took longer than a screen refresh (16.7 ms at 60 Hz), with the disassembly
or stats views open or with stats recording, the game ran slower than real time, typically 30-40 fps instead of
50. The sound queue held only about one frame (10-20 ms), so any slow pass made the sound drop out (9-18 times a
second in Ruff 'n' Tumble with stats recording).

**The fix** (`runtime_runRealTimeFrames()` in `runtime.c`):

- A pass runs up to 4 emulated frames to catch up, and the picture shows the newest. A slow UI lowers the
  picture rate, not the emulation speed. It stops early at a breakpoint, frame step, seek, or when a remote
  `frames`/`run frames=` count is reached (`remote_wantsFrameStop()`).
- While sound is playing, the sound queue steers it: about 60 ms is kept queued (up to 3 frames ahead of the
  clock), and above 100 ms it waits. This also absorbs drift between the sound card's clock and the system clock.
  Muted or silent, it paces on the clock alone.
- A full sound queue (fast-forward) now drops new sound instead of clearing everything queued (`libretro_host.c`).

**Measured** (Ruff 'n' Tumble, GUI, history on): sound underruns went from 9-18 a second to 0. With an
artificial 12 ms of extra drawing per pass, the emulation still ran at 50 fps (the old loop would have run at
the pass rate, 35-40).

**`looptime`** (console; `console looptime` remotely; `loop_timing.c`) reports the last second: emulated frames
per real second, passes, the most frames in one pass, time per phase (events, emulation, remote, UI drawing,
present/vsync wait, extra windows), and sound underruns, overflows and queue level. `e9ui_getLastPresentTicks()`
is a small e9ui addition that gives the vsync wait.

## 7. Amiga AUDIO window

The Neo Geo ROM window's AUDIO window, for the Amiga: the **Audio** button beside Chipset Log opens it.

- A meter per Paula channel (0 and 3 left, 1 and 2 right), labelled with the channel's volume, ProTracker note and
  rate in Hz (chipset clock / period, PAL or NTSC) and whether it is fed by DMA, by the CPU (AUDxDAT writes) or off.
  Hovering a row shows the sample address with its module symbol, length, period, loops (audio interrupts) and CPU
  writes, and whether the channel modulates the next one.
- Left/right meters for the output, and its spectrum (the Neo Geo window's 32 bands).
- A box per channel mutes it. It is the same switch as the custom chip window's Audio 0-3 boxes, and the two
  windows show each other's changes.
- The drawing is copied from `neogeo_audio_vis.c` into `amiga_audio_vis.c` rather than shared, so the Neo Geo
  window is untouched. The window remembers its place (`comp.amiga_audio_vis.*`).

**Core** (`ami9000/libretro/e9k_audio.c`, about 45 lines of hooks in `audio.c`, all under `E9K_HACK_DEBUGGER_HOST`):
off until the debugger asks (`e9k_debug_amiga_set_audio_vis`). Then, after each output sample, each channel's level
(sample times volume) updates its peak; `retro_audio_queue` passes the output to the L/R peaks and a ring of its
newest 1024 samples; `setirq` counts loops and `AUDxDAT` counts CPU writes. `e9k_debug_amiga_get_audio_frame` hands
over a frame (channel registers, peaks, samples) and starts the next. The struct is in `e9k-lib.h`.

**Host:** `libretro_host_amiga_audio.c` looks up the two exports, fetches a frame each vertical blank
(`target_amiga_onVblank`) while the window or the remote wants it, and keeps it for both.

**Remote:** `audio on|off`, `audio` (the frames since the last call: highest peaks, loops and CPU writes added up),
`audio mute <0-3> [on|off]`; MCP `e9k_chipset action=audio|audio_mute`. `make-amiga-test-adf.py --audio` plays a
known square wave on channel 0 (period 428, C-2, 8287 Hz on PAL, volume 64), and the tests check its registers,
rate, note, level, loops (518 a second), that it is on the left only, and that muting silences it.

## 8. Docking

Everything between the toolbar and the status bar is one `e9ui_dock` (`e9ui/e9ui_dock.c/.h`): a tree of splits (side by
side or stacked, any number of children, a grip between each pair) and tab groups (panels sharing a place, with a tab
strip when there are two or more). The panels are the old boxes, unchanged: registers, source, console (now with the
prompt under it), the emulator view (fixed: it cannot be left out), stack, memory, breakpoints, and the profiler
hotspots, checkpoints and trainer, which share one tab group instead of three thin rows.

- The arrangement is a short text, saved per system as `comp.dock.layout.<system>.<n>` (in pieces of 200 characters,
  since a settings value is at most 255): `H(...)` side by side, `V(...)` stacked, shares in thousandths,
  `T<active>(id,...)` a tab group. The default rebuilds today's layout:
  `H(700:V(200:reg,800:V(660:src,340:H(600:con,400:emu))),300:V(500:stk,300:mem,100:brk,100:T0(hot,chk,trn)))`.
- Unknown ids are dropped and panels a saved layout leaves out join its last tab group, so adding a panel later does
  not break saved layouts; a layout that does not parse, or lacks the emulator, falls back to the default.
- A collapsed box in a stacked split keeps its collapsed height, as with `e9ui_split`. All panels stay children of the
  dock, so `e9ui_findById`, focus, fullscreen and the boxes' own saved state work as before; the old split ratios
  (`upper`, `src_console`, `gdb_geo`, `left_right`, `right`) are no longer read.
- Moving: drag a panel's titlebar or tab. Over another panel, its edges put the panel beside it (half its space) and
  its middle or tab strip adds it as a tab; the dock's outer edges put it along the whole side (a quarter). A blue
  rectangle shows where it will go, and its name follows the pointer. A plain click on a titlebar still collapses
  the box. Splits inside splits of the same direction merge, so the tree stays flat.
- Right-click a titlebar or tab: Float or Dock it, Hide it (not the emulator), Show any hidden panel (it joins the last
  tab group), Reset layout. Hidden panels are saved after a `/` in the layout text. When the app sets a menu of its own
  (below), the dock opens none and the app's menu offers the same.
- Right-click anywhere (`e9ui_menu.c`, one global pop-up menu like any app's: submenus that open on hover, ticks, greyed
  items, separators, headers, arrow keys/Enter/Esc, a click outside closes it; drawn after tooltips, takes events first
  while open). `e9ui_menu_setContextProvider` names the function filling it for a point; a right press that no component
  claims (`e9ui_menu_claimRightClick`) opens it. e9k's (`context_menu.c`): the panel or tool window under the mouse
  (`e9ui_dock_panelAt`), View with every panel and tool window, its state and Locate/Docked/Floating/Hide, Reset layout,
  Settings, Core Options, Help. Console `menu [x y]` / `menu run <x> <y> <path>`.
  Over the emulator picture: Tools (the picture's own buttons for that system: zoom, DMA, Audio, Sprites, Planes, System,
  Stats, CRT...; the Amiga's Stats button moved there from the main toolbar), Pause/Run, Frame step/back, Save/Restore
  state, Screenshot, Capture mouse, Full screen, Speed, Sound, each with its key. A Menu hotkey (Shift+F10, in the hotkey
  settings) opens it from the keyboard, also while the Amiga has the mouse (it lets the mouse go).
  Each tool window can add its own options (`e9ui_windowSetMenuFiller`): they come first when the menu opens over it and
  in its View entry, with ticks for the current choice (zoom, pause, tabs, channels on or solo, glass, span...).
- Floating: the panel moves into an overlay window (`e9ui_window`, like AUDIO or Stats) where it was. The window's body
  is a small proxy that lays out, draws and passes events to the panel, which stays the dock's child, so
  `e9ui_findById`, saving and the panels' own settings work unchanged, and closing all overlay windows cannot destroy
  it (the panel docks again). Drag the panel's own titlebar inside the window over the dock to dock it; closing the
  window hides the panel. Floating windows are saved as `|id:x,y,w,h` after the layout and reopen on start.
- Console `layout` prints the layout and the panel ids; `layout reset|show|hide|float|dock <id>|set <text>`.
- Tool windows (AUDIO, Stats, Chipset Log, MORE DETAIL, FRAME CALLS, any `e9ui_window`) can be docked too, with no
  change to their code: the dock watches every overlay window that opens or closes (`e9ui_windowSetObserver`), and a
  docked window stays open but hidden (`e9ui_windowSetHidden`) while a panel (a box titled with the window's title over
  a view that lays out, draws and passes events to the window's body) shows it in the dock. Its id is `w_` and the
  title (`w_frame_statistics`). Right-click: Undock (the window shows again) or Close (the window closes); the menu
  also lists open tool windows to Dock. Closing a docked tool window leaves a placeholder that keeps its place, so
  reopening it later (the button, or `stats window`) puts it straight back in its tab; the placeholder takes no space
  and has no tab meanwhile, and is saved with the layout.
- `e9ui_window.c` gets the observer, `e9ui_windowGetTitle`, `e9ui_windowGetBody`, `e9ui_windowSetHidden` and
  `e9ui_windowRequestClose`; `e9ui_windowCloseTopOverlay` (Escape) skips hidden windows.
- `e9ui_box_getTitlebarRects` (new, in `e9ui_box.c`) tells the dock where a box's titlebar and fullscreen button are.
- One or two source panes: the SOURCE panel's right-click menu ("One source pane" / "Two source panes") or console `srcpanes 1|2` shows only the left code pane with all the width, for long lines with their notes; the right pane keeps its mode and place for when it comes back. Two is the default; saved as `comp.config.source_panes`. `e9ui_split_setSingle` (hides the second child and the grip) and `e9ui_dock_setMenuExtra` (an app item on a panel's menu) are the e9ui additions.
- Remote `layout` (same arguments as the console command) replies the layout text and every panel (id, title, where: docked, floating, hidden, window, closed), through `ui_layoutRun` / `ui_layoutPanel` in `ui.c`; MCP `e9k_layout`; remote_test's "window layout" group and a stats-window check in the Amiga statistics group.

## 9. Amiga hardware register names

Off by default: the settings dialog's **HW NAMES** box or console `hwnames on|off` (saved as `comp.config.hw_names`).

- The disassembly views (asm, symbols, hex) add `; NAME decode` after an instruction that uses a custom chip register
  ($DFF000-$DFF1FE) or a CIA register ($BFExx1 CIA-A, $BFDxx0 CIA-B), as an absolute address or the effective address the
  disassembler works out from the registers (`(a5,$0010) == $00dff010`). Since that uses the registers as they are
  now, the views and remote `disasm` also follow base registers line by line: after `lea $dff000,a4` (or `move.l
  #$bfd100,a3`), `move.w #$7fff,(a4,$009a)` is `INTENA: clear all`, until a4 is loaded with something else or the
  code ends (rts, rte, bra, jmp). Code scrolled in below its `lea` is not followed. The name has the custom chip window's colour
  for its register group; hovering the note shows the register's description and, for a known value, the custom chip
  window's full decode (`amiga_custom_regs_valueTooltipForOffset`).
- When the value written is known (`move #imm`, `clr`), it says what the write does: `COLOR00 = red ($F00)` with a
  swatch, `DMACON: set SPREN`, `INTENA: clear all`, `BPLCON0 = 5 planes lores`, `BLTCON0 = minterm $CA, use ABCD, A shift
  0`, `BLTSIZE = 20 words x 200 lines (starts the blit)`, `DIWSTRT = y $2C x $81`, `BPL1MOD = -40`, `AUD0PER = 428 (8287
  Hz PAL)`, `move.l` to a pointer pair as `BPL1PT = $012345` and to other pairs as both registers. CIA: `ICR: disable
  all`, `CRA = LOAD START`, and bit operations by line name (`CIAA PRA: set /LED (LED dim, filter off)`, `btst #6` as
  the port 0 fire button). `lea $dff000,a6` is `CUSTOM chip base`.
- `amiga_hw_names.c` has the parsing and decoding and no UI (it builds alone with `amiga_custom_regs*.c`);
  `amiga_hw_names_ui.c` draws the note, keeps the note positions for the hover tooltip and has the console command.
  The hooks are one call after each line in `source_pane_asm_view.c`, one in the source pane's mouse motion, and the
  checkbox and setting.
- Remote `disasm` lines carry `hw` on the Amiga (MCP `e9k_disasm` shows it after the line); console `hwnames
  <instruction>` names the register in any instruction text. remote_test writes two instructions to chip RAM and
  checks both.

## 10. Amiga library calls

Off by default: the settings dialog's **LIB NAMES** box or console `libnames on|off` (saved as `comp.config.lib_names`).

- The disassembly views add `; exec AllocMem(byteSize=#$400, requirements=#MEMF_CHIP|MEMF_CLEAR)` after `jsr
  -198(a6)` (or any `jsr`/`jmp -d(An)`), the library name in its own colour. Each argument is what the lines before
  put in its register: an immediate (`move.l #$10002,d1`, `moveq`, `clr`) with constant names for the well-known ones
  (`MEMF_*`, `MODE_OLDFILE`/`NEWFILE`/`READWRITE`, `SHARED_LOCK`/`EXCLUSIVE_LOCK`, `OFFSET_*`, `SIGBREAKF_CTRL_*`), a
  string for name arguments loaded with `lea` (`libName="dos.library"`), else the register or memory it was copied
  from (`file=d0`, `name=(a5,$0010)`); at the PC the registers themselves. Calls forget d0/d1/a0/a1; flow ends forget
  everything; an argument with nothing known shows its register (`byteSize/d0`). Hovering shows the library, offset,
  base register and each argument with its register and value.
- **LIB INLINE** (console `libnames inline on|off`, `comp.config.lib_inline`, off by default) also writes the name
  into the instruction: `jsr (a6,AllocMem)`, without the `== $addr`, and the comment drops the repeated name (`; exec:
  byteSize=#$400, ...`). Views call `amiga_hw_names_ui_prepareLine` before drawing a line (it runs the followers and
  returns the line to draw).
- Which library a register holds is followed line by line from the top of the view: `move.l 4.w,An` is exec; `lea
  name,a1` (the string read from memory) then exec OpenLibrary/OldOpenLibrary leaves that library in d0, and `move.l
  d0,An` takes it; `move.l _GfxBase,An` reads the pointer and checks for a library node there (`ln_Type` 9, 3 or 8,
  `ln_Name`); `move.l Am,An` copies. At the PC the register itself is read. Loading anything else, rts/rte/bra/jmp
  forget it. With nothing known, a6 calls show exec's name with a `?`.
- Offsets: `amiga_lvo_table.c`, generated by `tools/fd2c.py` from the NDK 3.9 `.fd` files (77 libraries, devices,
  resources and classes; 1,321 functions). `libnames fd <dir>` reads a folder of `.fd` files at run time (newer or
  other libraries replace or add to the table; saved as `comp.config.lib_fd_dir`).
- `amiga_lvo.c` has the table lookups, tracking and text and no UI; `amiga_hw_names_ui.c` draws its notes beside the
  hardware notes (a line with a hardware note keeps that).
- Remote `disasm` lines carry `lib` and `call` (the line with the name) on the Amiga (MCP `e9k_disasm` shows `lib`);
  console `libnames <instruction>`. remote_test writes an exec/OpenLibrary/dos sequence and an AllocMem/OpenLibrary
  one with arguments to chip RAM and checks each call.
- Next: library offsets in the source-file view, `jsr _LVOAllocMem(a6)` names.

## 11. Amiga SPRITES window

The overlay's **Sprites** button (beside Audio) or console `sprites on|off` opens a window that shows, every frame,
each hardware sprite the frame displayed: a row per channel 0-7, a card per use (a channel the copper or a DMA list
reuses down the screen shows each use), with the sprite enlarged in its own colours, `x y h`, the POS and CTL words,
where the control words came from (DMA list address, or the copper or CPU instruction that wrote SPRxPOS/CTL, with
symbols; not DMA is highlighted) and its palette swatches (16 for attached pairs, from the colours at its first line, so
a copper colour change between two uses shows). Clicking a card outlines that channel in the picture's sprite overlay
and opens its list in the memory view; hover for the full details. The header shows sprite DMA, and on AGA FMODE and
BPLCON4's sprite banks.

An attached pair's card shows each half alone in its own three colours, then the pair in fifteen. Zoom: Fit, 1x-8x
(header buttons, Ctrl+wheel, console `sprites zoom`); scrollbars both ways; hovering a picture names the pixel's colour
and, for a pair, each half's bits. Double-click a card for the detail view: the pictures as large as fit with a pixel grid
from 6x, the pixel under the mouse, and every line's DATA/DATB words (both halves for a pair) and who wrote them.
Dock/Float in the header.

Each channel row has an on box that hides it in the picture (Shift+click solos it), the same switch as the custom chip
window's Sprite 0-7 boxes. Pause/Live freezes what the window shows while the game runs on. Hovering a card outlines it
on the picture; right-clicking one saves it as a PNG. Row heights are held for a second, so a sprite that comes and goes
does not make the window jump. As on the chip, a copper or CPU write to SPRxDATB only latches: the DATA write arms the
line and takes the latched DATB.

- Core: `ami9000/libretro/e9k_sprites.c`, fed from `custom.c` (`do_sprite_fetch` for DMA, `SPRxPOS/CTL/DATA/DATB` for
  copper and CPU writes, the frame end at vsync) and off until `e9k_debug_amiga_set_sprite_window`; lines from several
  channels interleave, so each line records its sprite and the frame end groups them. AGA wide sprites keep all 64
  pixels. Colours read `custom.c`'s current registers (`custom_e9kSpriteColors`).
- Host: `libretro_host_amiga_sprites.c` fetches a frame each vblank while the window or remote wants it, and has the
  decoding (pixels, partner, colour). `amiga_sprites_ui.c` draws the window (an `e9ui_window`, so it docks as
  `w_sprites`).
- Remote `sprites on|off`, `sprites [pixels]` (with each line's source and the drawn channels), `sprites
  hide|show|solo <0-7>|all` (MCP `e9k_chipset action=sprites|sprite_hide`); remote_test checks it with
  `make-amiga-test-adf.py --sprites`.
- Next: BPLCON2 priorities, a uses-per-frame strip, break when a sprite list is written.

## 12. Amiga PLANES window

The overlay's **Planes** button (beside Sprites) or console `planes on|off` opens a window with two tabs.

**Bitplanes** shows the display mode and its registers (BPLCON0-4, FMODE, modulos, DDF, DIW, the lines fetched) and a
card per plane: an on box (Shift+click solos; the same switch as the Blitter Visualiser window's Bitplane boxes), the
plane's pointer at its first line with symbol, bytes a line, modulo, lines, pointer jumps (a copper reload or split
screen: a line whose pointer is not the last one plus the usual step), and the plane itself as the chip fetched it, line
by line from the core's per-line pointers. Hovering a pixel names its address and bit; clicking shows it in memory. With
Outline on, the picture shows the display window (dashed yellow), the fetched area (cyan) and the jumps (orange ticks).

**Blits** groups the blits that showed in the picture by the instruction that wrote BLTSIZE: blits, words, size,
channels, minterm and area per caller, each with its colour. Hovering a caller lights its blits on the picture; clicking
opens BLIT INFO and the code; right-click sets a breakpoint. **Colour by caller** colours the Blitter Visualiser's blits
by caller instead of by age. The tab needs the visualiser (Overlay mode) and offers to turn it on.

- Core: one export, `e9k_debug_amiga_hpos_to_video_x` (a DIW or DDF position to picture x); the plane pointers come from
  the existing `e9k_debug_amiga_get_video_line_states`.
- Host: `libretro_host_amiga_planes.c` (capture, plane pixels, blit grouping from `libretro_host_amiga_readBlitterVisSpans`),
  `amiga_planes_ui.c` (the window, an `e9ui_window` that docks as `w_planes`, and the overlay). `amiga_blittervis.c` gains
  colour by caller and a highlighted caller.
- Remote `planes`, `planes hide|show|solo <1-8>|all`, `blits on|off`, `blits bycaller on|off`, `blits` (MCP `e9k_chipset
  action=planes|plane_hide|blits`); remote_test checks them with `make-amiga-test-adf.py --planes`.
- Next: the playfield priorities and dual-playfield split in colour, DMA slots per line.

## 13. Amiga SYSTEM window

The overlay's **System** button (beside Planes) or console `system` opens a task-manager view of the machine:

- **Machine**: model, CPU (mode, VBR, stack pointers), chipset with its Agnus and Denise, the Kickstart (version, where it
  sits, ROM checksum, exec's id string, the file), the RAM configured, ExecBase, and the core's memory map with mirrors.
- **Memory**: exec's memory regions (range, MEMF type, priority, free, largest free chunk, a bar each) and the hardware RAM.
  Click one for its map: every known user of that memory on a coloured bar and listed: free chunks, task stacks and program
  segments, libraries and devices, bitplanes, copper and sprite lists, audio samples, disk DMA, the last blit, interrupt
  handlers, stack pointers, the PC, located modules. Click a user to see it in memory or as code.
- **Tasks**: every task and process (name, the CLI command, priority, state, stack range and how much is used, the signals
  it waits for, where its program is loaded), what the CPU runs now and whose stack it is on.
- **Libraries**: libraries, devices and resources with versions, bases and open counts.
- **Interrupts**: the CPU's interrupt vectors (exec's in ROM, or the program's own), INTENA/INTREQ/DMACON, exec's interrupt
  servers and handlers.

A line at the top says whether the OS still runs: running, multitasking stopped (Forbid), interrupts stopped (Disable),
taken over (a level 1-6 vector is no longer exec's) or gone (ExecBase at 4 no longer valid), and for a takeover the frame,
PC and reason. A game that shuts the OS down still shows the machine and the hardware's users of memory; exec's lists are
shown as they last were before the takeover. **Track from boot** follows the OS from the start so the takeover is caught;
**Break on takeover** pauses the machine at that moment. Both are off by default.

- Core: `ami9000/libretro/e9k_system.c`, two exports read on request: the running configuration with VBR, the stack
  pointers and INTENA/INTREQ/DMACON (`e9k_debug_amiga_get_system`), and the memory map as named bank runs
  (`e9k_debug_amiga_get_memory_map`).
- Host: `libretro_host_amiga_system.c` reads exec from RAM through the debugger's memory reads, only inside RAM/ROM
  banks and with every list walk bounded, judges the OS state, keeps the snapshot and works out the users of memory;
  `amiga_system_ui.c` draws the window (an `e9ui_window`, docks as `w_system`). One hook in the main loop
  (`libretro_host_amiga_systemPoll`) follows the OS while something wants it.
- Remote `system [all|machine|memory|tasks|libs|interrupts]`, `system owners [<start> <end>]`, `system track|break
  on|off`, `system reset` (MCP `e9k_system`); remote_test checks a running OS (the vasm disk's CLI program) and a takeover
  (the stress disk's own level 3 vector), with break on takeover.
- Next: an AllocMem/FreeMem log (who allocated what, by caller and task), write heat per region, a "code seen" map for
  programs without the OS, and Zorro boards from expansion.library's list.

## Video export

`video export <from> <to>|<from>-<to>|loop [<file|folder>] [scale=N]` (console and remote, MCP `e9k_video`; the stats chart's
Loop range menu, Export video..., with a save dialog) replays recorded frames from the time-travel history and writes every frame
with its sound: exact, whatever the encoding speed, and back to the frame it was on afterwards. The file type picks the output:
`.mp4/.mkv/.mov` (H.264 + AAC), `.webm` (VP9 + Opus) and `.gif` through an ffmpeg process (optional; found by `video ffmpeg`,
`$E9K_FFMPEG`, beside the exe or on the PATH: pictures are piped raw, the sound goes to a WAV and a second run joins them), `.wav`,
or a folder of `frame_000000.png`... + `audio.wav` with no ffmpeg at all. Pixels are repeated so none is lost (an Amiga frame's lines doubled), times `scale` (default: 540 lines or more), and the width
follows the core's aspect. New files `video_writer.c` (the file writing: open, add frame, add sound, close), `video_export.c` (the replay), `console_cmd_video.c`; hooks: `libretro_host_setAudioTap` (two lines in
the audio callbacks), `libretro_host_getTimingSampleRate`, `libretro_host_getAudioSuppressed`.

The window keeps drawing while it exports: from the GUI (console, the stats chart's **Export video** toolbar button for the
loop range, or its menu) the export is a job that `runtime_runLoop` runs about 40 ms at a time (`video_export_poll`), with a
progress window (bar, frames, elapsed and time left, Cancel; Esc cancels; `video export cancel`). Meanwhile the emulator stays
paused for the user: the loop runs no frames of its own, live input to the core is dropped (`libretro_host_setLiveInputBlocked`),
hotkeys and other console/remote commands wait, and it ends back on the frame it was on. Cancel aborts the writer (no part
files left). Remote `video export` still waits for the file (`wait=0` starts a job; `video export status|cancel`), as does the
console headless. The replay is `frame_stats_replayBegin/Step/End` (`frame_stats_replayFrames` is now those three in a row);
new file `video_export_ui.c`.

Live recording: `video record on [<file|folder>] [scale=N]` / `off` / `video record` (status) (console, remote, MCP `e9k_video
action=record_start|record_stop|record_status`) writes every frame the core runs forward, with its sound, while playing; no path
puts it in a `videos` folder beside the saves folder as `<game>-<date>-<time>.mp4` (PNGs + WAV without ffmpeg). The pictures are
encoded on a writer thread (x264 `veryfast`, a 16-picture queue; when it is full the picture before is repeated so sound and
picture stay together). In the GUI a **REC** toolbar button (every system, red and pulsing while recording), Record video in the
picture's right-click menu and a rebindable hotkey (`video_record`, Alt+R) start and stop it; the status bar shows a red
`REC 0:42`. New files `video_record.c`, `video_record_ui.c`; hooks: two lines around the core's frame in `runtime_executeFrame`,
one in `libretro_host_shutdown`, a poll in `runtime_runLoop`, the button in `ui.c`, a menu item in `context_menu.c`, a text in
`status_bar.c`.

## Live Amiga core options

- Settings > Core Options no longer restarts e9k for every Amiga option. The core already re-reads its options whenever
  the host reports a change and applies most to the running machine (`update_variables`: sound separation, filter and
  interpolation, video resolution and line mode, crop and position, CPU speed and compatibility, blitter, floppy speed
  and sounds, gamma, mouse, mapper...), so only the keys that take effect at start-up (model, Kickstart, cartridge,
  memory sizes, CPU/FPU model, Hz-change lock, colour depth, WHDLoad and boot-HD options) still mean "Save and Restart"
  (`target_amiga_coreOptionNeedsRestart`). On Save, `target_amiga_applyCoreOptions` drops the old `puae_` overrides
  before re-reading the .uae (`libretro_host_clearCoreOptionsWithPrefix`), so an option set back to its default also
  goes back live.
- Console `coreopt` lists the options changed from their defaults (`coreopt all [text]`: all), shows one with its values
  or sets one on the running core (`coreopt <key> <value|default>`; not saved). Checked: stereo separation 100% -> 0%
  changes the output from L 11332 / R 550 to 5888 / 5888 on the `--audio` disk; lores/auto changes the picture between
  360 and 720 wide, the same as starting in lores.

## Game pad set-up made plain (Amiga)

- The pad always drove libretro port 0, the Amiga's joystick port, but the options were called "Port 1/2 Device" (Amiga
  numbering is the other way round), sat at the end of the Input category after the core's mappers and key bindings,
  had no help text and asked for a restart. Now: "Joystick Port (Amiga port 2): game pad" and "Mouse Port (Amiga port 1)"
  head the Input category (`core_options.c` puts a target's own options first and keeps their help), the help gives the
  button layout per device, and a change applies at once (`retro_set_controller_port_device` refreshes UAE's input).
  Option keys are unchanged, so saved per-game settings still apply.
- More of the pad is used: triggers (SDL axes, passed to targets as `E9UI_CONTROLLER_BUTTON_TRIGGERLEFT/RIGHT`) are
  RetroPad L2/R2 on the Amiga, the left/right mouse buttons in PUAE's default mapper; stick clicks L3/R3; Elite paddles
  copy A/B/X/Y. Mega Drive and Neo Geo ignore the new buttons.
- Console `pad`: the open pad, the port and device it drives and what every button sends (on the Amiga, what it means
  for a joystick or CD32 pad); `pad test` prints each press; `pad port automatic|joystick|cd32pad|mouse` sets the
  joystick port live and saves it for the game.

## Fonts

Settings > **Fonts** picks the font and size of the interface and of code (source, disassembly, memory, registers, stack,
console) separately: Roboto Mono weights, fonts found on the system, or any .ttf/.otf file. Changes show at once; Save keeps them,
Cancel puts them back. Code takes monospaced fonts only. The defaults are the fonts and sizes from before, and nothing is saved
unless changed. Console `font` does the same.

- New: `fonts.c/.h` (choices, checks, settings), `fonts_ui.c/.h` (the page), `console_cmd_font.c`.
- e9ui: `theme.text.code`, used by the code panels; `e9ui_reloadFonts`; a layout scale that follows the interface font's size
  (`e9ui_theme_setLayoutScale`, in `e9ui_scale_px`; never below 1), with row widths and open floating windows following a change.
- Settings: when the dialog scrolls it has room below the last row, so that row can be scrolled clear of the buttons.
- Tested on Windows; the font folders for Linux and macOS are untested.

## Which build this is

`version.c`: the window title, F1 Help footer, console start-up line, `--version`, console `version` and remote `status`
show the version (from `assets/release_minor.txt`, as the help did), the commit (`-dirty` when built with uncommitted changes) and the build date. The Makefile
writes `version_git.h` only when the commit changes, so an unchanged tree does not rebuild.

## Small fixes found along the way

- `Makefile`: `mkdir -p` before copying the exe; `make w64` failed on a fresh checkout without it.
- `Makefile`: the release package's fixed DLL list (`RELEASE_W64_DLLS`) no longer matches current MSYS2, where SDL2 is
  sdl2-compat (it loads SDL3.dll at run time) and SDL2_image and freetype pull in about 30 more DLLs; a package built
  with it does not start without MSYS2. `tools/w64-copy-dlls.sh` now works the list out from the exe's imports (43 DLLs
  here, `libssp-0.dll` no longer among them); `make w64-dlls` puts them beside the exe for double-click runs.
- The game's debug-console text now also reaches the remote log (`runtime.c`); it bypassed `debug_printf`.
- A client that disconnects can't kill the debugger with SIGPIPE (`MSG_NOSIGNAL` / `SO_NOSIGPIPE`).

## Known limits

- The Mega Drive core (picodrive) doesn't emulate address errors, so `run` can't catch those there.
- `run` reads the vector table from address 0 (the cores don't report VBR); `vbr=` overrides.
- C programs with gcc debug info (locals through `eval`) are untested: no gcc 68k toolchain was available.
- Symbol modules under WHDLoad are untested live (the search doesn't depend on the loader).
- Only Windows (MSYS2) and Linux (CI) have been built; macOS has not.
- Frame statistics: bus figures are Amiga-only; CPU work from fast RAM does not show in them; an unchanged
  picture, or drawing straight into the visible screen, gives no new frames; copper colour cycling reads as
  full rate. The chart window does not remember its size and position yet. The **Stats** button on the main
  toolbar (Amiga only) shows or hides the chart; recording starts with the chart's Record button and carries on with
  the chart closed, while the button pulses red.
- A state saved part-way through an Amiga frame can run on one frame out after loading.
- A replay can end a frame one tight-loop pass (a few cycles) later than the original run: restore jitter in the
  core. The exact-replay test therefore uses the stress disk without the `tick` call chain. A core limit, not a
  test problem.
- The call log and NTSC timing are Amiga-only. The A1200 model's blitter phase stalls on the stress disk, so the
  NTSC/60 Hz tests run on an A600.
- Neo Geo is untested, and so are the Amiga core fixes on Linux and macOS.
- The GUI seek bar and frame step back have not been retried by hand since the replay fixes.
- Real-time pacing: after fast-forward the full sound queue can hold the emulation for up to about 0.15 s while
  it plays out (untested). With stats recording, single frames still take up to about 25 ms (history and
  statistics work on the main thread); catching up hides it.

## Merging upstream `ce1405c`

Upstream's `ce1405c` (Amiga frame timing trace, palette tools, opt-in repack) merged with five conflicts, each
both sides adding lines next to each other; both were kept:

- `ami9000/Makefile.common`: `e9k_calllog.c` and upstream's `e9k_frame_timing.c`.
- `e9k-debugger/Makefile`: upstream's `E9K_ENABLE_REPACK` block and this branch's `E9K_ENABLE_REMOTE`.
- `debugger.c`: both includes; at start-up the remote server starts first, then upstream's repack/intro block.
- `runtime.c` (`runtime_runLoop`): upstream's `replayPaused`, then `time_travel_reset()`, then the loop with
  `loop_timing_passBegin()` before upstream's repack checks.
- `ui.c`: upstream's Repack button and this branch's Replay, speed and Autostep buttons.

One change on top: part 6 runs up to four frames a pass, so in a repack build `runtime_shouldStopCatchUp()` also
stops at the pass where `repack_replayFinished()` becomes true. Without it a repack replay could overrun its end by
up to three frames. Only that pass stops, so running on after the inspection pause still catches up.

Tested after the merge: `make w64 E9K_ENABLE_REMOTE=1` (with ami9000) and a separate `E9K_ENABLE_REPACK=1` build;
`remote_test.py --kickstarts`: 367 passed; `repack_time_test` and `repack_core_test` pass. **Found in upstream, on
Windows:** `repack.c` opens files with `fopen(..., "wbx")`, and MinGW's msvcrt rejects the C11 `x` mode, so
`repack_test` and `repack_cli_test` fail on pure upstream too ("duplicate or unwritable ZIP entry"). With an
`_open(_O_CREAT | _O_EXCL)` + `_fdopen` stand-in, `repack_test` passes and the CLI replay pauses exactly at its end
frame; the CLI test's cleanup check still fails on Windows, because `terminate()` kills the process before it can
remove its temporary folder.

## Also in the branch

- `CLAUDE.md`: notes for AI assistants working in the repository (build, run, remote control). Optional.
- `.gitignore`: `CLAUDE.local.md` (machine-specific notes) and `__pycache__/`.
- Licensing: new files carry their author's copyright and the project's GPLv2; upstream files that were changed
  keep Enable Software's copyright and gain a short "Modified ... by" notice (GPLv2 section 2a).

Any part can be sent as patches, or taken straight from the branch.

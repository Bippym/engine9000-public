# engine9000

A 68k/Z80 debugger and profiler (`e9k-debugger`) with built-in Amiga (`ami9000`), Neo Geo
(`geo9000`) and Mega Drive (`mega9000`, a git submodule) libretro cores. Machine-specific
notes (install paths, personal projects) belong in `CLAUDE.local.md`, which is not committed.

## Build

See README.md, Building. On Windows the build runs in an MSYS2 MINGW64 shell; from PowerShell:

```powershell
$env:MSYSTEM='MINGW64'; $env:CHERE_INVOKING='1'
& C:\msys64\usr\bin\bash.exe -lc "make w64 E9K_ENABLE_REMOTE=1 -j`$(nproc)"                  # everything (first build is long: ami9000 LTO)
& C:\msys64\usr\bin\bash.exe -lc "make -C e9k-debugger w64 E9K_ENABLE_REMOTE=1 -j`$(nproc)"  # debugger only
# The remote control is opt-in: without E9K_ENABLE_REMOTE=1 it is left out (remote.h stubs its hooks) and
# --remote-port, e9k-ctl.py and the e9k MCP server cannot connect. Use a separate W64_BUILD_DIR when
# switching, since a changed flag does not rebuild existing objects.
```

Run long builds in the background. The exe is locked while the debugger runs, so quit it
before relinking. `make -C e9k-debugger w64-dlls` copies the MinGW DLLs it needs beside it (`tools/w64-copy-dlls.sh`:
from its imports, plus SDL3.dll for MSYS2's sdl2-compat), so it starts by double-click; the release package does the same. Outputs: `e9k-debugger/e9k-debugger(.exe)` and `e9k-debugger/system/` cores.

## Run

- System flags: `--amiga` (`--uae`, `--hunk`), `--neogeo` (`--rom`, `--elf`, `--source-dir`),
  `--megadrive` (`--rom`). `--headless`, `--warp`; `e9k-debugger --help` lists everything.
- Neo Geo needs a BIOS in the system folder and Amiga a Kickstart ROM; neither is in the repo.
  Mega Drive needs no BIOS. `.uae` configs name the Kickstart with `puae_kickstart=` and disks
  with `floppy0=`, `filesystem2=`, `hardfile2=`.
- e9k saves its settings to `%APPDATA%\e9k-debugger.cfg` (or `~/.e9k-debugger.cfg`) on exit, unless
  `$E9K_CONFIG_FILE` names a file or an `e9k-debugger.cfg` sits beside the exe (portable mode; release
  packages ship an empty one). Never
  let test runs touch the user's: use `tools/e9k-ctl.py launch` / `e9k_launch`, which give each
  run its own settings file and floppy copies. Hard drive folders and HDFs run in place (listed
  as `live_hard_drives`); say so when a game may write to them.

## Driving it (remote control)

`e9k-debugger/remote.c` is a localhost TCP server enabled by `--remote-port` or the GUI's Remote toolbar button
(`remote_ui.c`; remembered in the user's settings, so with it left on, port 9000 is taken and `e9k_launch` needs another `port`). The `e9k` MCP
server (`tools/e9k_mcp.py`) wraps it as `e9k_*` tools: prefer those when registered. From a shell:

```bash
python tools/e9k-ctl.py launch --system-dir <kickstarts> -- --amiga --uae game.uae
python tools/e9k-ctl.py frames 250 | screenshot out.png | click left | key space
python tools/e9k-ctl.py regs | read <addr> <len> | write <addr> <hex> | disasm <addr> [n]
python tools/e9k-ctl.py console break <addr|symbol> && python tools/e9k-ctl.py resume && python tools/e9k-ctl.py wait 5000
python tools/e9k-ctl.py savestate s.state | loadstate s.state | log
python tools/e9k-ctl.py stop
```

Source-level debugging: launch with the program's debug info (`--elf` / `--hunk`), `--source-dir` and
`--toolchain-prefix` (vasm hunks: `./system/v-hunk-`); then paused replies carry `src_file`/`src_line`/
`src_text`, and `source`, `stack`, `eval`, `step`/`next`/`finish` work (MCP `e9k_source`, `e9k_step`).
`tests/amiga/vasm` is a ready test program (`load9000 --break` stops at `main`; needs Kickstart 2.0+).

Run until: `run [at=LOC] [text=STR] [frames=N] [timeout=ms]` resumes until a CPU exception (caught by
default via one-shot breakpoints on the vector table's handlers; frame decoded), a breakpoint/watchpoint,
`at`, debug-console text, frames or timeout, and says which (MCP `e9k_run_until`).
`tools/make-md-test-rom.py --crash illegal|address|zerodiv` makes a ROM that faults (picodrive does not
emulate address errors, so use the Amiga for those).

Regression baselines: launch with `--make-smoke DIR`, drive the game, `smoke mark`, one more frame, quit;
after a change, `e9k_remote.smoke_compare()` replays the inputs against the new build and reports the first
differing frame (MCP `e9k_regression` record/finish/compare).

Time travel: `history` (rolling state buffer, on after `e9k_launch`, 1 GiB by default; AGA Amiga costs 60-155 KB per
frame, so as little as 35 s of exact frames per 512 MB, and can halve emulation speed), `seek <frame>` / `rewind <n>`, and `run rewind=N` re-run from
before a crash. Every input reaching the core (window or remote) is journalled and replayed on the same frames
after a seek, also after the UI's seek bar. The same commands are console commands in the UI (MCP
`e9k_time_travel`; `make-md-test-rom.py --input` is an input-dependent test ROM). Console `speed <factor>` (or the
toolbar speed button) plays at 0.05x-8x, sound muted away from 1x (`runtime_setPlaybackSpeed`).

Step player: console `autostep <rate> [line|instr|over]` / `autostep off` (toolbar **Autostep**: click faster, Shift
slower, Ctrl changes the step kind) steps by itself at N steps a second, refreshing code, registers and memory; seek back
first to watch a recorded run replay with its inputs. Breakpoints, watchpoints and Continue stop it (`step_player.c`,
hooked from `runtime_runLoop`). Remote `trace [n=N] [mode=] [until=LOC]` returns N steps in one reply with changed
registers (MCP `e9k_trace`); use it instead of repeated `e9k_step`.

Frame statistics: `stats on` (per-frame Amiga DMA load by owner and game frame rate from displayed bitplane-buffer swaps, copper hash for games that never swap;
a third to half slower; an unchanged picture is not a new game frame), `stats slow` lists the longest game frames (MCP `e9k_stats`). In the GUI, the Amiga's
**Stats** button (beside Chipset Log; pulses red while recording, also with the chart closed) or console
`stats on` opens a floating chart window (bus owners stacked to the whole bus with a bus-busy line, or lines; game frame rate; slow game frames in red; legend toggles; click to seek; 10 s span that
scrolls, `stats span`, Pause/Record button / `stats pause|record` (record clears stats and history), wheel zoom, Shift+wheel pan, overview strip; `stats keep` sets how much is kept). Slowdown log: `stats episodes` lists stretches slower than usual, each against the
frames around it (bus busier or not, owners and writes that changed, markers); the chart's **More detail** button,
right-click on the chart or `stats slowdowns` opens the MORE DETAIL window (`frame_stats_profile_ui.c`): the episodes, a
details pane for the selected one (fps, frames lost, bus and owners, blits, writes, interrupts, swap line, likely cause,
markers, what grew in CPU time), and an episode's arrow profiles it: `stats profile <#>` replays it and the frames before it
from history with the profiler on (`frame_stats_profile.c`); functions/labels/lines/addresses during against around and the
change, rows open to their hottest lines, click: source pane, right-click: disassembly, breakpoint, copy, seek or autostep
from the episode's start; the selected profile shows as heat in the source and disassembly views (`profile_heat.c`),
`stats export f.csv`, `stats markers [prefix]` (game debug text as chart markers) (`frame_stats_episodes.c`); `stats report f`
(chart **Export** button) writes f.html + f.json with every episode's figures, pictures and profiles (`frame_stats_report.c`),
`tools/e9k_stats_compare.py a.json b.json` (MCP `e9k_stats action=compare`) compares two runs. Blit list: `stats blits <frame|from-to|#ep> [all]`
(MCP `e9k_stats action=blits`, report `blits=N`) replays a game frame with the register log and DMA recorder on and lists
each blit: who wrote BLTSIZE, WxH, channels, minterm, pointers, start/end raster position and the blitter DMA cycles it used
(estimated as words x channels when the blitter is not cycle-exact), grouped by caller, with repeats flagged
(`frame_stats_blits.c`; episode replays share `frame_stats_replayFrames` in `frame_stats_profile.c`). Phase waterfall:
`stats waterfall <frame|from-to|#ep>` (MCP `action=waterfall`) cuts the longest game-loop pass of those frames at phase
markers (the game's `move.w #id,$dff1fe` writes, or PCs set with `stats phases add <sym> [name]`, caught with breakpoints
during the replay only) into phases with lines, ms, blits, blit DMA and interrupts, and which crossed VBL; also in the report
and the MORE DETAIL window (`frame_stats_phases.c`). The stress disk writes markers 1-4 (loop, work, wait, swap). Time per
routine: `stats calls <frame|from-to|#ep> [diff]` (MCP `action=calls`, report `calls=N`) replays a game frame with the core's
call log on (`ami9000/libretro/e9k_calllog.c`: calls, returns, exceptions with cycles and A7; one hook in `newcpu.c`
ExceptionX) and builds the call tree (`frame_stats_calls.c`: returns matched by stack pointer, interrupts as entries):
inclusive/self ms and calls per routine, diff against a normal game frame; in the GUI it opens the FRAME CALLS window (flame
chart on the raster, tree, by routine; `frame_stats_calls_ui.c`), also from MORE DETAIL's "Calls" button. The stress disk
calls tick (200 dbf passes) -> tick_inner (400), so tick_inner's self time is twice tick's. PAL and NTSC:
the per-frame tools take lines a frame, colour clocks a line and the chipset clock from the core
(`e9k_debug_amiga_read_timing` in `e9k_calllog.c`, `amiga_timing.c` on the host), so NTSC machines and PAL ECS/AGA
machines a game switches to 60 Hz (BEAMCON0; PUAE then runs the NTSC clock) read right; "a pause" is a game frame of a
second or more. `make-amiga-test-adf.py --60hz` makes a disk that switches to 60 Hz; the tests run NTSC and 60 Hz on
an A600 (the A1200 model's blitter phase stalls on the stress disk). Records also count blits, blit
words, interrupt acks and the buffer-swap line per frame. `tools/make-amiga-test-adf.py`
writes a bootable stress-test disk with known phases (light, blitter, copper, CPU).

Exact frames and restores on the Amiga need this branch's ami9000 (`make -C ami9000 platform=win
CC=x86_64-w64-mingw32-gcc`, about 9 minutes); rebuild it after switching from an upstream checkout.

Tests: run `python e9k-debugger/tests/remote_test.py` after changing remote.c, module.c or the tools (add
`--kickstarts <dir>` for the Amiga source-level checks). CI (`.github/workflows/remote-control.yml`) builds
on Ubuntu and runs it on every push.

Symbols for relocated code (Amiga programs load anywhere): `console module load <name> <hunk-or-binary> [map]`
finds the program in RAM by its bytes; then names work in `break`, `read`, `disasm`, and replies
carry `pc_sym`. `module watch` (or `--module name=file[,map]`, `e9k_launch modules`) keeps finding it as it loads and moves
(`module_poll` in the main loop); `module range <name> <start|sym|[sym]> <len> [offset] [map]` names a buffer such as an
arcade ROM copy (`rom+$1234`). Maps: vlink `-M` output (UTF-16 too) or `OFFSET NAME` lines. `module.c` /
`console_cmd_module.c`; MCP `e9k_module` (watch, range).

Main loop speed: console `looptime` reports the last second (emulated fps against real time, passes, ms per phase:
events, emu, remote, draw, present/vsync, extra windows; audio underruns/overflows). `runtime_runRealTimeFrames()`
runs up to 4 catch-up frames per pass and steers by the audio queue (~60 ms kept queued), so slow UI drawing lowers the
picture rate, not the emulation speed (`loop_timing.c`).

Insight beyond the CPU: `profile` (sampling profiler, report grouped by module symbols; MCP
`e9k_profile action=run`), `checkpoints`, and for the Amiga `custom` (register values and who wrote
them), `copper list|frame`, `customlog` (MCP `e9k_chipset`).

Amiga AUDIO window (`amiga_audio_vis.c`, overlay **Audio** button beside Chipset Log; drawing copied from
`neogeo_audio_vis.c`): a meter per Paula channel with volume, ProTracker note, Hz (chipset clock / period), DMA/CPU/off,
tooltip with the sample address and symbol; output L/R meters and spectrum; mute boxes shared with the custom chip
window's Audio 0-3 (`amiga_custom_ui_setAudioChannelEnabled`). Core: `ami9000/libretro/e9k_audio.c` (hooks in
`audio.c` and `retro_audio_queue`, off until `e9k_debug_amiga_set_audio_vis`); host: `libretro_host_amiga_audio.c`
fetches a frame each vblank while the window or remote wants it. Remote `audio on|off`, `audio` (frames since the last
call), `audio mute <0-3> [on|off]` (MCP `e9k_chipset action=audio|audio_mute`); `make-amiga-test-adf.py --audio` plays
a square wave on channel 0 (period 428 = C-2, 8287 Hz PAL).

Amiga hardware register names (`amiga_hw_names.c`: parsing and decoding, no UI; `amiga_hw_names_ui.c`: drawing, hover
tooltip, console): off by default (settings HW NAMES checkbox, console `hwnames on|off`, saved as `comp.config.hw_names`).
The disassembly views (asm, sym, hex; not Z80 or copper) draw `; NAME decode` after an instruction that uses $DFF000-$DFF1FE
or a CIA register ($BFExx1, $BFDxx0; absolute, `(An,$d)` after a `lea $dff000,An` seen earlier in the view, tracked
until An changes or rts/rte/bra/jmp, `amiga_hw_names_annotateCtx`; else the `== $addr` effective address), the name in the custom chip
window's colour, a swatch for colours; hover for the description and `amiga_custom_regs_valueTooltipForOffset`'s
decode. Writes with a known value are decoded (COLORxx, DMACON/INTENA/INTREQ/ADKCON set/clear, BPLCON0/1, BLTCON0/1,
BLTSIZE, DIW, mods, AUDxPER/VOL/LEN, DSKLEN, copper strobes, `move.l` pointer pairs, CIA ICR/CRA/CRB and PRA bits).
Remote `disasm` lines carry `hw` on the Amiga whether or not the view shows it. remote_test checks it in the audio group.
Library calls (`amiga_lvo.c`, table `amiga_lvo_table.c` from `tools/fd2c.py` over the NDK 3.9 .fd files): off by default
(LIB NAMES checkbox, console `libnames on|off`, `libnames fd <dir>` for more .fd files; `comp.config.lib_names`,
`lib_fd_dir`, `lib_inline`). `jsr -198(a6)` is drawn `; exec AllocMem(byteSize=#$400, requirements=#MEMF_CHIP)`, each
argument as the lines before set it (`amiga_lvo_ctx_t.reg`: immediates with MEMF_/MODE_/OFFSET_/lock/SIGBREAKF names,
lea'd strings, the source register or memory; `byteSize/d0` when unknown); `libnames inline on` (LIB INLINE) also draws
`jsr (a6,AllocMem)` (`amiga_lvo_rewrite`, via `amiga_hw_names_ui_prepareLine` before each line). The library in each register is
followed through the view (`move.l 4.w,a6`, `lea name,a1` + OpenLibrary + `move.l d0,An`, a library pointer loaded from
memory, register copies; the register itself at the PC); unknown a6 calls show `exec? ...`. Remote `disasm` lines carry
`lib` and `call`; checked in remote_test's audio group.

Docking: the main window's panes sit in an `e9ui_dock` (`e9ui/e9ui_dock.c`, built in `ui_build`): splits and tab groups
over panels with short ids (reg, src, con, emu, stk, mem, brk, hot, chk, trn), saved per system as
`comp.dock.layout.<system>.<n>`; the layout text is described in `e9ui_dock.h`. `emu` is fixed. Panels move by dragging
their titlebar or tab; right-click one to float, dock, hide or show panels or reset. Floating panels are overlay windows
whose body is a proxy (the panel stays the dock's child). Console `layout [reset|show|hide|float|dock <id>|set <text>]`.
Tool windows (any `e9ui_window`: AUDIO, Stats, ...) dock as panels `w_<title>` (`layout dock w_frame_statistics`): the dock
observes windows opening and closing (`e9ui_windowSetObserver`), hides a docked window and shows its body in a box; a
closed one leaves a placeholder, so reopening it docks it again. Remote `layout` (same arguments; replies the text and every panel's `where`: docked,
floating, hidden, window, closed; MCP `e9k_layout`), checked by remote_test's "window layout" group. The SOURCE panel's two code panes can be one (the left, full width): console
`srcpanes 1|2`, the SOURCE titlebar's right-click menu (`e9ui_dock_setMenuExtra`), saved as `comp.config.source_panes`;
`e9ui_split_setSingle` hides the second child and the grip. Two is the default.

Protocol and command reference: `e9k-debugger/docs/remote-control.md`.
`tools/make-md-test-rom.py out.bin` writes a BIOS-free Mega Drive test ROM for checking the interface.

When you add a remote command, update the `help` list in `remote.c`, the docs table, the MCP
tools in `tools/e9k_mcp.py` if it should be one, and this file. `tools/e9k_remote.py` is the
shared Python library (send, launch, stop). After changing the MCP server, sessions need a
restart (or `/mcp` reconnect) to pick it up.

## Code map

- `e9k-debugger/runtime.c`: main loop (`runtime_runLoop`); `remote_poll()` is called there each iteration.
- `e9k-debugger/console_cmd*.c`: console commands; `console_cmd_sendLine()` runs one line.
- `e9k-debugger/libretro_host*.c`: core host API (memory, regs, breakpoints, input, save states, frame buffer).
- `e9k-debugger/module.c`: relocatable symbol modules (hunk parser, RAM search, name lookups).
- `e9k-debugger/frame_stats.c`: per-frame DMA and game-frame statistics (hooked from `time_travel_beforeFrame`
  and the Amiga custom-register log in `emu_ami.c`); `frame_stats_ui.c`: the chart window (an e9ui overlay window).
- `e9k-debugger/time_travel.c`, `input_journal.c`, `console_cmd_history.c`: seek/rewind over `state_buffer.c`,
  the input journal (hooked in libretro_host's input setters), and the console commands.
- Dependencies between parts: `time_travel.c` knows nothing of its users (observer hook); frame statistics
  build on it; `remote.c` uses all parts. Keep it that way so parts can be merged alone.
- `e9k-debugger/amiga_logger.c`: the core's register logger switch, shared by the log window, remote and stats.
- `e9k-debugger/cli.c`: command-line options. `debug.c`: console output (also forwarded to the remote log).
- `e9k-debugger/tests/`: smoke and UI tests (`make test`, macOS/Linux oriented).

## Conventions

- C99, 4-space indent, `module_functionName` naming, return type on its own line.
- Keep upstream-merge friendliness: prefer new files and small hooks over large edits to upstream files.

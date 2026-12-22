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

Version (`version.c`): the release (`assets/release_minor.txt` + 1), the commit (-dirty: uncommitted changes; `version_git.h`, written by
the Makefile only when it changes) and the link date. Shown in the window title, the F1 Help footer, the console at start-up,
`--version`, console `version` (also the core's version) and remote `status`.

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
**Stats** button (over the picture beside System, and the picture menu's Tools; pulses red while recording, also with the chart closed) or console
`stats on` opens a floating chart window (bus owners stacked to the whole bus with a bus-busy line, or lines; game frame rate; slow game frames in red; legend toggles; click to seek; 10 s span that
scrolls, `stats span`, Pause/Record button / `stats pause|record` (record clears stats and history), wheel zoom, Shift+wheel pan, overview strip; `stats keep` sets how much is kept; keys once the window is clicked (keyboard focus, so docked too and never a focused console's; no hotkey uses them): Left/Right step 1 frame (Shift 8), Up/Down next/previous new
game picture (Shift: slowdown episode), I/O or Shift+drag mark a loop range, **Loop**/Space plays it over and over
(`stats loop`, `frame_stats_ui_loopPoll` in `runtime_runLoop`; Loop range > Export video... writes it out, see Video export); **Glass** button / `stats glass on|off|<10-90>` (off by default, saved as `comp.frame_stats_ui.glass`) makes the part of the window over the game picture see-through, solid again under the mouse: `e9ui_windowSetBackgroundAlpha` / `e9ui_windowFillSeeThrough`, picture rect from `emu_getVisibleVideoRect`). Slowdown log: `stats episodes` lists stretches slower than usual, each against the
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

Video export: console/remote `video export <from> <to>|<from>-<to>|loop [<path>] [scale=N]` (`video_export.c` drives `video_writer.c`, which does the files: open/addFrame/addAudio/close; `console_cmd_video.c`;
MCP `e9k_video`) replays the frames from the history with `frame_stats_replayFrames` (sound muted, then back where it was) and
writes each frame's picture (`libretro_host_getFrame`) and sound (`libretro_host_setAudioTap`, before muting): `.mp4/.mkv/.mov`
(H.264 + AAC), `.webm`, `.gif` through an ffmpeg process (pictures piped raw, sound to a WAV, then a second ffmpeg run joins them),
`.wav`, or a folder of PNGs + audio.wav (no ffmpeg). ffmpeg: `video ffmpeg <path>` (saved as `comp.config.ffmpeg`; `auto` forgets it), `$E9K_FFMPEG`, beside the exe, or the PATH.
No path in the GUI opens a save dialog; the stats chart's toolbar **Export video** button and Loop range menu export the loop range.
In the GUI the export is a job (`video_export_begin`, `video_export_poll` in `runtime_runLoop`, ~40 ms of replay a pass over
`frame_stats_replayBegin/Step/End`) with a progress window (`video_export_ui.c`: bar, frames, time left, Cancel/Esc; `video export
cancel`); meanwhile the loop runs no frames of its own, live input is dropped (`libretro_host_setLiveInputBlocked`), hotkeys are
swallowed and other console/remote commands refused; it ends back on the frame it was on. Remote `video export` (and the console
headless) waits for the file; `wait=0` starts a job, `video export status|cancel` (MCP `action=export_status|export_cancel`).
Live recording: `video record on [<path>] [scale=N]` / `off` / `video record` (status) (`video_record.c`, hooked around
`_libretro_host_runOnce` in `runtime_executeFrame` for frames run forward, not restores or `frame_stats_isReplaying()`
replays; stopped by `libretro_host_shutdown`) writes every emulated frame and its sound; no path: `videos/<game>-<date>-<time>.mp4`
beside the saves folder. `video_writer_openOptions` with `threaded` encodes on a writer thread (16-picture queue, x264
`veryfast`); when full it waits 10 ms, then repeats the picture before (`held`; `lost` after 2 s). Range export is
refused while recording (one audio tap). MCP `e9k_video action=record_start|record_stop|record_status`.
In the GUI (`video_record_ui.c`): the toolbar **REC** button (every system; red and pulsing while recording, whoever started it:
`video_record_ui_poll` in `runtime_runLoop`), the picture menu's Record video / Stop recording video (ticked while on) and the
rebindable `video_record` hotkey (Alt+R) start and stop a recording to the default file; the status bar shows a red `REC m:ss`
(real time) with `HELD:n` / `LOST:n` once there are any; stopping prints the file in the console and a transient message.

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

Amiga SPRITES window (`amiga_sprites_ui.c`, overlay **Sprites** button beside Audio, console `sprites on|off`): every hardware
sprite each frame shows, a row per channel and a card per use (a channel reused down the screen shows each use): enlarged
picture, x/y/height, POS/CTL, source of the control words (DMA list, or the copper/CPU instruction, with symbol), palette
(colours at its first line, so copper changes show; 16 when attached). An attached pair's card shows the even and odd halves
alone (3 colours each), then `=` the pair (15). Zoom Fit/1x-8x (header, Ctrl+wheel, console `sprites zoom`, saved as
`comp.amiga_sprites_ui.zoom`); scrollbars both ways (Shift+wheel sideways); hover a pixel for its colour and bits; double-click a
card for the detail view (as large as fits, grid from 6x, every line's DATA/DATB, Esc/Back returns); header Dock/Float
(`layout dock|float w_sprites`). Click outlines that channel in the sprite overlay and shows its list in memory; hovering a
card outlines it too. Each row has an on box hiding the channel in the picture (Shift+click: solo), shared with the custom
chip window's Sprite 0-7 boxes (`amiga_custom_ui_setSpriteChannelEnabled`); header Pause/Live freezes the window; right-click
a card writes it as a PNG; row heights are held for a second so a channel that comes and goes does not shift the rows.
Console `sprites pause|live`, `sprites hide|show|solo <0-7>`, `sprites all`. A copper/CPU DATB write only latches, as on the
chip: the line is armed by the DATA write (each line records its source; the detail view shows it). Core: `ami9000/libretro/e9k_sprites.c` (hooks in `custom.c`: `do_sprite_fetch`, `SPRxPOS/CTL/DATA/
DATB`, vsync; off until `e9k_debug_amiga_set_sprite_window`); host: `libretro_host_amiga_sprites.c`. Remote `sprites on|off`,
`sprites [pixels]` (with `line_sources` and `channels_enabled`), `sprites hide|show|solo <0-7>|all` (MCP `e9k_chipset
action=sprites|sprite_hide`); `make-amiga-test-adf.py --sprites` shows a DMA sprite reused at y $40
and $90 (colour 17 green, then red from the copper at $80), a copper-written one on channel 1 at $A0 and an attached pair on
channels 2/3 at $50.

Amiga PLANES window (`amiga_planes_ui.c`, overlay **Planes** button beside Sprites, console `planes on|off`; panel `w_planes`):
**Bitplanes** tab: the mode (planes, lores/hires/shres, lace, HAM, dual playfield, EHB), BPLCON0-4/FMODE, modulos, DDF, DIW and
the lines fetched, then a card per plane: on box (Shift: solo; shared with the Blitter Visualiser window's Bitplane boxes,
`amiga_custom_ui_setBitplaneEnabled`), BPLxPT at the first line with symbol, bytes a line, modulo, lines and pointer jumps
(a pointer that is not the last one plus the usual step: a copper reload or split screen), and the plane as it was fetched
(from `firstbpl[line][plane]`, `e9k_debug_amiga_get_video_line_states`); hover a pixel for its address and bit, click shows
it in memory. Outline (on by default while the window is open) draws on the picture the DIW (yellow, dashed), the fetched
area (cyan, DDFSTRT shown 17 lores pixels later, 9 hires) and the jumps (orange ticks); the core's
`e9k_debug_amiga_hpos_to_video_x` maps DIW/DDF positions to picture x. **Blits** tab: the blits that showed in the picture
grouped by the instruction that wrote BLTSIZE (blits, words, size, channels, minterm, area), from the Blitter Visualiser's
spans (it needs the visualiser on in Overlay mode; the tab has a button for it, turned off again on close); hover a caller to
light its areas, click opens BLIT INFO and the code, right-click sets a breakpoint; **Colour by caller** colours the
visualiser's blits by caller (`amiga_blittervis_setColorByCaller`). Zoom Fit/1x/2x, Pause, Dock/Float. Console `planes
zoom fit|1|2`, `pause|live`, `outline on|off`, `tab bitplanes|blits`, `bycaller on|off`, `hide|show|solo <1-8>`, `all`;
saved as `comp.amiga_planes_ui.*`. Host: `libretro_host_amiga_planes.c` (capture, pixels, blit grouping). Remote `planes`
(mode, registers, DIW, fetch lines, per plane ptr/step/bytes/modulo/jumps) and `planes hide|show|solo <1-8>|all`; `blits
on|off`, `blits bycaller on|off`, `blits` (callers with their blits) (MCP `e9k_chipset action=planes|plane_hide|blits`).
`make-amiga-test-adf.py --planes` adds a second plane with a copper BPL2PT reload at line $AC and a 32x32 blit into it from
`planeblit` (BLTSIZE at `planeblit_size`).

Amiga SYSTEM window (`amiga_system_ui.c`, overlay **System** button beside Planes, console `system [on|off]`; panel `w_system`),
like a task manager. Tabs: **Machine** (model, CPU and mode/VBR/USP/SSP, chipset with Agnus/Denise, Kickstart version, base, ROM
checksum and exec id string, RAM configured, ExecBase, the core's memory map with mirrors), **Memory** (exec's memory regions:
range, MEMF, free, largest chunk, a bar each; the hardware's RAM banks; click one, or `system region <addr>`, for its map: every
known user coloured on a bar and listed; click a user: memory or code), **Tasks** (name, CLI command, type, pri, state, stack
range and use, signals waited for, program segments; the PC, USP/SSP and whose stack; located modules), **Libraries** (libraries,
devices, resources with versions, bases, open counts), **Interrupts** (CPU autovectors at VBR in ROM or the program's own, INTENA/
INTREQ/DMACON, exec's servers and handlers, a link to `stats calls`). The top line says what the OS is doing: running, Forbid,
Disable, taken over (a level 1-6 vector no longer exec's) or gone (ExecBase at 4 fails its ChkBase complement), with the frame,
PC and reason of the takeover. Once the OS stops running exec is shown as it last was (the snapshot, marked), and the memory map
adds what the hardware uses with no OS: bitplanes (from the per-line pointers), copper lists (to their end), sprite lists, audio
samples, disk DMA, the last blit's destination, interrupt handlers, stack pointers, the PC and located modules (`module.c`).
Exec is read only through RAM/ROM banks of the core's map with bounded list walks (`libretro_host_amiga_system.c`), followed each
main loop pass (`libretro_host_amiga_systemPoll`, hooked in `runtime_runLoop`) while the window or remote asked in the last second
or tracking is on: **Track from boot** / `system track on` (catch a takeover; off by default), **Break on takeover** / `system break
on` (pauses the moment the OS stops running), `system reset` forgets it, `system info` prints a summary. Core: `ami9000/libretro/
e9k_system.c` (`e9k_debug_amiga_get_system`: the running configuration, VBR, USP/ISP/MSP, INTENA/INTREQ/DMACON;
`e9k_debug_amiga_get_memory_map`: bank runs with names and mirrors). Remote `system [all|machine|memory|tasks|libs|interrupts]`,
`system owners [<start> <end>]`, `system track|break on|off`, `system reset` (MCP `e9k_system`); remote_test's "Amiga system" group
checks it on the vasm disk (OS running, the CLI program's segments) and the stress disk (its own level 3 vector at frame ~177;
break on takeover). `remote_test.py --only <text>` runs the groups whose name contains text.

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
their titlebar or tab. Right-click anywhere opens the app's menu (`e9ui/e9ui_menu.c`: submenus, ticks, keys, drawn above
everything; `e9k-debugger/context_menu.c` fills it): the panel or tool window under the mouse (Docked/Floating/Hide, or
Dock/Undock/Close, plus `e9ui_dock_setMenuExtra`'s item), View (every panel and tool window with where it is, and Locate:
`e9ui_dock_locatePanel` raises a window and brings it back on screen), Reset layout, Settings, Core Options, Help. Places with
their own right-click call `e9ui_menu_claimRightClick()` while handling the press (sprite cards, stats chart, PLANES callers,
SYSTEM lines, MORE DETAIL and FRAME CALLS rows); on the picture the right button opens the menu, also with the mouse captured
(the left button still captures). Over the picture the menu has Tools (every overlay button of that system, from
`emu_listOverlayButtons`, pressed with `e9ui_button_click`), Pause/Run, Frame step/back, Save/Restore state, Screenshot to
clipboard, Capture mouse, Full screen, Speed (0.1x-4x, Warp), Sound; toolbar actions by name through `ui_runAction`, key
hints from `hotkeys_formatActionBindingDisplay`. The Menu hotkey (`context_menu`, Shift+F10) opens it at the mouse; while
the Amiga has the mouse it lets the mouse go and opens it over the picture. A tool window's own options come first over it
and in its View submenu: `e9ui_windowSetMenuFiller(win, fn, user)` after `e9ui_windowOpen`, items usually console lines
(`context_menu_addCommand`) with ticks from the window's state (SPRITES zoom/pause/channels/solo, PLANES tab/zoom/pause/
outline/by caller/planes/solo, SYSTEM tabs/track/break/reset/info, AUDIO channels heard, FRAME STATISTICS record/pause,
follow, span, lines, glass and amount, More detail). Console `menu [x y]` lists it, `menu run <x> <y> View/Stack/Floating` picks an item. Floating panels are overlay windows
whose body is a proxy (the panel stays the dock's child). Console `layout [reset|show|hide|float|dock <id>|set <text>]`.
Tool windows (any `e9ui_window`: AUDIO, Stats, ...) dock as panels `w_<title>` (`layout dock w_frame_statistics`): the dock
observes windows opening and closing (`e9ui_windowSetObserver`), hides a docked window and shows its body in a box; a
closed one leaves a placeholder, so reopening it docks it again. Remote `layout` (same arguments; replies the text and every panel's `where`: docked,
floating, hidden, window, closed; MCP `e9k_layout`), checked by remote_test's "window layout" group. The SOURCE panel's two code panes can be one (the left, full width): console
`srcpanes 1|2`, the SOURCE titlebar's right-click menu (`e9ui_dock_setMenuExtra`), saved as `comp.config.source_panes`;
`e9ui_split_setSingle` hides the second child and the grip. Two is the default.

Fonts: Settings > **Fonts** (`fonts_ui.c`: changes show at once, Save keeps, Cancel/Esc puts back) or console `font [list|reset]`,
`font ui|code [<name>|<file>] [<size>]` (`console_cmd_font.c`). Two fonts: interface (`theme.text.source`/`prompt`, buttons, titles,
tool windows) and code (`theme.text.code`: source, disassembly, memory, registers, stack, console; monospaced only, others are
refused). `fonts.c` holds the choices, checks a font and applies it: sizes 10-24 (16 default), saved only when changed as
`comp.config.font.ui|ui_size|code|code_size`; a saved font that is gone falls back to the default and the setting stays. A larger
(or wider) interface font scales the layout: `e9ui_scale_px` includes `e9ui_theme_layoutScale()`, so use it for sizes and
`e9ui_scale_coord` for mouse positions; keep no scaled pixel width across a change (`e9ui_theme_rescaleWidth`) and no `TTF_Font *`
beyond a frame (`e9ui_reloadFonts`). Open floating windows grow with it (`e9ui_windowRescaleAll`). remote_test group "fonts".

Core options live: Settings > Core Options applies most Amiga options to the running core (the core's `update_variables`
re-reads them each time the host reports a change, as WinUAE does); only the machine, memory, CPU/FPU model, ROM, boot-media
and start-up-only keys in `target_amiga_coreOptionNeedsRestart` ask for a restart. Console `coreopt [all [text]|<key>
[<value>|default]]` (`console_cmd_coreopt.c`) lists changed options or sets one live, not saved.

Game pad: e9k opens one pad (`e9ui.c`; Settings > Debugger Options > Controller picks it) and it drives libretro port 0, which on the Amiga is the joystick port (Amiga port 2). The Amiga Core Options list starts with "Joystick Port (Amiga port 2): game pad" / "Mouse Port (Amiga port 1)" (keys `e9k_debugger_amiga_port1/2_device`, saved per game, applied live through `target_amiga_configControllerPorts`). `target_amiga_controllerMapButton`: Xbox A/B/X/Y -> RetroPad B/A/Y/X (CD32 Red/Blue/Green/Yellow), LB/RB Rewind/FF, Menu Play, LT/RT -> L2/R2 (PUAE: left/right mouse button; triggers are axes, passed as `E9UI_CONTROLLER_BUTTON_TRIGGER*`), stick clicks L3/R3, Elite paddles copy A/B/X/Y. Console `pad` (`console_cmd_pad.c`) shows the open pad and each button's meaning, `pad test` echoes presses, `pad port cd32pad` sets the joystick port.

Protocol and command reference: `e9k-debugger/docs/remote-control.md`.
`tools/make-md-test-rom.py out.bin` writes a BIOS-free Mega Drive test ROM for checking the interface.

When you add a remote command, update the `help` list in `remote.c`, the docs table, the MCP
tools in `tools/e9k_mcp.py` if it should be one, and this file. `tools/e9k_remote.py` is the
shared Python library (send, launch, stop). After changing the MCP server, sessions need a
restart (or `/mcp` reconnect) to pick it up.

## Using e9k from an LLM (the e9k MCP server)

This section is written for a model driving e9k through MCP; it can be given to one on its own.

**What e9k is:** a debugger around emulators of the Amiga (68000-68040, OCS/ECS/AGA), Neo Geo (68000 + Z80) and
Mega Drive. Through the `e9k_*` tools a model can start a game, look at the screen, play it, stop it anywhere, read
and change memory and registers, debug at source level, go back in time, and measure why a game slows down.

**Setup:** build with `E9K_ENABLE_REMOTE=1` (without it no tool can connect), then register the server once:
`claude mcp add --scope user e9k -e E9K_SYSTEM_DIR=<kickstart/bios folder> -- python <repo>/tools/e9k_mcp.py`.
Optional env: `E9K_DEBUGGER_EXE` (which exe), `E9K_REMOTE_PORT` (default 9000), `E9K_EXTRA_ARGS`. Restart the MCP
session after changing `e9k_mcp.py`.

**Ground rules:**
- Start with `e9k_launch` and end with `e9k_stop`. A launch gets its own settings file and copies of floppy images,
  so the user's settings and disks are not touched (`shared_config`/`original_disks` change that; ask first). Hard
  drive folders and HDFs run in place: say so if a game may write to them.
- If launch says the port is taken, the user's own e9k probably has its Remote button on: pass another `port`
  to every call, never stop the user's instance.
- Time is in frames: 50 a second on a PAL Amiga, 60 on NTSC and the Mega Drive. Let a game boot with
  `e9k_run action=frames` (an Amiga floppy often needs 500-1500 frames) and check with `e9k_screenshot`.
- Addresses: decimal, `0x`/`$` hex, or symbols (`main`, `Name+0x10`, `module:Name`, `file.c:123`) once debug info or a
  module is loaded. After a stop, a seek or a step the machine is paused: `e9k_run action=resume` (or frames) goes on.
- Prefer the specific tools; `e9k_console` runs any console command (`help` lists them) and `e9k_command` sends a raw
  protocol line (`e9k-debugger/docs/remote-control.md`) for anything else.

**Tools:**

| Tool | Use it to |
|---|---|
| `e9k_launch` | start a game: `system` amiga/neogeo/megadrive, `uae` or `rom`; `hunk`/`elf` + `source_dir` + `toolchain_prefix` for source debugging; `modules` to name relocated Amiga code; `history`, `headless`, `audio`, `args` |
| `e9k_status`, `e9k_stop` | state (loaded, paused, frame, PC) / quit |
| `e9k_screenshot` | see the picture (PNG; `path` keeps a copy) |
| `e9k_run` | `frames` N, `wait` until stopped, `pause`, `resume` |
| `e9k_input` | play: `click`, `mouse_move`, `mouse_button`, `key`, `joypad` (RetroPad names), held for `frames` |
| `e9k_regs`, `e9k_read`, `e9k_write`, `e9k_disasm` | raw CPU state, memory, code (Amiga disasm lines name hardware registers and library calls) |
| `e9k_breakpoint` | add/remove/list/clear breakpoints (address, symbol, file:line) |
| `e9k_run_until` | run until a CPU exception (caught by default, frame decoded), breakpoint, `at`, debug `text`, `frames` or timeout; `rewind` first to replay up to a crash |
| `e9k_source`, `e9k_step`, `e9k_trace` | source around the PC, call stack, `eval`; step/next/finish/stepi; many steps in one reply with changed registers (use instead of repeated steps) |
| `e9k_time_travel` | history range, `seek` to a frame, `rewind` N; inputs replay exactly |
| `e9k_state` | save/load a state file |
| `e9k_video` | write recorded frames (`from`/`to` or the stats `loop` range) as .mp4/.mkv/.mov/.webm/.gif (ffmpeg), .wav, or a folder of PNGs; `record_start`/`record_stop` record live |
| `e9k_module` | Amiga: find a program in RAM by its bytes (`load`/`watch`), name buffers (`range`), list `syms`, `where` is an address |
| `e9k_profile` | sampling profiler: `run` N frames, report by function/label/pc |
| `e9k_stats` | Amiga frame statistics: `on`, `slow`, `episodes` (slowdowns), `profile`/`blits`/`waterfall`/`calls` of an episode or frame, `report` (HTML+JSON), `compare` two reports |
| `e9k_chipset` | Amiga custom registers and who wrote them, copper list/frame, write log, audio, sprites, planes, blits; hide sprite channels or planes |
| `e9k_system` | Amiga OS view: machine, memory and who owns it, tasks, libraries, interrupts; catch the OS being taken over (`track`, `break`) |
| `e9k_regression` | record a baseline run and compare a new build against it frame by frame |
| `e9k_layout` | show, hide, float or dock the GUI's panels and tool windows |
| `e9k_console`, `e9k_log`, `e9k_command` | any console command / console and game debug output since last call / raw protocol |

**Recipes:**
- *Why does it crash?* launch with `history: true` and debug info, `e9k_run_until` (stops at the exception),
  `e9k_source action=stack`, `e9k_regs`; then `e9k_run_until rewind=50 at=<suspect>` and `e9k_trace` to the fault.
- *Find a variable:* read RAM, act in the game with `e9k_input`, read again and compare; `e9k_console watch <addr>`
  then `e9k_run_until` to see the code that writes it.
- *Why is it slow?* (Amiga) `e9k_stats action=on`, play the slow part, `episodes`, then `profile`, `calls`, `blits`
  or `waterfall` with `number=<episode>`; `report` for a file to keep, `compare` after a change.
- *Did my change break anything?* `e9k_regression record`, then `compare` against the new build.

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

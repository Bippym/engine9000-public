# Remote control

Start the debugger with `--remote-port PORT` and it accepts commands over TCP on
`127.0.0.1:PORT`. It binds to localhost only, so other machines cannot reach it.
One client is served at a time; one-shot clients may connect, send and disconnect
repeatedly.

```
e9k-debugger --megadrive --rom game.bin --remote-port 9000
python tools/e9k-ctl.py status
```

In the GUI the **Remote** toolbar button does the same without the option: it asks for the port
(9000 unless changed) and starts the server; clicking it again stops it. The choice and the port
are saved (`comp.remote.enabled`, `comp.remote.port`), so the next start turns it on again and
shows a reminder; the button glows red while it is on. `--remote-port` takes precedence and does
not change the saved choice. The button is there only in builds with `E9K_ENABLE_REMOTE=1`.

## Protocol

- A request is one line of text: `command arg arg...`. Arguments containing
  spaces can be wrapped in double quotes.
- Every request gets exactly one reply line: a JSON object with `"ok": true|false`.
  Failures carry `"error"`.
- Numbers accept decimal, `0x...` hex or `$...` hex.
- Replies to `console`, `wait`, `frames` and `press` include `"output"` and
  `"errors"`: the console lines printed while the command ran.
- Many replies include the current state: `"paused"`, `"frame"` and `"pc"`.

`wait`, `frames` and `press` need emulated time to pass. The server completes them
on later main-loop iterations, so the UI stays responsive. Requests sent in the
meantime are queued and handled afterwards.

## Commands

| Command | Description |
|---|---|
| `ping` | Check the connection. |
| `help` | List commands. |
| `status` | `core_loaded`, `paused`, `frame`, `pc`, `rom`, `core`, `width`, `height`, `version` (which build: version, commit, build date), `core_version` (the core's own). |
| `console <line>` | Run any debugger console command (`break`, `step`, `next`, `finish`, `stepi`, `print`, `watch`, `protect`, `symbols`, ...). The rest of the line is passed verbatim. |
| `console font [list\|reset]` / `console font ui\|code [<name>\|<file>] [<size>]` | The interface's and the code panels' font (name from `font list`, or a .ttf/.otf file's full path) and size (10-24, default 16), applied at once and saved. Code takes monospaced fonts only. Refused while the Fonts page is open. |
| `pause` / `resume` | Pause or resume emulation (`continue` is an alias of `resume`). |
| `wait [timeoutMs]` | Return once emulation is paused, for example after a breakpoint or a step. `reason` is `paused` or `timeout`. The default timeout is 10000 ms. |
| `frames <n> [timeoutMs]` | Resume, run n frames, then pause. `reason` is `frames`, `break` (a breakpoint stopped it early) or `timeout`. Frames run at normal speed unless the debugger is in warp mode. |
| `regs` | Registers for every processor (for example M68000 and Z80), as hex strings. |
| `read <addr> <len>` | Read up to 65536 bytes. Returns `hex`. |
| `write <addr> <hexbytes>` | Write bytes, for example `write 0xFF0000 0000002A`. |
| `disasm <addr> [count]` | Disassemble up to 1024 instructions, each with `addr`, `len` and `text`. On the Amiga, a line that uses a custom chip or CIA register also has `hw`: the register and, when the written value is known (`move #imm`, `clr`, `bset`/`bclr`/`bchg`/`btst` on a CIA), what the write does: `COLOR00 = red ($F00)`, `DMACON: set SPREN`, `BLTSIZE = 20 words x 200 lines (starts the blit)`, `BPL1PT = $012345` (a `move.l` to a pointer pair), `CIAA PRA: set /LED (LED dim, filter off)`, `CUSTOM chip base` (`lea $dff000,a6`). As console `hwnames <instruction>`. A library call has `lib`: `exec AllocMem(byteSize=#$400, requirements=#MEMF_CHIP|MEMF_CLEAR)` (each argument as the lines before set it: immediates with well-known constant names, strings, the register or memory it came from; `byteSize/d0` when nothing is known) and `call`, the line with the function's name for the offset (`jsr (a6,AllocMem)`), for `jsr -198(a6)` with a6 holding exec (from `move.l 4.w,a6`, `lea name,a1` + OpenLibrary + `move.l d0,a6`, a pointer to a library node loaded from memory, or the register at the PC); `exec? ...` when no library is known for the register (exec's table guessed). As console `libnames <instruction>`. |
| `screenshot <path.png>` | Save the last emulated frame (native resolution) as a PNG. After `loadstate`, run a frame first (`frames 1`) to see the restored picture. |
| `video export <from> <to>\|loop <path> [scale=N]` | Replay recorded frames from the history (sound muted; e9k goes back to the frame it was on, paused) and write every frame with its sound to `path`: `.mp4` `.mkv` `.mov` (H.264 + AAC), `.webm` (VP9 + Opus) or `.gif` through ffmpeg, `.wav` (sound only), or a folder (ends in `/`, exists, or has no extension): `frame_000000.png`... and `audio.wav`. `loop` takes the stats chart's loop range. Video files repeat each pixel a whole number of times so none is lost (an Amiga frame of hires pixels on single lines has its lines doubled), times `scale` (1-8; default: the smallest giving 540 lines or more), then the width follows the core's aspect. Replies `kind`, `frames`, `samples`, `width`/`height` (the core's), `out_width`/`out_height` (the video's), `fps`, `seconds` (time taken). At most 30000 frames. Waits until the file is written; `wait=0` starts it as a job the main loop runs a step at a time instead (in the GUI with a progress window: bar, frames, time left, Cancel/Esc) and replies as `video export status`. While a job runs, e9k runs no frames but its own, window and remote input to the core is dropped, and remote commands other than `ping help status video screenshot log quit console` (and console commands other than `video help version`) are refused; another export and `video record on` are refused too. MCP `e9k_video`. |
| `video export status` / `video export cancel` | The running job's progress: `running`, `path`, `from`, `to`, `done`, `total`, `elapsed`, `eta` (seconds, -1 until known), `finishing` (writing the file), `cancelling`; and `last`, the last job's outcome (`ok`, `cancelled`, `path`, `kind`, `frames`, `samples`, `seconds`, `error`). `cancel` stops the job at the next main-loop pass: the writer is aborted (part files and the video/WAV removed; PNGs written so far stay) and e9k goes back to the frame it was on; refused when none runs. MCP `e9k_video action=export_status\|export_cancel`. |
| `video record on [<path>] [scale=N]` / `video record off` / `video record [status]` | Record live: from `on`, every emulated frame's picture and sound go to `path` (types and `scale` as `video export`; no path: a `videos` folder beside the saves folder, `<game>-<YYYYMMDD-HHMMSS>.mp4`, or a folder of PNGs without ffmpeg). Paused: nothing is recorded; warp or slow motion: still one video frame per emulated frame; replays of the history (stats profile, blits, ...) are left out. Pictures are encoded on a writer thread (x264 `veryfast`) through a 16-picture queue; when it is full addFrame waits up to 10 ms, then the picture before is written again in its place (`held`, so picture and sound stay together; after 2 s of that in a row pictures are `lost`). `off` finishes the file (quitting or unloading the core does too) and replies `path`, `kind`, `frames`, `held`, `lost`, `samples`, `queued`, `width`/`height`, `out_width`/`out_height`, `fps`, `seconds` (video length), `elapsed` (real time); `status` replies `recording` and, while recording, the same figures. `video export` is refused while recording. MCP `e9k_video action=record_start\|record_stop\|record_status`. |
| `video [ffmpeg [<path>\|auto]]` | Which ffmpeg is used (`null`: none found; looked for: `video ffmpeg <path>`, saved in the settings, `auto` forgets it; `$E9K_FFMPEG`, beside the exe, the PATH), the stats loop range and `recording`. |
| `input <button> <0\|1> [port]` | Hold or release a RetroPad button. |
| `press <button> [frames] [port]` | Hold a button for n frames (default 6), then release it. Resumes emulation if it is paused. |
| `click [left\|right\|middle] [frames]` | Click a mouse button, held 3 frames by default. Resumes emulation if it is paused. |
| `mouse move <dx> <dy>` | Move the mouse by a relative amount. Takes effect on the next frame. |
| `mouse <left\|right\|middle> <0\|1>` | Hold or release a mouse button. |
| `key <name> [frames\|down\|up]` | Press a key for n frames (default 3), or hold or release it. Names: `a`-`z`, `0`-`9`, `f1`-`f12`, `space`, `return`, `escape`, `tab`, `backspace`, `del`, `help`, `up`, `down`, `left`, `right`, `kp0`-`kp9`, `kpenter`, `lshift`, `rshift`, `ctrl`, `lalt`, `ralt`, `lamiga`, `ramiga`. |
| `breakpoints` | List breakpoints. |
| `unbreak <addr\|all>` | Remove one breakpoint or all of them. |
| `module load\|watch\|range\|map\|locate\|base\|sym\|where\|addr\|list\|unload ...` | The `module` console command (see Symbol modules), handled directly so quoted paths with spaces work. |
| `modules` | Loaded symbol modules, their hunks and where they were found (see Symbol modules). |
| `stats [on\|off\|clear\|pause\|record]` / `stats keep [frames]` / `stats frames <from> [to]` / `stats slow [n]` | Per-frame statistics for finding slowdown (see Frame statistics). |
| `stats episodes [n]` / `stats profile <#>` / `stats blits <frame\|from-to\|#ep>` / `stats phases` / `stats waterfall <frame\|from-to\|#ep>` / `stats calls <frame\|from-to\|#ep> [diff]` / `stats export <file.csv>` / `stats report <file>` / `stats markers [prefix\|all]` | Slowdown episodes against the frames around them, one replayed with the profiler, the blits of a game frame, its phases on the raster, its time per routine, every frame as CSV, the game's debug text as markers (see Frame statistics). |
| `history [on\|off\|clear\|replay on\|off]` | The rolling state history: `enabled`, `oldest` / `newest` frame, `exact_from`, `count`, `levels`, `used_bytes` / `max_bytes`, `seconds_exact` (see Time travel). `on` starts an empty history. |
| `seek <frame>` / `rewind <n>` | Pause and restore a recorded frame (or `n` frames back); reply has `requested`, `restored`, `exact`, `inputs_exact`. |
| `smoke [status\|mark]` | The smoke tester's mode (`none`, `record`, `compare`) and folder. `mark` ends a `--make-smoke` recording at this frame (see Regression baselines). |
| `syms [filter] [limit]` | Symbols of located modules with their current addresses (default limit 500; `*` for all). |
| `where <addr\|symbol>` | The module symbol an address is in, as `Name` or `Name+$12`. |
| `run [at=LOC] [text=STR] [frames=N] [timeout=ms] [nocatch] [traps] [vbr=ADDR]` | Resume until something happens and say what (see Run until). `at` and `text` also accept the value as the next argument, so `text "two words"` works. |
| `source [addr\|symbol\|file:line] [context=N]` | Source around the PC (or the given place): file, line, function and the lines either side, the current one marked. Needs debug info (below). |
| `stack [max]` | The call stack, each frame with address, function, file, line and source text. |
| `eval <expression>` | Evaluate a C expression with the program's debug info: globals, locals in scope, struct members, pointers. The rest of the line is the expression. |
| `step` / `next` / `finish` / `stepi [timeoutMs]` | Step one source line into calls, over calls, out of the function, or one instruction; the reply comes once execution has stopped, with the new location. |
| `trace [n=N] [mode=line\|instr\|over] [until=LOC] [timeout=ms]` | N steps (default 20, up to 10000) in one reply, run without pacing: `steps` lists each step's `pc`, `frame`, `sym`, `src` (`file:line`) and `text` in line modes or `asm` for instructions, and `regs` with the registers it changed. `reason` is `count`, `break` (breakpoint/watchpoint), `until`, `timeout` or `unsupported`. Line mode needs debug info (else instructions); code without source runs through. After a `seek` it walks the recorded run, inputs replaying. MCP `e9k_trace`. The console's `autostep <rate> [line\|instr\|over]` does the same at a watchable rate in the UI (toolbar Autostep button). |
| `profile start\|stop\|reset\|status` | Control the sampling profiler (the same one as the UI's profile button). |
| `profile report [top] [group=function\|label\|pc] [by=samples] [skip=PREFIX]` | Hotspots so far: samples and cycles per group, with percentages. Groups are named by module symbols (`function` folds `Name.local` into `Name`); `skip=L_` folds symbols with that prefix into the nearest other one. Sorted by cycles unless `by=samples`. |
| `checkpoints [reset]` | Checkpoint profiler segments (written by the game to the debug checkpoint register): count and cycles/scanlines last, average, minimum, maximum. |
| `custom [filter] [all]` | Amiga custom registers: the last value written to each, and whether the copper or the CPU wrote it, from which address (and module symbol). `filter` is comma-separated name substrings (`BPL,COLOR00`); `all` includes never-written registers. |
| `copper list [addr] [max=N]` | Decode a copper list from memory, default at COP1LC, up to its END (`$FFFF,$FFFE`): MOVE register/value, WAIT/SKIP positions and masks. |
| `copper debug on\|off` / `copper frame [max=N] [filter]` | With recording on (run a frame after turning it on), the copper instructions executed in the last complete frame, each with the beam position it ran at. |
| `customlog on\|off` / `customlog [filter] [source=copper\|cpu] [max=N]` | With logging on (run a frame), every custom register write in the last frame: beam position, register, value, copper or CPU, source address and symbol. |
| `audio on\|off` / `audio` / `audio mute <0-3> [on\|off]` | Amiga Paula (the AUDIO window's figures). With `audio on`, each `audio` reports the frames since the last call (`frames`): output `peak_l`/`peak_r` (0-32767), `sample_rate`, `chipset_clock`, and per channel `peak` (highest level), `volume`, `period`, `hz` (chipset clock / period), `note` (ProTracker: 428 is C-2), `dma` (channel DMA on) or `cpu_writes` (AUDxDAT writes), `loops` (audio interrupts), `sample` (AUDxLC, with `sample_sym`), `length_words`, `pointer`, `data`, `muted`, `modulates_next`. `audio mute` mutes or unmutes a channel (the custom chip window's Audio boxes) and replies its state. `tools/make-amiga-test-adf.py --audio` plays a known square wave on channel 0. |
| `system [all\|machine\|memory\|tasks\|libs\|interrupts]` / `system owners [<start> <end>]` / `system track\|break on\|off` / `system reset` | The Amiga as a system (the SYSTEM window's figures). Always: `frame`, `os` (`running`, `forbid`, `disabled`, `vectors`: a level 1-6 interrupt vector is no longer exec's, `gone`: ExecBase at 4 not valid), `os_state` (in words), `os_since`, `tracking`, `break_on_takeover`, and once the OS stopped running `taken_over` (`frame`, `pc`, `pc_sym`, `why`). `machine`: `machine` (`model`, `cpu`, `chipset`, `cpu_model`, `fpu_model`, `chipset_mask`, `aga`, `ntsc`, `address_space_24`, `chip_size`, `slow_size`, `fast_size[4]`, `z3_size[4]`, `vbr`, `usp`, `ssp`, `supervisor`, `ipl`, `intena`, `intreq`, `dmacon`, `rom_file`), `kickstart` (`base`, `size`, `version`, `revision`, `name`, `checksum`, `checksum_ok`, `id`), `banks` (`start`, `size`, `memory`, `ram`/`rom`/`chip`/`io`, `mirror_of`, `name`). Exec (live, or the last reading before the takeover: `exec.from_snapshot`): `exec` (`exec_base`, `version`, `id`, `id_nest`, `td_nest`, `this_task`, `attn_flags`, `vblank_hz`, `sys_stack`, `truncated`); `memory` adds `regions` (`name`, `memf`, `attributes`, `pri`, `lower`, `upper`, `size`, `free`, `largest`, `chunks`); `tasks`: `tasks` (`name`, `command`, `type` task/process/cli, `pri`, `state`, `sp`, `stack`, `sig_alloc`, `sig_wait`, `sig_recvd`, `segments` with `start` and `size`); `libs`: `libraries`, `devices`, `resources` (`name`, `version`, `revision`, `addr`, `open`, `id`); `interrupts`: `vectors` (`level`, `addr`, `handler`, `handler_sym`, `in_rom`) and `servers` (`int`, `server`, `pri`, `code`, `code_sym`, `data`, `name`). `all` is all of these. `owners`: what uses memory in [start, end): `owner_count`, `owners` (`start`, `end`, `size`, `kind`: free, bitplanes, copper, sprite, audio, disk, blit, stack, code, module, library, handler, pc, exec; `name`; `before_takeover`). `track on` follows the OS every frame (to catch a takeover; off by default), `break on` also pauses when it stops running, `reset` forgets the takeover and snapshot. |
| `planes` / `planes hide\|show\|solo <1-8>` / `planes all` | Amiga bitplanes (the PLANES window's figures) for the frame shown: `mode`, `plane_count`, `hires`/`shres`/`lace`/`ham`/`dpf`/`ehb`, `bplcon0`-`bplcon4`, `fmode`, `pf1_scroll`/`pf2_scroll`, `bpl1mod`/`bpl2mod`, `ddfstrt`/`ddfstop`, `diw` (`x0`, `x1`, `y0`, `y1`), `video_lines`, `fetch_first`/`fetch_last` (video lines with a fetch), `planes_enabled` (8 booleans), and per plane `plane`, `lines`, `first_line`, `last_line`, `ptr` and `ptr_sym` (at the first line), `step` (the usual pointer step a line), `bytes_per_line`, `modulo`, `jumps` (`line`, `ptr`: where the pointer was not the last one plus the step, such as a copper reload) and `jump_count`. `hide`/`show`/`solo`/`all` change which planes are drawn (the Blitter Visualiser window's Bitplane boxes). `make-amiga-test-adf.py --planes` makes a disk with a second plane reloaded by the copper and a blit into it. |
| `blits on\|off` / `blits bycaller on\|off` / `blits` | The Blitter Visualiser (on/off; Overlay mode) and its colour-by-caller option. `blits` lists the blits that showed in the last frame grouped by the instruction that wrote BLTSIZE: `frame_no`, `frame_w`/`frame_h` (picture size), `blit_count`, `dropped`, `callers` (most words first) with `addr`, `copper`, `sym`, `blits`, `words`, `channels` (`ABCD`, `-` for unused), `minterm`, `mixed` (callers whose blits differ), `area` (`x`, `y`, `w`, `h` in picture pixels) and `list` (each blit's `width_words`, `height`, `line`, `d` destination and area). Errors when the visualiser is off. |
| `sprites on\|off` / `sprites [pixels]` / `sprites hide\|show\|solo <0-7>` / `sprites all` | Amiga hardware sprites (the SPRITES window's figures). With `sprites on`, each `sprites` reports the last whole frame: `frame_no`, `aga`, `sprite_dma`, `fmode`, `bplcon3`, `bplcon4`, `count`, `dropped` (uses past 128 or lines past 4096), and per sprite (a channel reused down the screen is one entry per use) `channel`, `x`, `y`, `vstop`, `lines`, `pos`/`ctl` (hex), `width` (16, 32 or 64), `attached`, `source` (`dma`, `copper` or `cpu`: what set the control words) with `ctl_addr` (the list address, or the copper/CPU instruction) and `ctl_addr_sym`, `data_source` / `data_addr` / `data_addr_sym` likewise for the data, `line_sources` (per line `dma`, `copper` or `cpu`, with `+latch` when DATB came from an earlier write), and `colors` (`#RRGGBB`: 4, or 16 when attached); `channels_enabled` (8 booleans: which channels are drawn). `hide`/`show`/`solo`/`all` change which channels are drawn (the custom chip window's Sprite boxes) and reply `channels_enabled`. `pixels` adds each line as hex colour indexes. `tools/make-amiga-test-adf.py --sprites` shows a DMA sprite reused at two heights with a copper colour change between, a copper-written one, and an attached pair on channels 2/3. |
| `savestate <path>` / `loadstate <path>` | Save or restore the core state to a file. The debugger's frame counter is not part of the state. |
| `layout` / `layout reset` / `layout show\|hide\|float\|dock <id>` / `layout set <text>` | The debugger window's layout (its dock of panels), as the console `layout` command. Replies `layout` (the layout text; grammar in `e9ui/e9ui_dock.h`) and `panels`: each `id`, `title`, `where` (`docked`, `floating` in its own window, `hidden`, `window` for an undocked tool window, `closed` for a closed tool window that keeps its place), `fixed` (the emulator view: it cannot be hidden or left out), `tool` and `open`. Ids: reg, src, con, emu, stk, mem, brk, hot, chk, trn, and `w_<title>` for tool windows (`w_frame_statistics`; `dock` puts an open window in the last tab group, `float` undocks it). A refused action (unknown id, hiding the emulator, a text that does not parse or leaves out the emulator) is an error and changes nothing. Saved per system in the settings file on exit. MCP `e9k_layout`. |
| `log` | Console output since the last `log` call, across connections. The buffer holds 4096 lines; `truncated` is true if lines were lost. |
| `quit` | Exit the debugger. |

Buttons use RetroPad names: `up down left right a b x y l r l2 r2 l3 r3 start select`,
or a numeric id from 0 to 15. Which console button each one maps to depends on the core.

## Source-level debugging

When the debugger is started with the program's debug info, replies speak in source terms:

- Neo Geo and Mega Drive: `--elf game.elf` (DWARF), Amiga: `--hunk game` (gcc `-g` or vasm `-linedebug`).
- `--source-dir` where the sources are (the paths recorded in the debug info may be from another machine;
  files are looked up there by name first).
- `--toolchain-prefix` for the toolchain whose `addr2line`/`objdump` read the debug info: e9k's own tools
  for vasm hunks are `./system/v-hunk-` (`.\system\v-hunk-` on Windows); gcc builds use their cross
  toolchain, e.g. `m68k-amigaos-`, `m68k-elf-`, `m68k-neogeo-elf-`, on PATH.

Then every paused state reply carries `src_file`, `src_line`, `src_func` and `src_text`; `break file:line`
works through `console`; `source`, `stack`, `eval` and the step commands above return source locations.
Without debug info everything still works by address and symbol module.

## Run until

`run` resumes and replies once execution stops, with `reason` and `stop` saying why:

| Stop | When | Extra fields |
| --- | --- | --- |
| `exception` | a CPU exception is taken (caught unless `nocatch`) | `exception`, `vector`, `fault_pc` with `fault_sym` / `fault_file` / `fault_line` / `fault_text`, `access_addr` for bus/address errors, `handler`, `note` |
| `location` | execution reaches `at` (address, module symbol, debug symbol or `file:line`) | |
| `breakpoint` / `watchpoint` | one of the user's breakpoints or watchpoints | `watch`: the watchpoint line |
| reason `text` | the program prints a line containing `text` to e9k's debug console | `text_line` |
| reason `frames` / `timeout` | `frames` frames passed / the timeout ran out | |

- Exceptions caught: bus error, address error, illegal instruction, divide by zero, CHK, TRAPV, privilege
  violation, line-A, line-F, format error; with `traps`, also TRAP #0-15. They are caught by one-shot
  breakpoints on the handlers in the vector table (read from 0, or `vbr=` for 68010+ programs that move
  it), and the exception frame on the supervisor stack is decoded for the 68000 and the 68010+ layouts.
- The faulting PC is the instruction itself for illegal instruction and privilege violation; the next
  instruction for divide by zero, CHK, TRAPV and TRAP; and on the 68000 up to 10 bytes past it for bus and
  address errors (`access_addr` is the address it tried to use). Replies carry a `note` saying which.
- On the Amiga, Kickstart's `Supervisor()` enters supervisor mode by provoking a privilege violation in
  ROM; those are passed over (`os_exceptions_passed` counts them).
- The Mega Drive core (picodrive) does not emulate address errors, so none can be caught there.
- Debug-console text arrives once per frame, so a `text` stop happens within the frame the line was
  printed, a little after it. `at` stops on the exact instruction.
- `wait`, `frames` and the step commands also report `stop` (`breakpoint`, `watchpoint`, `paused`).

## Time travel

e9k can keep a rolling history of the machine state (`state_buffer.c`: keyframes plus deltas). `history on`
starts it (the launcher does this, and sizes it with `E9K_STATE_BUFFER_BYTES`, 1 GiB by default; e9k's own
default is 512 MB). It is off while recording or replaying a smoke baseline.

- Cost: about 6 KB per frame on the Mega Drive test ROM and 60-155 KB on an AGA Amiga game. Half of the budget
  holds every frame (`exact_from` .. `newest`); older frames are thinned to every 2nd, 4th, ... so the history
  reaches further back but sparsely. `seconds_exact` says how long the exact part is (at 155 KB a frame: about
  70 seconds in 1 GiB, 35 in 512 MB). `seek` on a thinned frame restores the nearest older one and replies
  `"exact":false`. Saving a state every frame costs speed: Alien Breed 3D AGA fell from 60-73 to 24 video frames
  a second with history on (real time is 50), so use `history off` (`history=false` at launch) when not needed.
- `seek <frame>` / `rewind <n>` pause and restore the machine to that frame. Registers, memory, screenshots
  and disassembly then show that moment. The frames after it stay: running on replays the recorded inputs and walks
  along them (the seek bar follows), until it passes the old end or a new input starts a new timeline, which drops them.
- Every input that reaches the core is logged with the frame it took effect on (`input_journal.c`, hooked
  into libretro_host's input functions): the window's keyboard, mouse and gamepad as well as `press`,
  `input`, `click`, `mouse` and `key`. After a seek, running on replays them on the same frames and restores
  the buttons that were held, so the program re-runs as it did. A new input after a seek discards the
  recorded future and starts a new timeline. `history replay off` makes a seek drop the future instead.
  `loadstate` and memory `write`s are not logged. The log holds 262144 events (`E9K_INPUT_JOURNAL_MAX`); when
  full its older half is dropped, and `inputs_exact` is false for a seek back into that part. `history clear`,
  and `history on` from off, start a new log.
- `history` also reports `replay`, `inputs_logged` and `inputs_to_replay` (events waiting to be replayed).
- The same commands work in the UI's console (`history`, `seek <frame>`, `rewind <n>`; `console_cmd_history.c`),
  and the UI's seek bar and frame step back replay the inputs too (`time_travel.c` is shared by all three).
- Exactness, as tested: the Mega Drive test ROM replays with identical 68000 RAM and registers on every
  frame. The Amiga stress disk restores exactly and replays with identical chip RAM (A500, cycle-exact A500,
  A600, A1200), except that in the first two frames an interrupt can land 2 cycles off and leave another
  stale byte below the stack. A real game is close, not identical: Captive AGA, 810 frames with two clicks,
  ended on the same screen with 475 bytes of 2 MB different (288,635 without the clicks). Neo Geo is untested.
- This needs the ami9000 built from this branch. With upstream's core each resume counts a frame that never
  ran and each restore lands about two frames late.
- History stores frame ends. A `savestate` made part-way through an Amiga frame (at a breakpoint) loads
  exactly but can run on one frame out, because the core does not save the beam position.
- `run rewind=N ...` rewinds N frames and then runs to the stop condition: after a crash, rewind past the
  cause, set a breakpoint or watchpoint (`console watch ...`), and `run` again to see what led to it.

## Main loop timing

`console looptime` prints, for the last second of running: emulated frames per real second, main loop passes,
the most frames run in one pass, slow passes (longer than a frame), real time given up, time per phase (avg/max
ms: `events`, `emu`, `remote`, `draw`, `present` (the vsync wait), `aux` (extra windows)), and sound underruns,
overflows and the queue level. Read it from the reply's `output` (or `log`). The loop runs up to 4 catch-up frames
per pass and keeps about 60 ms of sound queued, so a slow UI lowers the picture rate, not the emulation speed; a
`frames`/`run frames=` count still stops on its exact frame.

## Frame statistics

`stats on` records a small summary of every frame (`frame_stats.c`), for finding slowdown:

- **DMA slots by owner** (Amiga): CPU, copper, audio, blitter, bitplane, sprite, disk, other (refresh,
  conflicts) and idle, counted from the core's DMA recorder. `stats on` switches that recorder on, which
  costs a third to a half of emulation speed, more with the history (Alien Breed 3D AGA: 73 video frames a
  second plain, 49 with stats, 18 with stats and history; real time is 50).
- **Custom register writes**, and how many came from the copper.
- **Game frames**: a game frame ends when the game shows a new picture. For double-buffered games that is
  when the address the display fetches bitplane 1 from jumps by 4 KB or more (a buffer swap; scrolling moves it
  by less), taken from the DMA recorder, so it is what was actually shown (`flip_by: "bitplanes"`). A game that
  has not swapped bitplane buffers in the last 100 frames is judged instead by a hash of every register write
  the copper made that frame plus the bitplane pointers and copper lists the CPU set (`flip_by: "copper"`): that
  catches copper-chunky 3D engines such as Alien Breed 3D (the copper colours change). `update_frames` says how
  many video frames that game frame took (1 = 50 fps on PAL, 2 = 25 fps). On Datastorm the bitplane rule
  matched every one of the game's own buffer swaps; the copper hash alone had counted 30% too many. Games that
  draw straight into the visible screen read as no game frames, and copper colour cycling on a static screen
  reads as 50 fps. An unchanged picture is not counted: a 3D game standing still reads as 0 fps. Measure while
  the picture moves.

| Command | Reply |
| --- | --- |
| `stats` | `enabled`, `frames` recorded, `oldest` / `newest`, `game_frames`, `slow_game_frames` (took from 2 video frames up to a second: 50 PAL, 60 NTSC; longer is a pause), `game_fps`, `recording`, `keep_frames` / `keep_bytes`, and on the Amiga `video`: `standard` (PAL or NTSC, as the chipset runs now: an NTSC machine, or a PAL ECS/AGA machine a game switched to 60 Hz through BEAMCON0), `fps`, `lines_per_frame` (312/313 PAL, 262/263 NTSC), `clocks_per_line` (227 PAL, 227.5 NTSC: lines alternate 227 and 228), `chipset_clock` (3546895 or 3579545 colour clocks a second), `from_core` (false with an older core: worked out from the line count) |
| `stats pause` / `stats record` | pause stops recording (what was recorded stays; the DMA recorder goes off, so full speed again); record starts a fresh recording: clears the statistics and the time-travel history and inputs, so they cover only what follows (switches statistics on if needed). Both reply with the status |
| `stats keep <frames>` | keeps that many frames (256 to 4M; default 32768, about 11 minutes PAL, 3.5 MB); clears what was recorded; replies with the status |
| `stats frames <from> [to]` | `records`: per frame `frame`, `flip`, `flip_by` (`bitplanes` or `copper`), `update_frames`, `writes`, `copper_writes`, `bpl1` (first and last address bitplane 1 was fetched from), `dma` slot counts (at most 2000 frames) |
| `stats slow [n]` | the n longest game frames (2 video frames up to a second): `started`, `ended`, `video_frames`, `dma_percent` averaged over them |
| `stats episodes [n]` | the slowdowns: stretches where game frames took longer than the usual (most common) length, slow game frames less than a second apart joined. `total`, `usual_update`, `usual_fps`, and the newest n `episodes` (default 20, oldest first): `number` (1 = oldest), `start`/`end` frames, `game_frames`, `slow_game_frames`, `worst`, `lost` (video frames beyond the usual rate), `fps` and `base_fps` (the normal frames up to 3 s either side), `busy`/`base_busy`, `dma_percent` per owner as `[around, during]`, `writes`/`copper_writes` per frame and their `base_` values, `markers` during it and `marker_before`, and a one-line `summary` ("bus busier 57%->93%; blitter 0%->45%" or "bus no busier: more CPU work? (profile it)") |
| `stats profile <#>` | replays episode # from the time-travel history (recorded inputs too, whatever the replay setting) with the sampling profiler on, then goes back to the frame it started on: `samples`, `functions` (`name` by module symbol or source location, `pct` of cycles, `samples`, `cycles`, and `base_pct` / `change` against the normal frames just before it, else just after it: `base_frames`), `note` when a breakpoint cut it short. In the GUI it opens the profiler window instead. Needs the frames in the history and the profiler stopped; resets the profiler's data |
| `stats export <file.csv>` | one row per recorded frame: frame, flip, update_frames, game_fps, slow, busy_pct, slots per owner, dma_total, custom_writes, copper_writes, blits, blit_words, vertb_acks, copper_acks, blitter_acks (interrupts the CPU cleared in INTREQ), display_line (line of the CPU's last copper-list or bitplane-1 pointer write), marker. Replies `rows`, `path` |
| `stats blits <frame>\|<from>-<to>\|#<episode> [max=N\|all]` | replays a few frames from the time-travel history with the Amiga register log and DMA recorder on, then goes back to the frame it started on, and lists every blit started in them. `<frame>`: the game frame shown at or after it (the video frames since the previous picture, plus one before); `#<n>`: episode n's slowest game frame; `<from>-<to>`: those video frames (at most 50). Replies `from`, `to`, `episode`, `count`, `words`, `dma_cycles` / `dma_ms` (blitter DMA cycles in the range, one colour clock each), `carried_cycles` (by a blit started before `from`), `repeats`, `dma_frames`, `estimated` (true when the DMA recorder saw no blitter cycles because the blitter is not cycle-exact in this configuration: each blit's cycles are then words x channels, which is what the recorder counts when it does see them), `swaps` (`frame`/`line` of the CPU's copper-list or bitplane-1 pointer writes), `groups` (by who started them, most DMA cycles first: `who` (module symbol, `$PC`, or `copper $addr`), `pc`, `copper`, `count`, `words`, `dma_cycles`, `dma_ms`, `repeats`, `width`/`height` ranges) and `blits` in order (the first `max`, default 200: `n`, `frame`, `line`, `hpos`, `end_frame`/`end_line`/`end_hpos` of its last DMA cycle, `who`, `pc`, `copper`, `width`/`height` in words, `channels` ("ABCD", "L" line mode, "F" fill), `minterm`, `bltcon0`, `bltcon1`, `afwm`, `alwm`, `pt` (A, B, C, D), `mod` (bytes), `dma_cycles`, `finished`, `repeat_of` (an earlier blit with the same D pointer, size and BLTCON since the last buffer swap), `carried`), `blits_shown` when cut, `note`. `who` is the instruction that wrote BLTSIZE, usually inside a shared blit routine. Replays can land a blit up to a line apart from one capture to the next |
| `stats phases [add <loc> [name]\|del <name\|loc>\|name <id> [text]\|clear]` | phase markers for `stats waterfall`. The game marks its phases by writing an id to `$DFF1FE` (`move.w #id,$dff1fe`: a no-op register, harmless on real hardware); these always count and `name <id> <text>` labels one. `add` sets a PC marker (symbol, file:line or address; breakpoints that exist only while a waterfall replays, so they cost nothing otherwise; at most 64). Replies `marker_register`, `pc_markers` (`pc`, `where`, `name`) and `names` (`id`, `name`). Kept for the session |
| `stats waterfall <frame>\|<from>-<to>\|#<episode> [start=<marker>]` | replays the frames (as `stats blits` takes, plus one either side) and cuts the longest pass of the game loop in them into phases at the markers. A pass runs from one `start` marker to the next (default: the first PC marker added, else the lowest id seen). Replies `from`, `to`, `episode`, `loop`, `passes`, `pass_frame`, `lines`, `ms`, `video_frames`, `lines_per_frame`, `lines_over_one_frame`, `markers`, `note`, and `phases` in order: `name`, `kind` (write or pc), `id`, `pc`, `frame`/`line`/`hpos` where it began, `start`/`end`/`lines` (raster lines from line 0 of the pass's first frame, carrying on past the frame's last line), `ms`, `blits`/`blit_words`/`blit_dma_cycles` started in it, `ints` (vertical blank, copper, blitter interrupts acknowledged in it), `crossed_vbl` (a frame began during it) and `exact` (PC markers are placed where the DMA recorder had got to when the breakpoint stopped it; false: from the cycle counter, a few lines out). Errors when no marker ran in the frames |
| `stats calls <frame>\|<from>-<to>\|#<episode> [diff] [max=N]` | replays the video frames of a game frame (`<frame>`: the one shown at or after it; `#<n>`: episode n's slowest; `<from>-<to>`: exactly those, at most 50) with the Amiga core's call log on (JSR/BSR, RTS/RTD/RTR, exceptions and RTE with cycle counts and A7), then goes back. Returns are matched to calls by stack pointer, so routines left by `pea`+`rts`, jump tables or a longjmp do not throw the tree off; interrupts and traps are their own entries; code already running when the replay began is named by the routine it was in. Replies `from`, `to`, `episode`, `ms`, `clocks`, `lines_per_frame`, `routines`, `events`, `dropped` (the core's 2M-event buffer overflowed), `max_depth`, `note`, `functions` (most inclusive time first, the first `max`, default 60: `name` (module symbol, else `$entry`), `entry`, `kind` (routine, exception, running), `incl_ms` (with what it called; the outermost call of a recursive routine), `self_ms`, `calls`, `pct` of the frames) and `tree` (nodes over 0.5%: `id`, `parent`, `depth`, `name`, `incl_ms`, `self_ms`, `calls`). `diff` also replays a normal game frame near the episode (the newest before it that took the usual time): `normal_frames`, `normal_ms`, and per routine `normal_ms`, `normal_calls`, `change_ms`. In the GUI the console command also opens the FRAME CALLS window (flame chart on the raster, tree, list by routine, diff); MORE DETAIL's "Calls: slowest frame" button opens it for the selected episode. Needs this branch's ami9000 |
| `stats report <file> [shots=N] [profile=N] [blits=N] [calls=N]` | the whole log as `<file>.html` (opens in a browser: summary tiles, a chart of the recording, the episodes ranked by frames lost, then each one with a chart of it and 3 s either side, a table of around-against-during figures (game fps, bus busy and each owner, blits and blit words, copper and CPU register writes, interrupts acknowledged, the line of the buffer swap), markers, a picture of its slowest frame, a profile, the phase waterfall of its slowest game frame when the game writes phase markers or PC markers are set (a bar per phase on the raster), the blits of that frame (grouped by who started them, with every blit in a fold-out list) and its time per routine against a normal game frame) and `<file>.json` (the same figures, `blits`, `waterfall` and `calls` per episode; `tools/e9k_stats_compare.py before.json after.json` compares two). Pictures for the worst `shots` (default 10, saved in `<file>_shots/` too), profiles for the worst `profile` (default 5) and blit lists for the worst `blits` (default 10, Amiga) and routine times for the worst `calls` (default 5, Amiga) need the frames in the history; it comes back to the frame it started on. Replies `html`, `json`, `note` |
| `stats markers [prefix\|all]` | the game's debug-text lines (the core's debug console) noted against their frame while recording, newest 200: `count`, `markers` (`frame`, `text`). With a prefix only lines starting with it are noted from then on (`all`: every line); a replay after a seek adds no duplicates. Markers show on the chart as dotted lines |

Reading it: these are clues, not verdicts. `stats episodes` does the comparison for you: a slowdown with a
busier bus points at DMA (the owner that grew); one with the bus no busier points at the CPU, and
`stats profile <#>` replays it to show which code. A slow game frame with a busy blitter points to the blitter. An idle
bus means either CPU work in fast RAM or a wait (a frame limiter, say), and the profiler tells them apart.
`seek` to a slow frame to inspect the chipset at that moment.

**In the GUI**: type `stats on` in the console (also `stats`, `stats off`, `stats clear`, `stats window`,
`stats pause`, `stats record`, `stats span <seconds|all>`, `stats keep <seconds>`). It opens a floating, resizable FRAME STATISTICS window with
a chart on the same frame numbers as the rolling history. By default (`Stacked`) the bus owners are stacked
bands that add up to the whole bus (CPU, copper, blitter, bitplanes, sprites, audio, disk; other and idle are off
by default, so the top of the stack is the busy part), with a `bus busy` line (100% minus idle) along the top;
the `Stacked` button switches to one line per owner. The game frame rate is on the right axis: each video frame
shows the rate of the game frame it belongs to (2 video frames: 25 fps on PAL), so it is flat when the game is
steady. Game frames slower than usual (longer than the most common length over the recording) are tinted red,
with a red strip along the foot of the chart. Click a legend entry to show or hide it. A cyan line marks the current frame; hovering shows that
frame's numbers (bus busy, each owner, and how many video frames its game frame took); clicking or dragging in the chart seeks there (`seek`, so recorded inputs replay as usual)
and the custom-chip and DMA viewers show that moment (`frame_stats_ui.c`).

The chart shows a fixed span, 10 seconds by default, so it does not squash as the recording grows: it fills
from the left, then scrolls with the newest frame. The mouse wheel zooms around the pointer, Shift+wheel (or a
sideways wheel, or dragging with the right button) pans. The `-` and `+` buttons step the span (1, 2, 5, 10,
20, 30 s, 1, 2, 5 min ...), `All` fits everything recorded, `Live` follows the newest frame again (scrolling back stops following; scrolling to the end resumes it). `stats span` sets the same from the console. Below the
chart, an overview strip shows the whole recording (game frame rate and bus load) with a box for the part on
the chart: drag the box, or click to move it there. A cyan bar along its bottom marks where the history can
seek. Click anywhere in the window (floating or docked) to give it the keys (the chart's frame turns cyan);
clicking another pane, such as the console, gives them back. Left/Right step one frame back or on (Shift: 8), Up/Down go to the next or
previous frame where the game showed a new picture (Shift: the next or previous slowdown episode). Shift+drag
in the chart, or I and O at the current frame, mark a loop range (blue); `Loop` or Space plays it over and over
(it seeks to its start each time the end is reached) until stopped, paused or a breakpoint; Delete clears it.
`stats loop [<from> <to>|<from>-<to>|start|end|play|stop|off]` does the same from the console. The window's right-click
menu, Loop range > Export video..., and the toolbar's **Export video** button (dim without a range) write the range as a video (`video export loop`, see the table) with a progress window. `Pause` stops recording; the button turns into a red `Record`, which starts a fresh recording
(clearing the statistics and the history, so they cover only what follows). For example: `stats on`, `stats pause`,
boot the game, then press `Record` when the part to test starts. How much is kept is `stats keep <seconds>` (112 bytes a frame: 11 minutes, the default, is 3.5 MB;
an hour is 19 MB); it clears the statistics.

`tools/make-amiga-test-adf.py out.adf` writes a bootable test disk with known load: four phases of 250 frames
(light, blitter-bound, copper-heavy, CPU-bound) at known frame rates. The test uses it with `--kickstarts`.

## Symbol modules

Amiga programs load wherever memory is free, so their addresses change with the setup
(floppy, hard drive, WHDLoad, fast RAM or not). A *module* is a program file plus its symbols
stored relative to the start of each hunk; e9k finds the program in RAM and works out where
every symbol is now. This is a debugger console command, so it also works in the e9k UI.

```
module load <name> <file> [mapfile]   read a hunk executable or raw binary (+ map), then search RAM
module watch <name> <file> [mapfile]  the same, and keep finding it (until loaded, and when it moves)
module range <name> <start> <len> [offset] [mapfile]
                                      name an address range with no file (a buffer, a ROM copy)
module map <name> <mapfile>           add symbols from a map file
module locate <name> [start end]      search again (e.g. once the program has loaded)
module base <name> <addr> [hunk]      set a hunk's address by hand
module sym [filter] | where <addr> | addr <symbol> | list | unload <name|all>
```

- **Program file**: an AmigaDOS hunk executable (code, data and bss hunks; RELOC32, RELOC32SHORT,
  DREL32 relocations; HUNK_SYMBOL labels are read) or any raw binary.
- **Map file**: vlink's `-M` output (its "Section mapping" gives the hunks in order and each
  "Symbols of <section>" block their symbols; files PowerShell redirected as UTF-16 are read too),
  or one symbol per line, `OFFSET NAME [function|variable] [hunk=N]` (or `NAME OFFSET`),
  offsets in hex (`$1A2C`, `0x1A2C`) or decimal from the start of the hunk. `#` starts a comment.
- **Watching**: `module watch` (or `--module name=file[,map]` on the command line, MCP `e9k_launch`
  `modules`) loads the module and looks for it every 100 frames until it is in memory, so a program
  loaded from disk minutes later is named without a `module locate`. Found modules are checked every
  100 frames and searched for again if their code is no longer there (reloaded, reset). Profiles,
  episode replays and reports check watched modules first.
- **Ranges**: `module range rom [sb_program] 80000 0 rom.map` names 512 KB starting at the pointer
  stored at `sb_program` (followed when it changes) as `rom`: addresses in it show as `rom+$1234`, or
  by the map's symbols, whose offsets count from `offset`. The start can also be an address or a
  symbol (`sym+$10`); length and offset are hex. A range wins over the program around it, so a ROM
  copy inside the program's bss is named by ROM offset. Profiles grouped by function fold it into
  one `rom` row (the arcade code's share); group by label or address for the offsets.
- **Finding it**: the search compares the program's bytes with RAM (chip, Zorro II fast and slow
  RAM on the Amiga), skipping relocated longwords, and accepts a place where at least 90% of the
  bytes match, so variables and a few patched bytes (e.g. by a WHDLoad slave) don't stop it.
  The other hunks are found through the relocated longwords. When several places match, e.g. a
  loader's copy and the live one, it prefers the one the CPU is in, then the lowest address,
  and lists the others.
- **Using it**: symbol names (`Name`, `Name+0x10`, `module:Name`) work in `break` and in the remote
  `read`, `write`, `disasm`, `unbreak` and `where`. State replies gain `pc_sym`, and `disasm` lines
  gain `label`.
- If the program isn't found, it may still be loading or be packed on disk: run some frames and
  `module locate` again.

## Client

`tools/e9k-ctl.py` sends one command per invocation and prints the reply. It exits
with 0 if the reply was ok, 1 on an error reply and 2 if it cannot connect.

`launch` starts the debugger in the background and waits until it answers. It gives the run
its own settings file (so `%APPDATA%\e9k-debugger.cfg` is untouched), runs from copies of the
floppy and CD images named in a `--uae` config, adds the MSYS2 DLL folder to PATH, and keeps
saves and logs in `%TEMP%\e9k-sessions\<port>`. `stop` quits it, and kills it if it doesn't exit.

Hard drives are not copied: folders (`filesystem2=`) always run in place, and HDFs
(`hardfile2=`) too unless `--copy-hdfs` is given. The result lists them under
`live_hard_drives`, with a `hard_drive_note` when any are writable, because Workbench, WHDLoad
and the game can write to them just as they would in another emulator.

```
python tools/e9k-ctl.py launch --system-dir C:\path\to\kickstarts -- --amiga --uae game.uae
python tools/e9k-ctl.py launch -- --megadrive --rom game.bin
python tools/e9k-ctl.py stop
```

Other commands:

```
python tools/e9k-ctl.py --wait-ready          # wait for the debugger to start listening
python tools/e9k-ctl.py console break main
python tools/e9k-ctl.py resume
python tools/e9k-ctl.py wait 5000
python tools/e9k-ctl.py regs
printf 'pause\nread 0xFF0000 16\n' | python tools/e9k-ctl.py -    # batch mode
```

The port defaults to `$E9K_REMOTE_PORT`, or 9000 if that is unset.

## MCP server

`tools/e9k_mcp.py` exposes the same functionality as MCP tools for Claude Code and other MCP
clients. It uses only the standard library and speaks stdio. Register it once for all projects:

```
claude mcp add --scope user e9k -e E9K_SYSTEM_DIR=C:\path\to\kickstarts -- python C:\path\to\engine9000-public\tools\e9k_mcp.py
```

Tools: `e9k_launch`, `e9k_stop`, `e9k_status`, `e9k_screenshot` (returns the frame as an image),
`e9k_run` (frames/wait/pause/resume), `e9k_input` (click, mouse, key, joypad), `e9k_read`
(hex dump), `e9k_write`, `e9k_regs`, `e9k_disasm`, `e9k_breakpoint`, `e9k_run_until` (until an exception,
location, text, frames or timeout; on an exception it adds the stack and registers), `e9k_source` (source,
stack, eval), `e9k_step`
(step/next/finish/stepi), `e9k_module` (symbol modules), `e9k_profile` (run N frames
under the profiler and report hotspots by symbol), `e9k_chipset` (Amiga custom registers, copper list,
executed copper, register write log, checkpoints), `e9k_state`, `e9k_console`,
`e9k_log`, `e9k_regression` (record a baseline, compare a later build against it), `e9k_stats` (slowdown:
per-frame DMA load and game frame rate), `e9k_time_travel`
(history, seek, rewind; `e9k_run_until` takes `rewind`), and `e9k_command` (raw protocol line).
`e9k_launch` keeps the history on unless `history=false`. Every tool takes an optional `port`.

`tools/e9k_remote.py` is the shared library behind both the CLI and the MCP server. Set `E9K_EXTRA_ARGS`
to add debugger arguments to every launch (for example `--no-opengl` on a machine without a GPU).

## Regression baselines

e9k's smoke tester records a run (every frame as a PNG, the inputs and the audio) and later replays the
inputs against another build, comparing every frame and the audio. Through remote control:

1. Launch with `--make-smoke DIR` (MCP: `e9k_regression action=record`). Inputs sent remotely are recorded.
2. Drive the game, then `smoke mark`, run one more frame, and quit (MCP: `action=finish`). The marker makes the
   replay cover every recorded frame; replay otherwise stops at the last input event.
3. After a change, run the new build with `--smoke-test DIR` (MCP: `action=compare`, or
   `e9k_remote.smoke_compare()`). It replays at about 10x speed, headless, and exits 0 when everything
   matched. A differing frame N is reported as `Smoke test mismatch at frame #N`, with `DIR/N.png` (baseline)
   and `DIR/diff-N.png` (this build).

An audio difference ends the comparison before the screens are checked; `e9k_regression` then compares again
with `--smoke-no-audio` to find the first differing frame. `--smoke-threshold N` tolerates N differing frames.

## Tests

`python e9k-debugger/tests/remote_test.py` checks every command group against BIOS-free Mega Drive test ROMs:
run control, memory, registers, disassembly, breakpoints, save states, screenshots, input, the log, symbol
modules, the profiler, run-until exception catching, time travel (history, seek, input replay compared on all
of RAM and the registers, the input log's limit, re-running to a crash) and a smoke baseline round trip. With
`--kickstarts DIR` (a Kickstart 2.0+ ROM) it also checks source-level debugging and an Amiga address error on
`tests/amiga/vasm`. `.github/workflows/remote-control.yml` builds the debugger and the Mega Drive core on
Ubuntu and runs it on every push.

## Test ROM

`tools/make-md-test-rom.py out.bin` writes a tiny Mega Drive ROM that needs no BIOS.
It loops incrementing a 32-bit counter at `$FF0000`, which makes it useful for
checking the remote interface without a real game. `--crash illegal|address|zerodiv` makes it fault after
300000 iterations instead, with a separate handler per exception vector. `--input` makes the counter advance
only while pad 1's B button is held, so a run depends on its inputs.

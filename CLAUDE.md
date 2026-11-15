# engine9000 (fork)

A 68k/Z80 debugger and profiler (`e9k-debugger`) with built-in Amiga (`ami9000`), Neo Geo
(`geo9000`) and Mega Drive (`mega9000`, a git submodule) libretro cores. This is a private
fork of alpine9000/engine9000-public; `upstream` points at the original.

## Build (Windows, MSYS2)

MSYS2 is installed at `C:\msys64`. Run make through its MINGW64 bash:

```powershell
$env:MSYSTEM='MINGW64'; $env:CHERE_INVOKING='1'
& C:\msys64\usr\bin\bash.exe -lc "make w64 -j`$(nproc)"                  # everything (first build ~15-20 min, mostly ami9000 LTO)
& C:\msys64\usr\bin\bash.exe -lc "make -C e9k-debugger w64 -j`$(nproc)"  # debugger only (~1 min)
```

Run long builds in the background. The exe is locked while the debugger runs, so quit it
before relinking.

Outputs: `e9k-debugger/e9k-debugger.exe` and `e9k-debugger/system/{ami9000,geo9000,mega9000}.dll`.

## Run

The exe needs the MSYS2 DLLs on PATH: `export PATH=/c/msys64/mingw64/bin:$PATH` in Git Bash.
Start it with `run_in_background` and `--remote-port` so it can be driven:

```bash
cd e9k-debugger && ./e9k-debugger.exe --megadrive --rom=game.bin --remote-port 9000 --volume 0
```

- System flags: `--amiga` (`--hunk`, `--uae`), `--neogeo` (`--rom`, `--elf`, `--source-dir`), `--megadrive` (`--rom`).
- Neo Geo needs a BIOS (`aes.zip` etc.) in `e9k-debugger/system`, and Amiga needs a Kickstart ROM. Neither is in the repo.
  Mega Drive needs no BIOS.
- `--headless` hides the window. `--warp` runs fast. `e9k-debugger.exe --help` lists everything.
- e9k saves its settings to `%APPDATA%\e9k-debugger.cfg` on exit, and the user's own e9k install
  (`D:\WinUAE\e9k-debugger.exe`) shares that file. For test runs, set `APPDATA` to a temp folder
  (`APPDATA="$(cygpath -w "$T/appdata")"`) so the user's config isn't changed.
- Amiga: the user's Kickstarts are in `D:\WinUAE\system` (pass `--system-dir`). `.uae` configs
  name the ROM with `puae_kickstart=` and the disks with `floppy0=`. Use copies of the ADFs so the
  game can't write to the originals.

## Driving it (remote control)

`e9k-debugger/remote.c` is a localhost TCP server enabled by `--remote-port`. The `e9k` MCP
server (`tools/e9k_mcp.py`, registered at user scope) wraps it as `e9k_*` tools: prefer those.
From a shell, `tools/e9k-ctl.py launch` does the isolation above for you:

```bash
python tools/e9k-ctl.py launch --system-dir 'D:\WinUAE\system' -- --amiga --uae 'D:\Development\Projects\CaptiveAGA\Source\e9k_CaptiveAGA.uae'
python tools/e9k-ctl.py stop
python tools/e9k-ctl.py --wait-ready        # after launching by hand
python tools/e9k-ctl.py status
python tools/e9k-ctl.py console break 0x206 # any console command
python tools/e9k-ctl.py resume && python tools/e9k-ctl.py wait 5000
python tools/e9k-ctl.py regs | read <addr> <len> | write <addr> <hex> | disasm <addr> [n]
python tools/e9k-ctl.py frames 60 | press start 10 | screenshot out.png
python tools/e9k-ctl.py click left | mouse move 10 -5 | key space | key f1 10
python tools/e9k-ctl.py savestate s.state | loadstate s.state | log | quit
```

The full protocol is in `e9k-debugger/docs/remote-control.md`. `tools/make-md-test-rom.py out.bin` writes a
BIOS-free Mega Drive test ROM (a counter at `$FF0000`) for checking the interface.

When you add a remote command, update the `help` list in `remote.c`, the docs table, the MCP
tools in `tools/e9k_mcp.py` if it should be one, and this file. `tools/e9k_remote.py` is the
shared Python library (send, launch, stop). After changing the MCP server, sessions need a
restart (or `/mcp` reconnect) to pick it up.

## Code map

- `e9k-debugger/runtime.c`: main loop (`runtime_runLoop`); `remote_poll()` is called there each iteration.
- `e9k-debugger/console_cmd*.c`: console commands; `console_cmd_sendLine()` runs one line.
- `e9k-debugger/libretro_host*.c`: core host API (memory, regs, breakpoints, input, save states, frame buffer).
- `e9k-debugger/cli.c`: command-line options. `debug.c`: console output (also forwarded to the remote log).
- `e9k-debugger/tests/`: smoke and UI tests (`make test`, macOS/Linux oriented).

## Conventions

- C99, 4-space indent, `module_functionName` naming, return type on its own line.
- Keep upstream-merge friendliness: prefer new files and small hooks over large edits to upstream files.

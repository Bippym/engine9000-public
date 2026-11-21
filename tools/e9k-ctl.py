#!/usr/bin/env python3
# Copyright © 2026 Mark Green. GNU General Public License version 2; see COPYING.
"""e9k-ctl - start, drive and stop e9k-debugger through its remote-control port.

Usage:
  e9k-ctl.py [--port N] launch [launch options] -- <debugger args...>
  e9k-ctl.py [--port N] stop
  e9k-ctl.py [--port N] [--timeout S] <command> [args...]   one command
  e9k-ctl.py [--port N] -                                   commands from stdin, one per line
  e9k-ctl.py [--port N] --wait-ready [--timeout S]          wait until the debugger answers

launch starts the debugger in the background with --remote-port, waits until it answers,
and prints a JSON description of the session. By default it:
  - gives the run its own settings file, so the user's %APPDATA%\\e9k-debugger.cfg is untouched
  - runs from copies of the floppy/CD images named in a --uae config
  - adds the MSYS2 DLL folder to PATH, and puts saves in the session folder
Hard drives in a --uae config (folders, HDFs) are used in place and listed in the result
under live_hard_drives: the emulated Amiga can write to them.
Launch options (before --):
  --system-dir DIR     BIOS/Kickstart folder (default $E9K_SYSTEM_DIR)
  --shared-config      use the user's real settings file
  --original-disks     run from the original disk images (the game may write to them)
  --copy-hdfs          also run from copies of HDF hard drive images (folders are never copied)
  --headless           no window
  --start-timeout S    seconds to wait for the port (default 60)

Each command prints the debugger's JSON reply on one line. Exit status: 0 when every reply
had "ok": true, 1 if any reply reported an error, 2 on connection or launch errors.

Examples:
  e9k-ctl.py launch --system-dir C:\\kickstarts -- --amiga --uae C:\\games\\game.uae
  e9k-ctl.py frames 250
  e9k-ctl.py screenshot shot.png
  e9k-ctl.py click left
  e9k-ctl.py console break 0x206
  e9k-ctl.py stop

The port defaults to $E9K_REMOTE_PORT, or 9000.
"""

import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import e9k_remote  # noqa: E402


def print_json(obj):
    print(json.dumps(obj), flush=True)


def cmd_launch(args, port):
    opts = {"system_dir": None, "isolate_config": True, "isolate_disks": True,
            "headless": False, "timeout": 60.0}
    debugger_args = []
    while args:
        a = args.pop(0)
        if a == "--":
            debugger_args = args
            break
        if a == "--system-dir" and args:
            opts["system_dir"] = args.pop(0)
        elif a == "--shared-config":
            opts["isolate_config"] = False
        elif a == "--original-disks":
            opts["isolate_disks"] = False
        elif a == "--copy-hdfs":
            opts["copy_hdfs"] = True
        elif a == "--headless":
            opts["headless"] = True
        elif a == "--start-timeout" and args:
            opts["timeout"] = float(args.pop(0))
        else:
            # No "--": treat everything from here on as debugger arguments.
            debugger_args = [a] + args
            break
    if not debugger_args:
        print_json({"ok": False, "error": "launch needs debugger arguments, e.g. -- --amiga --uae game.uae"})
        return 2
    try:
        info = e9k_remote.launch(debugger_args, port=port, **opts)
    except e9k_remote.RemoteError as exc:
        print_json({"ok": False, "error": str(exc)})
        return 2
    print_json(dict(ok=True, **info))
    return 0


def main(argv):
    port = e9k_remote.DEFAULT_PORT
    timeout = 120.0
    wait = False
    args = list(argv)
    while args and args[0].startswith("--"):
        opt = args.pop(0)
        if opt == "--port" and args:
            port = int(args.pop(0))
        elif opt == "--timeout" and args:
            timeout = float(args.pop(0))
        elif opt == "--wait-ready":
            wait = True
        elif opt == "--help":
            print(__doc__)
            return 0
        else:
            print(f"unknown option {opt}", file=sys.stderr)
            return 2

    if wait:
        ok = e9k_remote.wait_ready(port, timeout=timeout if timeout != 120.0 else 30.0)
        print_json({"ok": ok} if ok else {"ok": False, "error": f"no debugger on 127.0.0.1:{port}"})
        return 0 if ok else 2

    if not args:
        print(__doc__)
        return 2

    if args[0] == "launch":
        return cmd_launch(args[1:], port)
    if args[0] == "stop" and len(args) == 1:
        result = e9k_remote.stop(port)
        print_json(result)
        return 0 if result["ok"] else 1

    if args == ["-"]:
        lines = [l for l in sys.stdin.read().splitlines() if l.strip() and not l.lstrip().startswith("#")]
    elif args[0] == "console":
        lines = [" ".join(args)]
    else:
        lines = [" ".join(e9k_remote.quote_arg(a) for a in args)]

    try:
        replies = e9k_remote.send(lines, port=port, timeout=timeout)
    except (e9k_remote.RemoteError, OSError) as exc:
        print_json({"ok": False, "error": str(exc)})
        return 2
    status = 0
    for reply in replies:
        print_json(reply)
        if not reply.get("ok", False):
            status = 1
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

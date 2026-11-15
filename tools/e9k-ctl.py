#!/usr/bin/env python3
"""e9k-ctl - send commands to a running e9k-debugger started with --remote-port.

Usage:
  e9k-ctl.py [--port N] [--timeout S] <command> [args...]   one command
  e9k-ctl.py [--port N] -                                   commands from stdin, one per line
  e9k-ctl.py [--port N] --wait-ready [--timeout S]           wait until the debugger accepts connections

Each command prints the debugger's JSON reply on one line. Exit status is 0 when
every reply had "ok": true, 1 if any reply reported an error, 2 on connection errors.

Examples:
  e9k-ctl.py status
  e9k-ctl.py console break main
  e9k-ctl.py resume
  e9k-ctl.py wait 5000
  e9k-ctl.py read 0x100000 64
  e9k-ctl.py screenshot shot.png
  e9k-ctl.py press start 10

The port defaults to $E9K_REMOTE_PORT, or 9000.
"""

import json
import os
import socket
import sys
import time

DEFAULT_PORT = int(os.environ.get("E9K_REMOTE_PORT", "9000"))


def connect(port, timeout):
    sock = socket.create_connection(("127.0.0.1", port), timeout=timeout)
    sock.settimeout(timeout)
    return sock


def send_command(sock, reader, line):
    sock.sendall((line.strip() + "\n").encode("utf-8"))
    reply = reader.readline()
    if not reply:
        raise ConnectionError("debugger closed the connection")
    return reply.decode("utf-8", errors="replace").rstrip("\r\n")


def wait_ready(port, timeout):
    deadline = time.monotonic() + timeout
    while True:
        try:
            with connect(port, 2.0) as sock:
                reader = sock.makefile("rb")
                print(send_command(sock, reader, "ping"))
                return 0
        except OSError:
            if time.monotonic() >= deadline:
                print(json.dumps({"ok": False, "error": f"no debugger on 127.0.0.1:{port}"}))
                return 2
            time.sleep(0.25)


def main(argv):
    port = DEFAULT_PORT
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
        elif opt in ("--help",):
            print(__doc__)
            return 0
        else:
            print(f"unknown option {opt}", file=sys.stderr)
            return 2

    if wait:
        return wait_ready(port, timeout if timeout != 120.0 else 30.0)

    if not args:
        print(__doc__)
        return 2

    if args == ["-"]:
        lines = [l for l in sys.stdin.read().splitlines() if l.strip() and not l.lstrip().startswith("#")]
    else:
        # Re-quote arguments that contain spaces so paths survive tokenizing.
        lines = [" ".join(f'"{a}"' if (" " in a and args[0] != "console") else a for a in args)]

    try:
        sock = connect(port, timeout)
    except OSError as exc:
        print(json.dumps({"ok": False, "error": f"cannot connect to 127.0.0.1:{port}: {exc}"}))
        return 2

    status = 0
    with sock:
        reader = sock.makefile("rb")
        for line in lines:
            try:
                reply = send_command(sock, reader, line)
            except (OSError, ConnectionError) as exc:
                print(json.dumps({"ok": False, "error": str(exc)}))
                return 2
            print(reply, flush=True)
            try:
                if not json.loads(reply).get("ok", False):
                    status = 1
            except json.JSONDecodeError:
                status = 1
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

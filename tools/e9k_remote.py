# Copyright © 2026 Mark Green. GNU General Public License version 2; see COPYING.
"""Shared helpers for driving e9k-debugger's remote-control port.

Used by e9k-ctl.py (command line) and e9k_mcp.py (MCP server). Standard library only.

    send(["status"], port=9000)            -> list of reply dicts
    launch(["--amiga", "--uae", "x.uae"])  -> dict describing the started session
    stop(port=9000)                        -> dict
"""

import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_DIR = os.path.dirname(TOOLS_DIR)
DEBUGGER_DIR = os.path.join(REPO_DIR, "e9k-debugger")
DEFAULT_PORT = int(os.environ.get("E9K_REMOTE_PORT", "9000"))
SESSIONS_DIR = os.environ.get("E9K_SESSIONS_DIR") or os.path.join(tempfile.gettempdir(), "e9k-sessions")


class RemoteError(Exception):
    pass


# --------------------------------------------------------------------------
# Talking to a running debugger
# --------------------------------------------------------------------------

def quote_arg(arg):
    """Quote an argument for the server's tokenizer if it contains spaces."""
    return f'"{arg}"' if (" " in arg or "\t" in arg) else arg


def send(lines, port=DEFAULT_PORT, timeout=120.0):
    """Send command lines over one connection; return the parsed replies in order."""
    if isinstance(lines, str):
        lines = [lines]
    try:
        sock = socket.create_connection(("127.0.0.1", port), timeout=timeout)
    except OSError as exc:
        raise RemoteError(f"no debugger listening on 127.0.0.1:{port} ({exc}). Launch one first.") from exc
    replies = []
    with sock:
        sock.settimeout(timeout)
        reader = sock.makefile("rb")
        for line in lines:
            sock.sendall((line.strip() + "\n").encode("utf-8"))
            raw = reader.readline()
            if not raw:
                raise RemoteError("the debugger closed the connection")
            text = raw.decode("utf-8", errors="replace").rstrip("\r\n")
            try:
                replies.append(json.loads(text))
            except json.JSONDecodeError:
                replies.append({"ok": False, "error": "unparseable reply", "raw": text})
    return replies


def command(line, port=DEFAULT_PORT, timeout=120.0):
    """Send one command line and return its reply dict."""
    return send([line], port=port, timeout=timeout)[0]


def is_listening(port=DEFAULT_PORT):
    try:
        return command("ping", port=port, timeout=2.0).get("ok", False)
    except (RemoteError, OSError):
        return False


def wait_ready(port=DEFAULT_PORT, timeout=30.0, proc=None):
    """Poll until the debugger answers ping. Returns True, or False on timeout/exit."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc is not None and proc.poll() is not None:
            return False
        if is_listening(port):
            return True
        time.sleep(0.25)
    return False


# --------------------------------------------------------------------------
# Launching and stopping
# --------------------------------------------------------------------------

def _debugger_exe():
    exe = os.environ.get("E9K_DEBUGGER_EXE")
    if exe:
        return exe
    name = "e9k-debugger.exe" if os.name == "nt" else "e9k-debugger"
    exe = os.path.join(DEBUGGER_DIR, name)
    packaged = os.path.join(REPO_DIR, name)   # a release package: tools/ sits beside the exe
    if not os.path.isfile(exe) and os.path.isfile(packaged):
        return packaged
    return exe


def _session_dir(port):
    return os.path.join(SESSIONS_DIR, str(port))


def _arg_value(args, name):
    """Return the value of --name VALUE or --name=VALUE in args, or None."""
    for i, a in enumerate(args):
        if a == name and i + 1 < len(args):
            return args[i + 1]
        if a.startswith(name + "="):
            return a[len(name) + 1:]
    return None


def _set_arg(args, name, value):
    """Replace --name's value in args (either form), or append it."""
    out, i, done = [], 0, False
    while i < len(args):
        a = args[i]
        if a == name and i + 1 < len(args):
            out += [name, value]
            i += 2
            done = True
            continue
        if a.startswith(name + "="):
            out.append(f"{name}={value}")
            done = True
        else:
            out.append(a)
        i += 1
    if not done:
        out += [name, value]
    return out


def _hard_drive_path(key, value):
    """The host path a UAE hard drive line points at, or None.

    filesystem2=rw,DH0:Work:"D:\\path\\",0      (folder)
    filesystem=rw,Work:D:\\path                   (folder, old form)
    hardfile2=rw,DH0:D:\\disk.hdf,32,1,2,512,0,,uae   (HDF)
    hardfile=rw,32,1,2,512,D:\\disk.hdf           (HDF, old form)
    """
    v = value.strip()
    if key == "filesystem2":
        parts = v.split(":", 2)          # access,DEVICE | VOLUME | path,bootpri
        if len(parts) < 3:
            return None
        rest = parts[2]
        if rest.startswith('"'):
            end = rest.find('"', 1)
            return rest[1:end].replace("\\\\", "\\") if end > 0 else None
        return rest.rsplit(",", 1)[0]
    if key == "filesystem":
        parts = v.split(":", 1)          # access,VOLUME | path
        return parts[1] if len(parts) == 2 else None
    if key == "hardfile2":
        after = v.split(",", 1)[1] if "," in v else ""
        dev, _, rest = after.partition(":")
        return rest.split(",", 1)[0] if rest else None
    if key == "hardfile":
        return v.rsplit(",", 1)[-1] if "," in v else None
    return None


def _isolate_uae(uae_path, session_dir, copy_hdfs=False):
    """Copy a .uae config and the floppy/CD images it names into the session folder.

    Hard drives are reported, not copied: folders (filesystem/filesystem2) are always used
    in place, and HDFs (hardfile/hardfile2) too unless copy_hdfs is set.
    Returns (new_uae_path, copied, live_hard_drives).
    """
    disks_dir = os.path.join(session_dir, "disks")
    os.makedirs(disks_dir, exist_ok=True)
    out_lines, copied, live = [], [], []
    with open(uae_path, "r", encoding="utf-8", errors="replace") as f:
        lines = f.read().splitlines()
    for line in lines:
        key, sep, value = line.partition("=")
        k = key.strip().lower()
        is_disk = sep and value.strip() and (
            (k.startswith("floppy") and k[6:].isdigit()) or k in ("cdimage0", "diskimage0"))
        if is_disk and os.path.isfile(value.strip()):
            src = value.strip()
            dst = os.path.join(disks_dir, os.path.basename(src))
            shutil.copy2(src, dst)
            copied.append({"from": src, "to": dst})
            line = f"{key}={dst}"
        elif sep and k in ("filesystem", "filesystem2", "hardfile", "hardfile2"):
            path = _hard_drive_path(k, value)
            if path and k.startswith("hardfile") and copy_hdfs and os.path.isfile(path):
                dst = os.path.join(disks_dir, os.path.basename(path))
                shutil.copy2(path, dst)
                copied.append({"from": path, "to": dst})
                line = line.replace(path, dst)
            elif path:
                live.append({"type": "folder" if k.startswith("filesystem") else "hdf",
                             "path": path, "writable": value.strip().lower().startswith("rw")})
        out_lines.append(line)
    new_uae = os.path.join(session_dir, os.path.basename(uae_path))
    with open(new_uae, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out_lines) + "\n")
    return new_uae, copied, live


def launch(args, port=DEFAULT_PORT, isolate_config=True, isolate_disks=True,
           system_dir=None, timeout=60.0, headless=False, copy_hdfs=False, history=True,
           history_mb=1024, audio=False):
    """Start e9k-debugger with --remote-port and wait until it answers.

    args: debugger arguments, e.g. ["--amiga", "--uae", "game.uae"] or
          ["--megadrive", "--rom", "game.bin"].
    isolate_config: give the run its own settings file (sets APPDATA) so the user's
          %APPDATA%\\e9k-debugger.cfg is neither read nor overwritten.
    isolate_disks: run from copies of the floppy/CD images named in a --uae config.
          Hard drive folders are always used in place (the result lists them under
          live_hard_drives); HDFs too, unless copy_hdfs is set.
    system_dir: BIOS/Kickstart folder (else $E9K_SYSTEM_DIR, else the debugger's ./system).
    history: keep e9k's rolling state history on (the "history"/"seek"/"rewind" commands: time
          travel). history_mb sizes it (unless $E9K_STATE_BUFFER_BYTES is set): about 60-155 KB per
          Amiga frame, 6 KB on the Mega Drive, and every frame is kept for the newest half of it.
    audio: play sound (for a person playing in the window). Runs are silent by default: --volume 0,
          and a fresh settings file has Amiga audio off, so this also switches audio on in the
          isolated settings.
    """
    if is_listening(port):
        raise RemoteError(f"a debugger is already listening on port {port}; stop it first or pick another port")
    if audio and _arg_value(args, "--volume") is None:
        args = list(args) + ["--volume", "100"]
    exe, args, env, session, copied, live = _prepare(args, _session_dir(port), isolate_config, isolate_disks,
                                                     system_dir, headless, copy_hdfs)
    if isolate_config:
        with open(os.path.join(session, "appdata", "e9k-debugger.cfg"), "w", encoding="utf-8", newline="\n") as f:
            # input replay after a seek is off by default in e9k; the tools rely on it
            f.write("comp.config.replay_enabled=1\n")
            if audio:
                for system in ("amiga", "neogeo", "megadrive"):
                    f.write(f"comp.config.{system}.audio_enabled=1\n")
    args = _set_arg(args, "--remote-port", str(port))
    if "--make-smoke" in args or "--smoke-test" in args:
        history = False   # e9k keeps the rolling history off while recording/replaying a baseline
    if history and "E9K_STATE_BUFFER_BYTES" not in env:
        env["E9K_STATE_BUFFER_BYTES"] = str(int(history_mb) * 1024 * 1024)

    log_path = os.path.join(session, "run.log")
    log = open(log_path, "wb")
    kwargs = {}
    if os.name == "nt":
        kwargs["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP | 0x00000008  # DETACHED_PROCESS
    else:
        kwargs["start_new_session"] = True
    proc = subprocess.Popen([exe] + args, cwd=os.path.dirname(exe), env=env,
                            stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT, **kwargs)
    log.close()

    info = {"pid": proc.pid, "port": port, "session_dir": session, "log": log_path,
            "args": args, "copied_disks": copied, "isolated_config": isolate_config,
            "live_hard_drives": live}
    writable = [d["path"] for d in live if d["writable"]]
    if writable:
        info["hard_drive_note"] = ("these hard drives are used in place, not copied: the emulated "
                                   "Amiga (Workbench, WHDLoad saves, the game) can write to them: "
                                   + "; ".join(writable))
    with open(os.path.join(session, "session.json"), "w", encoding="utf-8") as f:
        json.dump(info, f, indent=2)

    if not wait_ready(port, timeout=timeout, proc=proc):
        tail = read_log_tail(log_path)
        if proc.poll() is None:
            proc.kill()
        raise RemoteError(f"debugger did not start listening on port {port} within {timeout:.0f}s.\n"
                          f"log ({log_path}):\n{tail}")
    status = command("status", port=port, timeout=10.0)
    info["status"] = status
    if history:
        try:
            info["history"] = command("history on", port=port, timeout=10.0)
        except RemoteError as exc:
            info["history_error"] = str(exc)
    if not status.get("core_loaded"):
        info["warning"] = "the debugger is running but no core/game loaded: check the log"
        info["log_tail"] = read_log_tail(log_path)
    return info


def _prepare(args, session, isolate_config, isolate_disks, system_dir, headless, copy_hdfs):
    """Shared setup for a debugger run: session folder, disk copies, settings isolation, PATH.

    Returns (exe, args, env, session, copied_disks, live_hard_drives).
    """
    args = list(args)
    exe = _debugger_exe()
    if not os.path.isfile(exe):
        raise RemoteError(f"debugger not built: {exe} is missing (see CLAUDE.md, Build)")
    shutil.rmtree(session, ignore_errors=True)
    os.makedirs(session, exist_ok=True)

    copied, live = [], []
    uae = _arg_value(args, "--uae")
    if uae:
        if not os.path.isfile(uae):
            raise RemoteError(f"uae config not found: {uae}")
        if isolate_disks:
            new_uae, copied, live = _isolate_uae(uae, session, copy_hdfs=copy_hdfs)
            args = _set_arg(args, "--uae", new_uae)
        else:
            _, _, live = _isolate_uae(uae, session)  # only to list the drives

    system_dir = system_dir or os.environ.get("E9K_SYSTEM_DIR")
    if system_dir and _arg_value(args, "--system-dir") is None:
        args = _set_arg(args, "--system-dir", system_dir)
    if _arg_value(args, "--save-dir") is None:
        saves = os.path.join(session, "saves")
        os.makedirs(saves, exist_ok=True)
        args = _set_arg(args, "--save-dir", saves)
    if headless and "--headless" not in args:
        args.append("--headless")
    if _arg_value(args, "--volume") is None:
        args = _set_arg(args, "--volume", "0")
    extra = os.environ.get("E9K_EXTRA_ARGS", "").split()   # e.g. "--no-opengl" on a GPU-less CI machine
    args += [a for a in extra if a not in args]
    smoke_dir = _arg_value(args, "--make-smoke")
    if smoke_dir:
        os.makedirs(smoke_dir, exist_ok=True)   # e9k creates only the last folder level itself

    env = dict(os.environ)
    msys_bin = os.environ.get("E9K_MSYS_BIN", r"C:\msys64\mingw64\bin")
    if os.name == "nt" and os.path.isdir(msys_bin):
        env["PATH"] = msys_bin + os.pathsep + env.get("PATH", "")
    if isolate_config:
        appdata = os.path.join(session, "appdata")
        os.makedirs(appdata, exist_ok=True)
        env["APPDATA"] = appdata
        env["HOME"] = appdata
        # named outright too: it beats a portable e9k-debugger.cfg beside a packaged exe
        env["E9K_CONFIG_FILE"] = os.path.join(appdata, "e9k-debugger.cfg")
    return exe, args, env, session, copied, live


def smoke_compare(args, folder, isolate_config=True, isolate_disks=True, system_dir=None,
                  timeout=600.0, copy_hdfs=False, threshold=None, no_audio=False):
    """Replay a smoke baseline (recorded with --make-smoke) against the current build.

    Runs e9k-debugger headless with --smoke-test FOLDER until the recorded inputs are used up
    (about 10x speed), then reports whether every frame (and the audio) matched.
    Returns a dict: passed, exit_code, mismatches [{frame, reference, current}], messages, log.
    """
    import re
    folder = os.path.abspath(folder)
    if not os.path.isdir(folder):
        raise RemoteError(f"no baseline folder {folder}")
    session = os.path.join(SESSIONS_DIR, "compare")
    exe, args, env, session, copied, live = _prepare(args, session, isolate_config, isolate_disks,
                                                     system_dir, True, copy_hdfs)
    args = [a for a in args if a != "--remote-port"]
    args += ["--smoke-test", folder]
    if threshold is not None:
        args += ["--smoke-threshold", str(int(threshold))]
    if no_audio:
        args += ["--smoke-no-audio"]   # an audio difference otherwise ends the compare before the screens
    log_path = os.path.join(session, "run.log")
    with open(log_path, "wb") as log:
        try:
            proc = subprocess.run([exe] + args, cwd=os.path.dirname(exe), env=env, stdin=subprocess.DEVNULL,
                                  stdout=log, stderr=subprocess.STDOUT, timeout=timeout)
            code = proc.returncode
        except subprocess.TimeoutExpired:
            code = None
    with open(log_path, "r", encoding="utf-8", errors="replace") as f:
        text = f.read()
    mismatches = []
    for m in re.finditer(r"Smoke test mismatch at frame #(\d+)", text):
        frame = int(m.group(1))
        mismatches.append({"frame": frame,
                           "reference": os.path.join(folder, f"{frame}.png"),
                           "current": os.path.join(folder, f"diff-{frame}.png")})
    keep = ("smoke", "SMOKE", "mismatch", "playback")
    messages = [l for l in text.splitlines() if any(k in l for k in keep)]
    passed = code == 0 and "SMOKE TEST PASSED" in text and not mismatches
    audio = re.search(r"audio mismatch at byte (\d+)", text)
    result = {"passed": passed, "exit_code": code, "mismatches": mismatches, "messages": messages[-20:],
              "log": log_path, "baseline": folder, "live_hard_drives": live, "audio_checked": not no_audio}
    if audio:
        result["audio_mismatch_byte"] = int(audio.group(1))
    if code is None:
        result["error"] = f"timed out after {timeout:.0f}s"
    return result


def read_log_tail(path, lines=30):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return "\n".join(f.read().splitlines()[-lines:])
    except OSError:
        return ""


def _pid_alive(pid):
    if os.name == "nt":
        out = subprocess.run(["tasklist", "/FI", f"PID eq {pid}", "/NH"], capture_output=True, text=True)
        return str(pid) in out.stdout
    try:
        os.kill(pid, 0)
        return True
    except OSError:
        return False


def stop(port=DEFAULT_PORT, timeout=10.0):
    """Ask the debugger on port to quit; kill the launched process if it doesn't."""
    session_file = os.path.join(_session_dir(port), "session.json")
    pid = None
    if os.path.isfile(session_file):
        try:
            with open(session_file, encoding="utf-8") as f:
                pid = json.load(f).get("pid")
        except (OSError, json.JSONDecodeError):
            pid = None
    quit_sent = False
    try:
        command("quit", port=port, timeout=5.0)
        quit_sent = True
    except RemoteError:
        pass
    killed = False
    if pid:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline and _pid_alive(pid):
            time.sleep(0.25)
        if _pid_alive(pid):
            if os.name == "nt":
                subprocess.run(["taskkill", "/PID", str(pid), "/F"], capture_output=True)
            else:
                os.kill(pid, 9)
            killed = True
    return {"ok": quit_sent or killed or not pid, "quit_sent": quit_sent, "killed": killed, "pid": pid}

#!/bin/sh
# Copy the MinGW DLLs a Windows exe needs beside it (or into DEST), so it runs without MSYS2 on PATH.
# Walks the import tables with objdump, through every DLL found in the MinGW bin folder, so the list follows
# the installed MSYS2 packages. SDL3.dll is added when SDL2.dll is copied and SDL3.dll exists: recent MSYS2
# ships SDL2 as sdl2-compat, which loads SDL3 at run time (not an import objdump can see).
#
# Usage: w64-copy-dlls.sh <exe> [dest-dir]   (env: MINGW_BIN, default /mingw64/bin; OBJDUMP)
#
# Copyright © 2026 Mark Green
# Part of engine9000 (https://github.com/alpine9000/engine9000-public).
# GNU General Public License version 2; see COPYING for license details.

set -e
exe="$1"
dest="${2:-$(dirname "$exe")}"
bin="${MINGW_BIN:-/mingw64/bin}"
objdump="${OBJDUMP:-objdump}"
if [ -z "$exe" ] || [ ! -f "$exe" ]; then
    echo "usage: $0 <exe> [dest-dir]" >&2
    exit 2
fi
mkdir -p "$dest"

seen=" "
todo="$exe"
copied=0
add() {
    case "$seen" in *" $1 "*) return;; esac
    seen="$seen$1 "
    if [ -f "$bin/$1" ]; then
        todo="$todo $bin/$1"
        if [ ! -f "$dest/$1" ] || [ "$bin/$1" -nt "$dest/$1" ]; then
            cp "$bin/$1" "$dest/$1"
            copied=$((copied + 1))
        fi
    fi
}
while [ -n "$todo" ]; do
    set -- $todo
    file="$1"
    shift
    todo="$*"
    for dll in $("$objdump" -p "$file" | awk '/DLL Name:/ {print $3}'); do
        add "$dll"
        if [ "$dll" = "SDL2.dll" ] && [ -f "$bin/SDL3.dll" ]; then
            add SDL3.dll
        fi
    done
done
echo "w64-copy-dlls: $copied copied to $dest"

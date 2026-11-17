#!/usr/bin/env python3
"""Write a tiny Mega Drive ROM for exercising the e9k-debugger remote control.

It needs no BIOS and no toolchain. The default program is:

  0x200  lea    $FF0000,a0
  0x206  addq.l #1,(a0)       <- counter at $FF0000 increments forever
  0x208  bra.s  0x206

All exception vectors point at an RTE at 0x210. Nothing is drawn, so screenshots
are a blank 320x224 frame.

With --crash, the program counts to 300000 and then faults, for testing exception
catching ("run"):

  0x200  lea    $FF0000,a0
  0x206  addq.l #1,(a0)
  0x208  cmpi.l #300000,(a0)
  0x20E  bne.s  0x206
  0x210  <the fault>          illegal: ILLEGAL; address: move.w d0,$FF0001;
                              zerodiv: moveq #0,d1 / divu.w d1,d0
  then   bra.s  *

and each exception vector N has its own handler, a "bra.s *" at $400 + N*4, so the
reported vector is unambiguous.

Usage: make-md-test-rom.py [--crash illegal|address|zerodiv] <out.bin>
"""

import struct
import sys

CRASH_CODE = {
    "illegal": "4AFC",                    # ILLEGAL
    "address": "33C000FF0001",            # move.w d0,$00FF0001 (odd address)
    "zerodiv": "7200" "80C1",             # moveq #0,d1 / divu.w d1,d0
}


def header(rom):
    rom[0:4] = struct.pack(">I", 0x00FFFE00)      # initial SSP
    rom[4:8] = struct.pack(">I", 0x00000200)      # reset PC
    rom[0x100:0x110] = b"SEGA MEGA DRIVE "
    rom[0x150:0x160] = b"E9K REMOTE TEST "
    rom[0x1A0:0x1A8] = struct.pack(">II", 0, len(rom) - 1)
    rom[0x1A8:0x1B0] = struct.pack(">II", 0xFF0000, 0xFFFFFF)


def build(crash=None):
    rom = bytearray(0x20000)
    header(rom)
    if not crash:
        for v in range(2, 64):
            rom[v * 4:v * 4 + 4] = struct.pack(">I", 0x00000210)
        code = bytes.fromhex("41F900FF0000" "5290" "60FC")
        rom[0x200:0x200 + len(code)] = code
        rom[0x210:0x212] = bytes.fromhex("4E73")
        return rom
    for v in range(2, 64):
        handler = 0x400 + v * 4
        rom[v * 4:v * 4 + 4] = struct.pack(">I", handler)
        rom[handler:handler + 2] = bytes.fromhex("60FE")      # bra.s *
    code = bytes.fromhex("41F900FF0000" "5290" "0C90" + "%08X" % 300000 + "66F6")
    code += bytes.fromhex(CRASH_CODE[crash]) + bytes.fromhex("60FE")
    rom[0x200:0x200 + len(code)] = code
    return rom


if __name__ == "__main__":
    args = sys.argv[1:]
    crash = None
    if len(args) == 3 and args[0] == "--crash" and args[1] in CRASH_CODE:
        crash = args[1]
        args = args[2:]
    if len(args) != 1:
        print(__doc__)
        sys.exit(2)
    with open(args[0], "wb") as f:
        f.write(build(crash))
    print(args[0])

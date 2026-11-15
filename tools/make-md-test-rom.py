#!/usr/bin/env python3
"""Write a tiny Mega Drive ROM for exercising the e9k-debugger remote control.

It needs no BIOS and no toolchain. The program is:

  0x200  lea    $FF0000,a0
  0x206  addq.l #1,(a0)       <- counter at $FF0000 increments forever
  0x208  bra.s  0x206

All exception vectors point at an RTE at 0x210. Nothing is drawn, so screenshots
are a blank 320x224 frame.

Usage: make-md-test-rom.py <out.bin>
"""

import struct
import sys


def build():
    rom = bytearray(0x20000)
    rom[0:4] = struct.pack(">I", 0x00FFFE00)      # initial SSP
    rom[4:8] = struct.pack(">I", 0x00000200)      # reset PC
    for v in range(2, 64):
        rom[v * 4:v * 4 + 4] = struct.pack(">I", 0x00000210)
    rom[0x100:0x110] = b"SEGA MEGA DRIVE "
    rom[0x150:0x160] = b"E9K REMOTE TEST "
    rom[0x1A0:0x1A8] = struct.pack(">II", 0, len(rom) - 1)
    rom[0x1A8:0x1B0] = struct.pack(">II", 0xFF0000, 0xFFFFFF)
    code = bytes.fromhex("41F900FF0000" "5290" "60FC")
    rom[0x200:0x200 + len(code)] = code
    rom[0x210:0x212] = bytes.fromhex("4E73")
    return rom


if __name__ == "__main__":
    if len(sys.argv) != 2:
        print(__doc__)
        sys.exit(2)
    with open(sys.argv[1], "wb") as f:
        f.write(build())
    print(sys.argv[1])

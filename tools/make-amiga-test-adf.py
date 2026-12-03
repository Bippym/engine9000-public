#!/usr/bin/env python3
# Copyright © 2026 Mark Green. GNU General Public License version 2; see COPYING.
"""Write a bootable Amiga test disk (ADF) whose load and frame rate are known in advance.

It needs no assembler: the 68000 program below is assembled here from hand-checked opcodes.
It runs from the boot block, takes over the machine (any Kickstart, 512 KB chip RAM), shows a
one-plane screen and loops in four phases of 250 video frames each, repeating:

  phase  colour  work per game frame                         expected game frame rate
  0      blue    none                                         50 fps (PAL)
  1      red     a 112 KB blitter clear                       about 25 fps, blitter-bound
  2      green   none, but a copper list of 20 moves per line 50 fps, heavy copper DMA
  3      yellow  a CPU loop of about 1.5 frames               about 25 fps, CPU-bound

A game frame ends with a buffer swap: the CPU points both copper lists at the other bitplane,
which is what e9k's frame statistics (stats) watch for. A level-3 interrupt counts video frames.

Phase markers for e9k's phase waterfall (stats waterfall): each game frame writes 1 to the marker
register $DFF1FE (a no-op register) at the top of the loop, 2 before the work, 3 when it starts waiting
for the vertical blank and 4 before the buffer swap. label_address() gives code addresses for PC markers.
Each game frame also calls tick (a 200-pass dbf loop), which calls tick_inner (400 passes), for e9k's
per-frame call trees (stats calls): tick_inner's own time is about twice tick's. build_adf(calls=False) leaves
the call out (for exact-replay checks: a replay can end a frame one tight-loop pass later, which tick's counter
in D2 would show).

Memory: code copy $78000, stacks below $7E000, frame counter $7F000, copper lists $30000 and
$32000, bitplanes $40000 and $44000, blitter target $50000-$6BFFF.

With --60hz the program first writes 0 to BEAMCON0, switching an ECS/AGA PAL machine to 60 Hz (262 lines) as
some games do; the core then runs the NTSC chipset clock.

With --audio Paula channel 0 (left) plays a square wave by DMA all the time, for e9k's AUDIO window and the remote
`audio` command: a 16-byte sample at AUDIO_SAMPLE (8 bytes $7F, 8 bytes $81), AUD0LEN 8 words, period AUDIO_PERIOD
(428: ProTracker C-2, 3546895 / 428 = 8287 Hz on PAL, a 518 Hz tone), volume 64. Channels 1-3 stay off.

Usage: make-amiga-test-adf.py [--60hz] [--audio] out.adf
"""

import struct
import sys

CODE_COPY = 0x78000
BLITS = 1            # blitter clears per game frame in phase 1
BLTSIZE = 0xE000     # each clear: 896 lines x 64 words (112 KB)
CPU_LOOP = 15000     # subq/bne iterations in phase 3
AUDIO_SAMPLE = 0x20000   # --audio: the square wave's sample in chip RAM
AUDIO_PERIOD = 428       # --audio: AUD0PER


class Asm:
    """Two-pass assembler for a fixed list of encoded instructions with label fix-ups."""

    def __init__(self):
        self.items = []

    def w(self, *words):
        self.items.append(("words", words))

    def label(self, name):
        self.items.append(("label", name))

    def b8(self, op, target):          # Bcc.s / BRA.s: op is the high byte (0x60 bra, 0x66 bne, 0x67 beq)
        self.items.append(("b8", op, target))

    def b16(self, opword, target):     # BRA.w / BSR.w / DBcc: opword then a displacement from its own address
        self.items.append(("b16", opword, target))

    def pcrel(self, opword, target):   # LEA d16(PC),An
        self.items.append(("b16", opword, target))

    def abs_of(self, opword, target, tail=()):   # opword, then the copied address of a label, then more words
        self.items.append(("abs", opword, target, tail))

    def _size(self, item):
        kind = item[0]
        if kind == "words":
            return 2 * len(item[1])
        if kind == "label":
            return 0
        if kind == "b8":
            return 2
        if kind == "b16":
            return 4
        return 6 + 2 * len(item[3])

    def assemble(self):
        labels, pc = {}, 0
        for item in self.items:
            if item[0] == "label":
                labels[item[1]] = pc
            pc += self._size(item)
        self.labels = labels
        out, pc = bytearray(), 0
        for item in self.items:
            kind = item[0]
            if kind == "words":
                for word in item[1]:
                    out += struct.pack(">H", word & 0xFFFF)
            elif kind == "b8":
                disp = labels[item[2]] - (pc + 2)
                assert -128 <= disp <= 127 and disp != 0, item
                out += struct.pack(">BB", item[1], disp & 0xFF)
            elif kind == "b16":
                disp = labels[item[2]] - (pc + 2)
                assert -32768 <= disp <= 32767, item
                out += struct.pack(">Hh", item[1], disp)
            elif kind == "abs":
                out += struct.pack(">HI", item[1], CODE_COPY + labels[item[2]])
                for word in item[3]:
                    out += struct.pack(">H", word)
            pc += self._size(item)
        return bytes(out)


def program(beam60=False, calls=True, audio=False):
    a = Asm()
    # --- copy ourselves to CODE_COPY, enter supervisor mode there through TRAP #0
    a.label("start")
    a.pcrel(0x41FA, "start")                   # lea     start(pc),a0
    a.w(0x43F9, CODE_COPY >> 16, CODE_COPY & 0xFFFF)   # lea  CODE_COPY,a1
    a.w(0x303C, 255)                           # move.w  #255,d0
    a.label("copy")
    a.w(0x22D8)                                # move.l  (a0)+,(a1)+
    a.b16(0x51C8, "copy")                      # dbf     d0,copy
    a.abs_of(0x21FC, "super", (0x0080,))       # move.l  #super,$80.w   (TRAP #0 vector)
    a.w(0x4E40)                                # trap    #0
    a.label("super")
    a.w(0x4FF9, 0x0007, 0xE000)                # lea     $7e000,sp      (supervisor stack)
    a.w(0x46FC, 0x2000)                        # move.w  #$2000,sr
    # --- hardware off
    a.w(0x4BF9, 0x00DF, 0xF000)                # lea     $dff000,a5
    a.w(0x3B7C, 0x7FFF, 0x009A)                # move.w  #$7fff,INTENA(a5)
    a.w(0x3B7C, 0x7FFF, 0x0096)                # move.w  #$7fff,DMACON(a5)
    a.w(0x3B7C, 0x7FFF, 0x009C)                # move.w  #$7fff,INTREQ(a5)
    if beam60:
        a.w(0x3B7C, 0x0000, 0x01DC)            # move.w  #0,BEAMCON0(a5)  (60 Hz on an ECS/AGA PAL machine)
    a.w(0x49F9, 0x0007, 0xF000)                # lea     $7f000,a4      (frame counter)
    a.w(0x4294)                                # clr.l   (a4)
    # --- two bitplanes with different patterns, so a swap is visible
    a.w(0x41F9, 0x0004, 0x0000)                # lea     $40000,a0
    a.w(0x303C, 2559)                          # move.w  #2559,d0
    a.label("fill0")
    a.w(0x20FC, 0xAAAA, 0xAAAA)                # move.l  #$aaaaaaaa,(a0)+
    a.b16(0x51C8, "fill0")                     # dbf     d0,fill0
    a.w(0x41F9, 0x0004, 0x4000)                # lea     $44000,a0
    a.w(0x303C, 2559)                          # move.w  #2559,d0
    a.label("fill1")
    a.w(0x20FC, 0x0F0F, 0x0F0F)                # move.l  #$0f0f0f0f,(a0)+
    a.b16(0x51C8, "fill1")                     # dbf     d0,fill1
    # --- copper lists: light at $30000, heavy at $32000
    a.w(0x41F9, 0x0003, 0x0000)                # lea     $30000,a0
    a.w(0x7000)                                # moveq   #0,d0
    a.b16(0x6100, "build")                     # bsr     build
    a.w(0x41F9, 0x0003, 0x2000)                # lea     $32000,a0
    a.w(0x7001)                                # moveq   #1,d0
    a.b16(0x6100, "build")                     # bsr     build
    # --- vertical blank interrupt, copper, DMA on
    a.pcrel(0x41FA, "vbl")                     # lea     vbl(pc),a0
    a.w(0x21C8, 0x006C)                        # move.l  a0,$6c.w
    a.w(0x2B7C, 0x0003, 0x0000, 0x0080)        # move.l  #$30000,COP1LC(a5)
    a.w(0x3B40, 0x0088)                        # move.w  d0,COPJMP1(a5)
    if audio:
        hi, lo = AUDIO_SAMPLE >> 16, AUDIO_SAMPLE & 0xFFFF
        a.w(0x23FC, 0x7F7F, 0x7F7F, hi, lo)    # move.l  #$7f7f7f7f,AUDIO_SAMPLE
        a.w(0x23FC, 0x7F7F, 0x7F7F, hi, lo + 4)
        a.w(0x23FC, 0x8181, 0x8181, hi, lo + 8)    # move.l  #$81818181,AUDIO_SAMPLE+8
        a.w(0x23FC, 0x8181, 0x8181, hi, lo + 12)
        a.w(0x2B7C, hi, lo, 0x00A0)            # move.l  #AUDIO_SAMPLE,AUD0LC(a5)
        a.w(0x3B7C, 0x0008, 0x00A4)            # move.w  #8,AUD0LEN(a5)
        a.w(0x3B7C, AUDIO_PERIOD, 0x00A6)      # move.w  #AUDIO_PERIOD,AUD0PER(a5)
        a.w(0x3B7C, 0x0040, 0x00A8)            # move.w  #64,AUD0VOL(a5)
    a.w(0x3B7C, 0x83C1 if audio else 0x83C0, 0x0096)   # move.w  #$83c0,DMACON(a5)  DMAEN BPLEN COPEN BLTEN (+AUD0EN)
    a.w(0x3B7C, 0xC020, 0x009A)                # move.w  #$c020,INTENA(a5)  INTEN VERTB
    a.w(0x7C00)                                # moveq   #0,d6          (which buffer)
    # --- the game loop
    a.label("loop")
    a.w(0x3B7C, 0x0001, 0x01FE)                # move.w  #1,$1fe(a5)    (phase marker: loop)
    a.w(0x2A14)                                # move.l  (a4),d5        (frame at start of game frame)
    a.w(0x2005)                                # move.l  d5,d0
    a.w(0x80FC, 250)                           # divu    #250,d0
    a.w(0x0240, 0x0003)                        # andi.w  #3,d0          (phase)
    a.w(0xD040)                                # add.w   d0,d0
    a.pcrel(0x41FA, "colours")                 # lea     colours(pc),a0
    a.w(0x3230, 0x0000)                        # move.w  0(a0,d0.w),d1
    a.w(0x33C1, 0x0003, 0x000A)                # move.w  d1,$3000a      (COLOR00 in both lists)
    a.w(0x33C1, 0x0003, 0x200A)                # move.w  d1,$3200a
    a.w(0x0C40, 0x0004)                        # cmpi.w  #4,d0          (phase 2: heavy copper list)
    a.b8(0x66, "light")                        # bne.s   light
    a.w(0x2B7C, 0x0003, 0x2000, 0x0080)        # move.l  #$32000,COP1LC(a5)
    a.b8(0x60, "work")                         # bra.s   work
    a.label("light")
    a.w(0x2B7C, 0x0003, 0x0000, 0x0080)        # move.l  #$30000,COP1LC(a5)
    a.label("work")
    a.w(0x3B7C, 0x0002, 0x01FE)                # move.w  #2,$1fe(a5)    (phase marker: work)
    if calls:
        a.b16(0x6100, "tick")                  # bsr     tick           (a known call chain)
    a.w(0x0C40, 0x0002)                        # cmpi.w  #2,d0          (phase 1: blitter)
    a.b8(0x66, "notblit")                      # bne.s   notblit
    a.w(0x7400 | (BLITS - 1))                  # moveq   #BLITS-1,d2
    a.label("blit")
    a.w(0x082D, 0x0006, 0x0002)                # btst    #6,DMACONR(a5)  (BBUSY)
    a.b8(0x66, "blit")                         # bne.s   blit
    a.w(0x2B7C, 0x0100, 0x0000, 0x0040)        # move.l  #$01000000,BLTCON0(a5)  (D only, clear)
    a.w(0x2B7C, 0x0005, 0x0000, 0x0054)        # move.l  #$50000,BLTDPT(a5)
    a.w(0x3B7C, 0x0000, 0x0066)                # move.w  #0,BLTDMOD(a5)
    a.w(0x3B7C, BLTSIZE, 0x0058)               # move.w  #BLTSIZE,BLTSIZE(a5)
    a.b16(0x51CA, "blit")                      # dbf     d2,blit
    a.label("blitwait")
    a.w(0x082D, 0x0006, 0x0002)                # btst    #6,DMACONR(a5)
    a.b8(0x66, "blitwait")                     # bne.s   blitwait
    a.b8(0x60, "done")                         # bra.s   done
    a.label("notblit")
    a.w(0x0C40, 0x0006)                        # cmpi.w  #6,d0          (phase 3: CPU)
    a.b8(0x66, "done")                         # bne.s   done
    a.w(0x243C, CPU_LOOP >> 16, CPU_LOOP & 0xFFFF)     # move.l  #CPU_LOOP,d2
    a.label("cpu")
    a.w(0x5382)                                # subq.l  #1,d2
    a.b8(0x66, "cpu")                          # bne.s   cpu
    a.label("done")
    a.w(0x3B7C, 0x0003, 0x01FE)                # move.w  #3,$1fe(a5)    (phase marker: wait)
    a.label("waitvbl")
    a.w(0xBA94)                                # cmp.l   (a4),d5
    a.b8(0x67, "waitvbl")                      # beq.s   waitvbl
    a.label("swap")
    a.w(0x3B7C, 0x0004, 0x01FE)                # move.w  #4,$1fe(a5)    (phase marker: swap)
    # --- swap buffers: point BPL1PT in both copper lists at the other plane
    a.w(0x0A46, 0x0001)                        # eori.w  #1,d6
    a.w(0x223C, 0x0004, 0x0000)                # move.l  #$40000,d1
    a.w(0x4A46)                                # tst.w   d6
    a.b8(0x67, "plane0")                       # beq.s   plane0
    a.w(0x223C, 0x0004, 0x4000)                # move.l  #$44000,d1
    a.label("plane0")
    a.w(0x33C1, 0x0003, 0x0006)                # move.w  d1,$30006      (BPL1PTL)
    a.w(0x33C1, 0x0003, 0x2006)                # move.w  d1,$32006
    a.w(0x4841)                                # swap    d1
    a.w(0x33C1, 0x0003, 0x0002)                # move.w  d1,$30002      (BPL1PTH)
    a.w(0x33C1, 0x0003, 0x2002)                # move.w  d1,$32002
    a.b16(0x6000, "loop")                      # bra     loop
    # --- vertical blank: count frames
    a.label("vbl")
    a.w(0x52B9, 0x0007, 0xF000)                # addq.l  #1,$7f000
    a.w(0x33FC, 0x0020, 0x00DF, 0xF09C)        # move.w  #$0020,INTREQ
    a.w(0x33FC, 0x0020, 0x00DF, 0xF09C)        # move.w  #$0020,INTREQ
    a.w(0x4E73)                                # rte
    # --- tick: 200 dbf passes, then tick_inner: 400 passes
    a.label("tick")
    a.w(0x343C, 199)                           # move.w  #199,d2
    a.label("tickloop")
    a.b16(0x51CA, "tickloop")                  # dbf     d2,tickloop
    a.b16(0x6100, "tick_inner")                # bsr     tick_inner
    a.w(0x4E75)                                # rts
    a.label("tick_inner")
    a.w(0x343C, 399)                           # move.w  #399,d2
    a.label("tickinloop")
    a.b16(0x51CA, "tickinloop")                # dbf     d2,tickinloop
    a.w(0x4E75)                                # rts
    # --- build a copper list at a0; d0 != 0 adds 20 COLOR00 moves on each line $2c-$ef
    a.label("build")
    a.w(0x20FC, 0x00E0, 0x0004)                # BPL1PTH $0004   (offset 0, value at +2)
    a.w(0x20FC, 0x00E2, 0x0000)                # BPL1PTL $0000   (value at +6)
    a.w(0x20FC, 0x0180, 0x0006)                # COLOR00         (value at +10)
    a.w(0x20FC, 0x0100, 0x1200)                # BPLCON0 one plane, colour
    a.w(0x20FC, 0x008E, 0x2C81)                # DIWSTRT
    a.w(0x20FC, 0x0090, 0x2CC1)                # DIWSTOP
    a.w(0x20FC, 0x0092, 0x0038)                # DDFSTRT
    a.w(0x20FC, 0x0094, 0x00D0)                # DDFSTOP
    a.w(0x20FC, 0x0108, 0x0000)                # BPL1MOD
    a.w(0x20FC, 0x0182, 0x0FFF)                # COLOR01
    a.w(0x4A40)                                # tst.w   d0
    a.b8(0x67, "buildend")                     # beq.s   buildend
    a.w(0x323C, 0x2C01)                        # move.w  #$2c01,d1      (WAIT line $2c)
    a.label("line")
    a.w(0x30C1)                                # move.w  d1,(a0)+
    a.w(0x30FC, 0xFFFE)                        # move.w  #$fffe,(a0)+
    a.w(0x7413)                                # moveq   #19,d2
    a.label("move")
    a.w(0x30FC, 0x0180)                        # move.w  #$0180,(a0)+
    a.w(0x30C2)                                # move.w  d2,(a0)+
    a.b16(0x51CA, "move")                      # dbf     d2,move
    a.w(0x0641, 0x0100)                        # addi.w  #$0100,d1
    a.w(0x0C41, 0xF001)                        # cmpi.w  #$f001,d1
    a.b8(0x66, "line")                         # bne.s   line
    a.label("buildend")
    a.w(0x20FC, 0xFFFF, 0xFFFE)                # end of copper list
    a.w(0x4E75)                                # rts
    a.label("colours")
    a.w(0x0006, 0x0600, 0x0060, 0x0660)        # blue, red, green, yellow
    code = a.assemble()
    program.labels = a.labels
    return code


def label_address(name):
    """Where a label of the program runs (after it copies itself to CODE_COPY)."""
    program()
    return CODE_COPY + program.labels[name]


def bootblock(beam60=False, calls=True, audio=False):
    code = program(beam60, calls, audio)
    assert len(code) <= 1024 - 12, f"boot code is {len(code)} bytes"
    block = bytearray(1024)
    block[0:4] = b"DOS\0"
    block[8:12] = struct.pack(">I", 880)
    block[12:12 + len(code)] = code
    total = 0
    for i in range(0, 1024, 4):
        total += struct.unpack(">I", block[i:i + 4])[0]
        if total > 0xFFFFFFFF:
            total = (total & 0xFFFFFFFF) + 1
    block[4:8] = struct.pack(">I", (~total) & 0xFFFFFFFF)
    return bytes(block)


def build_adf(beam60=False, calls=True, audio=False):
    adf = bytearray(901120)
    adf[0:1024] = bootblock(beam60, calls, audio)
    return bytes(adf)


if __name__ == "__main__":
    args = sys.argv[1:]
    beam60 = "--60hz" in args
    audio = "--audio" in args
    paths = [x for x in args if x not in ("--60hz", "--audio")]
    if len(paths) != 1 or paths[0].startswith("-"):
        print(__doc__)
        sys.exit(2)
    with open(paths[0], "wb") as f:
        f.write(build_adf(beam60, audio=audio))
    print(paths[0])

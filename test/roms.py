#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""roms.py ROMSTEST FOLDER [BIOS]: cards with the C64's ROMs under many names, and what src/roms.c finds.

The ROMs are made up: only the bytes that tell a C64's from another
computer's are in them. With BIOS (a folder of real ones, C64_Kernal.bin,
C64_Basic.bin, C64_Chargen.bin), those are used instead."""
import os
import shutil
import subprocess
import sys
import zipfile

exe, work = sys.argv[1:3]
bios = sys.argv[3] if len(sys.argv) > 3 else None
here = os.path.dirname(os.path.abspath(__file__))
# fonts: the letter A is what tells them apart
FAT, THIN = bytes([0x18, 0x3C, 0x66, 0x7E, 0x66, 0x66, 0x66, 0]), bytes([0x18, 0x24, 0x42, 0x7E, 0x42, 0x42, 0x42, 0])


def made(seed, size, at):
    b = bytearray((i * seed >> 3) & 255 for i in range(size))
    for a, data in at.items():
        b[a:a + len(data)] = data
    return bytes(b)


def font(letter):
    half = bytearray((i * 7 >> 2) & 255 for i in range(1024))
    half[8:16] = letter
    half[256:264] = bytes(8)
    return (bytes(half) + bytes(c ^ 255 for c in half)) * 2


K = made(5, 8192, {0x1F81: b"\x4c", 0x1FFA: bytes([0x43, 0xFE, 0xE2, 0xFC, 0x48, 0xFF])})
B = made(3, 8192, {0: b"\x94\xe3\x7b\xe3CBMBASIC"})
C = font(FAT)
if bios:
    K, B, C = [open(os.path.join(bios, "C64_%s.bin" % n), "rb").read() for n in ("Kernal", "Basic", "Chargen")]
VK = made(5, 8192, {0x1F81: b"\x4c", 0x1FFA: bytes([0xA9, 0xFE, 0x22, 0xFD, 0x72, 0xFF])})      # a VIC-20's
VB = made(3, 8192, {0: b"\x78\xe3\x67\xe4CBMBASIC"})
VC = font(THIN)
CV = made(9, 8192, {})                                                                         # another computer's
UK, UB, UC = "BIOS/C64_Kernal.bin", "BIOS/C64_Basic.bin", "BIOS/C64_Chargen.bin"
OTHERS = {"BIOS/coleco.rom": CV, "BIOS/vic20 kernal.bin": VK, "BIOS/vic20 basic.bin": VB, "BIOS/vic20 char.bin": VC}
NEEDS = b"# picked\r\n/BIOS/C64_Kernal.bin\t%s\r\n"
bad = 0


def zipped(files):
    p = os.path.join(work, "z.zip")
    with zipfile.ZipFile(p, "w", zipfile.ZIP_DEFLATED) as z:
        for n, d in files.items():
            z.writestr(n, d)
    with open(p, "rb") as f:
        return f.read()


def case(what, files, *want):
    global bad
    tree = os.path.join(work, "tree")
    shutil.rmtree(tree, ignore_errors=True)
    for n, d in files.items():
        p = os.path.join(tree, n)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(d)
    img = os.path.join(work, "card.img")
    subprocess.run([sys.executable, os.path.join(here, "fatcard.py"), tree, img], check=True)
    out = subprocess.run([exe, img], stdout=subprocess.PIPE, check=True).stdout.decode().replace("\r", "").split("\n")
    got = [" ".join(line.split(" ")[1:]).rsplit(" ", 1)[0] for line in out[:3]]
    ok = got == list(want)
    print("%-46s %s  (%s)" % (what, "ok" if ok else "FAIL", out[3]))
    if not ok:
        bad += 1
        print("   wanted", want, "\n   got   ", got)


def found(*names):
    return ["found /" + n for n in names]


case("the usual names", {UK: K, UB: B, UC: C}, *found(UK, UB, UC))
case("kernel, any case", {"BIOS/c64_kernel.BIN": K, UB: B, UC: C}, "found /BIOS/C64_Kernel.bin", *found(UB, UC))
case("names of one's own, others' about", dict(OTHERS, **{"BIOS/one": K, "BIOS/two": B, "BIOS/three": C}),
     *found("BIOS/one", "BIOS/two", "BIOS/three"))
case("VICE's names, a folder deep", dict(OTHERS, **{"BIOS/VICE/kernal": K, "BIOS/VICE/basic": B, "BIOS/Fonts/chargen": C}),
     *found("BIOS/VICE/kernal", "BIOS/VICE/basic", "BIOS/Fonts/chargen"))
case("BIOS/C64 first", {"BIOS/A/k": K, "BIOS/C64/k": K, "BIOS/C64/b": B, "BIOS/C64/c": C},
     *found("BIOS/C64/k", "BIOS/C64/b", "BIOS/C64/c"))
case("two folders deep doesn't count", {"BIOS/A/B/k": K, UB: B, UC: C}, "missing -", *found(UB, UC))
case("BASIC and the KERNAL in one file", {"BIOS/251913-01.bin": B + K, "BIOS/c": C},
     *found("BIOS/251913-01.bin", "BIOS/251913-01.bin", "BIOS/c"))
case("MAME's c64.zip", dict(OTHERS, **{"BIOS/c64.zip": zipped({"901226-01.u3": B, "901227-03.u4": K, "901225-01.u5": C, "pla": b"x" * 245})}),
     *found("BIOS/c64.zip", "BIOS/c64.zip", "BIOS/c64.zip"))
case("only the others'", OTHERS, "missing -", "missing -", "missing -")
case("the others' with a C64's names", {UK: VK, UB: VB, UC: VC}, *["wrong /" + n for n in (UK, UB, UC)])
case("the same, and right ones too", {UK: VK, UB: CV, UC: VC, "BIOS/k": K, "BIOS/b": B, "BIOS/c": C},
     *found("BIOS/k", "BIOS/b", "BIOS/c"))
case("a game with the KERNAL's name", {UK: bytes(174848), UB: B, UC: C}, "size /" + UK, *found(UB, UC))
case("the menu was given a game", {"PLUGINS/NEEDS.TXT": NEEDS % b"/C64/game.d64", "C64/game.d64": bytes(174848), UB: B, UC: C},
     "size /C64/game.d64", *found(UB, UC))
case("the same, and the right one there", {"PLUGINS/NEEDS.TXT": NEEDS % b"/C64/game.d64", "C64/game.d64": bytes(174848),
     UK: K, UB: B, UC: C}, *found(UK, UB, UC))
case("the menu was given a good one elsewhere", {"PLUGINS/NEEDS.TXT": NEEDS % b"/Old/rom k", "Old/rom k": K, UB: B, UC: C},
     *found("Old/rom k", UB, UC))
case("the old places", {"C64/C64_Kernal.bin": K, "C64_Basic/C64_Basic.bin": B, "C64_Chargen.bin": C},
     *found("C64/C64_Kernal.bin", "C64_Basic/C64_Basic.bin", "C64_Chargen.bin"))
case("a Mac's ._ files", {"BIOS/._k": K, "BIOS/k": K, "BIOS/b": B, "BIOS/c": C}, *found("BIOS/k", "BIOS/b", "BIOS/c"))
case("an empty card", {"x": b"x"}, "missing -", "missing -", "missing -")
many = {"BIOS/bios file number %d.bin" % i: made(i | 1, (8192, 4096, 16384, 2048)[i % 4], {}) for i in range(97)}
case("100 files in /BIOS", dict(many, **{"BIOS/zk": K, "BIOS/zb": B, "BIOS/zc": C}), *found("BIOS/zk", "BIOS/zb", "BIOS/zc"))
sys.exit(1 if bad else 0)

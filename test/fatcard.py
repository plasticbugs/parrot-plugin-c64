#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""fatcard.py FOLDER OUT.img: a small FAT16 card image with the folder's files, long names and all.

For tests that read a card and must run anywhere, Windows too (tools/mkcard.sh
makes real ones, on a Mac or Linux)."""
import os
import struct
import sys

SPC, RES, ROOT = 4, 1, 512                      # sectors a cluster (2K), before the FAT, entries at the top
src, out = sys.argv[1:3]
clusters, chain = [b"", b""], [0xFFF8, 0xFFFF]  # each cluster's bytes, and the FAT


def store(data):                                # a file's or a folder's clusters: the first one
    if not data:
        return 0
    first = len(clusters)
    for i in range(0, len(data), SPC * 512):
        clusters.append(data[i:i + SPC * 512].ljust(SPC * 512, b"\0"))
        chain.append(len(clusters))
    chain[-1] = 0xFFFF
    return first


def entry(short, attr, first, size):
    return struct.pack("<11sB14xHI", short, attr, first, size)


def named(name, n, attr, first, size):          # the long name's pieces, then the short entry
    short = b"F%07dBIN" % n
    total = 0
    for c in short:
        total = ((total & 1) << 7 | total >> 1) + c & 255
    u = name.encode("utf-16-le") + b"\0\0"
    u += b"\xff" * (-len(u) % 26)
    parts = [u[i:i + 26] for i in range(0, len(u), 26)]
    b = b""
    for i in range(len(parts), 0, -1):
        p = parts[i - 1]
        b += bytes([i | (0x40 if i == len(parts) else 0)]) + p[:10] + bytes([15, 0, total]) + p[10:22] + b"\0\0" + p[22:]
    return b + entry(short, attr, first, size)


def folder(path, top):
    b = b"" if top else entry(b".          ", 16, 0, 0) + entry(b"..         ", 16, 0, 0)
    for n, name in enumerate(sorted(os.listdir(path))):
        p = os.path.join(path, name)
        if os.path.isdir(p):
            b += named(name, n, 16, folder(p, False), 0)
        else:
            with open(p, "rb") as f:
                data = f.read()
            b += named(name, n, 32, store(data), len(data))
    return b.ljust(ROOT * 32, b"\0") if top else store(b)


top = folder(src, True)
count = max(len(clusters) - 2, 5000)            # (fewer than 4085 would be FAT12)
fat = struct.pack("<%dH" % len(chain), *chain).ljust((count + 2) * 2, b"\0")
fat = fat.ljust((len(fat) + 511) // 512 * 512, b"\0")
total = RES + len(fat) // 512 + ROOT // 16 + count * SPC
boot = struct.pack("<3s8sHBHBHHBHHHII", b"\xeb\x3c\x90", b"C64TEST ", 512, SPC, RES, 1, ROOT, 0, 0xF8,
                   len(fat) // 512, 32, 64, 0, total)
boot += struct.pack("<BBBI11s8s", 0x80, 0, 0x29, 1, b"C64TEST    ", b"FAT16   ")
with open(out, "wb") as f:
    f.write(boot.ljust(510, b"\0") + b"\x55\xaa" + fat + top)
    for c in clusters[2:]:
        f.write(c)
    f.truncate(total * 512)

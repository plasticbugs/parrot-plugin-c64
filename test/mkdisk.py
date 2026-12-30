#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""test/mkdisk.py OUT.d64 [KIND] -- a disk image for the tests, made here
from nothing (Python 3 alone).

KIND  files     files of every type, for test/drive.c (the start)
      files40   the same with 40 tracks and error bytes, two sectors bad
      red       one program: the screen red, then RED2 loaded by it, green
      two       a program that waits for the next disk (NEXT on it, KIND blue)
      blue      NEXT: the screen blue
      code      a program that starts code of its own in the drive (M-E) and waits
      many      30 programs, for the list
"""
import sys


def spt(t):
    return 21 if t < 18 else 19 if t < 25 else 18 if t < 31 else 17


class Disk:
    def __init__(self, name, ident, tracks=35):
        self.tracks = tracks
        self.d = bytearray(sum(spt(t) for t in range(1, tracks + 1)) * 256)
        self.free = {t: set(range(spt(t))) for t in range(1, 36)}
        self.free[18] -= {0, 1}
        self.entries = []
        self.name, self.ident = name, ident
        self.at = (17, 0)

    def off(self, t, s):
        return (sum(spt(i) for i in range(1, t)) + s) * 256

    def put(self, t, s, b):
        o = self.off(t, s)
        self.d[o:o + len(b)] = b

    def take(self):
        t, s = self.at
        while True:
            for k in range(spt(t)):
                n = (s + k) % spt(t)
                if n in self.free[t]:
                    self.free[t].discard(n)
                    self.at = (t, (n + 10) % spt(t))
                    return t, n
            t = 19 if t == 1 else t - 1 if t < 18 else t + 1
            s = 0

    def chain(self, data, size=254):
        parts = [data[i:i + size] for i in range(0, len(data), size)] or [b"\r"]
        ts = [self.take() for _ in parts]
        for i, p in enumerate(parts):
            link = bytes(ts[i + 1]) if i + 1 < len(parts) else bytes((0, len(p) + 1))
            self.put(*ts[i], link + p)
        return ts

    def add(self, name, data, kind=0x82, hidden=b"", rec=0):
        ts = self.chain(data)
        side = (0, 0)
        blocks = len(ts)
        if rec:                                 # its side sector
            side = self.take()
            b = bytearray(256)
            b[0:6] = bytes((0, 15 + 2 * len(ts), 0, rec)) + bytes(side)
            for i, x in enumerate(ts):
                b[16 + 2 * i:18 + 2 * i] = bytes(x)
            self.put(*side, b)
            blocks += 1
        n = (name.encode("latin1") + (b"\xa0" + hidden if hidden else b"")).ljust(16, b"\xa0")[:16]
        self.entries.append(bytes((kind, *ts[0])) + n + bytes((*side, rec)) + bytes(6) + bytes((blocks & 255, blocks >> 8)))
        return ts

    def image(self, errors=None):
        dirs = [(18, 1)]
        for k in range(1, max(1, (len(self.entries) + 7) // 8)):
            s = (dirs[-1][1] + 3) % 19 or 1
            self.free[18].discard(s)
            dirs.append((18, s))
        for i, ts in enumerate(dirs):
            b = bytearray(256)
            b[0:2] = bytes(dirs[i + 1]) if i + 1 < len(dirs) else b"\0\xff"
            for k, e in enumerate(self.entries[i * 8:i * 8 + 8]):
                b[k * 32 + 2:k * 32 + 32] = e
            self.put(*ts, b)
        bam = bytearray(256)
        bam[0:4] = b"\x12\x01A\0"
        for t in range(1, 36):
            m = sum(1 << s for s in self.free[t])
            bam[4 * t:4 * t + 4] = bytes((len(self.free[t]), m & 255, m >> 8 & 255, m >> 16))
        bam[0x90:0xa0] = self.name.encode("latin1").ljust(16, b"\xa0")
        bam[0xa0:0xab] = b"\xa0\xa0" + self.ident.encode("latin1") + b"\xa02A" + b"\xa0" * 4
        self.put(18, 0, bam)
        out = bytes(self.d)
        if errors is not None:
            e = bytearray(b"\1" * (len(self.d) // 256))
            for (t, s), code in errors.items():
                e[self.off(t, s) // 256] = code
            out += bytes(e)
        return out


def basic(lines, at=0x0801):
    """[(number, bytes)] -> a BASIC program, its load address first"""
    out, p = bytearray((at & 255, at >> 8)), at
    for n, b in lines:
        p += len(b) + 5
        out += bytes((p & 255, p >> 8, n & 255, n >> 8)) + b + b"\0"
    return bytes(out) + b"\0\0"


def files(tracks=35):
    d = Disk("TEST DISK", "PC", tracks)
    d.add("HELLO", basic([(10, b"\x99\"HI\""), (20, b"\x80")]))
    d.add("BIG", b"\0\x60" + bytes((i * 7 + (i >> 8)) & 255 for i in range(598)))
    d.add("NOTES", b"".join(b"LINE %d OF THE NOTES\r" % i for i in range(1, 16)), 0x81)
    d.add("GONE", b"x", 0)
    d.add("USERS", b"USER FILE\r", 0x83)
    d.add("SPLAT", b"NOT CLOSED\r", 0x01)
    d.add("LOCKED", b"\0\xc0\x60", 0xc2)
    d.add("DELETED", b"DEL\r", 0x80)
    d.add("GAME", b"\0\x60GAME", 0x82, b",8,1")
    recs = b"".join((b"RECORD %d\r" % i).ljust(40, b"\0") for i in range(1, 9))
    recs += (b"\xff" + bytes(39)) * 4
    d.add("RECORDS", recs + b"\0" * (508 - len(recs)), 0x84, rec=40)
    d.add("EXACT", bytes(range(254)), 0x81)
    d.add("ONE", b"1", 0x81)
    d.add("SIXTEEN LETTERS!", b"\0\x6016", 0x82)
    d.add("OLD VIC GAME", basic([(10, b"\x99\"VIC\"")], 0x1001))
    return d


# (6510 code, put together by hand: each line's text is beside it)
def loader(name, colour):
    """at $0801 with a SYS to it: the border and background in colour, then
    LOAD"name",8,1 over and over until it's there, and a jump to $C000"""
    head = basic([(10, b"\x9e2061")])
    assert len(head) == 2 + 12
    c = bytearray()
    org = 0x080d
    n = name.encode("latin1")
    c += bytes((0xa9, colour, 0x8d, 0x20, 0xd0, 0x8d, 0x21, 0xd0))      # LDA #colour / STA $D020 / STA $D021
    again = org + len(c)
    c += bytes((0xa9, len(n), 0xa2, 0, 0xa0, 0, 0x20, 0xbd, 0xff))      # LDA #len / LDX #<name / LDY #>name / JSR SETNAM
    fix = len(c) - 9
    c += bytes((0xa9, 2, 0xa2, 8, 0xa0, 1, 0x20, 0xba, 0xff))           # LDA #2 / LDX #8 / LDY #1 / JSR SETLFS
    c += bytes((0xa9, 0, 0x20, 0xd5, 0xff))                             # LDA #0 / JSR LOAD
    c += bytes((0xb0, (again - (org + len(c) + 2)) & 255))              # BCS again
    c += bytes((0x4c, 0x00, 0xc0))                                      # JMP $C000
    at = org + len(c)
    c[fix + 3], c[fix + 5] = at & 255, at >> 8
    return head + bytes(c) + n


def screen(colour):
    return bytes((0x00, 0xc0, 0xa9, colour, 0x8d, 0x20, 0xd0, 0x8d, 0x21, 0xd0, 0x4c, 0x08, 0xc0))


def drive_code():
    """OPEN 15,8,15,"M-E" to $0500 and a wait on the bus, as fast loaders do"""
    head = basic([(10, b"\x9e2061")])
    org, cmd = 0x080d, b"M-E\x00\x05"
    c = bytearray((0xa9, len(cmd), 0xa2, 0, 0xa0, 0, 0x20, 0xbd, 0xff,  # SETNAM
                   0xa9, 15, 0xa2, 8, 0xa0, 15, 0x20, 0xba, 0xff,       # SETLFS 15,8,15
                   0x20, 0xc0, 0xff,                                    # JSR OPEN
                   0x2c, 0x00, 0xdd, 0x70, 0xfb, 0x50, 0xf9))           # BIT $DD00 / BVS -5 / BVC -7
    at = org + len(c)
    c[3], c[5] = at & 255, at >> 8
    return head + bytes(c) + cmd


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    kind = sys.argv[2] if len(sys.argv) > 2 else "files"
    errors = None
    if kind == "files":
        d = files()
    elif kind == "files40":
        d = files(40)
        errors = {(1, 0): 5, (2, 3): 2}
    elif kind == "red":
        d = Disk("RED", "01")
        d.add("RED", loader("RED2", 2))
        d.add("RED2", screen(5))
    elif kind == "two":
        d = Disk("DISK ONE", "01")
        d.add("START", loader("NEXT", 2))
    elif kind == "blue":
        d = Disk("DISK TWO", "02")
        d.add("NEXT", screen(6))
    elif kind == "code":
        d = Disk("DRIVE CODE", "01")
        d.add("FAST", drive_code())
    elif kind == "many":
        d = Disk("MANY PROGRAMS", "01")
        for i in range(1, 31):
            d.add("PROGRAM %d" % i, basic([(10, b"\x99\"PROGRAM %d\"" % i)]))
    else:
        sys.exit("mkdisk.py: no kind called " + kind)
    with open(sys.argv[1], "wb") as f:
        f.write(d.image(errors))


if __name__ == "__main__":
    main()

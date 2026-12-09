#!/usr/bin/env python3
"""Writes a small ISO 9660 CD image holding one file, MARKER.TXT, for the
CD tests (tests/boot/cdtest.asm reads it; Linux mounts it). The same
arguments give the same bytes: every date in it is 2000-01-01.

    make-iso.py <out.iso> <volume name> <text of MARKER.TXT> [sectors]

The image is <sectors> sectors of 2048 bytes (default 32): nothing before
sector 16, the volume descriptor, its terminator, the two path tables, the
root directory and the file.
"""
import struct
import sys

out, volume, text = sys.argv[1], sys.argv[2], sys.argv[3].encode("ascii")
sectors = int(sys.argv[4]) if len(sys.argv) > 4 else 32
S = 2048
PVD, TERM, LPATH, MPATH, ROOT, FILE = 16, 17, 18, 19, 20, 21
assert sectors > FILE and len(text) <= S

both16 = lambda v: struct.pack("<H", v) + struct.pack(">H", v)
both32 = lambda v: struct.pack("<I", v) + struct.pack(">I", v)
DATE7 = bytes([100, 1, 1, 0, 0, 0, 0])            # 2000-01-01 00:00:00 UTC
DATE17 = b"2000010100000000\0"


def record(name, extent, size, directory):
    r = bytes([0, 0]) + both32(extent) + both32(size) + DATE7
    r += bytes([2 if directory else 0, 0, 0]) + both16(1) + bytes([len(name)]) + name
    if len(r) % 2:
        r += b"\0"
    return bytes([len(r)]) + r[1:]


def text_field(s, n):
    return s.encode("ascii").ljust(n, b" ")


root = record(b"\0", ROOT, S, True) + record(b"\1", ROOT, S, True)
root += record(b"MARKER.TXT;1", FILE, len(text), False)

pvd = bytes([1]) + b"CD001" + bytes([1, 0])
pvd += text_field("", 32) + text_field(volume, 32) + bytes(8)
pvd += both32(sectors) + bytes(32)
pvd += both16(1) + both16(1) + both16(S)
pvd += both32(10) + struct.pack("<I", LPATH) + bytes(4) + struct.pack(">I", MPATH) + bytes(4)
pvd += record(b"\0", ROOT, S, True)
pvd += text_field("", 128) * 4 + text_field("", 37) * 3
pvd += DATE17 + DATE17 + b"0" * 16 + b"\0" + DATE17
pvd += bytes([1])
assert len(pvd) == 882, len(pvd)

img = bytearray(sectors * S)
img[PVD * S:PVD * S + len(pvd)] = pvd
img[TERM * S:TERM * S + 7] = bytes([255]) + b"CD001" + bytes([1])
img[LPATH * S:LPATH * S + 10] = bytes([1, 0]) + struct.pack("<I", ROOT) + struct.pack("<H", 1) + b"\0\0"
img[MPATH * S:MPATH * S + 10] = bytes([1, 0]) + struct.pack(">I", ROOT) + struct.pack(">H", 1) + b"\0\0"
img[ROOT * S:ROOT * S + len(root)] = root
img[FILE * S:FILE * S + len(text)] = text
open(out, "wb").write(img)

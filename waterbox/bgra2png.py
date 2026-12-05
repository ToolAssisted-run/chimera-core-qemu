#!/usr/bin/env python3
"""bgra2png.py <in> <out.png>: a picture the test scripts write (a 12-byte
header of width, height and 0, then BGRA pixels) as a PNG, to look at."""
import struct, sys, zlib
data = open(sys.argv[1], "rb").read()
w, h, _ = struct.unpack("<III", data[:12])
px = data[12:12 + w * h * 4]
rows = b"".join(b"\0" + bytes(c for i in range(w) for c in (px[(y*w+i)*4+2], px[(y*w+i)*4+1], px[(y*w+i)*4])) for y in range(h))
def chunk(t, d):
    return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
open(sys.argv[2], "wb").write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))

#!/usr/bin/env python3
"""check-export.py <original image> <exported image> <MiB>

Says whether a raw hard disk image that Export Save Data wrote (issue 788) is
the original image with what tests/boot/disktest.asm, assembled with
-DMIB=<MiB>, wrote to it: from LBA 2048 on, MiB * 2048 sectors, each the
pattern made from its own LBA, every eighth (LBA & 7 == 7) all zeros; every
other byte the original's. Prints "ok ..." and exits 0, or says the first
sector that differs and exits 1. Reads both a sector at a time."""
import struct
import sys

FIRST = 2048


def pattern(lba):
    if lba & 7 == 7:
        return bytes(512)
    edx = (lba * 0x9E3779B1) & 0xFFFFFFFF
    return b"".join(struct.pack("<I", (edx + k * 0x01000193) & 0xFFFFFFFF) for k in range(128))


def main():
    original, exported, mib = sys.argv[1], sys.argv[2], int(sys.argv[3])
    count = mib * 2048
    with open(original, "rb") as o, open(exported, "rb") as e:
        o.seek(0, 2)
        e.seek(0, 2)
        if o.tell() != e.tell():
            print("the exported image is %d bytes, the original %d" % (e.tell(), o.tell()))
            return 1
        size = o.tell()
        o.seek(0)
        e.seek(0)
        lba = 0
        while lba * 512 < size:
            want = o.read(512)
            got = e.read(512)
            if FIRST <= lba < FIRST + count:
                want = pattern(lba)
            if got != want:
                print("sector %d differs from what was %s" % (lba, "written" if FIRST <= lba < FIRST + count else "in the original"))
                return 1
            lba += 1
    print("ok: %d bytes, the %d sectors written and every other one the original's" % (size, count))
    return 0


if __name__ == "__main__":
    sys.exit(main())

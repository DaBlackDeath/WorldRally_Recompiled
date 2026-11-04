#!/usr/bin/env python3
"""Write the 1 MiB 68000 program image of World Rally (set wrally) from the ROM zip.

  python3 tools/dump_prg.py roms/wrally.zip work/prg.bin

Same layout as src/romset.cpp: one even/odd byte ROM pair, interleaved, 68000 byte order.
Works without a built game (the game cannot be built before the recompiled code exists).
"""
import sys
import zipfile
import zlib

# (name, crc, offset, lane): lane 0 = even (high) bytes, 1 = odd bytes
FILES = [
    ("invers_taula_c23_coche_8-11-93_e.bin", 0x593189bf, 0x00000, 0),
    ("invers_taula_c22_coche_8-11-93_o.bin", 0xaf91579b, 0x00000, 1),
]
SIZE = 0x100000


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    prg = bytearray(SIZE)
    with zipfile.ZipFile(sys.argv[1]) as z:
        names = z.namelist()
        for name, crc, base, lane in FILES:
            found = next((n for n in (name, "wrally/" + name) if n in names), None)
            if not found:
                sys.exit("not in the zip: " + name)
            data = z.read(found)
            if zlib.crc32(data) != crc:
                print("warning: %s has CRC %08x, expected %08x" % (name, zlib.crc32(data), crc))
            for i, b in enumerate(data[:SIZE // 2]):
                prg[base + 2 * i + lane] = b
    with open(sys.argv[2], "wb") as f:
        f.write(prg)
    print("wrote %s (%d bytes)" % (sys.argv[2], len(prg)))


if __name__ == "__main__":
    main()

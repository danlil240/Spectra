#!/usr/bin/env python3
"""Regenerates the .xz files that tests/unit/test_px4_events.cpp decodes.

    python3 tests/data/xz/make_xz_fixtures.py

They hold the bytes of pattern(), which the test makes again to compare:
  * python.xz: Python's lzma with its defaults (CRC64, one block), as PX4 packs its events
  * none.xz:   other literal and position bits, no checksum
  * blocks.xz: `xz --block-size` with threads: CRC32, several blocks with their sizes in the headers
  * zeros.xz:  3 000 000 zeros in a few hundred bytes
"""

import lzma
import os
import subprocess

HERE = os.path.dirname(os.path.abspath(__file__))


def pattern(n):
    """Letters, repeated pieces from short and long distances, and noise that does not compress."""
    out = bytearray()
    x = 1

    def draw(below):
        nonlocal x
        x = (x * 1103515245 + 12345) & 0x7FFFFFFF
        return (x >> 8) % below

    while len(out) < n:
        if len(out) // 4096 % 4 == 3:
            out.append(draw(256))
        elif len(out) < 16 or draw(4) != 0:
            out.append(ord("a") + draw(6))
        else:
            distance = 1 + draw(len(out) if draw(2) else 16)
            for _ in range(2 + draw(30)):
                out.append(out[-distance])
    return bytes(out[:n])


def write(name, data):
    with open(os.path.join(HERE, name), "wb") as f:
        f.write(data)
    print(name, len(data))


data = pattern(20000)
write("python.xz", lzma.compress(data))
write("none.xz", lzma.compress(data, check=lzma.CHECK_NONE, filters=[
    {"id": lzma.FILTER_LZMA2, "preset": 9, "lc": 1, "lp": 2, "pb": 0}]))
write("blocks.xz", subprocess.run(["xz", "-c", "-T2", "--check=crc32", "--block-size=6000"],
                                  input=data, capture_output=True, check=True).stdout)
write("zeros.xz", lzma.compress(bytes(3000000)))

#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Andrea Mattera
"""Turns a picture into the boot picture of the ThinkSmart View, and back.

The first bootloader shows one picture before anything else starts: it reads it from the `splash` partition. The
picture sits 4096 bytes into the partition: a 512-byte block with the text `SPLASH!!`, the width, the height, the
type (1: compressed) and the length in 512-byte blocks, then the pixels, three bytes each (blue, green, red), packed
row by row in runs: a count byte with the top bit set repeats the next pixel (count & 127) + 1 times, a count byte
without it is followed by count + 1 different pixels. The panel is 800 x 1280 and mounted on its side, so a picture
drawn for the device as it stands (1280 x 800) is turned a quarter turn before it is stored.

    image/tools/make-splash.py picture.png my.splash     the file that `thinksmart-splash write` takes
    image/tools/make-splash.py --decode my.splash out.png    (also takes a copy of the whole partition)

Needs Pillow (Debian: python3-pil). Flat colours pack best: the picture that ships with the device is 120 KB, and a
picture larger than that has not been tried. Writing it to the device: docs/splash.md.
"""

import struct
import sys

from PIL import Image

MAGIC = b"SPLASH!!"
WIDTH, HEIGHT = 800, 1280
OFFSET = 4096


def encode(image):
    """The header block and the packed pixels of an 800 x 1280 RGB picture."""
    if image.size != (WIDTH, HEIGHT):
        raise ValueError(f"the picture must be {WIDTH}x{HEIGHT}, not {image.size[0]}x{image.size[1]}")
    raw = image.convert("RGB").tobytes("raw", "BGR")
    out = bytearray()
    for y in range(HEIGHT):
        row = [raw[i : i + 3] for i in range(y * WIDTH * 3, (y + 1) * WIDTH * 3, 3)]
        x = 0
        while x < WIDTH:
            run = 1
            while x + run < WIDTH and run < 128 and row[x + run] == row[x]:
                run += 1
            if run > 1:
                out.append(0x80 | (run - 1))
                out += row[x]
                x += run
                continue
            # different pixels, up to the next pair of equal ones
            n = 1
            while x + n < WIDTH and n < 128 and not (x + n + 1 < WIDTH and row[x + n] == row[x + n + 1]):
                n += 1
            out.append(n - 1)
            out += b"".join(row[x : x + n])
            x += n
    blocks = -(-len(out) // 512)
    head = (MAGIC + struct.pack("<4I", WIDTH, HEIGHT, 1, blocks)).ljust(512, b"\0")
    return head + bytes(out).ljust(blocks * 512, b"\0")


def decode(blob):
    """The picture in a payload, or in a copy of the whole partition."""
    if blob[:8] != MAGIC:
        blob = blob[OFFSET:]
    if blob[:8] != MAGIC:
        raise ValueError("no SPLASH!! header at 0 or at 4096")
    width, height, kind, blocks = struct.unpack("<4I", blob[8:24])
    if kind != 1:
        raise ValueError(f"type {kind} is not the compressed one")
    body = blob[512 : 512 + blocks * 512]
    want = width * height * 3
    pixels = bytearray()
    i = 0
    while len(pixels) < want:
        count = body[i]
        i += 1
        if count & 0x80:
            pixels += body[i : i + 3] * ((count & 0x7F) + 1)
            i += 3
        else:
            n = (count + 1) * 3
            pixels += body[i : i + n]
            i += n
    return Image.frombytes("RGB", (width, height), bytes(pixels[:want]), "raw", "BGR")


def main(argv):
    if len(argv) == 4 and argv[1] == "--decode":
        with open(argv[2], "rb") as f:
            decode(f.read()).rotate(-90, expand=True).save(argv[3])
        return 0
    if len(argv) != 3:
        print(__doc__.split("\n\n")[2], file=sys.stderr)
        return 2
    image = Image.open(argv[1]).convert("RGB")
    if image.size == (HEIGHT, WIDTH):
        image = image.rotate(90, expand=True)
    blob = encode(image)
    if decode(blob).tobytes() != image.tobytes():
        raise SystemExit("the packed picture does not unpack to the same pixels")
    with open(argv[2], "wb") as f:
        f.write(blob)
    print(f"{argv[2]}: {len(blob)} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

"""Draws assets/enip-scan.ico: a ring network (teal ring, cream nodes) with one node in
vermilion, the fault the tool finds, on a navy tile. The app draws the same logo in its title
row (gui_main.cpp, draw_logo), so keep the two in step.

Standard library only. Run from anywhere: python -I tools/make_icon.py
"""

import math
import pathlib
import struct

NAVY = (0x26, 0x2B, 0x42)
TEAL = (0x35, 0xC9, 0xC9)
CREAM = (0xF6, 0xEE, 0xDF)
VERMILION = (0xFF, 0x5A, 0x3C)
SIZES = [16, 24, 32, 48, 64, 256]
SUPERSAMPLE = 4

# In the unit square. Same numbers as LOGO_* in gui_main.cpp.
CORNER = 0.22
RING_RADIUS = 0.30
RING_WIDTH = 0.075
NODE_RADIUS = 0.095
NODE_COUNT = 6
FAULT_NODE = 1  # counted clockwise from the top


def nodes():
    points = []
    for k in range(NODE_COUNT):
        angle = -math.pi / 2 + k * 2 * math.pi / NODE_COUNT
        points.append((0.5 + RING_RADIUS * math.cos(angle), 0.5 + RING_RADIUS * math.sin(angle)))
    return points


NODES = nodes()


def color_at(x, y):
    """Colour at a point in the unit square, or None outside the rounded tile."""
    dx = max(abs(x - 0.5) - (0.5 - CORNER), 0.0)
    dy = max(abs(y - 0.5) - (0.5 - CORNER), 0.0)
    if math.hypot(dx, dy) > CORNER:
        return None
    for k, (nx, ny) in enumerate(NODES):
        if math.hypot(x - nx, y - ny) < NODE_RADIUS:
            return VERMILION if k == FAULT_NODE else CREAM
    if abs(math.hypot(x - 0.5, y - 0.5) - RING_RADIUS) < RING_WIDTH / 2:
        return TEAL
    return NAVY


def render(size):
    rows = []
    n = SUPERSAMPLE * SUPERSAMPLE
    for py in range(size):
        row = []
        for px in range(size):
            total = [0, 0, 0]
            covered = 0
            for sy in range(SUPERSAMPLE):
                for sx in range(SUPERSAMPLE):
                    c = color_at((px + (sx + 0.5) / SUPERSAMPLE) / size,
                                 (py + (sy + 0.5) / SUPERSAMPLE) / size)
                    if c:
                        total = [t + v for t, v in zip(total, c)]
                        covered += 1
            if covered:
                alpha = 255 * covered // n
                row.append((total[2] // covered, total[1] // covered, total[0] // covered, alpha))
            else:
                row.append((0, 0, 0, 0))
        rows.append(row)
    return rows


def bmp_entry(size):
    pixels = render(size)
    header = struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    body = b"".join(bytes(c for pixel in row for c in pixel) for row in reversed(pixels))
    mask_row = ((size + 31) // 32) * 4
    return header + body + b"\0" * (mask_row * size)


def main():
    images = [bmp_entry(size) for size in SIZES]
    out = struct.pack("<HHH", 0, 1, len(images))
    offset = 6 + 16 * len(images)
    for size, data in zip(SIZES, images):
        out += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(data), offset)
        offset += len(data)
    out += b"".join(images)
    target = pathlib.Path(__file__).resolve().parent.parent / "assets" / "enip-scan.ico"
    target.write_bytes(out)
    print("wrote", target)


if __name__ == "__main__":
    main()

"""Draws assets/ac500-card.ico: a vermilion memory card with gold contacts on a navy tile. The
app draws the same logo in its title row (gui_main.cpp, draw_logo), so keep the two in step.

Standard library only. Run from anywhere: python -I tools/make_icon.py
"""

import math
import pathlib
import struct

NAVY = (0x26, 0x2B, 0x42)
GOLD = (0xFF, 0xB6, 0x27)
VERMILION = (0xFF, 0x5A, 0x3C)
SIZES = [16, 24, 32, 48, 64, 256]
SUPERSAMPLE = 4

# In the unit square. Same numbers as LOGO_* in gui_main.cpp.
CORNER = 0.22
CARD_LEFT = 0.24
CARD_RIGHT = 0.76
CARD_TOP = 0.16
CARD_BOTTOM = 0.84
CARD_CUT = 0.18  # the slanted top-right corner
CONTACT_COUNT = 3
CONTACT_WIDTH = 0.08
CONTACT_TOP = 0.24
CONTACT_BOTTOM = 0.42
CONTACT_FIRST = 0.31
CONTACT_STEP = 0.12


def color_at(x, y):
    """Colour at a point in the unit square, or None outside the rounded tile."""
    dx = max(abs(x - 0.5) - (0.5 - CORNER), 0.0)
    dy = max(abs(y - 0.5) - (0.5 - CORNER), 0.0)
    if math.hypot(dx, dy) > CORNER:
        return None
    inside = CARD_LEFT < x < CARD_RIGHT and CARD_TOP < y < CARD_BOTTOM
    if not inside or (x - (CARD_RIGHT - CARD_CUT)) > (y - CARD_TOP):
        return NAVY
    for k in range(CONTACT_COUNT):
        left = CONTACT_FIRST + k * CONTACT_STEP
        if left < x < left + CONTACT_WIDTH and CONTACT_TOP < y < CONTACT_BOTTOM:
            return GOLD
    return VERMILION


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
    target = pathlib.Path(__file__).resolve().parent.parent / "assets" / "ac500-card.ico"
    target.write_bytes(out)
    print("wrote", target)


if __name__ == "__main__":
    main()

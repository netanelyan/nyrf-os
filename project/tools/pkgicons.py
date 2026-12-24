#!/usr/bin/env python3
"""Icons for packages, drawn in nyrf's own style and written as PNGs.

    python tools/pkgicons.py NAME OUT.png [--size 128]
    python tools/pkgicons.py --all DIR

Each is what kernel/gui/icons.c draws for an app: a rounded square of a
colour, top to bottom, and a white symbol on it, laid out on a 64-unit
grid. The shapes are sampled four times by four a pixel, so the edges are
smooth. A package with an icon.png of its own needs none of this; mkpkg.py
calls it for the ones whose PKG names a drawing (icon=snake). Only the
standard library is used.
"""

import argparse
import math
import os
import struct
import sys
import zlib

SUB = 4  # samples a pixel, each way


def png(path, w, h, rgba):
    """rgba: bytes, w*h*4, straight (not premultiplied) alpha."""
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw += rgba[y * w * 4:(y + 1) * w * 4]

    def chunk(kind, data):
        c = struct.pack(">I", len(data)) + kind + data
        return c + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    out = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
    out += chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(out)


class Canvas:
    def __init__(self, size):
        self.n = size
        self.px = [[0.0, 0.0, 0.0, 0.0] for _ in range(size * size)]  # premultiplied, 0..1

    def paint(self, cover, color):
        """cover(x, y) in units (0..64) is 1 inside; color(x, y) gives (r, g, b, a)."""
        n, k = self.n, 64.0 / self.n
        for py in range(n):
            for px in range(n):
                hit = 0
                for sy in range(SUB):
                    for sx in range(SUB):
                        if cover((px + (sx + 0.5) / SUB) * k, (py + (sy + 0.5) / SUB) * k):
                            hit += 1
                if hit == 0:
                    continue
                r, g, b, a = color(px * k, py * k)
                a *= hit / (SUB * SUB)
                d = self.px[py * n + px]
                for i, c in enumerate((r * a, g * a, b * a, a)):
                    d[i] = c + d[i] * (1 - a)

    def bytes(self):
        out = bytearray()
        for r, g, b, a in self.px:
            if a > 0:
                out += bytes((round(min(1, r / a) * 255), round(min(1, g / a) * 255), round(min(1, b / a) * 255),
                              round(a * 255)))
            else:
                out += b"\0\0\0\0"
        return bytes(out)


def hexrgb(v, a=1.0):
    return ((v >> 16 & 255) / 255, (v >> 8 & 255) / 255, (v & 255) / 255, a)


def rrect(x, y, w, h, r):
    def inside(px, py):
        qx = min(max(px, x + r), x + w - r)
        qy = min(max(py, y + r), y + h - r)
        return (px - qx) ** 2 + (py - qy) ** 2 <= r * r and x <= px <= x + w and y <= py <= y + h
    return inside


def circle(cx, cy, r):
    return lambda px, py: (px - cx) ** 2 + (py - cy) ** 2 <= r * r


def capsule(x0, y0, x1, y1, w):
    """A line w units wide with round ends."""
    def inside(px, py):
        dx, dy = x1 - x0, y1 - y0
        t = 0 if dx == dy == 0 else max(0, min(1, ((px - x0) * dx + (py - y0) * dy) / (dx * dx + dy * dy)))
        return (px - x0 - t * dx) ** 2 + (py - y0 - t * dy) ** 2 <= (w / 2) ** 2
    return inside


def polyline(points, w):
    parts = [capsule(*points[i], *points[i + 1], w) for i in range(len(points) - 1)]
    return lambda px, py: any(p(px, py) for p in parts)


def arc(cx, cy, r, w, a0, a1):
    """A ring's part from angle a0 to a1 (degrees, clockwise from 3 o'clock, y down), round ends."""
    ends = [circle(cx + r * math.cos(math.radians(a)), cy + r * math.sin(math.radians(a)), w / 2) for a in (a0, a1)]

    def inside(px, py):
        d = math.hypot(px - cx, py - cy)
        if abs(d - r) <= w / 2:
            ang = math.degrees(math.atan2(py - cy, px - cx)) % 360
            lo, hi = a0 % 360, a1 % 360
            if (lo <= hi and lo <= ang <= hi) or (lo > hi and (ang >= lo or ang <= hi)):
                return True
        return any(e(px, py) for e in ends)
    return inside


def base(c, top, bottom):
    """The rounded square, top to bottom in colour, as icons.c's base()."""
    t, b = hexrgb(top), hexrgb(bottom)
    c.paint(rrect(0, 0, 64, 64, 64 * 29 / 128),
            lambda x, y: tuple(t[i] + (b[i] - t[i]) * y / 64 for i in range(3)) + (1.0,))


WHITE = lambda x, y: (1.0, 1.0, 1.0, 0.97)


def draw_snake(c):
    base(c, 0x5ee07a, 0x1a9a52)
    body = [(14, 46), (14, 38), (28, 38), (28, 26), (44, 26), (44, 18)]
    c.paint(polyline(body, 7.5), WHITE)
    c.paint(circle(44, 17, 5.2), WHITE)
    c.paint(circle(45.5, 15.5, 1.3), lambda x, y: hexrgb(0x116b38))
    c.paint(circle(50, 44, 3.6), lambda x, y: hexrgb(0xff6b6b))  # the apple


def draw_mandel(c):
    base(c, 0x2b2f6e, 0x0c0e24)
    n = c.n

    def escape(px, py):
        cr, ci = -0.62 + (px - 32) / 24.0, (py - 32) / 24.0
        zr = zi = 0.0
        for i in range(48):
            zr, zi = zr * zr - zi * zi + cr, 2 * zr * zi + ci
            if zr * zr + zi * zi > 4:
                return i
        return 48

    inside = rrect(3, 3, 58, 58, 12)

    def cover(px, py):
        return inside(px, py) and escape(px, py) >= 9

    def color(px, py):
        e = escape(px + 32 / n, py + 32 / n)
        if e >= 48:
            return (1.0, 1.0, 1.0, 0.96)
        t = (e - 9) / 39.0
        return (0.55 + 0.45 * t, 0.45 + 0.4 * t, 1.0, 0.35 + 0.6 * t)
    c.paint(cover, color)


def draw_calc(c):
    base(c, 0xffb44d, 0xff6a14)
    for seg in ((15, 22, 29, 22), (22, 15, 22, 29), (35, 22, 49, 22), (17, 37, 27, 47), (27, 37, 17, 47),
                (35, 39, 49, 39), (35, 45, 49, 45)):
        c.paint(capsule(*seg, 4.2), WHITE)


def draw_guess(c):
    base(c, 0x8aa2ff, 0x5b4cf0)
    c.paint(arc(32, 24, 9, 6.5, 180, 90), WHITE)
    c.paint(capsule(32, 33, 32, 38, 6.5), WHITE)
    c.paint(circle(32, 48, 3.8), WHITE)


def draw_fortune(c):
    base(c, 0x4fd6c8, 0x2a63e6)
    # A ball on a stand, with a glint and a spark in it.
    c.paint(circle(32, 28, 15), lambda x, y: (1.0, 1.0, 1.0, 0.92))
    c.paint(rrect(20, 44, 24, 7, 3.5), WHITE)
    c.paint(circle(26, 22, 3.2), lambda x, y: hexrgb(0x8fd8ff))
    for a in range(0, 360, 90):
        c.paint(capsule(36, 31, 36 + 4.5 * math.cos(math.radians(a)), 31 + 4.5 * math.sin(math.radians(a)), 1.8),
                lambda x, y: hexrgb(0x2a63e6))


DRAWINGS = {"snake": draw_snake, "mandel": draw_mandel, "calc": draw_calc, "guess": draw_guess,
            "fortune": draw_fortune}


def draw(name, out, size=128):
    c = Canvas(size)
    DRAWINGS[name](c)
    png(out, size, size, c.bytes())


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("name", nargs="?")
    ap.add_argument("out", nargs="?")
    ap.add_argument("--size", type=int, default=128)
    ap.add_argument("--all", metavar="DIR")
    a = ap.parse_args()
    if a.all:
        os.makedirs(a.all, exist_ok=True)
        for n in DRAWINGS:
            draw(n, os.path.join(a.all, n + ".png"), a.size)
        return 0
    if a.name not in DRAWINGS or not a.out:
        print("drawings: " + ", ".join(sorted(DRAWINGS)), file=sys.stderr)
        return 2
    draw(a.name, a.out, a.size)
    return 0


if __name__ == "__main__":
    sys.exit(main())

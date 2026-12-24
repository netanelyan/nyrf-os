#!/usr/bin/env python3
"""Turn pixel TrueType fonts into bitmaps for a program: Last Ember's fonts.

A pixel font is drawn on a grid: every outline runs along the lines of a
square lattice, so the glyph is exactly the set of lattice cells whose
centres lie inside it. This script reads such a font with nothing but the
standard library (cmap, loca, glyf and hmtx are all it needs), finds the
lattice from the outlines' coordinates, and writes each glyph as rows of
bits - the leftmost pixel in bit 0 - with its advance, both in lattice
cells. Curves are followed too, though in these fonts their control points
sit on the lattice and change nothing.

Last Ember's look is two Google fonts, both under the SIL Open Font
Licence 1.1: Tiny5 for its text and Jersey 15 for its titles.

    python tools/pixfont2c.py Tiny5.ttf Jersey15.ttf \\
        > userland/apps/lastember/fontdata.c

(Tiny5 from https://github.com/Gissio/font_tiny5, Jersey 15 from
https://github.com/scfried/soft-type-jersey - or both from the google/fonts
repository, ofl/tiny5 and ofl/jersey15.)
"""

import math
import struct
import sys
from functools import reduce

# What the game writes besides ASCII: the middle dot of its labels, the
# multiplication sign of "x6", dashes, an ellipsis and a right arrow.
EXTRA = [0xB7, 0xD7, 0x2013, 0x2014, 0x2026, 0x2192]


class Font:
    def __init__(self, path):
        d = self.d = open(path, "rb").read()
        n = struct.unpack(">H", d[4:6])[0]
        self.t = {}
        for i in range(n):
            tag, _, off, ln = struct.unpack(">4sIII", d[12 + 16 * i: 28 + 16 * i])
            self.t[tag.decode("latin-1")] = (off, ln)
        off = self.t["head"][0]
        self.upem = struct.unpack(">H", d[off + 18: off + 20])[0]
        self.locfmt = struct.unpack(">h", d[off + 50: off + 52])[0]
        off = self.t["hhea"][0]
        self.asc, self.desc = struct.unpack(">hh", d[off + 4: off + 8])
        self.nmetrics = struct.unpack(">H", d[off + 34: off + 36])[0]
        off = self.t["maxp"][0]
        self.nglyphs = struct.unpack(">H", d[off + 4: off + 6])[0]
        self.read_cmap()
        self.read_loca()

    def read_cmap(self):
        d = self.d
        off = self.t["cmap"][0]
        n = struct.unpack(">H", d[off + 2: off + 4])[0]
        self.cmap = {}
        for i in range(n):
            pid, _, so = struct.unpack(">HHI", d[off + 4 + 8 * i: off + 12 + 8 * i])
            st = off + so
            if struct.unpack(">H", d[st: st + 2])[0] != 4 or pid not in (0, 3):
                continue
            segx2 = struct.unpack(">H", d[st + 6: st + 8])[0]
            seg = segx2 // 2
            ends = struct.unpack(">%dH" % seg, d[st + 14: st + 14 + segx2])
            p = st + 16 + segx2
            starts = struct.unpack(">%dH" % seg, d[p: p + segx2])
            p += segx2
            deltas = struct.unpack(">%dh" % seg, d[p: p + segx2])
            p += segx2
            roff = p
            ranges = struct.unpack(">%dH" % seg, d[p: p + segx2])
            for k in range(seg):
                for c in range(starts[k], ends[k] + 1):
                    if c == 0xFFFF:
                        continue
                    if ranges[k] == 0:
                        g = (c + deltas[k]) & 0xFFFF
                    else:
                        a = roff + 2 * k + ranges[k] + 2 * (c - starts[k])
                        g = struct.unpack(">H", d[a: a + 2])[0]
                        if g:
                            g = (g + deltas[k]) & 0xFFFF
                    if g and c not in self.cmap:
                        self.cmap[c] = g

    def read_loca(self):
        d, off, n = self.d, self.t["loca"][0], self.nglyphs + 1
        if self.locfmt == 0:
            self.loca = [2 * v for v in struct.unpack(">%dH" % n, d[off: off + 2 * n])]
        else:
            self.loca = list(struct.unpack(">%dI" % n, d[off: off + 4 * n]))

    def advance(self, g):
        off = self.t["hmtx"][0]
        k = min(g, self.nmetrics - 1)
        return struct.unpack(">H", self.d[off + 4 * k: off + 4 * k + 2])[0]

    def contours(self, g):
        """The glyph's contours, each a list of (x, y, on_curve)."""
        d = self.d
        a, b = self.loca[g], self.loca[g + 1]
        if a == b:
            return []
        p = self.t["glyf"][0] + a
        nc = struct.unpack(">h", d[p: p + 2])[0]
        if nc < 0:
            out, q = [], p + 10
            while True:
                flags, gi = struct.unpack(">HH", d[q: q + 4])
                q += 4
                if flags & 1:
                    dx, dy = struct.unpack(">hh", d[q: q + 4])
                    q += 4
                else:
                    dx, dy = struct.unpack(">bb", d[q: q + 2])
                    q += 2
                sx = sy = 1.0
                if flags & 8:
                    sx = sy = struct.unpack(">h", d[q: q + 2])[0] / 16384
                    q += 2
                elif flags & 0x40:
                    sx, sy = [v / 16384 for v in struct.unpack(">hh", d[q: q + 4])]
                    q += 4
                elif flags & 0x80:
                    v = struct.unpack(">hhhh", d[q: q + 8])
                    q += 8
                    sx, sy = v[0] / 16384, v[3] / 16384
                for c in self.contours(gi):
                    out.append([(x * sx + dx, y * sy + dy, on) for (x, y, on) in c])
                if not flags & 0x20:
                    return out
        ends = struct.unpack(">%dH" % nc, d[p + 10: p + 10 + 2 * nc])
        q = p + 10 + 2 * nc
        q += 2 + struct.unpack(">H", d[q: q + 2])[0]
        npts = ends[-1] + 1
        flags = []
        while len(flags) < npts:
            f = d[q]
            q += 1
            flags.append(f)
            if f & 8:
                flags.extend([f] * d[q])
                q += 1
        coords = []
        for short, same in ((2, 16), (4, 32)):
            v, vals = 0, []
            for f in flags:
                if f & short:
                    v += d[q] if f & same else -d[q]
                    q += 1
                elif not f & same:
                    v += struct.unpack(">h", d[q: q + 2])[0]
                    q += 2
                vals.append(v)
            coords.append(vals)
        out, s = [], 0
        for e in ends:
            out.append([(coords[0][i], coords[1][i], bool(flags[i] & 1)) for i in range(s, e + 1)])
            s = e + 1
        return out


def flatten(contour):
    """A contour as a polygon: quadratic pieces cut into short lines."""
    pts = contour
    if not any(on for _, _, on in pts):
        return []
    while not pts[0][2]:
        pts = pts[1:] + pts[:1]
    poly, n, i = [(pts[0][0], pts[0][1])], len(pts), 1
    while i <= n:
        x, y, on = pts[i % n]
        if on:
            poly.append((x, y))
            i += 1
            continue
        nx, ny, non = pts[(i + 1) % n]
        if not non:
            nx, ny = (x + nx) / 2, (y + ny) / 2
            step = 1
        else:
            step = 2
        x0, y0 = poly[-1]
        for k in range(1, 9):
            t = k / 8
            poly.append(((1 - t) ** 2 * x0 + 2 * (1 - t) * t * x + t * t * nx,
                         (1 - t) ** 2 * y0 + 2 * (1 - t) * t * y + t * t * ny))
        i += step
    return poly


def winding(polys, px, py):
    w = 0
    for poly in polys:
        for (x0, y0), (x1, y1) in zip(poly, poly[1:] + poly[:1]):
            if (y0 <= py) != (y1 <= py):
                x = x0 + (py - y0) * (x1 - x0) / (y1 - y0)
                if x > px:
                    w += 1 if y1 > y0 else -1
    return w


def grid_of(font):
    vals = set()
    for c in "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789":
        for ct in font.contours(font.cmap[ord(c)]):
            for x, y, _ in ct:
                vals.add(abs(int(round(x))))
                vals.add(abs(int(round(y))))
    return reduce(math.gcd, [v for v in vals if v])


def convert(path, name):
    font = Font(path)
    unit = grid_of(font)
    asc = int(math.ceil(font.asc / unit))
    desc = int(math.ceil(-font.desc / unit))
    height = asc + desc
    codes = list(range(32, 127)) + [c for c in EXTRA if c in font.cmap]
    glyphs = []
    for code in codes:
        g = font.cmap.get(code)
        if g is None:
            continue
        polys = [p for p in (flatten(c) for c in font.contours(g)) if len(p) > 2]
        adv = int(round(font.advance(g) / unit))
        xs = [x for p in polys for x, _ in p]
        x0 = int(math.floor(min(xs) / unit)) if xs else 0
        x1 = int(math.ceil(max(xs) / unit)) if xs else 0
        rows = []
        for r in range(height):
            cy = (asc - r - 0.5) * unit
            bits = 0
            for cx in range(x0, x1):
                if winding(polys, (cx + 0.5) * unit, cy) != 0:
                    bits |= 1 << (cx - x0)
            rows.append(bits)
        glyphs.append((code, adv, x0, rows))
    return name, height, asc, glyphs


def emit(fonts):
    out = []
    out.append("/* Last Ember's two pixel fonts as bitmaps. Generated by tools/pixfont2c.py;")
    out.append(" * do not edit by hand. Each glyph is a row of bits per lattice row, the")
    out.append(" * leftmost pixel in bit 0, starting at column x0 of the pen; see font.h.")
    out.append(" *")
    out.append(" * Tiny5: Copyright 2022-2024 The Tiny5 Project Authors")
    out.append(" * (https://github.com/Gissio/font_tiny5).")
    out.append(" * Jersey 15: Copyright 2023 The Soft Type Project Authors")
    out.append(" * (https://github.com/scfried/soft-type-jersey).")
    out.append(" *")
    out.append(" * Both are licensed under the SIL Open Font License, Version 1.1:")
    out.append(" * https://openfontlicense.org. These bitmaps are a Modified Version of the")
    out.append(" * fonts under that licence, and are distributed under it. */")
    out.append("")
    out.append('#include "font.h"')
    out.append("")
    for name, height, asc, glyphs in fonts:
        out.append("static const pglyph_t %s_glyphs[] = {" % name)
        for code, adv, x0, rows in glyphs:
            body = ", ".join("0x%x" % r for r in rows)
            out.append("    { 0x%04x, %d, %d, { %s } }," % (code, adv, x0, body))
        out.append("};")
        out.append("")
        out.append("const pfont_t %s = { %d, %d, %d, %s_glyphs };" % (name, height, asc, len(glyphs), name))
        out.append("")
    return "\n".join(out)


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: pixfont2c.py Tiny5.ttf Jersey15.ttf")
    fonts = [convert(sys.argv[1], "font_tiny5"), convert(sys.argv[2], "font_jersey")]
    sys.stdout.reconfigure(newline="\n")
    print(emit(fonts))


if __name__ == "__main__":
    main()

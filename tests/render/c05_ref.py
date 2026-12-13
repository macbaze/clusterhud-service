#!/usr/bin/env python3
"""c05_ref.py - the reference the C encoders (src/render/c05.c) are compared with, byte for byte.

rle, unrle, px16, rev4, rle16 and unrle16 below are COPIED from tools/hud_c05.py of nbtevo-carplay-advanced, branch claude/f54-c05-16bit
(`git show claude/f54-c05-16bit:tools/hud_c05.py`), the maintainer's own tool, whose output the MINI F54 HUD and the 6WB emulation take;
nothing was changed in them. What this file adds: the colour reduction (the reference uses Pillow's quantize, which is another median cut;
here the one the unit-side encoder uses: median cut on RGB555, weighted by pixel count, widest axis first, no dithering), the picture
preparation of hud_c05.py (alpha thresholded at 110 by posterize(), a clear pixel (0,0,0,0) in 0x81 and 0x0000 in 0x83 since clusterhud 0.5.2 (hud_c05.py: black), pixels() in the
order abgr, 15-bit colours of px16), the padding of the width to a multiple of 4 that rle16 demands, and the comparison.

usage: c05_ref.py <dir>   the directory test_render wrote: list.txt ("name w h colours"), name.argb, name.rle32, name.rle16
exit 0 when every picture's output equals the reference's.
"""
import os
import struct
import sys
from collections import Counter

ALPHA = 110


def rle(width, height, px):
    """px(i, j) -> 4 bytes; the C05 data: [w][h] + run-length rows, padded to 8 bytes"""
    d = bytearray([width >> 8, width & 255, height >> 8, height & 255])
    for j in range(height):
        row = [bytes(px(i, j)) for i in range(width)]
        i = 0
        while i < width:
            n = 1
            while i + n < width and row[i + n] == row[i] and n < 127:
                n += 1
            if n >= 2:
                d.append(0x80 | n)
                d += row[i]
                i += n
                continue
            n = 1
            while i + n < width and n < 127 and (i + n + 1 >= width or row[i + n] != row[i + n + 1]):
                n += 1
            d.append(n)
            for q in row[i:i + n]:
                d += q
            i += n
    d += bytes(-len(d) % 8)
    return bytes(d)


def unrle(data):
    """the other way (a check, and the preview): -> (w, h, rows of 4-byte pixels)"""
    w, h = data[0] << 8 | data[1], data[2] << 8 | data[3]
    rows, p = [], 4
    for _ in range(h):
        row = []
        while len(row) < w:
            c = data[p]
            p += 1
            if c & 0x80:
                row += [bytes(data[p:p + 4])] * (c & 0x7F)
                p += 4
            else:
                for _ in range(c):
                    row.append(bytes(data[p:p + 4]))
                    p += 4
        if len(row) != w:
            raise ValueError('row %d: %d pixels, not %d' % (len(rows), len(row), w))
        rows.append(row)
    return w, h, rows


def px16(r, g, b, a):
    # clusterhud 0.5.2: a clear pixel is 0x0000 (top bit clear = transparent), no longer black 0x8000 as hud_c05.py
    return 0 if a == 0 else 0x8000 | (r >> 3) << 10 | (g >> 3) << 5 | b >> 3


def rev4(d):
    d = bytes(d) + bytes(-len(d) % 4)
    return b''.join(d[i:i + 4][::-1] for i in range(0, len(d), 4))


def rle16(width, height, px):
    """px(i, j) -> a 16-bit pixel; the --f54 C05 data: [w][h] + the 4-byte reversed run-length stream"""
    if width % 4:
        raise ValueError('--f54: the width must be a multiple of 4 (%d)' % width)
    d = bytearray()
    for j in range(height):
        row = [px(i, j) for i in range(width)]
        row = [row[i ^ 1] for i in range(width)]
        i = 0
        while i < width:
            n = 1
            while i + n < width and row[i + n] == row[i] and n < 128:
                n += 1
            if n >= 2:
                d += bytes([0x80 | (n - 1), row[i] >> 8, row[i] & 255])
                i += n
                continue
            n = 1
            while i + n < width and n < 128 and (i + n + 1 >= width or row[i + n] != row[i + n + 1]):
                n += 1
            d.append(n - 1)
            for v in row[i:i + n]:
                d += bytes([v >> 8, v & 255])
            i += n
    return bytes([width >> 8, width & 255, height >> 8, height & 255]) + rev4(d)


def unrle16(data):
    """the other way, as the HUD shows it: -> (w, h, rows of 16-bit pixels)"""
    w, h = data[0] << 8 | data[1], data[2] << 8 | data[3]
    s, rows, p = rev4(data[4:]), [], 0
    for _ in range(h):
        row = []
        while len(row) < w:
            c = s[p]
            p += 1
            n = (c & 0x7F) + 1
            if c & 0x80:
                row += [s[p] << 8 | s[p + 1]] * n
                p += 2
            else:
                row += [s[q] << 8 | s[q + 1] for q in range(p, p + 2 * n, 2)]
                p += 2 * n
        if len(row) != w:
            raise ValueError('row %d: %d pixels, not %d' % (len(rows), len(row), w))
        rows.append([row[i ^ 1] for i in range(w)])
    return w, h, rows


# ---------------------------------------------------------------------------------------------------------- what is added
def quantize(px, colours):
    """px: 16-bit pixels (bit 15 set), -> the same reduced to `colours` colours: median cut on the 15-bit colour, count weighted."""
    hist = Counter(v & 0x7FFF for v in px)

    def comp(c, a):
        return (c >> 10) & 31 if a == 0 else (c >> 5) & 31 if a == 1 else c & 31

    boxes = [sorted(hist)]

    def count(b):
        return sum(hist[c] for c in b)

    def split(i):
        b = boxes[i]
        if len(b) < 2:
            return False
        mn = [min(comp(c, a) for c in b) for a in range(3)]
        mx = [max(comp(c, a) for c in b) for a in range(3)]
        axis = 0
        for a in (1, 2):
            if mx[a] - mn[a] > mx[axis] - mn[axis]:
                axis = a
        if mx[axis] == mn[axis]:
            return False
        h = [0] * 32
        for c in b:
            h[comp(c, axis)] += hist[c]
        total = sum(h)
        cut, run = mn[axis], 0
        for v in range(mn[axis], mx[axis]):
            run += h[v]
            cut = v
            if run * 2 >= total:
                break
        left = [c for c in b if comp(c, axis) <= cut]
        right = [c for c in b if comp(c, axis) > cut]
        if not left or not right:
            return False
        boxes[i] = left
        boxes.append(right)
        return True

    colours = max(2, min(255, colours))
    while len(boxes) < colours:
        best, bestn = None, 0
        for i, b in enumerate(boxes):
            n = count(b)
            if len(b) >= 2 and (best is None or n > bestn):
                best, bestn = i, n
        if best is None:
            break
        if not split(best):
            if not any(split(i) for i in range(len(boxes)) if i != best):
                break
    lut = {}
    for b in boxes:
        n = count(b)
        s = [sum(comp(c, a) * hist[c] for c in b) for a in range(3)]
        pal = 0x8000 | (s[0] // n) << 10 | (s[1] // n) << 5 | s[2] // n
        for c in b:
            lut[c] = pal
    return [v if v == 0 else lut[v & 0x7FFF] for v in px]  # 0.5.2: a transparent pixel (0x0000) stays transparent


def load(dirname, name, w, h):
    raw = open(os.path.join(dirname, name + '.argb'), 'rb').read()
    v = struct.unpack('<%dI' % (w * h), raw)
    # (r, g, b, a) per pixel, alpha thresholded as posterize() does: >= ALPHA is opaque 255, else clear
    return [((x >> 16) & 255, (x >> 8) & 255, x & 255, 255 if (x >> 24) >= ALPHA else 0) for x in v]


def main(dirname):
    bad = 0
    for line in open(os.path.join(dirname, 'list.txt')):
        name, w, h, colours = line.split()
        w, h, colours = int(w), int(h), int(colours)
        pix = load(dirname, name, w, h)
        # 0x81, order abgr: (r, g, b, a) indexed (3, 2, 1, 0); a clear pixel is (0, 0, 0, 0)
        idx = (3, 2, 1, 0)

        def p32(i, j):
            v = pix[j * w + i]
            return (0, 0, 0, 0) if v[3] == 0 else tuple(v[k] for k in idx)

        want32 = rle(w, h, p32)
        got32 = open(os.path.join(dirname, name + '.rle32'), 'rb').read()
        # 0x83: px16 of every pixel, reduced if asked, the width padded with black to a multiple of 4
        p16 = [px16(*v) for v in pix]
        if colours:
            p16 = quantize(p16, colours)
        pw = (w + 3) & ~3
        want16 = rle16(pw, h, lambda i, j: p16[j * w + i] if i < w else 0x8000)
        got16 = open(os.path.join(dirname, name + '.rle16'), 'rb').read()
        for what, want, got in (('rle32 (0x81)', want32, got32), ('rle16 (0x83)', want16, got16)):
            if want == got:
                print('c05_ref: %-14s %-13s %6d bytes identical' % (name, what, len(got)))
            else:
                bad += 1
                n = next((k for k in range(min(len(want), len(got))) if want[k] != got[k]), min(len(want), len(got)))
                print('c05_ref: %-14s %-13s DIFFERENT: reference %d bytes, ours %d, first difference at byte %d' % (name, what, len(want), len(got), n))
        # and the reference's own decoders read our bytes back to the picture
        if want32 == got32:
            w2, h2, rows = unrle(got32)
            assert (w2, h2) == (w, h)
        if want16 == got16:
            w2, h2, rows = unrle16(got16)
            assert (w2, h2) == (pw, h)
            assert all(rows[j][i] == (p16[j * w + i] if i < w else 0x8000) for j in range(h) for i in range(pw))
    return 1 if bad else 0


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1]))

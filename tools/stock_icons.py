#!/usr/bin/env python3
"""Draws clean, flat stock icons (white symbol on a colour gradient) for the Vita's system apps,
in the style of the PS5's system tiles. Pure Python: shapes are point tests sampled 4x4 per pixel.

usage: stock_icons.py <out-dir>      writes <TITLEID>.png (128x128 RGBA) for each app below
"""
import math
import os
import struct
import sys
import zlib

N = 128
SS = 4  # samples per axis per pixel


# ---------- shapes: functions (x, y) -> bool, in 0..128 coordinates, y down ----------
def circle(cx, cy, r):
    return lambda x, y: (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def ring(cx, cy, r_in, r_out, a0=None, a1=None):
    """Annulus; with a0/a1 (degrees, 0 = right, counter-clockwise) only that arc."""
    def f(x, y):
        d = math.hypot(x - cx, y - cy)
        if not r_in <= d <= r_out:
            return False
        if a0 is None:
            return True
        a = math.degrees(math.atan2(-(y - cy), x - cx)) % 360
        lo, hi = a0 % 360, a1 % 360
        return lo <= a <= hi if lo <= hi else (a >= lo or a <= hi)
    return f


def ellipse(cx, cy, rx, ry):
    return lambda x, y: ((x - cx) / rx) ** 2 + ((y - cy) / ry) ** 2 <= 1


def rect(x0, y0, x1, y1, r=0):
    def f(x, y):
        if not (x0 <= x <= x1 and y0 <= y <= y1):
            return False
        if r <= 0:
            return True
        dx = max(x0 + r - x, 0, x - (x1 - r))
        dy = max(y0 + r - y, 0, y - (y1 - r))
        return dx * dx + dy * dy <= r * r
    return f


def line(x0, y0, x1, y1, w):
    """A capsule (thick line with round ends)."""
    def f(x, y):
        vx, vy = x1 - x0, y1 - y0
        t = max(0, min(1, ((x - x0) * vx + (y - y0) * vy) / (vx * vx + vy * vy)))
        return math.hypot(x - (x0 + t * vx), y - (y0 + t * vy)) <= w / 2
    return f


def poly(*pts):
    def f(x, y):
        inside = False
        n = len(pts)
        for i in range(n):
            (ax, ay), (bx, by) = pts[i], pts[(i + 1) % n]
            if (ay > y) != (by > y) and x < (bx - ax) * (y - ay) / (by - ay) + ax:
                inside = not inside
        return inside
    return f


def rotated(shape, cx, cy, deg):
    c, s = math.cos(math.radians(deg)), math.sin(math.radians(deg))
    return lambda x, y: shape(cx + (x - cx) * c + (y - cy) * s, cy - (x - cx) * s + (y - cy) * c)


ADD, SUB = 1, 0


def draw(ops, top, bottom):
    """ops: [(ADD|SUB, shape)] in order. Gradient background top->bottom (RGB), white symbol."""
    rows = []
    for py in range(N):
        t = py / (N - 1)
        bg = [round(top[i] + (bottom[i] - top[i]) * t) for i in range(3)]
        row = bytearray()
        for px in range(N):
            cover = 0
            for sy in range(SS):
                for sx in range(SS):
                    x, y = px + (sx + .5) / SS, py + (sy + .5) / SS
                    inside = False
                    for mode, shape in ops:
                        if mode == ADD:
                            inside = inside or shape(x, y)
                        elif inside:
                            inside = not shape(x, y)
                    cover += inside
            a = cover / (SS * SS)
            row += bytes(round(bg[i] + (255 - bg[i]) * a) for i in range(3)) + b'\xff'
        rows.append(bytes(row))
    raw = b''.join(b'\0' + r for r in rows)

    def chunk(t, b):
        return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', N, N, 8, 6, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(raw, 9)) + chunk(b'IEND', b''))


# ---------- the icons ----------
def gear():
    ops = [(ADD, circle(64, 64, 30))]
    for k in range(8):
        ops.append((ADD, rotated(rect(57, 22, 71, 40, 3), 64, 64, k * 45)))
    ops.append((SUB, circle(64, 64, 13)))
    return ops


def star():
    pts = []
    for k in range(10):
        r = 38 if k % 2 == 0 else 16
        a = math.radians(90 + k * 36)
        pts.append((64 + r * math.cos(a), 66 - r * math.sin(a)))
    return [(ADD, poly(*pts))]


ICONS = {
    # Welcome Park: a star
    'NPXS10007': (star(), (0x2b, 0x63, 0xd6), (0x17, 0x2f, 0x7a)),
    # PS Store: a shopping bag
    'NPXS10002': ([(ADD, rect(34, 50, 94, 100, 8)), (ADD, ring(64, 50, 12, 19, 0, 180)),
                   (SUB, circle(48, 64, 4)), (SUB, circle(80, 64, 4))], (0x1e, 0x7b, 0xe8), (0x0d, 0x3c, 0x8c)),
    # Browser: a globe
    'NPXS10003': ([(ADD, ring(64, 64, 28, 34)), (ADD, rect(30, 61, 98, 67)),
                   (ADD, lambda x, y: ellipse(64, 64, 15, 34)(x, y) and not ellipse(64, 64, 9, 28)(x, y)),
                   (ADD, line(37, 48, 91, 48, 5)), (ADD, line(37, 80, 91, 80, 5))], (0x16, 0x9c, 0xd8), (0x0b, 0x4d, 0x82)),
    # Trophies: a cup
    'NPXS10008': ([(ADD, lambda x, y: y >= 34 and ellipse(64, 34, 26, 36)(x, y) and y <= 64),
                   (ADD, rect(38, 30, 90, 40)), (ADD, ring(36, 46, 6, 11, 90, 270)), (ADD, ring(92, 46, 6, 11, -90, 90)),
                   (ADD, rect(59, 64, 69, 82)), (ADD, rect(44, 82, 84, 92, 3))], (0xd6, 0x9a, 0x1e), (0x7a, 0x4a, 0x0a)),
    # Friends: two people
    'NPXS10006': ([(ADD, circle(50, 48, 13)), (ADD, lambda x, y: y <= 96 and ellipse(50, 96, 24, 28)(x, y)),
                   (ADD, circle(82, 54, 11)), (ADD, lambda x, y: y <= 96 and ellipse(82, 96, 20, 24)(x, y)),
                   (SUB, lambda x, y: ellipse(50, 96, 27, 31)(x, y) and x > 62 and not ellipse(50, 96, 24, 28)(x, y))],
                  (0x3a, 0xb0, 0x6a), (0x15, 0x5c, 0x36)),
    # Messages: a speech bubble
    'NPXS10014': ([(ADD, rect(28, 32, 100, 84, 14)), (ADD, poly((44, 80), (62, 80), (40, 100)))],
                  (0x8e, 0x4b, 0xd8), (0x47, 0x1f, 0x7e)),
    # Party: a headset
    'NPXS10001': ([(ADD, ring(64, 66, 27, 34, 0, 180)), (ADD, rect(26, 62, 44, 92, 7)), (ADD, rect(84, 62, 102, 92, 7))],
                  (0xe0, 0x3c, 0x3c), (0x82, 0x14, 0x1e)),
    # PS4 Link: a screen with a controller-ish link arrow
    'NPXS10013': ([(ADD, rect(26, 34, 102, 84, 6)), (SUB, rect(32, 40, 96, 78, 3)), (ADD, rect(54, 88, 74, 94, 2)),
                   (ADD, poly((52, 50), (52, 70), (78, 60)))], (0x25, 0x48, 0xa8), (0x10, 0x1e, 0x55)),
    # Parental Controls: a shield
    'NPXS10094': ([(ADD, poly((64, 26), (96, 38), (92, 72), (64, 102), (36, 72), (32, 38))),
                   (SUB, poly((64, 36), (86, 44), (83, 70), (64, 91), (45, 70), (42, 44))),
                   (ADD, poly((64, 44), (78, 50), (76, 69), (64, 82)))], (0x2f, 0x9e, 0x8e), (0x12, 0x50, 0x4a)),
    # Videos: play in a circle
    'NPXS10010': ([(ADD, ring(64, 64, 30, 36)), (ADD, poly((55, 46), (55, 82), (84, 64)))], (0xe0, 0x2a, 0x3a), (0x80, 0x0c, 0x1c)),
    # Music: a pair of notes
    'NPXS10009': ([(ADD, ellipse(44, 86, 12, 9)), (ADD, ellipse(84, 78, 12, 9)), (ADD, rect(51, 36, 57, 86)),
                   (ADD, rect(91, 28, 97, 78)), (ADD, poly((51, 36), (97, 26), (97, 40), (51, 50)))],
                  (0xe8, 0x3e, 0x8c), (0x86, 0x14, 0x4c)),
    # Photos: mountains and a sun in a frame
    'NPXS10004': ([(ADD, rect(24, 30, 104, 98, 8)), (SUB, rect(30, 36, 98, 92, 4)), (ADD, circle(80, 52, 8)),
                   (ADD, poly((32, 90), (54, 58), (70, 78), (80, 68), (96, 90)))], (0x14, 0xa5, 0xb4), (0x08, 0x52, 0x62)),
    # Email: an envelope
    'NPXS10072': ([(ADD, rect(24, 38, 104, 92, 6)), (SUB, rect(30, 44, 98, 86, 3)), (ADD, line(30, 46, 64, 70, 6)),
                   (ADD, line(98, 46, 64, 70, 6))], (0x2a, 0x7f, 0xd4), (0x10, 0x3c, 0x76)),
    # Calendar: a calendar sheet
    'NPXS10091': ([(ADD, rect(28, 32, 100, 100, 8)), (SUB, rect(34, 52, 94, 94, 3)), (ADD, rect(42, 24, 50, 40, 3)),
                   (ADD, rect(78, 24, 86, 40, 3))] + [(ADD, rect(42 + c * 16, 60 + r * 12, 50 + c * 16, 66 + r * 12, 1.5))
                                                       for r in range(3) for c in range(4)], (0xf0, 0x6a, 0x2a), (0x8c, 0x30, 0x0e)),
    # Content Manager: a folder with two arrows
    'NPXS10026': ([(ADD, poly((26, 36), (54, 36), (62, 44), (102, 44), (102, 94), (26, 94))),
                   (SUB, poly((32, 50), (96, 50), (96, 88), (32, 88))), (ADD, line(46, 64, 82, 64, 5)), (ADD, poly((80, 56), (92, 64), (80, 72))),
                   (ADD, line(46, 76, 82, 76, 5)), (ADD, poly((48, 68), (36, 76), (48, 84)))], (0x5a, 0x6b, 0x88), (0x26, 0x2e, 0x40)),
    # near: a location pin
    'NPXS10000': ([(ADD, circle(64, 52, 24)), (ADD, poly((44, 64), (84, 64), (64, 102))), (SUB, circle(64, 52, 10))],
                  (0x9a, 0x6a, 0x3a), (0x4a, 0x2e, 0x14)),
    # PS3 Remote Play: a screen with play
    'NPXS10012': ([(ADD, rect(24, 32, 104, 86, 6)), (SUB, rect(30, 38, 98, 80, 3)), (ADD, rect(48, 92, 80, 98, 2)),
                   (ADD, poly((56, 46), (56, 72), (78, 59)))], (0x44, 0x4c, 0x60), (0x1a, 0x1e, 0x2a)),
    # Settings: a gear
    'NPXS10015': (gear(), (0x6a, 0x74, 0x88), (0x2c, 0x32, 0x40)),
}


def main(out):
    os.makedirs(out, exist_ok=True)
    for tid, (ops, top, bottom) in ICONS.items():
        open(os.path.join(out, tid + '.png'), 'wb').write(draw(ops, top, bottom))
        print(tid)


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    main(sys.argv[1])

#!/usr/bin/env python3
#
# Draws the category icons of the XMB menu (32x32, white on the menu background) and writes them as
# res/xmb.bin: 32x32 bytes per icon, 0 = see through, 1..3 = edge to full white (antialiasing).
# Plain Python, no libraries: each icon is a set of shapes, sampled 4x4 times per pixel.
#
# Usage: xmb-icons.py <output file> [--preview out.pgm]

import math, sys

S = 32

def circle(cx, cy, r):
    return lambda x, y: (x - cx) ** 2 + (y - cy) ** 2 <= r * r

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

def poly(pts):
    def f(x, y):
        inside = False
        n = len(pts)
        for i in range(n):
            (ax, ay), (bx, by) = pts[i], pts[(i + 1) % n]
            if (ay > y) != (by > y) and x < (bx - ax) * (y - ay) / (by - ay) + ax:
                inside = not inside
        return inside
    return f

def line(ax, ay, bx, by, w):
    def f(x, y):
        dx, dy = bx - ax, by - ay
        t = max(0, min(1, ((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy)))
        px, py = ax + t * dx - x, ay + t * dy - y
        return px * px + py * py <= w * w / 4
    return f

def ring(cx, cy, r0, r1):
    return lambda x, y: r0 * r0 <= (x - cx) ** 2 + (y - cy) ** 2 <= r1 * r1

def icon(add, sub=()):
    out = []
    for py in range(S):
        for px in range(S):
            n = 0
            for sy in range(4):
                for sx in range(4):
                    x, y = px + (sx + 0.5) / 4, py + (sy + 0.5) / 4
                    if any(f(x, y) for f in add) and not any(f(x, y) for f in sub):
                        n += 1
            out.append(0 if n < 2 else 1 if n < 7 else 2 if n < 12 else 3)
    return out

def gear():
    teeth = []
    for k in range(8):
        a = k * math.pi / 4
        c, s = math.cos(a), math.sin(a)
        pts = [(-2.6, 8), (2.6, 8), (2.2, 14), (-2.2, 14)]
        teeth.append(poly([(16 + px * c - py * s, 16 + px * s + py * c) for px, py in pts]))
    return icon([circle(16, 16, 10)] + teeth, [circle(16, 16, 4.2)])

def clock():
    return icon([ring(16, 16, 10.5, 13.5), line(16, 16, 16, 8, 3), line(16, 16, 21.5, 19, 3), circle(16, 16, 2.2)])

def star():
    pts = []
    for k in range(10):
        a = -math.pi / 2 + k * math.pi / 5
        r = 14 if k % 2 == 0 else 6
        pts.append((16 + r * math.cos(a), 17 + r * math.sin(a)))
    return icon([poly(pts)])

def gba():
    body = rect(2, 8, 30, 25, 6)
    return icon([body], [rect(9.5, 10.5, 22.5, 21.5, 1), rect(4, 15.5, 8, 17.5), rect(5, 14.5, 7, 18.5),
                         circle(25.5, 15, 1.3), circle(27.5, 18, 1.3)])

def pad():
    body = [rect(4, 10, 28, 22, 6), circle(9, 21, 6), circle(23, 21, 6)]
    return icon(body, [rect(6.5, 14.8, 12.5, 17.2), rect(8.3, 13, 10.7, 19), circle(21, 14.5, 1.5),
                       circle(24.5, 17, 1.5), circle(21, 19.5, 1.5), circle(17.5, 17, 1.5)])

def folder():
    return icon([rect(3, 7, 14, 12, 2), rect(3, 10, 29, 26, 2)], [rect(5, 12.5, 27, 13.5)])

def book():
    left = poly([(3, 9), (15, 10.5), (15, 27), (3, 25.5)])
    right = poly([(17, 10.5), (29, 9), (29, 25.5), (17, 27)])
    return icon([left, right], [line(5.5, 14, 12.5, 15, 1.2), line(5.5, 18, 12.5, 19, 1.2), line(5.5, 22, 12.5, 23, 1.2),
                                line(19.5, 15, 26.5, 14, 1.2), line(19.5, 19, 26.5, 18, 1.2), line(19.5, 23, 26.5, 22, 1.2)])

def picture():
    frame = rect(3, 6, 29, 26, 2)
    inner = rect(5.5, 8.5, 26.5, 23.5)
    mount = poly([(6, 23.5), (13, 14), (18, 20), (21, 17), (26.5, 23.5)])
    return icon([frame, mount, circle(21.5, 12.5, 2.3)], [lambda x, y: inner(x, y) and not mount(x, y) and not circle(21.5, 12.5, 2.3)(x, y)])

def wrench():
    a, b = (9, 23), (22, 10)
    head = circle(23, 9, 6.5)
    return icon([line(a[0], a[1], b[0], b[1], 5.5), head, circle(8.5, 23.5, 3.2)],
                [poly([(23, 9), (27, 1), (31, 5)]), circle(25.5, 6.5, 3.2), circle(8.5, 23.5, 1.3)])

# Order of the categories (see menu_xmb.inc.c)
ICONS = [gear, clock, star, gba, pad, folder, book, picture, wrench]

data = bytearray()
for f in ICONS:
    data += bytes(f())
open(sys.argv[1], "wb").write(data)
if len(sys.argv) > 3 and sys.argv[2] == "--preview":
    w = S * len(ICONS)
    with open(sys.argv[3], "wb") as o:
        o.write(b"P5 %d %d 255\n" % (w, S))
        for y in range(S):
            o.write(bytes(data[i * S * S + y * S + x] * 85 for i in range(len(ICONS)) for x in range(S)))

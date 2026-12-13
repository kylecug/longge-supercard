#!/usr/bin/env python3
# Longge logo generator (needs numpy and Pillow).
#
# Draws the ink dragon (vector shapes in d3.py, turned into pixels) and writes:
#  - res/longge.bin   boot animation asset "LONG" (the dragon swimming in, then the "longge." text)
#  - src/res/logo.h   in-game menu logo (small dragon + "longge.")
#
# Both outputs are committed, run this only to change the artwork:
#   python3 tools/longge/gen.py [--gif preview.gif]
#
# Image format (both outputs), "span rows":
#   u8 x0, u8 y0, u8 h, then h rows; each row: u8 ntok, ntok tokens.
#   A token is (color << 5) | (len - 1): len pixels (1..32) of color 1..7 starting at the
#   current x (x starts at x0 on every row). Color 0 skips len pixels (transparent).
#
# longge.bin layout (little endian):
#   "LGB1", u16 nframes, u16 reserved, u16 palette[8] (BGR555, entry 0 = background),
#   u8 text_y, u8 line_y, u8 ver_y, u8 grey_color,
#   u32 text_off, u32 frame_off[nframes]   (offsets from the start of the file)
#   then the images (swim frames: full 240x160 screen positions; text: x0 relative to the
#   centre is not used, x0 is absolute).

import math, os, struct, sys
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, '..', '..'))
sys.path.insert(0, HERE)
import px
from d3 import Art, cr, body, SCHEMES, PAL

INK = SCHEMES['ink']
# Final pose (a gentle S), and the path the tail follows off-screen to the right while swimming in.
CTRL = [(26, 40), (50, 20), (80, 26), (100, 50), (126, 60), (150, 46), (166, 26), (180, 18)]
EXT = [(198, 16), (222, 30), (248, 46), (276, 30), (304, 14), (332, 30), (360, 46), (388, 30), (420, 20)]
R0, R1 = 7.5, 2.0
NSWIM = 44
BLOCK_H = 38          # "longge." (18) + 2 + line (3) + 2 + version (13), as in the preview


def render(w, h, fn, ol=None, S=8):
    A = Art(w, h, S); fn(A); return A.done(ol=ol)


def trim(a):
    ys, xs = np.where(a > 0)
    return a[ys.min():ys.max() + 1, xs.min():xs.max() + 1]


def longge_text(s):
    t = px.text('longge', px.LOW, 2, sp=1)
    dot = np.zeros((t.shape[0], 3), np.uint8); dot[5:7, 1:3] = 4
    t = np.hstack([t, dot])
    if s > 1: t = np.kron(t, np.ones((s, s), np.uint8))
    return t


def arclen(P):
    return np.r_[0, np.cumsum(np.linalg.norm(np.diff(P, axis=0), axis=1))]


def at(P, d, u):
    u = np.clip(u, 0, d[-1])
    return np.stack([np.interp(u, d, P[:, 0]), np.interp(u, d, P[:, 1])], 1)


def swim_frames(k=0.8):
    legs, legs_far = (0.12, 0.56), (0.18, 0.62)

    def path(ox, oy):
        sc = lambda pts: [(x * k + ox, y * k + oy) for x, y in pts]
        P = cr(sc(CTRL) + sc(EXT), 3000)
        Lb = arclen(cr(sc(CTRL), 600))[-1]
        return P, arclen(P), Lb

    def draw(ox, oy, s0):
        P, d, Lb = path(ox, oy)
        pts = at(P, d, np.linspace(s0, s0 + Lb, 500))
        return render(240, 160, lambda A: body(A, INK, None, R0 * k, R1 * k, pts=pts, legs=legs,
                                                 legs_far=legs_far), INK['ol'])

    ox, oy = 20, 20
    a = draw(ox, oy, 0)
    ys, xs = np.where(a > 0)
    h = ys.max() - ys.min() + 1; w = xs.max() - xs.min() + 1
    ty = (160 - (h + 6 + BLOCK_H)) // 2; tx = (240 - w) // 2
    ox += tx - xs.min(); oy += ty - ys.min()
    P, d, Lb = path(ox, oy)
    smax = d[-1] - Lb
    frames = []
    for f in range(NSWIM + 1):
        t = f / NSWIM
        e = 1 - (1 - t) ** 2.2
        frames.append(draw(ox, oy, smax * (1 - e)))
    return frames, ty + h + 6


def spans(img, cmap, x0=None):
    """img: 2D array of PAL indices (0 = transparent). Returns the span-row bytes."""
    ys, xs = np.where(img > 0)
    if not len(ys):
        return bytes([0, 0, 0])
    y0, y1 = ys.min(), ys.max()
    if x0 is None: x0 = xs.min()
    out = bytearray([x0, y0, y1 - y0 + 1])
    for y in range(y0, y1 + 1):
        row = img[y, x0:]
        nz = np.where(row > 0)[0]
        toks = []
        if len(nz):
            end = nz.max() + 1
            x = 0
            while x < end:
                c = cmap[int(row[x])] if row[x] else 0
                n = 1
                while x + n < end and n < 32 and (cmap[int(row[x + n])] if row[x + n] else 0) == c:
                    n += 1
                toks.append((c << 5) | (n - 1))
                x += n
        assert len(toks) < 256
        out.append(len(toks)); out += bytes(toks)
    return bytes(out)


def bgr555(rgb):
    r, g, b = rgb
    return (r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10)


# Palette slots: 0 background (white), then the ink colors; grey is slot 5 because the
# firmware's boot messages are drawn with color 5.
CMAP = {1: 1, 2: 2, 4: 3, 16: 4, 9: 5, 14: 6}
GREY = CMAP[9]


def boot_asset():
    frames, by = swim_frames()
    t = longge_text(2)
    th = t.shape[0]
    text_img = np.zeros((160, 240), np.uint8)
    tx = (240 - t.shape[1]) // 2
    text_img[by:by + th, tx:tx + t.shape[1]] = t
    line_y = by + th + 2 + 1          # 1 blank row then 2 red rows (block(2) in the preview)
    ver_y = line_y + 2 + 2
    for f in frames:
        assert set(np.unique(f)) - {0} <= set(CMAP), np.unique(f)
    pal = [0x7fff] * 8
    for k, v in CMAP.items(): pal[v] = bgr555(PAL[k])
    imgs = [spans(text_img, CMAP)] + [spans(f, CMAP) for f in frames]
    hdr = bytearray(b'LGB1') + struct.pack('<HH', len(frames), 0) + struct.pack('<8H', *pal)
    hdr += bytes([by, line_y, ver_y, GREY])
    off = len(hdr) + 4 * len(imgs)
    offs = []
    for im in imgs:
        offs.append(off); off += len(im)
    hdr += struct.pack('<%dI' % len(imgs), *offs)
    data = bytes(hdr) + b''.join(imgs)
    return data, frames, text_img, (line_y, ver_y)


def menu_logo():
    def f(A):
        cc = [(x * 0.25 + 40, y * 0.25 + 40) for x, y in CTRL]
        body(A, INK, cc, R0 * 0.25, R1 * 0.25, legs=(0.12,), legs_far=(), scales=False)
    d = trim(render(320, 200, f, INK['ol']))
    t = longge_text(1)
    gap = 4
    img = np.zeros((d.shape[0], d.shape[1] + gap + t.shape[1]), np.uint8)
    img[:, :d.shape[1]] = d
    tx = d.shape[1] + gap
    img[1:1 + t.shape[0], tx:] = t
    return img, tx, 1 + t.shape[0]


def logo_header():
    img, tx, tbot = menu_logo()
    used = sorted(set(np.unique(img)) - {0})
    cmap = {k: i + 1 for i, k in enumerate(used)}
    assert len(cmap) <= 7
    grey = cmap.get(9)
    if grey is None:
        cmap[9] = len(cmap) + 1; grey = cmap[9]
    data = spans(img, cmap, x0=0)
    pal = [0] * len(cmap)
    for k, v in cmap.items(): pal[v - 1] = bgr555(PAL[k])
    red = cmap[4]
    L = ['// Generated by tools/longge/gen.py, do not edit.',
         '// In-game menu logo: the ink dragon and "longge." (span rows, see gen.py), drawn at the',
         '// top left. The red line and the version text under "longge." are drawn by the menu.',
         '',
         '#define LOGO_W        %d' % img.shape[1],
         '#define LOGO_H        %d' % img.shape[0],
         '#define LOGO_TEXT_X   %d     // Left of "longge." (and of the line/version under it)' % tx,
         '#define LOGO_TEXT_B   %d     // Bottom of "longge."' % tbot,
         '#define LOGO_PAL_N    %d     // Palette entries, used from index 1' % len(pal),
         '#define LOGO_RED      %d' % red,
         '#define LOGO_GREY     %d' % grey,
         '',
         'static const uint16_t logo_pal[LOGO_PAL_N] = {',
         '  ' + ','.join('0x%04x' % p for p in pal),
         '};',
         '',
         'static const uint8_t logo_spans[%d] = {' % len(data)]
    for i in range(0, len(data), 24):
        L.append('  ' + ','.join(str(b) for b in data[i:i + 24]) + ',')
    L += ['};', '']
    return '\n'.join(L), img


if __name__ == '__main__':
    data, frames, text_img, (line_y, ver_y) = boot_asset()
    open(os.path.join(ROOT, 'res', 'longge.bin'), 'wb').write(data)
    hdr, img = logo_header()
    open(os.path.join(ROOT, 'src', 'res', 'logo.h'), 'w').write(hdr)
    print('longge.bin: %d bytes, %d frames; menu logo %dx%d' % (len(data), len(frames), img.shape[1], img.shape[0]))

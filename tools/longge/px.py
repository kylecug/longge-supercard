import numpy as np
from PIL import Image, ImageDraw, ImageFont

PAL = {0: None, 1: (255, 255, 255), 2: (20, 20, 24), 3: (128, 16, 16), 4: (208, 40, 32), 5: (248, 200, 48),
       6: (168, 104, 16), 7: (32, 140, 104), 8: (255, 244, 184), 9: (112, 112, 120), 10: (240, 128, 32),
       11: (96, 200, 160), 12: (64, 8, 8)}

def g(rows, m):
    return np.array([[m.get(c, 0) for c in r] for r in rows], dtype=np.uint8)

BIG = {  # 7x9, 2px strokes
 'L': ["XX.....","XX.....","XX.....","XX.....","XX.....","XX.....","XX.....","XXXXXXX","XXXXXXX"],
 'O': [".XXXXX.","XXXXXXX","XX...XX","XX...XX","XX...XX","XX...XX","XX...XX","XXXXXXX",".XXXXX."],
 'N': ["XX...XX","XXX..XX","XXXX.XX","XXXXXXX","XX.XXXX","XX..XXX","XX...XX","XX...XX","XX...XX"],
 'G': [".XXXXX.","XXXXXXX","XX.....","XX.....","XX..XXX","XX..XXX","XX...XX","XXXXXXX",".XXXXX."],
 'E': ["XXXXXXX","XXXXXXX","XX.....","XX.....","XXXXXX.","XX.....","XX.....","XXXXXXX","XXXXXXX"],
}
MED = {  # 5x7
 'L': ["X....","X....","X....","X....","X....","X....","XXXXX"],
 'O': [".XXX.","X...X","X...X","X...X","X...X","X...X",".XXX."],
 'N': ["X...X","XX..X","XX..X","X.X.X","X..XX","X..XX","X...X"],
 'G': [".XXX.","X...X","X....","X.XXX","X...X","X...X",".XXX."],
 'E': ["XXXXX","X....","X....","XXXX.","X....","X....","XXXXX"],
}
SML = {  # 3x5
 'L': ["X..","X..","X..","X..","XXX"], 'O': ["XXX","X.X","X.X","X.X","XXX"], 'N': ["XX.","X.X","X.X","X.X","X.X"],
 'G': ["XXX","X..","X.X","X.X","XXX"], 'E': ["XXX","X..","XX.","X..","XXX"],
}
LOW = {  # rounded lowercase, x-height 5, descender for g
 'l': ["X..","X..","X..","X..","X..","X..",".XX"],
 'o': [".....",".....",".XXX.","X...X","X...X","X...X",".XXX."],
 'n': [".....",".....","XXXX.","X...X","X...X","X...X","X...X"],
 'g': [".....",".....",".XXXX","X...X","X...X","X...X",".XXXX","....X",".XXX."],
 'e': [".....",".....",".XXX.","X...X","XXXXX","X....",".XXX."],
}

def text(word, font, col, sp=1):
    hs = max(len(font[c]) for c in word)
    parts = []
    for i, c in enumerate(word):
        a = g(font[c] + ["." * len(font[c][0])] * (hs - len(font[c])), {'X': col})
        parts.append(a)
        if i < len(word) - 1:
            parts.append(np.zeros((hs, sp), np.uint8))
    return np.hstack(parts)

def han(txt, size, col, idx=1):
    f = ImageFont.truetype('/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc', size, index=idx)
    im = Image.new('1', (size * len(txt) + 8, size + 8), 0)
    d = ImageDraw.Draw(im); d.fontmode = '1'; d.text((2, 2), txt, font=f, fill=1)
    im = im.crop(im.getbbox())
    return (np.array(im, dtype=np.uint8) * col).astype(np.uint8)

def pad(a, t=0, r=0, b=0, l=0):
    return np.pad(a, ((t, b), (l, r)))

def canvas(h, w):
    return np.zeros((h, w), np.uint8)

def put(dst, src, y, x, only=None):
    h, w = src.shape
    sub = dst[y:y + h, x:x + w]
    m = src > 0 if only is None else (src > 0) & (sub == 0)
    sub[m] = src[m]
    return dst

def outline(a, col, diag=True):
    m = a > 0
    o = np.zeros_like(m)
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            if (dy or dx) and (diag or not (dy and dx)):
                o |= np.roll(np.roll(np.pad(m, 1), dy, 0), dx, 1)[1:-1, 1:-1] if False else shift(m, dy, dx)
    r = a.copy(); r[o & ~m] = col
    return r

def shift(m, dy, dx):
    h, w = m.shape
    r = np.zeros_like(m)
    ys, yd = (slice(0, h - dy), slice(dy, h)) if dy >= 0 else (slice(-dy, h), slice(0, h + dy))
    xs, xd = (slice(0, w - dx), slice(dx, w)) if dx >= 0 else (slice(-dx, w), slice(0, w + dx))
    r[yd, xd] = m[ys, xs]
    return r

def shadow(a, col, dy=1, dx=1, n=1):
    r = a.copy()
    m = a > 0
    for k in range(1, n + 1):
        s = shift(m, dy * k, dx * k)
        r[s & (r == 0)] = col
    return r

def recolor_rows(a, frm, cols):
    """rows of pixels of color frm get cols[row index scaled]"""
    r = a.copy(); ys = np.where((a == frm).any(1))[0]
    if not len(ys): return r
    y0, y1 = ys.min(), ys.max()
    for y in range(y0, y1 + 1):
        c = cols[min(len(cols) - 1, (y - y0) * len(cols) // (y1 - y0 + 1))]
        r[y][a[y] == frm] = c
    return r

def grow(a, n=1):
    return np.pad(a, n)

def vec(w, h, draw, scale=8, thresh=0.5):
    """draw(ImageDraw, s) at scale on an RGBA 'P' layer with palette indices as fills; downsample by majority"""
    W, H = w * scale, h * scale
    im = Image.new('L', (W, H), 0)
    d = ImageDraw.Draw(im)
    draw(d, scale)
    a = np.array(im).reshape(h, scale, w, scale).transpose(0, 2, 1, 3).reshape(h, w, scale * scale)
    out = np.zeros((h, w), np.uint8)
    for y in range(h):
        for x in range(w):
            v = a[y, x]
            nz = v[v > 0]
            if len(nz) >= thresh * len(v):
                vals, cnt = np.unique(nz, return_counts=True)
                out[y, x] = vals[cnt.argmax()]
    return out

def to_img(a, s=1, bg=None):
    h, w = a.shape
    im = Image.new('RGB', (w, h), bg or (255, 255, 255))
    px = im.load()
    for y in range(h):
        for x in range(w):
            c = PAL.get(int(a[y, x]))
            if c: px[x, y] = c
    return im.resize((w * s, h * s), Image.NEAREST)

def trim(a):
    ys, xs = np.where(a > 0)
    return a[ys.min():ys.max() + 1, xs.min():xs.max() + 1]

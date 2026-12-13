import math, numpy as np
from PIL import Image, ImageDraw
import px
px.PAL.update({13: (16, 96, 72), 14: (200, 200, 208), 15: (176, 216, 240), 16: (72, 72, 80), 17: (255, 150, 120)})
PAL = px.PAL

def cr(pts, n=400):
    """Catmull-Rom through pts (with endpoints repeated)"""
    P = [pts[0]] + list(pts) + [pts[-1]]
    out = []
    seg = len(pts) - 1
    for i in range(seg):
        p0, p1, p2, p3 = map(np.array, P[i:i + 4])
        for k in range(n // seg):
            t = k / (n // seg)
            out.append(0.5 * ((2 * p1) + (-p0 + p2) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t * t + (-p0 + 3 * p1 - 3 * p2 + p3) * t ** 3))
    out.append(np.array(pts[-1], float))
    return np.array(out)

def bez(p, n=30):
    p = [np.array(q, float) for q in p]
    out = []
    for i in range(n + 1):
        t = i / n
        q = p[:]
        while len(q) > 1: q = [(1 - t) * a + t * b for a, b in zip(q, q[1:])]
        out.append(q[0])
    return np.array(out)

class Art:
    def __init__(s, w, h, S=8):
        s.w, s.h, s.S = w, h, S
        s.im = Image.new('L', (w * S, h * S), 0)
        s.d = ImageDraw.Draw(s.im)
    def P(s, p): return (float(p[0]) * s.S, float(p[1]) * s.S)
    def poly(s, pts, c): s.d.polygon([s.P(p) for p in pts], fill=c)
    def circ(s, p, r, c): x, y = s.P(p); R = r * s.S; s.d.ellipse([x - R, y - R, x + R, y + R], fill=c)
    def ell(s, p, rx, ry, c): x, y = s.P(p); s.d.ellipse([x - rx * s.S, y - ry * s.S, x + rx * s.S, y + ry * s.S], fill=c)
    def line(s, pts, c, wd):
        W = max(1, int(round(wd * s.S)))
        s.d.line([s.P(p) for p in pts], fill=c, width=W, joint='curve')
        for p in (pts[0], pts[-1]): s.circ(p, wd / 2, c)
    def stroke(s, pts, c, w0, w1=None):
        """variable width stroke"""
        w1 = w0 if w1 is None else w1
        P = [np.array(p, float) for p in pts]
        dense = [P[0]]
        for a, b in zip(P, P[1:]):
            k = max(1, int(np.linalg.norm(b - a) * 2))
            for j in range(1, k + 1): dense.append(a + (b - a) * j / k)
        pts = dense
        n = len(pts)
        for i in range(n):
            s.circ(pts[i], (w0 + (w1 - w0) * i / max(1, n - 1)) / 2, c)
    def done(s, ol=None, thresh=0.45):
        S = s.S
        a = np.array(s.im).reshape(s.h, S, s.w, S).transpose(0, 2, 1, 3).reshape(s.h, s.w, S * S)
        labels = np.unique(a)
        labels = labels[labels > 0]
        cnt = np.stack([(a == L).sum(-1) for L in labels], -1) if len(labels) else None
        out = np.zeros((s.h, s.w), np.uint8)
        if cnt is None: return out
        tot = cnt.sum(-1)
        best = labels[cnt.argmax(-1)]
        out[tot >= thresh * S * S] = best[tot >= thresh * S * S]
        if ol: out = px.outline(out, ol, diag=False)
        return out

def xf(pts, origin, ang, scale, flip=False):
    c, sn = math.cos(ang), math.sin(ang)
    out = []
    for x, y in pts:
        if flip: y = -y
        out.append((origin[0] + scale * (x * c - y * sn), origin[1] + scale * (x * sn + y * c)))
    return out

SCHEMES = {
 'red':  dict(body=4, shade=3, hi=10, belly=5, bline=6, fin=5, fin2=10, horn=8, mane=5, mane2=10, eye=1, pupil=2, ol=12, mouth=12, tooth=1, whisker=5, claw=8),
 'gold': dict(body=5, shade=6, hi=8, belly=8, bline=6, fin=4, fin2=10, horn=1, mane=4, mane2=10, eye=1, pupil=2, ol=12, mouth=3, tooth=1, whisker=4, claw=1),
 'jade': dict(body=7, shade=13, hi=11, belly=8, bline=6, fin=5, fin2=6, horn=8, mane=5, mane2=11, eye=1, pupil=2, ol=2, mouth=3, tooth=1, whisker=5, claw=8),
 'ink':  dict(body=2, shade=16, hi=9, belly=14, bline=9, fin=16, fin2=9, horn=9, mane=16, mane2=9, eye=1, pupil=2, ol=None, mouth=4, tooth=1, whisker=16, claw=9),
}

def head(A, C, origin, ang, L, flip=False, mouth_open=1.0):
    T = lambda pts: xf(pts, origin, ang, L, flip)
    mo = mouth_open
    # mane flames behind skull (drawn first)
    for k, (y0, y1, ln, col) in enumerate([(-0.30, -0.12, 0.75, 'mane'), (-0.18, 0.02, 0.85, 'mane2'), (-0.05, 0.14, 0.8, 'mane'), (0.08, 0.24, 0.6, 'mane2')]):
        ym = (y0 + y1) / 2
        pts = bez([(0.12, y0), (-0.25 * ln, y0 - 0.12), (-0.55 * ln, ym + 0.05), (-0.95 * ln, ym - 0.12)], 16) + 0
        pts2 = bez([(-0.95 * ln, ym - 0.12), (-0.55 * ln, ym + 0.15), (-0.25 * ln, y1 + 0.05), (0.12, y1)], 16)
        A.poly(T(list(pts) + list(pts2)), C[col])
    # antlers
    for off, col in ((0.0, 'horn'), (0.08, 'shade')):
        a1 = bez([(0.28 + off, -0.32), (0.05 + off, -0.58), (-0.35 + off, -0.66), (-0.72 + off, -0.92)], 20)
        A.stroke(T(a1), C[col], 0.11 * L, 0.05 * L)
        b1 = bez([(-0.20 + off, -0.58), (-0.22 + off, -0.78), (-0.12 + off, -0.92)], 10)
        A.stroke(T(b1), C[col], 0.07 * L, 0.04 * L)
    # lower jaw
    jaw = [(0.42, 0.04), (0.70, 0.12 + 0.06 * mo), (0.93, 0.18 + 0.10 * mo), (0.92, 0.27 + 0.10 * mo), (0.62, 0.30 + 0.05 * mo), (0.32, 0.27), (0.12, 0.20)]
    A.poly(T(jaw), C['body'])
    A.poly(T([(0.40, 0.18), (0.88, 0.24 + 0.10 * mo), (0.90, 0.27 + 0.10 * mo), (0.6, 0.29 + 0.05 * mo), (0.32, 0.26)]), C['belly'])
    # mouth interior
    A.poly(T([(0.40, 0.05), (1.00, 0.03), (0.90, 0.18 + 0.10 * mo)]), C['mouth'])
    # beard
    for k, bx in enumerate((0.55, 0.72)):
        bp = bez([(bx, 0.27 + 0.05 * mo), (bx - 0.05, 0.45), (bx - 0.25, 0.55), (bx - 0.40, 0.48)], 12)
        A.stroke(T(bp), C['mane2' if k else 'mane'], 0.10 * L, 0.03 * L)
    # skull / upper jaw
    sk = [(0.0, -0.18), (0.10, -0.30), (0.30, -0.36), (0.46, -0.30), (0.62, -0.22), (0.80, -0.20), (0.86, -0.30), (0.96, -0.31), (1.04, -0.22),
          (1.06, -0.08), (1.02, 0.03), (0.70, 0.04), (0.42, 0.06), (0.20, 0.16), (0.04, 0.12)]
    A.poly(T(sk), C['body'])
    # nose highlight / snout ridge
    A.poly(T([(0.62, -0.20), (0.80, -0.18), (0.86, -0.27), (0.94, -0.27), (0.98, -0.20), (0.80, -0.12), (0.60, -0.14)]), C['hi'])
    A.circ(T([(0.97, -0.17)])[0], 0.035 * L, C['shade'])
    # teeth
    for tx in (0.62, 0.78, 0.92):
        A.poly(T([(tx - 0.04, 0.04), (tx + 0.04, 0.04), (tx, 0.12)]), C['tooth'])
    A.poly(T([(0.80, 0.16 + 0.08 * mo), (0.86, 0.17 + 0.09 * mo), (0.84, 0.08 + 0.08 * mo)]), C['tooth'])
    # cheek flame
    cf = bez([(0.30, 0.10), (0.15, 0.05), (-0.05, 0.18), (-0.18, 0.10)], 12)
    A.stroke(T(cf), C['mane'], 0.10 * L, 0.03 * L)
    # brow + eye
    A.poly(T([(0.26, -0.30), (0.42, -0.36), (0.56, -0.28), (0.50, -0.22), (0.36, -0.26)]), C['fin'])
    A.ell(T([(0.42, -0.17)])[0], 0.085 * L, 0.07 * L, C['eye'])
    A.circ(T([(0.45, -0.17)])[0], 0.045 * L, C['pupil'])
    # whiskers
    w1 = bez([(1.00, -0.08), (1.30, 0.05), (1.15, 0.45), (0.85, 0.55)], 30)
    w2 = bez([(0.92, -0.28), (1.10, -0.55), (0.95, -0.80), (0.70, -0.72)], 30)
    A.stroke(T(w1), C['whisker'], max(1.05, 0.045 * L), max(1.0, 0.02 * L))
    A.stroke(T(w2), C['whisker'], max(1.05, 0.045 * L), max(1.0, 0.02 * L))

def leg(A, C, p, nrm, tan, r, L, side=1, col='body'):
    """p: attachment point on ventral side; nrm points away from body (ventral); tan along body toward tail"""
    p = np.array(p); nrm = np.array(nrm); tan = np.array(tan)
    elbow = p + nrm * (r * 1.5) - tan * (r * 0.6)
    foot = elbow + nrm * (r * 0.5) - tan * (r * 1.2 * side)
    A.stroke([p, elbow], C[col], r * 1.3, r * 0.9)
    A.stroke([elbow, foot], C[col], r * 0.9, r * 0.65)
    # elbow tuft
    tuft = [elbow + tan * r * 0.1 - nrm * r * 0.3, elbow + tan * r * 1.5 + nrm * r * 0.2, elbow + nrm * r * 0.35]
    A.poly(tuft, C['mane'])
    # claws
    d = foot - elbow; d = d / np.linalg.norm(d)
    q = np.array([-d[1], d[0]])
    for k in (-1, 0, 1):
        c0 = foot + q * k * r * 0.3
        c1 = c0 + d * r * 0.6 + q * k * r * 0.35
        c2 = c1 + d * r * 0.15 - nrm * r * 0.35
        A.stroke([c0, c1, c2], C['claw'], r * 0.3, r * 0.12)

def body(A, C, ctrl, r0, r1, n=500, pts=None, spikes=0.9, scales=True, legs=(0.12, 0.45), tailfin=True, head_L=None, flip_head=False, legs_far=(0.18, 0.52), dorsal=1):
    if pts is None: pts = cr(ctrl, n)
    N = len(pts)
    tan = np.gradient(pts, axis=0); tan /= np.linalg.norm(tan, axis=1)[:, None]
    nrm = dorsal * np.stack([tan[:, 1], -tan[:, 0]], 1)  # dorsal side
    R = np.array([r0 + (r1 - r0) * (i / (N - 1)) ** 1.2 for i in range(N)])
    # far legs (behind body) in shade colour
    for t in legs_far:
        i = int(t * (N - 1)); leg(A, C, pts[i] - nrm[i] * R[i] * 0.6, -nrm[i], tan[i], R[i], 0, col='shade')
    # dorsal spikes
    step = max(3, int(N * 0.022))
    for i in range(int(N * 0.03), N - int(N * 0.06), step):
        r = R[i]; hgt = r * 0.9 * spikes
        b0 = pts[i] + nrm[i] * r * 0.7 - tan[i] * r * 0.45
        b1 = pts[i] + nrm[i] * r * 0.7 + tan[i] * r * 0.45
        tip = pts[i] + nrm[i] * (r + hgt) + tan[i] * hgt * 0.7
        A.poly([b0, tip, b1], C['fin'] if (i // step) % 2 else C['fin2'])
    # tail fin
    if tailfin:
        e = pts[-1]; tn = tan[-1]; nn = nrm[-1]; rr = r0 * 0.9
        for k, (a, ln) in enumerate(((0.9, 1.8), (0.25, 2.3), (-0.5, 1.7), (-1.0, 1.1))):
            dirv = tn * math.cos(a) + nn * math.sin(a)
            fl = bez([e, e + dirv * rr * ln * 0.5 + nn * rr * 0.4, e + dirv * rr * ln], 10)
            A.stroke(fl, C['fin' if k % 2 else 'fin2'], rr * 0.7, rr * 0.12)
    # body tube: outline-ish shade edge, base, belly, highlight
    for i in range(N): A.circ(pts[i], R[i], C['shade'])
    for i in range(N): A.circ(pts[i] + nrm[i] * R[i] * 0.12, R[i] * 0.82, C['body'])
    for i in range(N): A.circ(pts[i] + nrm[i] * R[i] * 0.45, R[i] * 0.28, C['hi'])
    # belly plates
    for i in range(N):
        A.circ(pts[i] - nrm[i] * R[i] * 0.58, R[i] * 0.36, C['belly'])
    bstep = max(2, int(N * 0.012))
    for i in range(0, N, bstep):
        a0 = pts[i] - nrm[i] * R[i] * 0.25; a1 = pts[i] - nrm[i] * R[i] * 0.95
        A.line([a0, a1], C['bline'], max(0.5, R[i] * 0.16))
    # scales: small arcs
    if scales:
        sstep = max(3, int(N * 0.014))
        for j, i in enumerate(range(0, N, sstep)):
            for off in ((0.0, 0.62) if j % 2 else (0.3,)):
                c = pts[i] + nrm[i] * R[i] * off
                rr = R[i] * 0.22
                arc = [c - tan[i] * rr + nrm[i] * rr * 0.2, c + nrm[i] * -rr * 0.6, c + tan[i] * rr + nrm[i] * rr * 0.2]
                A.line(arc, C['shade'], max(0.45, R[i] * 0.1))
    # near legs
    for t in legs:
        i = int(t * (N - 1)); leg(A, C, pts[i] - nrm[i] * R[i] * 0.5, -nrm[i], tan[i], R[i], 0)
    # head at start pointing backward along -tan
    hd = -tan[0]
    ang = math.atan2(hd[1], hd[0])
    L = head_L or r0 * 4.8
    origin = pts[0] - hd * r0 * 0.6
    flip = hd[0] < 0
    head(A, C, origin, ang, L, flip=flip ^ flip_head)
    return pts

if __name__ == '__main__':
    out = []
    for sch in ('red', 'gold', 'jade', 'ink'):
        C = SCHEMES[sch]
        W, H = 220, 84
        A = Art(W, H)
        ctrl = [(62, 34), (90, 22), (120, 50), (150, 66), (178, 40), (196, 22), (214, 30)]
        body(A, C, ctrl, 7.5, 2.0, legs=(0.1, 0.55), legs_far=(0.16, 0.6))
        a = A.done(ol=C['ol'])
        out.append(a)
    S = Image.new('RGB', (900, 4 * 180 + 10), (255, 255, 255)); y = 5
    for a in out:
        S.paste(px.to_img(a, 2, (255, 255, 255)), (5, y)); S.paste(px.to_img(a, 1), (460, y)); y += 180
    S.save('d3.png')

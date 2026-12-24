"""Paints the setup window's artwork (nothing in it is from the game): a night camp under a big moon.

  python paint.py                 the window's layers, seal and icon, into this folder
  python paint.py --store <dir>   the pictures for a store page (cover, backdrop, grid, logo, icon)

The scene comes as layers, so the window can move them a little and let the torches flicker:
sky.jpg (sky, moon, far mountains), hills.png (near mountains, the fortress), army.png (the men and
their banners) and torches.txt (where the fires are).
"""
import math
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
FONTS = 'C:/Windows/Fonts/'


def rgb(text):
    return np.array([int(text[i:i + 2], 16) for i in (0, 2, 4)], float) / 255


NIGHT, DEEP, TEAL, MISTY = rgb('050b14'), rgb('0a1a28'), rgb('1f5563'), rgb('6fa3a3')
MOON, GOLD, FIRE, JADE = rgb('f6e7c1'), rgb('e3b565'), rgb('ff9a3c'), rgb('2f8f79')


def smooth(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


def mix(a, b, t):
    return a + (b - a) * t


def blur(a, sigma):
    n = int(sigma * 3) + 1
    k = np.exp(-0.5 * (np.arange(-n, n + 1) / sigma) ** 2)
    k /= k.sum()
    for axis in (0, 1):
        a = sum(np.roll(a, i - n, axis) * k[i] for i in range(len(k)))
    return a


def cloud(w, h, seed, slope=1.9, stretch=3.2):
    """Soft noise, 0 to 1, longer than high (clouds and mist)."""
    r = np.random.default_rng(seed)
    fy, fx = np.fft.fftfreq(h)[:, None] * h, np.fft.rfftfreq(w)[None, :] * w
    f = np.sqrt((fx * h / w * stretch) ** 2 + fy ** 2)
    f[0, 0] = 1
    n = np.fft.irfft2(np.fft.rfft2(r.standard_normal((h, w))) / f ** slope, s=(h, w))
    lo, hi = np.percentile(n, (2, 98))
    return np.clip((n - lo) / (hi - lo), 0, 1)


def rough(w, seed, octaves=7, first=3):
    """A one-dimensional rough line around 0."""
    r = np.random.default_rng(seed)
    x = np.arange(w) / w
    y = np.zeros(w)
    for o in range(octaves):
        n = first * 2 ** o
        p = r.standard_normal(n + 3)
        y += np.interp(x * n, np.arange(n + 3), p) * 0.52 ** o
    return y


def peaks(w, seed, count, height, width, grain=1.0):
    """Karst mountains: steep rounded towers standing side by side. Height over the width, 0 up."""
    r = np.random.default_rng(seed)
    x = np.arange(w) / w
    y = np.zeros(w)
    for i in range(count):
        c = (i + r.uniform(0.1, 0.9)) / count
        hh, ww = height * r.uniform(0.45, 1.0), width * r.uniform(0.6, 1.35)
        lean = r.uniform(-0.25, 0.25)
        d = (x - c) / ww
        d = d * (1 + lean * np.sign(d))
        y = np.maximum(y, hh * np.exp(-np.abs(d) ** r.uniform(1.5, 2.4)))
    crag = rough(w, seed + 77, 5, 60) * 0.030 + rough(w, seed + 78, 4, 14) * 0.050
    return y + crag * height * grain * (0.35 + 0.65 * np.clip(y / height * 1.6, 0, 1))


class Scene:
    def __init__(self, w, h, seed=7, moon=(0.755, 0.33), radius=0.205, ground=0.80, scale=None):
        self.w, self.h, self.seed = w, h, seed
        self.s = scale or h / 1360     # the size of men, banners and strokes
        self.moon = (moon[0] * w, moon[1] * h)
        self.radius = radius * h
        self.ground = ground
        self.torches = []
        self.yy, self.xx = np.mgrid[0:h, 0:w].astype(np.float32)

    # --- sky, moon, far mountains ---------------------------------------------------------------
    def sky(self):
        w, h = self.w, self.h
        v = self.yy / h
        img = mix(NIGHT, DEEP, smooth(0.0, 0.35, v)[..., None])
        img = mix(img, TEAL * 0.9, smooth(0.25, 0.75, v)[..., None])
        mx, my = self.moon
        d = np.hypot(self.xx - mx, self.yy - my) / self.radius
        # the light around the moon
        img += (MOON * 0.55)[None, None] * (np.exp(-np.maximum(d - 1, 0) * 1.15) * 0.42)[..., None]
        img += (TEAL * 0.9)[None, None] * (np.exp(-np.maximum(d - 1, 0) * 0.42) * 0.40)[..., None]
        # stars, away from the moon
        r = np.random.default_rng(self.seed + 5)
        n = int(w * h / 5200)
        sx, sy, sb = r.integers(0, w, n), (r.random(n) ** 1.6 * h * 0.62).astype(int), r.random(n) ** 5
        stars = np.zeros((h, w), np.float32)
        stars[sy, sx] = sb
        stars = blur(stars, 0.7 * max(1, self.s)) * 3.4 * max(1, self.s) ** 2
        img += (rgb('cfe6ea')[None, None] * (stars * smooth(1.3, 3.2, d))[..., None])
        # the moon: warm, a little mottled, darker to its lower left
        disc = 1 - smooth(1 - 1.6 / self.radius, 1 + 1.6 / self.radius, d)
        size = int(self.radius * 2) + 8
        spots = np.zeros((h, w), np.float32)
        tex = cloud(size, size, self.seed + 9, 1.7, 1.0)
        x0, y0 = int(mx) - size // 2, int(my) - size // 2
        ax0, ay0, ax1, ay1 = max(x0, 0), max(y0, 0), min(x0 + size, w), min(y0 + size, h)
        spots[ay0:ay1, ax0:ax1] = tex[ay0 - y0:ay1 - y0, ax0 - x0:ax1 - x0]
        light = 1.0 - 0.17 * smooth(0.52, 0.92, spots) - 0.12 * smooth(0.2, 1.3, ((self.xx - mx) * -0.5 + (self.yy - my) * 0.85) / self.radius)
        face = MOON[None, None] * light[..., None]
        img = mix(img, face, disc[..., None])
        # thin clouds, some across the moon's lower half
        c = cloud(w, h, self.seed + 21, 2.0, 4.6)
        band = smooth(0.42, 0.92, c) * smooth(0.00, 0.26, v) * (1 - smooth(0.62, 0.84, v))
        lit = np.exp(-np.maximum(d - 0.9, 0) * 0.85)
        tone = mix(TEAL * 0.62, rgb('d9c9a0'), np.clip(lit * 0.62, 0, 1)[..., None])
        img = mix(img, tone, (band * (0.50 + 0.34 * smooth(-0.2, 0.9, (self.yy - my) / self.radius)))[..., None])
        # three far ranges, each in front of its own mist
        for i, (base, height, count, width, near) in enumerate(((0.66, 0.24, 13, 0.030, 0.0), (0.71, 0.23, 10, 0.040, 0.30), (0.775, 0.20, 9, 0.052, 0.62))):
            img = self.range_(img, base, height, count, width, near, self.seed + 100 + i * 13, d)
        return np.clip(img, 0, 1)

    def range_(self, img, base, height, count, width, near, seed, d):
        w, h = self.w, self.h
        count = max(3, round(count * w / h / 1.647))
        top = (base - peaks(w, seed, count, height, width * 1.647 * h / w)) * h
        a = smooth(-1.0, 1.0, self.yy - top[None, :])
        depth = np.clip((self.yy - top[None, :]) / (0.26 * h), 0, 1)
        dark = mix(mix(TEAL, MISTY, 0.22), DEEP * 0.95, near)
        mist = mix(MISTY * 0.80, TEAL * 0.95, near)
        tone = mix(dark[None, None], mist[None, None], (depth ** 0.85)[..., None])
        # light from the moon on the slopes that face it
        slope = np.gradient(top) * np.sign(self.moon[0] - np.arange(w))
        rim = np.clip(slope * 0.22, 0, 1)[None, :] * np.exp(-np.maximum(self.yy - top[None, :], 0) / (0.012 * h)) * np.exp(-d * 0.28)
        tone = tone + (MOON * 0.42)[None, None] * rim[..., None]
        # brush strokes down the rock, as in an ink painting
        rock = cloud(w, h, seed + 4, 1.45, 0.42)
        tone = tone * (1 + (rock - 0.5) * 0.42 * (1 - depth * 0.8))[..., None]
        streaks = cloud(w, h, seed + 3, 2.1, 6.0)
        tone = mix(tone, mist[None, None] * 1.08, (smooth(0.55, 0.95, streaks) * depth * 0.7)[..., None])
        return mix(img, tone, a[..., None])

    # --- the near hills with the fortress -------------------------------------------------------
    def hills(self):
        w, h = self.w, self.h
        rgba = np.zeros((h, w, 4), np.float32)
        top = (0.835 - peaks(w, self.seed + 300, max(3, round(6 * w / h / 1.647)), 0.15, 0.085 * 1.647 * h / w, 0.7) * (0.45 + 0.55 * smooth(0.0, 0.35, np.abs(np.arange(w) / w - self.moon[0] / w)))) * h
        # a level spur for the fortress, left of the moon
        fx = self.moon[0] - self.radius * 1.55
        level = float(0.712 * h)
        off = np.abs(np.arange(w) - fx) / h
        flat = np.exp(-(off / 0.21) ** 6)
        top = np.minimum(top, level + np.maximum(off - 0.150, 0) ** 1.25 * h * 1.15 + (rough(w, self.seed + 305, 5, 24) * 0.006 + 0.004) * h * (off > 0.152))
        jag = rough(w, self.seed + 310, 6, 40) * 0.0016 * h
        top = top + jag * (1 - flat * 0.8)
        a = smooth(-1.0, 1.0, self.yy - top[None, :])
        depth = np.clip((self.yy - top[None, :]) / (0.17 * h), 0, 1)
        tone = mix((DEEP * 0.62)[None, None], (TEAL * 0.60)[None, None], (depth ** 1.2)[..., None])
        slope = np.gradient(top) * np.sign(self.moon[0] - np.arange(w))
        rim = np.clip(slope * 0.25, 0, 1)[None, :] * np.exp(-np.maximum(self.yy - top[None, :], 0) / (0.007 * h))
        tone = tone + (MOON * 0.26)[None, None] * rim[..., None]
        rgba[..., :3] = tone
        rgba[..., 3] = a
        fort, light = self.fortress(fx, level)
        fa = np.asarray(fort, np.float32) / 255
        rgba[..., :3] = mix(rgba[..., :3], fa[..., :3], fa[..., 3:])
        rgba[..., 3] = np.maximum(rgba[..., 3], fa[..., 3])
        glow = np.asarray(light.filter(ImageFilter.GaussianBlur(5 * self.s)), np.float32) / 255 * 0.9 + np.asarray(light.filter(ImageFilter.GaussianBlur(20 * self.s)), np.float32) / 255 * 0.8
        rgba[..., :3] += FIRE[None, None] * glow[..., None]
        rgba[..., 3] = np.clip(np.maximum(rgba[..., 3], glow * 0.55), 0, 1)
        return np.clip(rgba, 0, 1)

    def fortress(self, cx, base):
        """A gate tower on a wall, with lower towers beside it, against the sky."""
        ss = 2
        im = Image.new('RGBA', (self.w * ss, self.h * ss), (0, 0, 0, 0))
        li = Image.new('L', (self.w * ss, self.h * ss), 0)
        dr, dl = ImageDraw.Draw(im), ImageDraw.Draw(li)
        u = self.s * ss * 1.06
        ink = tuple(int(c * 255) for c in DEEP * 0.42) + (255,)
        warm = tuple(int(c * 255) for c in rgb('ffc46b')) + (255,)
        cx, base = cx * ss, base * ss + 6 * u

        def roof(x, y, half, height, flare):
            p = []
            for i in range(41):     # the eaves sweep up at both ends
                t = i / 40 * 2 - 1
                p.append((x + t * half, y - flare * abs(t) ** 3.2))
            up = []
            for i in range(41):
                t = 1 - i / 40 * 2
                up.append((x + t * half * (0.52 + 0.48 * abs(t) ** 3), y - height + height * abs(t) ** 1.7 * 0.93 - flare * abs(t) ** 3.2))
            dr.polygon(p + up, fill=ink)
            dr.rectangle((x - half * 0.40, y - height - 3 * u, x + half * 0.40, y - height + 5 * u), fill=ink)
            for e in (-1, 1):
                dr.polygon([(x + e * half * 0.40, y - height + 4 * u), (x + e * half * 0.40, y - height - 9 * u), (x + e * half * 0.33, y - height - 2 * u)], fill=ink)

        def tower(x, y, half, floors, step):
            for f in range(floors):
                k = 1 - 0.20 * f
                body, hh = half * k, step * k
                dr.rectangle((x - body * 0.80, y - hh, x + body * 0.80, y + 2 * u), fill=ink)
                n = max(2, round(body / (11 * u)))
                for i in range(n):
                    wx = x + (i - (n - 1) / 2) * body * 1.42 / n
                    ww = body * 0.34 / n
                    dr.rectangle((wx - ww, y - hh * 0.62, wx + ww, y - hh * 0.22), fill=warm)
                    dl.rectangle((wx - ww, y - hh * 0.62, wx + ww, y - hh * 0.22), fill=255)
                roof(x, y - hh * 0.82, body * 1.42, hh * 0.80, 9 * u * k)
                y -= hh * 1.18

        wall = 200 * u
        dr.polygon([(cx - wall - 4 * u, base + 10 * u), (cx - wall + 6 * u, base - 34 * u), (cx + wall - 6 * u, base - 34 * u), (cx + wall + 4 * u, base + 10 * u)], fill=ink)
        n = 34
        for i in range(n):
            x = cx - wall + 9 * u + i * (2 * wall - 18 * u) / (n - 1)
            dr.rectangle((x - 3.4 * u, base - 41 * u, x + 3.4 * u, base - 32 * u), fill=ink)
        for x in (-150, 150):
            tower(cx + x * u, base - 34 * u, 27 * u, 1, 25 * u)
        dr.rectangle((cx - 72 * u, base - 50 * u, cx + 72 * u, base + 6 * u), fill=ink)
        tower(cx, base - 50 * u, 60 * u, 3, 35 * u)
        # the gate, lit from inside
        gate = (cx - 11 * u, base - 18 * u, cx + 11 * u, base + 5 * u)
        dr.pieslice((gate[0], gate[1] - 13 * u, gate[2], gate[1] + 13 * u), 180, 360, fill=warm)
        dr.rectangle(gate, fill=warm)
        dl.rectangle(gate, fill=200)
        size = (self.w, self.h)
        return im.resize(size, Image.LANCZOS), li.resize(size, Image.LANCZOS)

    # --- the army -------------------------------------------------------------------------------
    def army(self):
        w, h, ss = self.w, self.h, 2
        r = np.random.default_rng(self.seed + 400)
        out = np.zeros((h, w, 4), np.float32)
        ground0 = self.ground
        rows = 6
        for row in range(rows):
            t = row / (rows - 1)
            size = self.s * mix(0.50, 2.05, t ** 1.30)     # how tall a man is here
            foot = (ground0 + (1.045 - ground0) * t ** 1.25) * h
            im = Image.new('RGBA', (w * ss, h * ss), (0, 0, 0, 0))
            dr = ImageDraw.Draw(im)
            tone = mix(TEAL * 0.46, NIGHT * 0.55, t ** 0.7)
            ink = tuple(int(c * 255) for c in tone) + (255,)
            hill = foot + rough(w, self.seed + 410 + row, 5, 3) * 5 * size
            pts = [(x * ss, hill[min(x, w - 1)] * ss) for x in range(0, w + 8, 8)]
            dr.polygon(pts + [(w * ss, h * ss), (0, h * ss)], fill=ink)
            men = int(w / (17 * size))
            fires = []
            for i in range(men):
                x = (i + r.uniform(0.15, 0.85)) / men * w
                self.man(dr, x * ss, hill[int(x)] * ss, size * ss * r.uniform(0.92, 1.08), ink, r)
            for i in range(max(2, int(w / (150 * size + 130 * self.s)))):
                n = max(2, int(w / (150 * size + 130 * self.s)))
                x = (i + r.uniform(0.08, 0.92)) / n * w
                self.banner(dr, x * ss, hill[min(int(x), w - 1)] * ss, size * 0.74 * ss * r.uniform(0.86, 1.16), ink, r, t)
            nf = max(2, int(w / (270 * size + 190 * self.s)))
            for i in range(nf):
                x = (i + r.uniform(0.1, 0.9)) / nf * w
                y = hill[min(int(x), w - 1)] - 66 * size
                dr.line((x * ss, y * ss, x * ss + 2 * size * ss, (y + 66 * size) * ss), fill=ink, width=max(1, round(2.6 * size * ss)))
                fires.append((x, y, size))
            layer = np.asarray(im.resize((w, h), Image.LANCZOS), np.float32) / 255
            # firelight on the men around each torch
            lit = np.zeros((h, w), np.float32)
            for x, y, s in fires:
                reach = 78 * s
                x0, x1, y0, y1 = [int(np.clip(q, 0, m)) for q, m in ((x - 3 * reach, w), (x + 3 * reach, w), (y - 2 * reach, h), (y + 3 * reach, h))]
                if x1 <= x0 or y1 <= y0:
                    continue
                dd = np.hypot(self.xx[y0:y1, x0:x1] - x, (self.yy[y0:y1, x0:x1] - y) * 1.1) / reach
                lit[y0:y1, x0:x1] += np.exp(-dd ** 1.25 * 1.7)
                self.torches.append((x, y, s))
            col = layer[..., :3] + (FIRE * 0.60)[None, None] * np.clip(lit, 0, 1.3)[..., None] * (0.30 + 1.5 * layer[..., :3].max(-1, keepdims=True))
            a = layer[..., 3:]
            out[..., :3] = mix(out[..., :3], col, a)
            out[..., 3:] = np.maximum(out[..., 3:], a)
            # mist between this row and the next
            if row < rows - 2:
                m = cloud(w, h, self.seed + 430 + row, 2.0, 5.0)
                z = np.exp(-((self.yy - (foot + 6 * size)) / (26 * self.s + 30 * size)) ** 2) * (0.50 + 0.50 * m) * (0.86 - 0.30 * t)
                out[..., :3] = mix(out[..., :3], (mix(MISTY * 0.62, TEAL * 0.80, t))[None, None], z[..., None] * (out[..., 3:] > 0.02))
        return np.clip(out, 0, 1)

    def man(self, dr, x, y, s, ink, r):
        """From behind: helmet with a plume, shoulders, a spear."""
        top = y - 34 * s
        dr.ellipse((x - 4.4 * s, top - 1 * s, x + 4.4 * s, top + 9 * s), fill=ink)
        dr.polygon([(x - 5.6 * s, top + 6 * s), (x, top - 3.4 * s), (x + 5.6 * s, top + 6 * s)], fill=ink)
        dr.line((x, top - 2 * s, x + r.uniform(-1, 1) * s, top - 7 * s), fill=ink, width=max(1, round(1.5 * s)))
        dr.polygon([(x - 8.8 * s, top + 14 * s), (x - 4 * s, top + 8 * s), (x + 4 * s, top + 8 * s), (x + 8.8 * s, top + 14 * s), (x + 9.6 * s, y + 6 * s), (x - 9.6 * s, y + 6 * s)], fill=ink)
        if r.random() < 0.66:
            lean, long = r.normal(0, 2.6) * s, r.uniform(46, 62) * s
            bx = x + 9 * s
            tx, ty = bx + lean, y - long - 16 * s
            dr.line((bx, y, tx, ty), fill=ink, width=max(1, round(1.25 * s)))
            dr.polygon([(tx - 2.1 * s, ty + 1 * s), (tx + lean * 0.05, ty - 9 * s), (tx + 2.1 * s, ty + 1 * s)], fill=ink)
            dr.polygon([(tx, ty + 2 * s), (tx - 3.4 * s, ty + 7 * s), (tx + 1.2 * s, ty + 6 * s)], fill=ink)

    def banner(self, dr, x, y, s, ink, r, t):
        """A tall war banner, its cloth in the wind, with a swallow tail."""
        pole = r.uniform(148, 186) * s
        top = y - pole
        dr.line((x, y, x, top - 8 * s), fill=ink, width=max(1, round(2.8 * s)))
        dr.polygon([(x - 3 * s, top - 7 * s), (x, top - 21 * s), (x + 3 * s, top - 7 * s)], fill=ink)
        wide, long = r.uniform(30, 38) * s, r.uniform(80, 104) * s
        dr.line((x - wide - 3 * s, top, x + 2 * s, top), fill=ink, width=max(1, round(2.4 * s)))
        phase, sway = r.uniform(0, 6.28), r.uniform(4, 9) * s
        base = mix(JADE * 0.60, JADE * 0.36, t) if r.random() < 0.74 else mix(rgb('a63a2a') * 0.80, rgb('8c2c20') * 0.55, t)

        def at(u, v):    # u across the cloth, v down it
            return (x - wide * u - sway * v * (0.35 + 0.65 * math.sin(phase + v * 3.1)) * (0.5 + u * 0.6) - 1.2 * s, top + long * v + 2.6 * s * math.sin(phase * 1.7 + u * 3.5 + v * 5))
        steps = 22
        for i in range(steps):
            v0, v1 = i / steps, (i + 1) / steps
            for k in range(6):
                u0, u1 = k / 6, (k + 1) / 6
                shade = 0.86 + 0.24 * math.sin(phase + u0 * 4.2 + v0 * 5.4)
                c = tuple(int(np.clip(q * shade, 0, 1) * 255) for q in base) + (255,)
                dr.polygon([at(u0, v0), at(u1, v0), at(u1, v1 + 0.01), at(u0, v1 + 0.01)], fill=c)
        edge = tuple(int(q * 255) for q in mix(GOLD * 0.62, GOLD * 0.40, t)) + (255,)
        ew = max(1, round(1.9 * s))
        for u in (0.07, 0.93):
            dr.line([at(u, i / 20) for i in range(21)], fill=edge, width=ew)
        c = tuple(int(q * 0.9 * 255) for q in base) + (255,)
        dr.polygon([at(0, 0.99), at(0.0, 1.26), at(0.5, 1.03), at(1.0, 1.26), at(1, 0.99)], fill=c)
        cx, cy = at(0.5, 0.42)     # a round sign on the cloth
        q = wide * 0.27
        dr.ellipse((cx - q, cy - q, cx + q, cy + q), outline=edge, width=ew)
        dr.ellipse((cx - q * 0.42, cy - q * 0.42, cx + q * 0.42, cy + q * 0.42), fill=edge)

    # --- everything in one picture --------------------------------------------------------------
    def fires(self, img, strength=1.0):
        for x, y, s in self.torches:
            for reach, k, c in ((8.5 * s, 1.0, rgb('ffdf9e')), (24 * s, 0.50, FIRE), (105 * s, 0.17, FIRE * 0.9)):
                m = 2.4
                x0, x1, y0, y1 = [int(np.clip(q, 0, n)) for q, n in ((x - m * reach, self.w), (x + m * reach, self.w), (y - m * reach, self.h), (y + m * reach, self.h))]
                if x1 <= x0 or y1 <= y0:
                    continue
                dy = self.yy[y0:y1, x0:x1] - y
                d = np.hypot((self.xx[y0:y1, x0:x1] - x) * (1.5 if k == 1.0 else 1.0), np.where(dy < 0, dy * 0.72, dy * 1.25)) / reach
                img[y0:y1, x0:x1] += c[None, None] * (np.exp(-d * d * 2.2) * k * strength)[..., None]
        return img

    def whole(self, sparks=True):
        img = self.sky()
        for layer in (self.hills(), self.army()):
            img = mix(img, layer[..., :3], layer[..., 3:])
        img = self.fires(img)
        if sparks:
            r = np.random.default_rng(self.seed + 900)
            for _ in range(int(150 * self.w / self.h)):
                fx, fy, fs = self.torches[r.integers(len(self.torches))]
                rise = r.random() ** 1.6
                x, y, q = fx + r.normal(0, 26 + 90 * rise) * fs, fy - rise * 330 * fs, r.uniform(0.7, 1.7) * self.s * (0.6 + fs * 0.4)
                x0, x1, y0, y1 = max(int(x - 6 * q), 0), min(int(x + 6 * q), self.w), max(int(y - 6 * q), 0), min(int(y + 6 * q), self.h)
                if x1 <= x0 or y1 <= y0:
                    continue
                d = np.hypot(self.xx[y0:y1, x0:x1] - x, self.yy[y0:y1, x0:x1] - y) / q
                img[y0:y1, x0:x1] += rgb('ff9d45')[None, None] * (np.exp(-d * d) * r.uniform(0.3, 0.95) * (1 - rise * 0.6))[..., None]
        return np.clip(img, 0, 1)


def picture(a):
    r = np.random.default_rng(1)
    noise = (r.random(a.shape[:2])[..., None] - 0.5) / 255 * 1.6     # no bands in the dark parts
    b = a.copy()
    b[..., :3] = np.clip(b[..., :3] + noise, 0, 1)
    return Image.fromarray((b * 255 + 0.5).astype(np.uint8), 'RGBA' if a.shape[2] == 4 else 'RGB')


def seal(size):
    """The sign on the window and the icon: 猛, "fierce", from the game's Japanese name, in a stamped seal."""
    k = 4
    n = size * k
    im = Image.new('RGBA', (n, n), (0, 0, 0, 0))
    dr = ImageDraw.Draw(im)
    v = np.linspace(0, 1, n)[:, None, None]
    face = mix(rgb('2f9a82'), rgb('0f4f4c'), v) * np.ones((n, n, 1))
    mask = Image.new('L', (n, n), 0)
    ImageDraw.Draw(mask).rounded_rectangle((n * 0.03, n * 0.03, n * 0.97, n * 0.97), n * 0.15, fill=255)
    im.paste(Image.fromarray((face * 255).astype(np.uint8), 'RGB'), (0, 0), mask)
    gold, dark = tuple(int(c * 255) for c in rgb('f3d18a')) + (255,), tuple(int(c * 255) for c in rgb('06251f')) + (255,)
    dr.rounded_rectangle((n * 0.03, n * 0.03, n * 0.97, n * 0.97), n * 0.15, outline=dark, width=max(1, round(n * 0.018)))
    if size >= 40:
        dr.rounded_rectangle((n * 0.095, n * 0.095, n * 0.905, n * 0.905), n * 0.095, outline=gold, width=max(1, round(n * 0.022)))
    # a book hand, thickened as a brush would; at icon sizes a plain bold one stays readable
    book = size >= 40
    font = ImageFont.truetype(FONTS + ('simsun.ttc' if book else 'YuGothB.ttc'), int(n * (0.70 if book else 0.80)))
    thick = round(n * (0.019 if book else 0.010))
    box = dr.textbbox((0, 0), '猛', font=font)
    at = ((n - box[2] - box[0]) / 2, (n - box[3] - box[1]) / 2)
    if book:
        dr.text((at[0] + n * 0.012, at[1] + n * 0.016), '猛', font=font, fill=dark, stroke_width=thick, stroke_fill=dark)
    dr.text(at, '猛', font=font, fill=gold, stroke_width=thick, stroke_fill=gold)
    return im.resize((size, size), Image.LANCZOS)


def spaced(dr, x, y, text, font, fill, gap):
    for ch in text:
        dr.text((x, y), ch, font=font, fill=fill)
        x += dr.textlength(ch, font=font) + gap
    return x - gap


def title(width, two_lines=False):
    """The name as a picture with a see-through background, for a store page."""
    k = width / 1000
    big, small = ImageFont.truetype(FONTS + 'pala.ttf', int(106 * k)), ImageFont.truetype(FONTS + 'palab.ttf', int(52 * k))
    im = Image.new('RGBA', (width, int((420 if two_lines else 270) * k)), (0, 0, 0, 0))

    def words(target, col, col2):
        dr = ImageDraw.Draw(target)
        if two_lines:
            for i, line in enumerate(('Dynasty', 'Warriors 3')):
                f = ImageFont.truetype(FONTS + 'pala.ttf', int(168 * k))
                dr.text(((width - dr.textlength(line, font=f)) / 2, (6 + i * 148) * k), line, font=f, fill=col)
            y = 340 * k
        else:
            line = 'Dynasty Warriors 3'
            dr.text(((width - dr.textlength(line, font=big)) / 2, 38 * k), line, font=big, fill=col)
            y = 182 * k
        text = 'XTREME LEGENDS'
        gap = 19 * k
        wide = sum(dr.textlength(c, font=small) for c in text) + gap * (len(text) - 1)
        spaced(dr, (width - wide) / 2, y, text, small, col2, gap)
    shade = Image.new('RGBA', im.size, (0, 0, 0, 0))
    words(shade, (0, 0, 0, 255), (0, 0, 0, 255))
    im.alpha_composite(shade.filter(ImageFilter.GaussianBlur(9 * k)))
    im.alpha_composite(shade.filter(ImageFilter.GaussianBlur(3 * k)))
    words(im, (252, 241, 214, 255), (236, 190, 110, 255))
    return im


def window():
    s = Scene(2240, 1360)
    picture(s.sky()).save(os.path.join(HERE, 'sky.jpg'), quality=93, subsampling=0)
    picture(s.hills()).save(os.path.join(HERE, 'hills.png'), optimize=True)
    picture(s.army()).save(os.path.join(HERE, 'army.png'), optimize=True)
    # mist to drift past: it meets itself at the ends
    m = np.zeros((380, 2240, 4), np.float32)
    v = np.linspace(-1, 1, 380)[:, None]
    m[..., :3] = MISTY * 0.78
    m[..., 3] = np.clip((cloud(2240, 380, 77, 2.0, 1.5) * 1.25 - 0.22) * np.exp(-(v * 1.75) ** 2) * (1 - np.abs(v) ** 6) * 0.75, 0, 1)
    picture(m).resize((1120, 190), Image.LANCZOS).save(os.path.join(HERE, 'mist.png'), optimize=True)
    with open(os.path.join(HERE, 'torches.txt'), 'w', newline='\n') as f:
        for x, y, k in sorted(s.torches, key=lambda q: q[2]):
            f.write('%.1f %.1f %.3f\n' % (x / 2, y / 2, k / 2))


def sign():
    seal(192).save(os.path.join(HERE, 'seal.png'), optimize=True)
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    pics = [seal(n) for n in sizes]
    pics[-1].save(os.path.join(HERE, 'icon.ico'), sizes=[(n, n) for n in sizes], append_images=pics[:-1])


def store(out):
    os.makedirs(out, exist_ok=True)
    cover = Scene(1200, 1800, moon=(0.5, 0.40), radius=0.175, ground=0.83, scale=1.32)
    im = picture(cover.whole()).convert('RGBA')
    v = np.linspace(0, 1, im.height)[:, None]
    dark = np.zeros((im.height, im.width, 4), np.uint8)
    dark[..., 3] = (np.clip(1 - v / 0.30, 0, 1) ** 1.2 * 150).astype(np.uint8)
    im.alpha_composite(Image.fromarray(dark, 'RGBA'))
    t = title(1080, True)
    im.alpha_composite(t, ((im.width - t.width) // 2, 70))
    im.convert('RGB').resize((600, 900), Image.LANCZOS).save(os.path.join(out, 'cover 600x900.png'), optimize=True)
    picture(Scene(3840, 1240, moon=(0.72, 0.36), radius=0.23, ground=0.80, scale=1.05).whole()).save(os.path.join(out, 'backdrop 3840x1240.jpg'), quality=92, subsampling=0)
    grid = picture(Scene(1840, 860, moon=(0.76, 0.36), radius=0.24, ground=0.80, scale=0.80).whole()).convert('RGBA')
    t = title(980)
    grid.alpha_composite(t, (60, 250))
    grid.convert('RGB').resize((920, 430), Image.LANCZOS).save(os.path.join(out, 'grid 920x430.png'), optimize=True)
    title(1200).save(os.path.join(out, 'logo.png'), optimize=True)
    seal(512).save(os.path.join(out, 'icon 512x512.png'), optimize=True)


if __name__ == '__main__':
    if sys.argv[1:2] == ['--store']:
        store(sys.argv[2])
    elif sys.argv[1:2] == ['--look']:     # everything in one picture, to judge it
        picture(Scene(2240, 1360).whole()).resize((1120, 680), Image.LANCZOS).save(sys.argv[2])
    elif sys.argv[1:2] == ['--seal']:
        sign()
    else:
        window()
        sign()

#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Retro_Metro contributors
#
# SPDX-License-Identifier: MIT

"""Draw the "Bamboo Dojo" launcher theme: Mochi, a kung fu panda, in a
bamboo forest at night.

    make_bamboo_dojo_theme.py <themes folder>      e.g. extras/themes

Everything is drawn by this script (no source art), as pixel art at scale 3.
Format: extras/THEMES.md. Needs ImageMagick (brew install imagemagick) for the
lettering and the JPEG, and a font (--font; the default is a macOS one).
"""

import argparse
import math
import os
import random
import shutil
import struct
import subprocess
import tempfile
import zlib

NAME = "Bamboo Dojo"
FONT = "/System/Library/Fonts/Supplemental/Herculanum.ttf"

LABELS = {
    "nes": "NES", "snes": "Super NES", "gb": "Game Boy", "gbc": "Game Boy Color",
    "gba": "Game Boy Advance", "megadrive": "Genesis", "mastersystem": "Master System",
    "gamegear": "Game Gear", "pcengine": "PC Engine", "atari2600": "Atari 2600",
    "zxspectrum": "ZX Spectrum", "atarist": "Atari ST", "amiga": "Amiga", "arcade": "Arcade", "atarilynx": "Lynx",
    "coleco": "ColecoVision", "doom": "Doom", "favorites": "Favorites",
}

THEME_XML = """<?xml version="1.0" encoding="UTF-8"?>
<!-- Written by Retro_Metro make_bamboo_dojo_theme.py -->
<retroMetroTheme version="1">
  <name>Bamboo Dojo</name>
  <credit>Original artwork: Mochi the panda, drawn for Retro_Metro</credit>
  <color name="base">C23A2B</color>
  <color name="background">0B2430</color>
  <color name="text">F6D98B</color>
  <splash fps="8" scale="1" min_ms="2500" patch_x="{px}" patch_y="{py}"/>
  <panorama scale="3" loop="true" step="300"/>
  <mascot x="640" bottom="648" scale="3" fps="12"/>
  <sounds set="retro"/>
</retroMetroTheme>
"""

LICENSE = """Bamboo Dojo theme for Retro_Metro

Artwork: original pixel art, drawn by extras/tools/make_bamboo_dojo_theme.py.
License: MIT. The full text is in LICENSES/MIT.txt in the Retro_Metro library.
"""


def rgb(h):
    return tuple(int(h[i:i + 2], 16) for i in (0, 2, 4))


# --- A tiny raster canvas -------------------------------------------------

class Canvas:
    def __init__(self, w, h, wrap=False):
        self.w, self.h, self.wrap = w, h, wrap
        self.px = [[None] * w for _ in range(h)]

    def set(self, x, y, c):
        if self.wrap:
            x %= self.w
        if 0 <= x < self.w and 0 <= y < self.h:
            self.px[y][x] = c

    def rect(self, x0, y0, x1, y1, c):
        for y in range(int(y0), int(y1)):
            for x in range(int(x0), int(x1)):
                self.set(x, y, c)

    def fill(self, pixels, c):
        for x, y in pixels:
            self.set(x, y, c)

    def blit(self, src, ox, oy, scale=1):
        for y, row in enumerate(src.px):
            for x, c in enumerate(row):
                if c is not None:
                    self.rect(ox + x * scale, oy + y * scale, ox + (x + 1) * scale, oy + (y + 1) * scale, c)

    def mirrored(self):
        m = Canvas(self.w, self.h)
        m.px = [row[::-1] for row in self.px]
        return m

    def crop(self, x0, y0, x1, y1):
        m = Canvas(x1 - x0, y1 - y0)
        m.px = [row[x0:x1] for row in self.px[y0:y1]]
        return m

    def save(self, path):
        rows = b"".join(b"\0" + b"".join(bytes((*c, 255)) if c else b"\0\0\0\0" for c in row) for row in self.px)

        def chunk(tag, data):
            return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        with open(path, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", self.w, self.h, 8, 6, 0, 0, 0)) +
                    chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def ellipse(cx, cy, rx, ry, deg=0):
    c, s = math.cos(math.radians(deg)), math.sin(math.radians(deg))
    r = int(max(rx, ry)) + 2
    out = set()
    for y in range(int(cy) - r, int(cy) + r + 1):
        for x in range(int(cx) - r, int(cx) + r + 1):
            dx, dy = x - cx, y - cy
            if ((dx * c + dy * s) / rx) ** 2 + ((dy * c - dx * s) / ry) ** 2 <= 1:
                out.add((x, y))
    if min(rx, ry) > 2:     # no single pixel sticking out at the poles
        out -= {(x, y) for x, y in out
                if sum(q in out for q in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1))) < 2}
    return out


def capsule(x0, y0, x1, y1, r0, r1=None):
    r1 = r0 if r1 is None else r1
    out, n = set(), int(math.hypot(x1 - x0, y1 - y0)) + 1
    for i in range(n + 1):
        t = i / n
        out |= ellipse(x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, r0 + (r1 - r0) * t, r0 + (r1 - r0) * t)
    return out


# --- Mochi ----------------------------------------------------------------

INK = rgb("120E1C")
FUR, FUR_SH = rgb("F7F1E1"), rgb("CFC8C6")
BLACK, BLACK_HI = rgb("2B2838"), rgb("48445C")
JADE, JADE_SH, JADE_HI = rgb("1F9E86"), rgb("14705F"), rgb("46C9A8")
CREAM = rgb("FBE9BE")
GOLD, GOLD_SH = rgb("F2B53A"), rgb("B87A1E")
RED, RED_SH = rgb("E0402F"), rgb("99241F")
BLUSH = rgb("F0A79A")

MW, MH, GROUND = 88, 88, 86


def part(cv, shape, color, shade=None, off=(-2, -2), outline=True):
    """Fill a shape with a 1px ink outline; shade its lower right side."""
    if outline:
        for x, y in shape:
            for q in ((x + 1, y), (x - 1, y), (x, y + 1), (x, y - 1)):
                if q not in shape:
                    cv.set(*q, INK)
    for x, y in shape:
        lit = shade is None or (x - off[0], y - off[1]) in shape
        cv.set(x, y, color if lit else shade)


def limb(cv, x0, y0, x1, y1, r0, r1):
    s = capsule(x0, y0, x1, y1, r0, r1)
    part(cv, s, BLACK)
    for x, y in s:   # a rim light keeps black limbs readable on the night sky
        if (x - 1, y - 1) not in s and (x, y - 1) not in s:
            cv.set(x, y, BLACK_HI)


def panda(x=44, y=0, bob=0, squash=0, hands=((-25, -2), (25, -2)), feet=((-9, 0), (9, 0)),
          look=0, lean=0, eyes="open", tail=0, kick=False, mouth="smile", arms_front=(True, True), pad=False):
    """One frame. x: center; y: height above the ground; hands relative to the
    chest, feet relative to the standing position; look: face turned right."""
    cv = Canvas(MW, MH)
    g = GROUND - y
    cx, cy = x + lean * 0.4, g - 20 + bob + squash
    hx, hy = x + lean, g - 44 + bob * 1.4 + squash * 1.8

    # headband tails fly behind the head
    kx, ky = hx - 18, hy - 6
    for k, (length, drop) in enumerate(((15, 2), (12, 8))):
        pts = set()
        for i in range(length):
            wy = math.sin(i * 0.5 - tail * math.tau + k) * 1.6 * i / length
            for w in range(3):
                pts.add((round(kx - i), round(ky + drop * i / length + wy + w)))
        part(cv, pts, RED if k == 0 else RED_SH)

    # legs
    for i, (fx, fy) in enumerate(feet):
        hipx = cx + (-8 if i == 0 else 8)
        limb(cv, hipx, g - 11 + bob / 2 + squash, x + fx, g - 5 + fy, 6, 5)
        if kick and i == 1:
            sole = ellipse(x + fx + 3, g - 8 + fy, 4, 8, 15)
            part(cv, sole, BLACK)
            cv.fill(ellipse(x + fx + 4, g - 7 + fy, 1.6, 2.6), BLUSH)
            for k in (-1, 1):
                cv.rect(x + fx + 4 + k, g - 13 + fy, x + fx + 5 + k, g - 11 + fy, BLUSH)
            continue
        part(cv, ellipse(x + fx + 1.5 + look * 0.4, g - 4 + fy, 7, 4), BLACK, BLACK, outline=True)
        cv.rect(x + fx - 1, g - 7 + fy, x + fx + 3, g - 6 + fy, BLACK_HI)

    def arm(i):
        side = -1 if i == 0 else 1
        ax, ay = hands[i]
        sx, sy = cx + side * 13, cy - 7
        tx, ty = cx + ax, cy + ay
        # elbow bends outward/down
        ex, ey = (sx + tx) / 2 + side * 2, (sy + ty) / 2 + 3
        limb(cv, sx, sy, ex, ey, 5, 5)
        limb(cv, ex, ey, tx, ty, 5, 5)
        part(cv, capsule(sx, sy, ex, ey, 4) & ellipse(sx, sy, 5, 5), JADE, JADE_SH)

    for i in (0, 1):
        if not arms_front[i]:
            arm(i)

    # body: fur, vest, collar, belt
    body = ellipse(cx, cy, 17, 15 - squash * 0.3)
    part(cv, body, JADE, JADE_SH, off=(-4, -3))
    inner = {p for p in body if (p[0] - cx - look * 0.6) ** 2 / 36 + (p[1] - cy + 14) ** 2 / 170 <= 1}
    cv.fill(inner, FUR)
    for px, py in inner:
        if any(q in body and q not in inner for q in ((px - 1, py), (px + 1, py), (px, py + 1))):
            cv.set(px, py, CREAM)
            cv.set(px, py + 1, GOLD_SH)
    belt = {p for p in body if cy + 4 <= p[1] + (p[0] - cx) ** 2 * -0.008 + 2 <= cy + 8}
    part(cv, belt, GOLD, GOLD_SH, off=(0, -2), outline=False)
    bx = cx + 3 + look * 0.5
    part(cv, capsule(bx, cy + 6, bx + 5, cy + 13 + tail % 1, 1.2), GOLD, GOLD_SH)
    part(cv, capsule(bx, cy + 6, bx - 2, cy + 12, 1.2), GOLD, GOLD_SH)
    part(cv, ellipse(bx, cy + 5, 2.6, 2.4), GOLD)

    # head
    for side in (-1, 1):
        ex = hx + side * 15 - look * 0.3
        part(cv, ellipse(ex, hy - 13, 6, 6), BLACK)
        cv.fill(ellipse(ex - 1, hy - 15, 2.5, 2), BLACK_HI)
    head = ellipse(hx, hy, 21, 17)
    part(cv, head, FUR, FUR_SH, off=(-3, -3))
    band = {p for p in head if -11 <= p[1] - hy + (p[0] - hx) ** 2 * 0.006 <= -6}
    cv.fill(band, RED)
    cv.fill({p for p in band if (p[0], p[1] + 1) not in band}, RED_SH)
    part(cv, ellipse(kx, ky, 2.6, 3), RED, RED_SH, off=(-1, -1))

    fx = hx + look
    for side in (-1, 1):
        px, py = fx + side * 8.5, hy + 1
        cv.fill(ellipse(px, py, 4.6, 6, side * 30), BLACK)
        ix, iy = round(px - side * 0.6 + look * 0.15), round(py - 1)
        if eyes == "open":
            cv.rect(ix - 1, iy - 1, ix + 2, iy + 3, (255, 255, 255))
            cv.rect(ix, iy, ix + 2, iy + 3, rgb("4A2A12"))
        elif eyes == "fierce":
            cv.rect(ix - 1, iy, ix + 2, iy + 2, (255, 255, 255))
            cv.rect(ix, iy, ix + 2, iy + 2, rgb("4A2A12"))
            for d in range(-2, 3):
                cv.set(ix + d, iy - 1 + (d * -side) // 2, INK)
        else:
            cv.rect(ix - 2, iy + 1, ix + 2, iy + 2, FUR_SH)
        cv.rect(px + side * 5 - 1, hy + 7, px + side * 5 + 2, hy + 9, BLUSH)
    nx, ny = round(fx + look * 0.2), round(hy + 6)
    cv.rect(nx - 2, ny, nx + 3, ny + 2, INK)
    cv.rect(nx - 1, ny + 2, nx + 2, ny + 3, INK)
    if mouth == "smile":
        for d, dy in ((-4, 4), (-3, 5), (-2, 5), (-1, 5), (0, 4), (1, 5), (2, 5), (3, 5), (4, 4)):
            cv.set(nx + d, ny + dy, INK)
    else:
        cv.fill(ellipse(nx, ny + 6, 3, 2.4), INK)
        cv.rect(nx - 1, ny + 7, nx + 2, ny + 8, RED)

    if pad:
        p = {(a, b) for a in range(round(cx) - 13, round(cx) + 14) for b in range(round(cy) - 1, round(cy) + 10)}
        p -= {(round(cx) + sx * 13, round(cy) + b) for sx in (-1, 1) for b in (-1, 9)}
        part(cv, p, rgb("D8D3DF"), rgb("8F889E"), off=(0, -2))
        a, b = round(cx), round(cy) + 4
        cv.rect(a - 10, b - 1, a - 3, b + 1, INK)
        cv.rect(a - 8, b - 3, a - 5, b + 3, INK)
        cv.rect(a + 3, b, a + 6, b + 3, RED)
        cv.rect(a + 8, b - 2, a + 11, b + 1, JADE)
    for i in (0, 1):
        if arms_front[i]:
            arm(i)
    return cv


def idle_frames(n=16):
    out = []
    for i in range(n):
        t = i / n * math.tau
        b = round(math.sin(t))
        out.append(panda(bob=b, look=2, tail=i / n * 2 % 1,
                         feet=((-13, 0), (12, 0)),
                         hands=((-7 + 2 * math.cos(t), 0 + 2 * math.sin(t)),
                                (25 + 2 * math.cos(t), -9 - 3 * math.sin(t))),
                         eyes="closed" if i in (11, 12) else "open"))
    return out


def run_frames(n=8):
    out = []
    for i in range(n):
        t = i / n * math.tau
        s, c = math.sin(t), math.cos(t)
        out.append(panda(y=round(abs(c) * 3), look=6, lean=4, tail=i / n * 2 % 1,
                         feet=((-2 + 13 * s, -5 * max(0, c)), (2 - 13 * s, -5 * max(0, -c))),
                         hands=((-10 - 12 * s, 1), (12 + 12 * s, 1 - 4 * max(0, s))),
                         arms_front=(True, False), mouth="open"))
    return out


def jump_frames():
    """Crouch, leap, a flying kick, and back into the stance."""
    fists = ((-14, -4), (16, -6))
    kick = dict(kick=True, feet=((-13, -3), (33, -20)), hands=((-24, -10), (12, -8)), look=6, lean=-5, eyes="fierce", mouth="open")
    return [
        panda(squash=3, look=3, hands=fists, feet=((-13, 0), (13, 0)), eyes="fierce"),
        panda(squash=4, look=3, hands=fists, feet=((-14, 0), (14, 0)), eyes="fierce", tail=.2),
        panda(y=6, look=5, hands=((-20, -18), (20, -18)), feet=((-8, 0), (8, 0)), eyes="fierce", tail=.4),
        panda(x=40, y=14, tail=.5, **{**kick, "feet": ((-12, -3), (22, -12))}),
        panda(x=40, y=17, tail=.6, **kick),
        panda(x=40, y=18, tail=.7, **kick),
        panda(x=40, y=17, tail=.8, **kick),
        panda(x=40, y=14, tail=.9, **kick),
        panda(y=7, look=4, hands=((-20, -14), (22, -14)), feet=((-9, 0), (10, 0)), eyes="fierce", tail=.1),
        panda(squash=4, look=3, hands=((-16, 2), (18, 0)), feet=((-15, 0), (15, 0)), tail=.3),
        panda(squash=2, look=2, hands=((-7, 0), (25, -9)), feet=((-13, 0), (12, 0)), tail=.4),
    ]


# --- The forest -----------------------------------------------------------

PW, PH = 960, 240   # 2880x720 on screen: 4.1 MB flattened on the board
BAYER = ((0, 8, 2, 10), (12, 4, 14, 6), (3, 11, 1, 9), (15, 7, 13, 5))


def dither(stops, t, x, y):
    t = max(0, min(0.9999, t)) * (len(stops) - 1)
    i = int(t)
    return stops[i + 1] if t - i > (BAYER[y % 4][x % 4] + .5) / 16 else stops[i]


def ridge(x, base, parts):
    """A skyline that repeats every PW pixels: whole cycles only."""
    return base + sum(a * math.sin(math.tau * f * x / PW + p) for a, f, p in parts)


def sky():
    cv = Canvas(PW, PH, wrap=True)
    stops = [rgb(c) for c in ("081A2A", "0B2434", "0F3342", "15474F", "20605D", "3C7F6C", "79A67C", "D2C48A")]
    for y in range(PH):
        for x in range(PW):
            cv.set(x, y, dither(stops, y / 175, x, y))
    rnd = random.Random(7)
    for _ in range(150):
        cv.set(rnd.randrange(PW), rnd.randrange(105), rnd.choice((rgb("8FC1B5"), rgb("F6E9C0"), rgb("3C7F6C"))))
    mx, my = 330, 108
    for r, c in ((44, "1B5358"), (38, "2C6E68")):
        cv.fill({p for p in ellipse(mx, my, r, r) if (p[0] + p[1]) % 2}, rgb(c))
    cv.fill(ellipse(mx, my, 31, 31), rgb("F8E7B0"))
    cv.fill(ellipse(mx, my, 31, 31) - ellipse(mx - 4, my - 3, 30, 30), rgb("E3C27F"))
    for a, b, r in ((-10, -8, 6), (9, 4, 8), (-6, 13, 4), (13, -14, 3)):
        cv.fill(ellipse(mx + a, my + b, r, r * .8), rgb("EBD294"))
    for col, lit, base, parts in (
            ("2B6B69", "3F8579", 142, ((13, 3, 0), (7, 7, 1), (3, 17, 2))),
            ("1C5258", "2B6B69", 160, ((11, 4, 2), (6, 9, 0), (2, 23, 1)))):
        for x in range(PW):
            top = round(ridge(x, base, parts))
            for y in range(top, PH):
                cv.set(x, y, dither([rgb(col), rgb(lit), rgb("79A67C")], (y - top) / 70, x, y))
    return cv


def leaf(cv, x, y, side, length, c, droop=.5):
    for i in range(length):
        w = 2 if length * .2 < i < length * .65 else 1
        for k in range(w):
            cv.set(x + side * i, round(y + i * droop + k), c)


def stalk(cv, x, w, top, bottom, cols, rnd, leaves):
    dark, mid, lit = cols
    y, seg = bottom, rnd.randrange(16, 24)
    while y > top:
        for yy in range(max(top, y - seg), y):
            for i in range(w):
                cv.set(x + i, yy, lit if i == 1 and w > 2 else dark if i >= w - max(1, w // 3) else mid)
        if y - seg < top:
            break
        for i in range(-1, w + 1):
            cv.set(x + i, y - seg, lit)
            cv.set(x + i, y - seg + 1, dark)
        if rnd.random() < leaves:
            side = rnd.choice((-1, 1))
            ox = x + (w if side > 0 else -1)
            for k in range(3):
                leaf(cv, ox, y - seg - k * 2, side, rnd.randrange(7, 14), rnd.choice((mid, lit)), .2 + k * .3)
        y -= seg


def lantern(cv, x, y):
    cv.rect(x, y - 8, x + 1, y - 4, INK)
    part(cv, ellipse(x, y + 2, 7, 6), RED, RED_SH)
    cv.fill(ellipse(x, y + 2, 3, 5), rgb("FF8A4A"))
    cv.fill(ellipse(x, y + 2, 1, 3), rgb("FFE08A"))
    cv.rect(x - 3, y - 5, x + 4, y - 3, GOLD)
    cv.rect(x - 3, y + 8, x + 4, y + 10, GOLD)
    cv.rect(x, y + 10, x + 1, y + 15, GOLD_SH)


def hut(cv, cx, ground, half, wall):
    """A small training hut: thatched roof, round window, lit from inside."""
    top = ground - wall
    cv.rect(cx - half, top, cx + half, ground, rgb("6B3A2A"))
    for x in range(cx - half, cx + half, 8):
        cv.rect(x, top, x + 1, ground, rgb("4A251F"))
    cv.rect(cx - half, ground - 4, cx + half, ground, rgb("3A1D1C"))
    for wx in (cx - half // 2, cx + half // 2):
        part(cv, ellipse(wx, top + wall // 2, 10, 10), rgb("FFD979"), rgb("F2A83F"), off=(-2, -2))
        cv.rect(wx - 10, top + wall // 2, wx + 11, top + wall // 2 + 1, rgb("4A251F"))
        cv.rect(wx, top + wall // 2 - 10, wx + 1, top + wall // 2 + 11, rgb("4A251F"))
    cv.rect(cx - 9, ground - 27, cx + 10, ground, INK)
    cv.rect(cx - 8, ground - 26, cx + 9, ground, rgb("F2A83F"))
    cv.rect(cx, ground - 26, cx + 1, ground, rgb("8A4A28"))
    cv.rect(cx - 8, ground - 14, cx + 9, ground - 13, rgb("8A4A28"))
    height = 26
    for i in range(height):       # thatch, stepped
        w = half + 14 - (height - i) * (half + 4) // height
        c = (rgb("C79A4B"), rgb("A87A36"), rgb("8A5F2A"))[i % 3]
        for x in range(cx - w, cx + w):
            cv.set(x, top - height + 4 + i, rgb("6D4820") if (x * 7 + i * 5) % 11 == 0 else c)
    cv.rect(cx - half - 14, top + 4, cx + half + 14, top + 6, INK)
    lantern(cv, cx - half - 6, top + 15)
    lantern(cv, cx + half + 6, top + 15)


def dummy(cv, x, ground):
    """A wooden training post."""
    part(cv, {(a, b) for a in range(x - 4, x + 5) for b in range(ground - 40, ground)}, rgb("9A6536"), rgb("6D4424"), off=(-3, 0))
    for y, l in ((ground - 34, 11), (ground - 27, -11), (ground - 18, 11)):
        part(cv, {(x + (4 if l > 0 else -4) + (k if l > 0 else -k), b) for k in range(abs(l)) for b in range(y, y + 3)}, rgb("B87F48"))
    cv.rect(x - 4, ground - 24, x + 5, ground - 21, RED)


def grove():
    cv = Canvas(PW, PH, wrap=True)
    rnd = random.Random(21)
    far = (rgb("12424A"), rgb("17525A"), rgb("22676A"))
    near = (rgb("134B40"), rgb("1F6E4F"), rgb("3B9860"))
    clear = [(262, 398), (560, 760)]     # the moon and the hut stay in view
    for cols, n, w, leaves in ((far, 62, 3, .45), (near, 34, 5, .5)):
        for i in range(n):
            x = round((i + rnd.random() * .8) * PW / n)
            if any(a < x < b for a, b in clear):
                continue
            stalk(cv, x, w, rnd.randrange(0, 45), 205, cols, rnd, leaves)
    for x in range(PW):                  # undergrowth
        for y in range(round(ridge(x, 184, ((4, 11, 0), (3, 29, 1), (2, 67, 2)))), 206):
            cv.set(x, y, dither([rgb("1F6E4F"), rgb("134B40"), rgb("0D3533")], (y - 180) / 24, x, y))
    hut(cv, 660, 203, 52, 40)
    return cv


def path():
    cv = Canvas(PW, PH, wrap=True)
    rnd = random.Random(5)
    for x in range(PW):
        for y in range(200, PH):
            cv.set(x, y, dither([rgb("56704E"), rgb("3F5A48"), rgb("2B4340"), rgb("1B2E33")], (y - 200) / 34, x, y))
    for row, y in enumerate((205, 213, 222)):      # flagstones
        h, x = 6 + row, row * 13
        n = 32 - row * 4
        for i in range(n):
            x0 = round(i * PW / n) + row * 9
            x1 = round((i + 1) * PW / n) + row * 9 - 2
            c, hi = rnd.choice((("8D9A7C", "B0BA94"), ("7F8E76", "A2AE8B"), ("98A181", "BCC49B")))
            cv.rect(x0 + 1, y, x1 - 1, y + h, rgb(c))
            cv.rect(x0, y + 1, x1, y + h - 1, rgb(c))
            cv.rect(x0 + 1, y, x1 - 1, y + 1, rgb(hi))
            cv.rect(x0 + 1, y + h - 1, x1 - 1, y + h, rgb("4C5F50"))
    for _ in range(170):                           # grass along the edge
        x, h = rnd.randrange(PW), rnd.randrange(3, 8)
        for k in range(h):
            cv.set(x + (k // 3) * rnd.choice((-1, 1)), 203 - k, rnd.choice((rgb("3B9860"), rgb("1F6E4F"))))
    for x in (120, 480, 860):                      # lantern posts
        cv.rect(x - 2, 128, x + 2, 206, rgb("4A251F"))
        cv.rect(x - 2, 128, x - 1, 206, rgb("8A4A28"))
        cv.rect(x - 14, 126, x + 15, 130, rgb("6B3A2A"))
        cv.rect(x - 14, 126, x + 15, 127, rgb("A9663A"))
        lantern(cv, x - 11, 138)
        lantern(cv, x + 11, 138)
    for x in (200, 790):
        dummy(cv, x, 205)
    lit = (rgb("1F6E4F"), rgb("3BA45F"), rgb("8ED66F"))
    for x in (28, 40, 420, 545, 920):
        stalk(cv, x, 7, 0, 207, lit, rnd, .6)
    return cv


# --- Lettering and pictures -----------------------------------------------

def magick(*args):
    subprocess.run(["magick", *map(str, args)], check=True)


def plaque(text, out, tmp, font, box):
    """A carved wooden sign, at most box pixels."""
    w, h = box
    t = os.path.join(tmp, "text.png")
    magick("-background", "none", "-fill", "#FFF0C4", "-stroke", "#FFF0C4", "-strokewidth", 3, "-font", font,
           "-pointsize", 150, f"label:{text}", "-trim", "+repage", "-resize", f"{w - 52}x{h - 40}", t)
    tw, th = map(int, subprocess.check_output(["magick", "identify", "-format", "%w %h", t], text=True).split())
    pw, ph = tw + 48, th + 36
    magick("-size", f"{pw}x{ph}", "xc:none",
           "-fill", "#120E1C", "-draw", f"roundrectangle 0,0 {pw - 1},{ph - 1} 12,12",
           "-fill", "#F2B53A", "-draw", f"roundrectangle 3,3 {pw - 4},{ph - 4} 10,10",
           "-fill", "#7E2219", "-draw", f"roundrectangle 6,6 {pw - 7},{ph - 7} 8,8",
           "-fill", "#A83226", "-draw", f"roundrectangle 6,6 {pw - 7},{ph // 2} 8,8",
           "(", t, "-fill", "#3A0F10", "-colorize", 100, ")", "-gravity", "center", "-geometry", "+2+3", "-composite",
           t, "-gravity", "center", "-geometry", "+0+0", "-composite", "-strip", f"PNG32:{out}")


def splash(theme, tmp, font, idle):
    """The idle stance in front of the moon: a base and small patches."""
    bg = Canvas(800, 600)
    bg.rect(0, 0, 800, 600, (0, 0, 0))
    small = Canvas(266, 200)
    small.fill(ellipse(133, 125, 62, 62), rgb("F8E7B0"))
    small.fill(ellipse(133, 125, 62, 62) - ellipse(127, 121, 61, 61), rgb("E3C27F"))
    for a, b, r in ((-34, -24, 9), (36, 8, 11), (-38, 20, 7), (26, -36, 6)):
        small.fill(ellipse(133 + a, 125 + b, r, r * .8), rgb("EBD294"))
    rnd = random.Random(3)
    lit = (rgb("1F6E4F"), rgb("3BA45F"), rgb("8ED66F"))
    for x in (38, 54, 208, 226):
        stalk(small, x, 6, 72, 190, lit, rnd, .8)
    small.fill(ellipse(133, 188, 105, 9), rgb("134B40"))
    small.fill(ellipse(133, 186, 100, 7), rgb("1F6E4F"))
    bg.blit(small, 1, 0, 3)
    ox, oy = 400 - MW * 3 // 2, 566 - GROUND * 3

    frames = idle[::2]
    diff = [(x, y) for f in frames for y in range(MH) for x in range(MW) if f.px[y][x] != frames[0].px[y][x]]
    x0, x1 = min(p[0] for p in diff), max(p[0] for p in diff) + 1
    y0, y1 = min(p[1] for p in diff), max(p[1] for p in diff) + 1
    px, py = ox + x0 * 3, oy + y0 * 3
    for i, f in enumerate(frames):
        full = bg.crop(ox, oy, ox + MW * 3, oy + MH * 3)
        full.blit(f, 0, 0, 3)
        full.crop(x0 * 3, y0 * 3, x1 * 3, y1 * 3).save(f"{theme}/splash/patch_{i}.png")
    bg.blit(frames[0], ox, oy, 3)
    raw, title = os.path.join(tmp, "base.png"), os.path.join(tmp, "title.png")
    bg.save(raw)
    plaque("Retro Metro", title, tmp, font, (600, 130))
    magick(raw, title, "-gravity", "north", "-geometry", "+0+30", "-composite", "-strip", f"PNG32:{theme}/splash/base.png")
    return px, py


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("themes", help="folder to write the theme's folder into")
    ap.add_argument("--font", default=FONT)
    a = ap.parse_args()
    # Before touching an existing theme: a missing tool must not leave it half built.
    if not shutil.which("magick"):
        ap.error("ImageMagick 7 (magick) is required: brew install imagemagick")
    if not os.path.isfile(a.font):
        ap.error(f"no font file at {a.font}: name one with --font")
    theme = os.path.join(a.themes, NAME)
    for d in ("mascot", "splash", "panorama"):     # no stale frames
        shutil.rmtree(os.path.join(theme, d), ignore_errors=True)
        os.makedirs(os.path.join(theme, d))

    idle, run = idle_frames(), run_frames()
    anims = {"idle": idle, "run": run, "run_left": [f.mirrored() for f in run], "jump": jump_frames()}
    for name, frames in anims.items():
        for i, f in enumerate(frames):
            f.save(f"{theme}/mascot/{name}_{i}.png")

    layers = [sky(), grove(), path()]
    for i, l in enumerate(layers):
        l.save(f"{theme}/panorama/layer{i}.png")

    sit = panda(bob=4, feet=((-22, 0), (22, 0)), hands=((-19, 5), (19, 5)), pad=True)
    console = Canvas(MW * 3, 74 * 3)
    console.blit(sit.crop(0, 14, MW, MH), 0, 0, 3)
    console.save(f"{theme}/console.png")

    with tempfile.TemporaryDirectory() as tmp:
        flat = Canvas(PW, PH)
        for l in layers:
            flat.blit(l, 0, 0)
        flat.save(f"{tmp}/flat.png")
        magick(f"{tmp}/flat.png", "-crop", "427x240+440+0", "+repage", "-sample", "1281x720!", "-crop", "1280x720+0+0",
               "+repage", "-interlace", "none", "-strip", "-quality", 88, f"{theme}/background.jpg")
        plaque("Retro Metro", f"{theme}/brand.png", tmp, a.font, (340, 76))
        for system, label in LABELS.items():
            os.makedirs(f"{theme}/{system}", exist_ok=True)
            plaque(label, f"{theme}/{system}/logo.png", tmp, a.font, (380, 130))
        px, py = splash(theme, tmp, a.font, idle)
    with open(f"{theme}/theme.xml", "w") as f:
        f.write(THEME_XML.format(px=px, py=py))
    with open(f"{theme}/LICENSE.txt", "w") as f:
        f.write(LICENSE)
    print(f"wrote {theme}")


if __name__ == "__main__":
    main()

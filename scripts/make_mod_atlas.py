#!/usr/bin/env python3
"""Draw mod/notice.png and mod/atlas.png: the button symbols of the CONTROLS page, the
GitHub mark and the padlocks, 8 x 4 cells of 64 pixels. White on transparent, tinted in game.

    python3 -I scripts/make_mod_atlas.py

The GitHub mark is the "mark-github" path of GitHub's Octicons (MIT).
"""
import math, os, re
from PIL import Image, ImageChops, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
S = 8                         # supersampling
C = 64 * S
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
MARK = ("M8 0C3.58 0 0 3.58 0 8c0 3.54 2.29 6.53 5.47 7.59.4.07.55-.17.55-.38 0-.19-.01-.82-.01-1.49-2.01.37-2.53-.49-2.69-.94"
        "-.09-.23-.48-.94-.82-1.13-.28-.15-.68-.52-.01-.53.63-.01 1.08.58 1.23.82.72 1.21 1.87.87 2.33.66.07-.52.28-.87.51-1.07"
        "-1.78-.2-3.64-.89-3.64-3.95 0-.87.31-1.59.82-2.15-.08-.2-.36-1.02.08-2.12 0 0 .67-.21 2.2.82.64-.18 1.32-.27 2-.27"
        ".68 0 1.36.09 2 .27 1.53-1.04 2.2-.82 2.2-.82.44 1.1.16 1.92.08 2.12.51.56.82 1.27.82 2.15 0 3.07-1.87 3.75-3.65 3.95"
        ".29.25.54.73.54 1.48 0 1.07-.01 1.93-.01 2.2 0 .21.15.46.55.38A8.013 8.013 0 0016 8c0-4.42-3.58-8-8-8z")


def cell():
    im = Image.new("L", (C, C), 0)
    return im, ImageDraw.Draw(im)


def px(*v): return [x * S for x in v]


def ring(d): d.ellipse(px(3, 3, 61, 61), outline=255, width=4 * S)


def text(d, s, size):
    d.text((C / 2, C / 2), s, fill=255, font=ImageFont.truetype(FONT, size * S), anchor="mm")


def face(kind):
    im, d = cell(); ring(d); w = 5 * S
    if kind == "x":
        d.line(px(21, 21, 43, 43), fill=255, width=w); d.line(px(43, 21, 21, 43), fill=255, width=w)
    if kind == "o": d.ellipse(px(18, 18, 46, 46), outline=255, width=w)
    if kind == "s": d.rectangle(px(20, 20, 44, 44), outline=255, width=w)
    if kind == "t": d.line(px(32, 16, 47, 42, 17, 42, 32, 16, 47, 42), fill=255, width=w, joint="curve")
    return im


def pill(s, size, top=16):
    im, d = cell()
    d.rounded_rectangle(px(2, top, 62, 64 - top), radius=10 * S, outline=255, width=4 * S)
    text(d, s, size)
    return im


def stick():
    im, d = cell(); ring(d)
    d.ellipse(px(20, 20, 44, 44), fill=255)
    for a in range(4):
        x, y = 32 + 20 * math.cos(a * math.pi / 2), 32 + 20 * math.sin(a * math.pi / 2)
        d.ellipse(px(x - 2, y - 2, x + 2, y + 2), fill=255)
    return im


def dpad(on):
    im, d = cell()
    arms = {"u": (23, 4, 41, 23), "d": (23, 41, 41, 60), "l": (4, 23, 23, 41), "r": (41, 23, 60, 41)}
    for k, r in arms.items():
        if k in on: d.rounded_rectangle(px(*r), radius=4 * S, fill=255)
        else: d.rounded_rectangle(px(*r), radius=4 * S, outline=150, width=3 * S)
    return im


def pad():
    im, d = cell()
    d.rounded_rectangle(px(10, 17, 54, 41), radius=11 * S, fill=255)
    for x in (4, 40): d.ellipse(px(x, 22, x + 20, 52), fill=255)
    d.polygon(px(16, 36, 48, 36, 41, 43, 23, 43), fill=255)
    d.rectangle(px(17, 24, 21, 36), fill=0); d.rectangle(px(13, 28, 25, 32), fill=0)
    for x, y in ((45, 25), (45, 35), (40, 30), (50, 30)): d.ellipse(px(x - 2.4, y - 2.4, x + 2.4, y + 2.4), fill=0)
    return im


def github():
    toks = re.findall(r"[MCcAzaS]|-?(?:\d+\.\d+|\.\d+|\d+)", MARK)
    pts, i, cur, cmd = [], 0, (0, 0), None
    while i < len(toks):
        if toks[i].isalpha(): cmd = toks[i]; i += 1
        if cmd == "z": break
        if cmd == "M":
            cur = (float(toks[i]), float(toks[i + 1])); i += 2; pts.append(cur); cmd = "C"
        elif cmd == "A":              # the one arc: a piece of the outer circle, "0 0016 8" = flags 0,0 then 16 8
            a0 = math.atan2(cur[1] - 8, cur[0] - 8)
            for k in range(1, 33):
                a = a0 * (1 - k / 32)
                pts.append((8 + 8 * math.cos(a), 8 + 8 * math.sin(a)))
            cur = (16.0, 8.0)
            while toks[i] != "c": i += 1
        else:
            v = [float(t) for t in toks[i:i + 6]]; i += 6
            o = cur if cmd == "c" else (0, 0)
            p = [cur] + [(v[k] + o[0], v[k + 1] + o[1]) for k in (0, 2, 4)]
            for k in range(1, 17):
                t = k / 16; u = 1 - t
                pts.append(tuple(u**3 * p[0][n] + 3 * u * u * t * p[1][n] + 3 * u * t * t * p[2][n] + t**3 * p[3][n] for n in (0, 1)))
            cur = p[3]
    im, d = cell()
    k = 60 / 16
    d.polygon([((x * k + 2) * S, (y * k + 2) * S) for x, y in pts], fill=255)
    return im


def unlock():
    im, d = cell()
    d.arc(px(30, 5, 56, 35), 180, 360, fill=255, width=6 * S)          # open shackle
    d.rectangle(px(30, 19, 36, 32), fill=255); d.rectangle(px(50, 19, 56, 26), fill=255)
    d.rounded_rectangle(px(8, 30, 42, 58), radius=4 * S, fill=255)
    d.ellipse(px(21, 38, 29, 46), fill=0); d.rectangle(px(23, 43, 27, 52), fill=0)
    return im


def lock():
    im, d = cell()
    d.arc(px(19, 5, 45, 35), 180, 360, fill=255, width=6 * S)
    d.rectangle(px(19, 19, 25, 32), fill=255); d.rectangle(px(39, 19, 45, 32), fill=255)
    d.rounded_rectangle(px(15, 30, 49, 58), radius=4 * S, fill=255)
    d.ellipse(px(28, 38, 36, 46), fill=0); d.rectangle(px(30, 43, 34, 52), fill=0)
    return im


cells = [face("x"), face("o"), face("s"), face("t"), pill("L", 26), pill("R", 26), stick(), pill("SELECT", 11, 20),
         dpad("lr"), dpad("u"), dpad("d"), pill("START", 13, 20), dpad("udlr"), github(), pad(), unlock(), lock()]
out = Image.new("L", (512, 256), 0)
for i, im in enumerate(cells):
    out.paste(im.resize((64, 64), Image.LANCZOS), (64 * (i % 8), 64 * (i // 8)))
rgba = Image.new("RGBA", out.size, (255, 255, 255, 0)); rgba.putalpha(out)
rgba.save(os.path.join(ROOT, "mod/atlas.png"), optimize=True)
print("wrote mod/atlas.png")

# mod/notice.png: the LOADING screen of the very first start, 1:1 pixels
im = Image.new("L", (1024, 256), 0)
d = ImageDraw.Draw(im)
for y, size, s in ((34, 40, "First start"), (104, 24, "Preparing the graphics. This can take about 3 minutes,"),
                   (138, 24, "and the bar may stop for a while."), (196, 24, "The next starts will be much faster.")):
    d.text((512, y), s, fill=255, font=ImageFont.truetype(FONT, size), anchor="mm")
rgba = Image.new("RGBA", im.size, (255, 255, 255, 0)); rgba.putalpha(im)
rgba.save(os.path.join(ROOT, "mod/notice.png"), optimize=True)
print("wrote mod/notice.png")

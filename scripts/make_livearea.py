#!/usr/bin/env python3
"""Make the VPK's sce_sys artwork from the APK's own art.

    python3 -I scripts/make_livearea.py

icon0.png from res/drawable-xxxhdpi-v4/app_icon.png; bg.png and
startup.png cut from Unity's splash (assets/bin/Data/splash.png).
All three are written as 8-bit palette PNGs, the only kind the Vita's
installer accepts (see check_sce_sys.py).
"""

import os
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
APK = os.path.join(ROOT, "apk")
OUT = os.path.join(ROOT, "sce_sys")


def cover(im, w, h):
    """Scale to cover w x h, then centre-crop."""
    s = max(w / im.width, h / im.height)
    im = im.resize((round(im.width * s), round(im.height * s)), Image.LANCZOS)
    x, y = (im.width - w) // 2, (im.height - h) // 2
    return im.crop((x, y, x + w, y + h))


def save_palette(im, path):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    im.convert("RGB").quantize(colors=256, method=Image.MEDIANCUT,
                               dither=Image.FLOYDSTEINBERG).save(path, optimize=True)
    print("wrote", os.path.relpath(path, ROOT))


icon = Image.open(os.path.join(APK, "res/drawable-xxxhdpi-v4/app_icon.png")).convert("RGBA")
bg = Image.new("RGBA", icon.size, (0, 0, 0, 255))
bg.alpha_composite(icon)
save_palette(bg.resize((128, 128), Image.LANCZOS), os.path.join(OUT, "icon0.png"))

splash = Image.open(os.path.join(APK, "assets/bin/Data/splash.png")).convert("RGB")
save_palette(cover(splash, 840, 500), os.path.join(OUT, "livearea/contents/bg.png"))
save_palette(cover(splash, 280, 158), os.path.join(OUT, "livearea/contents/startup.png"))

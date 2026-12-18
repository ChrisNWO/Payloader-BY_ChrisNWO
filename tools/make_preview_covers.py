#!/usr/bin/env python3
"""Sample covers for `make preview` (Payloader BY_ChrisNWO)."""
import os, sys
from PIL import Image, ImageDraw, ImageFont

root = sys.argv[1] if len(sys.argv) > 1 else "preview_fs"
d = os.path.join(root, "data/payloader/payloads")
os.makedirs(d, exist_ok=True)
F = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"


def cover(name, size, top, bottom, label, sub):
    w, h = size
    im = Image.new("RGB", size)
    dr = ImageDraw.Draw(im)
    for y in range(h):
        t = y / (h - 1)
        dr.line([(0, y), (w, y)], fill=tuple(int(top[i] + (bottom[i] - top[i]) * t) for i in range(3)))
    for k in range(0, w + h, 46):
        dr.line([(k, 0), (k - h, h)], fill=(255, 255, 255, 18), width=2)
    f1 = ImageFont.truetype(F, h // 4)
    f2 = ImageFont.truetype(F, h // 12)
    bb = dr.textbbox((0, 0), label, font=f1)
    dr.text(((w - bb[2]) // 2, h // 2 - bb[3] + 10), label, font=f1, fill=(245, 230, 190))
    bb = dr.textbbox((0, 0), sub, font=f2)
    dr.text(((w - bb[2]) // 2, h // 2 + 30), sub, font=f2, fill=(210, 190, 140))
    im.save(os.path.join(d, name), quality=88)


cover("ftpsrv.png", (960, 540), (24, 36, 54), (8, 10, 16), "FTP", "port 2121")
cover("cheat-menu.jpg", (600, 800), (60, 20, 10), (10, 6, 4), "CHEATS", "menu")

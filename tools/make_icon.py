#!/usr/bin/env python3
"""Draw the black & gold Payloader BY_ChrisNWO icon (icon0.png, 512x512)."""
import math, sys
from PIL import Image, ImageDraw, ImageFilter, ImageFont

S = 512
SS = 4  # supersample
W = S * SS
out = sys.argv[1] if len(sys.argv) > 1 else "icon0.png"

img = Image.new("RGB", (W, W), (0, 0, 0))
px = img.load()
# radial dark background with a warm center
bg = Image.new("L", (S, S))
bp = bg.load()
for y in range(S):
    for x in range(S):
        d = math.hypot(x - S * 0.5, y - S * 0.42) / (S * 0.75)
        bp[x, y] = int(max(0, 1 - d) ** 1.6 * 255)
bg = bg.resize((W, W), Image.BICUBIC)
base = Image.merge("RGB", [bg.point(lambda v: int(v * 0.16)), bg.point(lambda v: int(v * 0.12)), bg.point(lambda v: int(v * 0.05))])
img = base

def gold_fill(size):
    """vertical gold gradient"""
    g = Image.new("RGB", (size, size))
    d = ImageDraw.Draw(g)
    stops = [(0, (255, 236, 160)), (0.35, (226, 182, 72)), (0.55, (170, 124, 34)), (0.75, (232, 192, 90)), (1, (130, 92, 24))]
    for y in range(size):
        t = y / (size - 1)
        for i in range(len(stops) - 1):
            a, b = stops[i], stops[i + 1]
            if a[0] <= t <= b[0]:
                k = (t - a[0]) / (b[0] - a[0])
                c = tuple(int(a[1][j] + (b[1][j] - a[1][j]) * k) for j in range(3))
                break
        d.line([(0, y), (size, y)], fill=c)
    return g

gold = gold_fill(W)
mask = Image.new("L", (W, W), 0)
m = ImageDraw.Draw(mask)

def R(v): return int(v * SS)

# double frame
m.rounded_rectangle([R(22), R(22), R(490), R(490)], radius=R(54), outline=255, width=R(10))
m.rounded_rectangle([R(42), R(42), R(470), R(470)], radius=R(40), outline=255, width=R(3))
# corner diamonds
for cx, cy in [(42, 42), (470, 42), (42, 470), (470, 470)]:
    r = 11
    m.polygon([(R(cx), R(cy - r)), (R(cx + r), R(cy)), (R(cx), R(cy + r)), (R(cx - r), R(cy))], fill=255)

# emblem: hexagon with a "launch" chevron/arrow
cx, cy, r = 256, 205, 118
hexpts = [(R(cx + r * math.cos(math.radians(a))), R(cy + r * math.sin(math.radians(a)))) for a in range(-90, 270, 60)]
m.polygon(hexpts, outline=255, width=R(9))
r2 = 96
hex2 = [(R(cx + r2 * math.cos(math.radians(a))), R(cy + r2 * math.sin(math.radians(a)))) for a in range(-90, 270, 60)]
m.polygon(hex2, outline=255, width=R(3))
# play/launch triangle + up arrow stem
m.polygon([(R(222), R(150)), (R(222), R(260)), (R(312), R(205))], fill=255)
m.rectangle([R(190), R(150), R(204), R(260)], fill=255)

# text
font = ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", R(50))
t = "PAYLOADER"
bb = m.textbbox((0, 0), t, font=font)
tw = bb[2] - bb[0]
# letter-spaced
spacing = R(3)
x = (W - (tw + spacing * (len(t) - 1))) // 2
for ch in t:
    m.text((x, R(340)), ch, font=font, fill=255)
    cb = m.textbbox((0, 0), ch, font=font)
    x += cb[2] - cb[0] + spacing
# author line
m.rectangle([R(150), R(408), R(362), R(410)], fill=255)
font2 = ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", R(30))
a = "BY_ChrisNWO"
bb = m.textbbox((0, 0), a, font=font2)
m.text(((W - (bb[2] - bb[0])) // 2 - bb[0], R(420)), a, font=font2, fill=255)

# glow
glow = mask.filter(ImageFilter.GaussianBlur(R(10)))
glow_col = Image.new("RGB", (W, W), (212, 160, 40))
img = Image.composite(glow_col, img, glow.point(lambda v: int(v * 0.35)))
img = Image.composite(gold, img, mask)
img = img.resize((S, S), Image.LANCZOS)
img.save(out)
print("saved", out)

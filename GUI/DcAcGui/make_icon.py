"""Render the DC-AC GUI icon (app.ico). Run: python make_icon.py app.ico preview.png
Render the DC-AC GUI icon at each ICO size (drawn per size, 8x supersampled)."""
import math
import sys
from PIL import Image, ImageDraw, ImageFilter

OUT_ICO = sys.argv[1]
OUT_PNG = sys.argv[2]
SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]

NAVY = (13, 34, 58)
TEAL = (31, 163, 122)
AMBER = (245, 181, 61)
WHITE = (255, 255, 255)


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def render(size):
    ss = 8
    S = size * ss
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))

    # Diagonal gradient tile.
    grad = Image.new("RGBA", (S, S))
    gp = grad.load()
    for y in range(S):
        for x in range(S):
            t = (x * 0.35 + y * 0.65) / S
            gp[x, y] = lerp(TEAL, NAVY, min(1, max(0, t))) + (255,)
    mask = Image.new("L", (S, S), 0)
    pad = 0 if size <= 24 else S * 0.04
    r = S * (0.20 if size > 24 else 0.16)
    ImageDraw.Draw(mask).rounded_rectangle([pad, pad, S - pad - 1, S - pad - 1], radius=r, fill=255)
    img.paste(grad, (0, 0), mask)

    # Soft top highlight for depth (large sizes only).
    if size >= 48:
        hl = Image.new("RGBA", (S, S), (0, 0, 0, 0))
        ImageDraw.Draw(hl).ellipse([-S * 0.3, -S * 0.75, S * 1.3, S * 0.42], fill=(255, 255, 255, 34))
        hl_masked = Image.new("RGBA", (S, S), (0, 0, 0, 0))
        hl_masked.paste(hl, (0, 0), mask)
        img = Image.alpha_composite(img, hl_masked)

    d = ImageDraw.Draw(img)
    cx0, cx1 = S * 0.17, S * 0.83
    cy = S * 0.52
    amp = S * (0.20 if size > 24 else 0.24)

    # Zero axis (faint), large sizes only.
    if size >= 32:
        ov = Image.new("RGBA", (S, S), (0, 0, 0, 0))
        ImageDraw.Draw(ov).line([(cx0, cy), (cx1, cy)], fill=(255, 255, 255, 80), width=max(ss, int(S * 0.012)))
        img = Image.alpha_composite(img, ov)
        d = ImageDraw.Draw(img)

    # Amber sine (one full period) behind the square wave.
    if size >= 24:
        w = max(int(1.6 * ss), int(S * 0.045))
        pts = []
        for i in range(121):
            t = i / 120
            pts.append((cx0 + (cx1 - cx0) * t, cy - amp * 0.92 * math.sin(2 * math.pi * t)))
        d.line(pts, fill=AMBER + (255,), width=w, joint="curve")
        for p in (pts[0], pts[-1]):
            d.ellipse([p[0] - w / 2, p[1] - w / 2, p[0] + w / 2, p[1] + w / 2], fill=AMBER + (255,))

    # White asymmetric AC square wave: +V for Ton (60 %), -V for Toff.
    w = max(int(2.0 * ss), int(S * (0.07 if size > 24 else 0.10)))
    ton = cx0 + (cx1 - cx0) * 0.58
    sq = [(cx0, cy), (cx0, cy - amp), (ton, cy - amp), (ton, cy + amp), (cx1, cy + amp), (cx1, cy)]
    d.line(sq, fill=WHITE + (255,), width=w, joint="curve")
    for p in (sq[0], sq[-1]):
        d.ellipse([p[0] - w / 2, p[1] - w / 2, p[0] + w / 2, p[1] + w / 2], fill=WHITE + (255,))

    # Small lightning bolt badge, top right (large sizes only).
    if size >= 48:
        bx, by, bs = S * 0.70, S * 0.14, S * 0.15
        bolt = [(bx + bs * 0.55, by), (bx + bs * 0.10, by + bs * 0.58), (bx + bs * 0.45, by + bs * 0.58),
                (bx + bs * 0.30, by + bs * 1.10), (bx + bs * 0.85, by + bs * 0.42), (bx + bs * 0.50, by + bs * 0.42),
                (bx + bs * 0.70, by)]
        d.polygon(bolt, fill=AMBER + (255,))

    return img.resize((size, size), Image.LANCZOS)


imgs = [render(s) for s in SIZES]
imgs[-1].save(OUT_ICO, format="ICO", sizes=[(s, s) for s in SIZES], append_images=imgs[:-1])

# Preview sheet on light and dark backgrounds.
sheet = Image.new("RGBA", (sum(SIZES) + 12 * len(SIZES) + 12, 2 * (256 + 24)), (255, 255, 255, 255))
ImageDraw.Draw(sheet).rectangle([0, 280, sheet.width, sheet.height], fill=(32, 32, 32, 255))
x = 12
for s, im in zip(SIZES, imgs):
    sheet.alpha_composite(im, (x, 12 + 256 - s))
    sheet.alpha_composite(im, (x, 292 + 256 - s))
    x += s + 12
sheet.save(OUT_PNG)
print("ok", OUT_ICO)

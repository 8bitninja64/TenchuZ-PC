"""Draws the Android app icon (issue #13): an original brush-stroke "Z" over a moonlit night.

  python tools/make_android_icon.py [preview.png]

Writes the adaptive icon's layers into android/app/src/main/res (mipmap-*/ic_launcher_foreground.png,
ic_launcher_background.png and a 512 px preview when a path is given). Drawn from scratch with Pillow;
no game artwork is used. Deterministic: the brush texture comes from a fixed random seed.
"""
import math
import random
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parents[1]
RES = ROOT / "android/app/src/main/res"
SIZE = 1024  # drawn large, scaled down per density
DENSITIES = {"mdpi": 108, "hdpi": 162, "xhdpi": 216, "xxhdpi": 324, "xxxhdpi": 432}


def background() -> Image.Image:
    """Night sky: deep blue fading to black, a pale moon behind the letter."""
    img = Image.new("RGB", (SIZE, SIZE))
    px = img.load()
    for y in range(SIZE):
        for x in range(SIZE):
            d = math.hypot(x - SIZE * 0.5, y - SIZE * 0.42) / (SIZE * 0.75)
            t = min(1.0, d)
            px[x, y] = (int(28 * (1 - t) + 6 * t), int(26 * (1 - t) + 6 * t), int(64 * (1 - t) + 14 * t))
    moon = Image.new("L", (SIZE, SIZE), 0)
    ImageDraw.Draw(moon).ellipse((SIZE * 0.24, SIZE * 0.16, SIZE * 0.76, SIZE * 0.68), fill=255)
    glow = moon.filter(ImageFilter.GaussianBlur(SIZE * 0.05))
    img = Image.composite(Image.new("RGB", img.size, (70, 66, 120)), img, glow.point(lambda v: v * 0.45))
    img = Image.composite(Image.new("RGB", img.size, (214, 210, 232)), img, moon.point(lambda v: v * 0.42))
    return img


def brush_stroke(draw: ImageDraw.ImageDraw, rng: random.Random, start, end, width0, width1):
    """A tapered stroke with ragged edges and dry-brush gaps, as many short bristle lines."""
    (x0, y0), (x1, y1) = start, end
    length = math.hypot(x1 - x0, y1 - y0)
    nx, ny = -(y1 - y0) / length, (x1 - x0) / length
    bristles = 70
    for b in range(bristles):
        offset = (b / (bristles - 1) - 0.5)
        jitter = rng.uniform(-0.02, 0.02)
        skip_from = rng.uniform(0.75, 1.0) if rng.random() < 0.35 else 2.0
        steps = 60
        points = []
        for i in range(steps + 1):
            t = i / steps
            if t > skip_from:
                break
            w = width0 + (width1 - width0) * t
            o = (offset + jitter) * w * (1 + 0.08 * math.sin(t * 9 + b))
            points.append((x0 + (x1 - x0) * t + nx * o, y0 + (y1 - y0) * t + ny * o))
        if len(points) > 1:
            draw.line(points, fill=255, width=max(2, int(width0 / bristles * 2.2)))


def letter_mask() -> Image.Image:
    rng = random.Random(1307)
    mask = Image.new("L", (SIZE, SIZE), 0)
    draw = ImageDraw.Draw(mask)
    # top bar, diagonal, bottom bar (inside the adaptive icon's 66% safe zone)
    brush_stroke(draw, rng, (300, 330), (730, 300), 120, 80)
    brush_stroke(draw, rng, (720, 320), (330, 710), 125, 95)
    brush_stroke(draw, rng, (300, 715), (760, 690), 110, 70)
    # ragged ink where the brush lands: a cluster of small dabs, not a round blot
    for cx, cy, r in ((305, 332, 50), (322, 712, 48)):
        for _ in range(40):
            a, d = rng.uniform(0, math.tau), rng.uniform(0, r)
            q = rng.uniform(6, 18)
            x, y = cx + math.cos(a) * d * 0.7, cy + math.sin(a) * d
            draw.ellipse((x - q, y - q, x + q, y + q), fill=255)
    return mask.filter(ImageFilter.GaussianBlur(1.5))


def foreground() -> Image.Image:
    mask = letter_mask()
    # fire gradient: deep red at the top to orange-gold at the bottom, with streaks
    color = Image.new("RGB", (SIZE, SIZE))
    px = color.load()
    rng = random.Random(77)
    streak = [rng.uniform(-0.08, 0.08) for _ in range(SIZE)]
    for y in range(SIZE):
        for x in range(SIZE):
            t = min(1.0, max(0.0, (y - 280) / 460 + streak[x]))
            px[x, y] = (int(200 + 50 * t), int(24 + 150 * t), int(16 + 40 * t ** 2))
    shadow = mask.filter(ImageFilter.GaussianBlur(14)).point(lambda v: v * 0.8)
    glow = mask.filter(ImageFilter.GaussianBlur(30)).point(lambda v: v * 0.5)
    out = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    out = Image.alpha_composite(out, Image.merge("RGBA", (*Image.new("RGB", out.size, (255, 120, 30)).split(), glow)))
    out = Image.alpha_composite(out, Image.merge("RGBA", (*Image.new("RGB", out.size, (8, 4, 4)).split(),
                                                          ImageChops.offset(shadow, 10, 12))))
    out = Image.alpha_composite(out, Image.merge("RGBA", (*color.split(), mask)))
    return out


def main():
    bg, fg = background(), foreground()
    # launchers mask the outer third of an adaptive icon: keep the letter well inside
    small = fg.resize((int(SIZE * 0.82),) * 2, Image.LANCZOS)
    fg = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    fg.paste(small, ((SIZE - small.width) // 2, (SIZE - small.height) // 2))
    for density, size in DENSITIES.items():
        folder = RES / f"mipmap-{density}"
        folder.mkdir(parents=True, exist_ok=True)
        fg.resize((size, size), Image.LANCZOS).save(folder / "ic_launcher_foreground.png", optimize=True)
        bg.resize((size, size), Image.LANCZOS).save(folder / "ic_launcher_background.png", optimize=True)
    if len(sys.argv) > 1:
        preview = Image.alpha_composite(bg.convert("RGBA"), fg).resize((512, 512), Image.LANCZOS)
        round_mask = Image.new("L", (512, 512), 0)
        ImageDraw.Draw(round_mask).ellipse((0, 0, 511, 511), fill=255)
        preview.putalpha(round_mask)
        preview.save(sys.argv[1])
    print("icon written to", RES)


if __name__ == "__main__":
    main()

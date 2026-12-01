#!/usr/bin/env python3
"""Build the UWP tile, icon and splash images in Assets/ from the mod's title art.

Needs Pillow (pip install pillow). Run it again after changing the art, then run
gen_uwp_project.py so the project lists the files. Each image is written at scale 100
and 200 (Name.scale-100.png, Name.scale-200.png); the manifest refers to Name.png and
the package resource index picks the right size.
"""

import os

from PIL import Image, ImageDraw, ImageEnhance, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.join(HERE, "..", "..")

# The split-screen title screen (1024x717).
ART = os.path.join(REPO, "docs", "images", "main-screen-cover.png")
# Parts of ART (left, top, right, bottom) shown by each kind of image. Each is scaled
# to fit the image and centred over a blurred, darker copy of BACKGROUND_REGION of ART
# (black for the splash screen, whose background colour is black).
ICON_REGION = (445, 0, 595, 150)    # Duke's face
TILE_REGION = (153, 0, 870, 717)    # the whole title
WIDE_REGION = (0, 0, 1024, 717)     # the whole title
BACKGROUND_REGION = None            # blur all of ART behind them
BACKGROUND_BRIGHTNESS = 0.45
BACKGROUND_BLUR = 1 / 40          # blur radius, as a fraction of the image size

SCALES = (100, 200)
MAX_BYTES = 200 * 1024  # the packager refuses bigger logo files
QUANTIZE_STEPS = ((256, Image.Dither.FLOYDSTEINBERG), (256, Image.Dither.NONE),
                  (128, Image.Dither.NONE), (64, Image.Dither.NONE))
IMAGES = {
    # name: (width, height, region, background) at scale 100
    "Square44x44Logo": (44, 44, ICON_REGION, "blur"),
    "StoreLogo": (50, 50, ICON_REGION, "blur"),
    "Square150x150Logo": (150, 150, TILE_REGION, "blur"),
    "Wide310x150Logo": (310, 150, WIDE_REGION, "blur"),
    "SplashScreen": (620, 300, WIDE_REGION, "black"),
}


def background(src, width, height, kind):
    if kind == "black":
        return Image.new("RGB", (width, height), (0, 0, 0))

    if BACKGROUND_REGION:
        src = src.crop(BACKGROUND_REGION)
    scale = max(width / src.width, height / src.height)
    scaled = src.resize((round(src.width * scale), round(src.height * scale)), Image.LANCZOS)
    left, top = (scaled.width - width) // 2, (scaled.height - height) // 2
    canvas = scaled.crop((left, top, left + width, top + height))
    canvas = canvas.filter(ImageFilter.GaussianBlur(max(width, height) * BACKGROUND_BLUR))
    return ImageEnhance.Brightness(canvas).enhance(BACKGROUND_BRIGHTNESS)


def fade_mask(size, fade_x, fade_y):
    """Opaque in the middle, fading to transparent at the sides that don't touch an edge."""
    width, height = size
    mask = Image.new("L", size, 255)
    draw = ImageDraw.Draw(mask)
    for i in range(fade_x):
        alpha = int(255 * i / fade_x)
        draw.line([(i, 0), (i, height)], fill=alpha)
        draw.line([(width - 1 - i, 0), (width - 1 - i, height)], fill=alpha)
    for i in range(fade_y):
        alpha = int(255 * i / fade_y)
        for y in (i, height - 1 - i):
            for x in range(width):
                mask.putpixel((x, y), min(mask.getpixel((x, y)), alpha))
    return mask


def render(src, width, height, region, bg):
    canvas = background(src, width, height, bg)
    part = src.crop(region)
    scale = min(width / part.width, height / part.height)
    part = part.resize((max(1, round(part.width * scale)), max(1, round(part.height * scale))), Image.LANCZOS)
    fade_x = part.width // 12 if part.width < width - 1 else 0
    fade_y = part.height // 12 if part.height < height - 1 else 0
    canvas.paste(part, ((width - part.width) // 2, (height - part.height) // 2),
                 fade_mask(part.size, fade_x, fade_y))
    return canvas


def main():
    src = Image.open(ART).convert("RGB")
    out = os.path.join(HERE, "Assets")
    os.makedirs(out, exist_ok=True)
    for name in os.listdir(out):
        if name.endswith(".png"):
            os.remove(os.path.join(out, name))

    for name, (width, height, region, bg) in IMAGES.items():
        for scale in SCALES:
            w, h = width * scale // 100, height * scale // 100
            path = os.path.join(out, f"{name}.scale-{scale}.png")
            image = render(src, w, h, region, bg)
            image.save(path, optimize=True)
            # The game art has 256 colours anyway; dithering the blurred backgrounds
            # costs the most bytes, so drop it before dropping colours.
            for colours, dither in QUANTIZE_STEPS:
                if os.path.getsize(path) <= MAX_BYTES:
                    break
                image.quantize(colours, method=Image.Quantize.MEDIANCUT, dither=dither).save(path, optimize=True)
            if os.path.getsize(path) > MAX_BYTES:
                # Still too big: leave this scale out, Windows scales another one.
                os.remove(path)
                print("skipped", os.path.relpath(path, HERE), "(too big)")
                continue
            print("wrote", os.path.relpath(path, HERE), f"{w}x{h}", os.path.getsize(path), "bytes")


if __name__ == "__main__":
    main()

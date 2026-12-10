#!/usr/bin/env python3
"""Build the Tureen brand files from one master logo image.

The master is a square PNG of the mark on a plain white background. The
script removes the outer background, snaps the colors to the palette in
specs/BRANDING.md and writes every derived file into assets/brand/:

  master.png                 the master without metadata, source of the rest
  tureen-mark.png            1024 px mark, transparent
  favicon.ico                16, 32 and 48 px, for the documentation site
  apple-touch-icon.png       180 px on Porcelain, no transparency
  icons/tureen-<n>.png       16 to 1024 px, Linux hicolor sizes and web
  icons/tureen.ico           Windows icon, 16 to 256 px
  icons/tureen.icns          macOS icon
  social-preview.png         1280 x 640 GitHub social preview

Requires Pillow. Output is deterministic for a given master and Pillow
version.

  python3 scripts/brand/build_icons.py <master.png>
"""
import argparse
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "assets" / "brand"

GLAZE = (0x2F, 0x6F, 0x62)
EMBER = (0xE0, 0x7A, 0x3F)
INK = (0x1B, 0x1F, 0x23)
PORCELAIN = (0xF6, 0xF3, 0xEE)
WHITE = (0xFF, 0xFF, 0xFF)
PALETTE = (GLAZE, EMBER, WHITE)

PNG_SIZES = (16, 24, 32, 48, 64, 128, 256, 512, 1024)
ICO_SIZES = [(s, s) for s in (16, 24, 32, 48, 64, 128, 256)]
FAVICON_SIZES = [(s, s) for s in (16, 32, 48)]


def pixels(img):
    # getdata is deprecated from Pillow 13; keep older Pillow working.
    return getattr(img, "get_flattened_data", img.getdata)()


def nearest(rgb):
    return min(PALETTE, key=lambda p: sum((a - b) ** 2 for a, b in zip(rgb, p)))


def cut_out(master):
    """Make the white background connected to the border transparent."""
    img = master.convert("RGB")
    w, h = img.size
    # 255 marks near-white pixels; flood fill from the border marks the
    # background (value 128). White inside the mark stays opaque.
    mask = Image.new("L", (w, h), 0)
    mask.putdata([255 if min(p) > 200 else 0 for p in pixels(img)])
    for x, y in ((0, 0), (w - 1, 0), (0, h - 1), (w - 1, h - 1)):
        if mask.getpixel((x, y)) == 255:
            ImageDraw.floodfill(mask, (x, y), 128)
    out = []
    for p, m in zip(pixels(img), pixels(mask)):
        if m == 128:
            # Antialiased edge: coverage from how far the pixel is from white.
            a = max(0, min(255, round((255 - min(p)) * 255 / (255 - 47))))
            out.append(nearest(p) + (a,) if a else (0, 0, 0, 0))
        else:
            out.append(nearest(p) + (255,))
    rgba = Image.new("RGBA", (w, h))
    rgba.putdata(out)
    return rgba


def square(mark, size, margin):
    """Trim to the visible mark and center it on a transparent square."""
    box = mark.getchannel("A").point(lambda a: 255 if a > 8 else 0).getbbox()
    if not box:
        sys.exit("master image has no visible mark")
    mark = mark.crop(box)
    inner = round(size * (1 - 2 * margin))
    scale = inner / max(mark.size)
    mark = mark.resize((max(1, round(mark.width * scale)), max(1, round(mark.height * scale))),
                       Image.LANCZOS)
    canvas = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    canvas.alpha_composite(mark, ((size - mark.width) // 2, (size - mark.height) // 2))
    return canvas


def on(color, img):
    bg = Image.new("RGBA", img.size, color + (255,))
    bg.alpha_composite(img)
    return bg.convert("RGB")


def font(size):
    try:
        return ImageFont.load_default(size)
    except TypeError:
        sys.exit("Pillow 10.1 or newer is required")


def social(mark):
    img = Image.new("RGBA", (1280, 640), PORCELAIN + (255,))
    img.alpha_composite(square(mark, 400, 0.02), (100, 108))
    d = ImageDraw.Draw(img)
    d.text((560, 200), "Tureen", font=font(128), fill=INK, stroke_width=3, stroke_fill=INK)
    d.text((564, 360), "Web apps, natively served.", font=font(46), fill=GLAZE)
    d.text((566, 432), "Open source framework on the system WebView", font=font(29), fill=INK)
    d.rectangle((0, 616, 1280, 640), fill=GLAZE)
    return img.convert("RGB")


def save(img, path, **kw):
    path.parent.mkdir(parents=True, exist_ok=True)
    img.save(path, optimize=True, **kw)
    print(path)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("master", type=Path, help="square PNG of the mark on white")
    ap.add_argument("--out", type=Path, default=OUT)
    args = ap.parse_args()
    out = args.out.resolve()

    master = out / "master.png"
    if args.master.resolve() != master:
        # Re-encode pixels only: generator metadata (EXIF, text, C2PA
        # manifests) does not enter the repository.
        with Image.open(args.master) as src:
            clean = Image.new("RGB", src.size)
            clean.paste(src.convert("RGB"))
        save(clean, master)
    mark = cut_out(Image.open(master))
    big = square(mark, 1024, 0.04)
    # Small icons get a tighter margin so the mark stays legible.
    icon = square(mark, 1024, 0.02)

    save(big, out / "tureen-mark.png")
    for s in PNG_SIZES:
        save(icon.resize((s, s), Image.LANCZOS), out / "icons" / f"tureen-{s}.png")
    save(icon, out / "icons" / "tureen.ico", sizes=ICO_SIZES)
    save(icon, out / "icons" / "tureen.icns")
    save(icon, out / "favicon.ico", sizes=FAVICON_SIZES)
    save(on(PORCELAIN, square(mark, 180, 0.1)), out / "apple-touch-icon.png")
    save(social(mark), out / "social-preview.png")


if __name__ == "__main__":
    main()

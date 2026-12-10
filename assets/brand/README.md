# Tureen brand assets

Artwork for the Tureen mark, from the concept in
[BRANDING](../../specs/BRANDING.md#logo-concept). Every file here is
derived from one master image by
[`scripts/brand/build_icons.py`](../../scripts/brand/build_icons.py).

| File | Use |
|---|---|
| [`master.png`](master.png) | Master image of the mark on white; the source of every other file |
| [`tureen-mark.png`](tureen-mark.png) | The mark, 1024 px, transparent background; README and documents |
| [`favicon.ico`](favicon.ico) | Documentation site favicon (16, 32 and 48 px) |
| [`apple-touch-icon.png`](apple-touch-icon.png) | Home screen icon for the documentation site (180 px, Porcelain background) |
| [`icons/tureen-<size>.png`](icons/) | 16 to 1024 px; Linux `hicolor` icon theme sizes and web use |
| [`icons/tureen.ico`](icons/tureen.ico) | Windows icon, 16 to 256 px |
| [`icons/tureen.icns`](icons/tureen.icns) | macOS icon |
| [`social-preview.png`](social-preview.png) | 1280 × 640 repository social preview |

These are the icons of the Tureen project itself. Apps built with Tureen
use their own icons, not this mark.

## Rebuild

The master is a square PNG of the mark on a plain white background,
made with an image generation model and chosen by the maintainers. The
script removes the background around the mark, snaps every color to the
[palette](../../specs/BRANDING.md#palette-proposal) (Glaze, Ember and
white), and writes all files above. It needs Python 3 and Pillow 10.1 or
newer:

```sh
python3 -m venv .venv && .venv/bin/pip install --only-binary=:all: Pillow
.venv/bin/python scripts/brand/build_icons.py assets/brand/master.png
```

The social preview sets its text in the font bundled with Pillow, so the
PNG looks the same on every machine. GitHub reads the social preview from
**Settings → General → Social preview**; upload `social-preview.png` there.

## License and trademark

The artwork in this directory is licensed under
[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). The name
"Tureen" and the mark are not licensed for use that suggests an official
project; see the [trademark summary](../../specs/BRANDING.md#trademark-policy-summary).
Scale the mark freely; do not change its shapes or colors.

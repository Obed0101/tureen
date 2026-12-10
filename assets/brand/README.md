# Tureen brand assets

Original artwork for the Tureen mark, drawn for this project from the
concept in [BRANDING](../../specs/BRANDING.md#logo-concept). Status:
**Draft**, pending maintainer approval.

| File | Use |
|---|---|
| [`tureen-mark.svg`](tureen-mark.svg) | Mark on light backgrounds (Glaze and Ember) |
| [`tureen-mark-dark.svg`](tureen-mark-dark.svg) | Mark on dark backgrounds (Porcelain and Ember) |
| [`tureen-mark-mono.svg`](tureen-mark-mono.svg) | One-color mark (Ink); for print, favicons and stamps |
| [`tureen-wordmark.svg`](tureen-wordmark.svg) | Mark and name on light backgrounds |
| [`tureen-wordmark-dark.svg`](tureen-wordmark-dark.svg) | Mark and name on dark backgrounds |
| [`social-preview.svg`](social-preview.svg) | Source of the 1280 × 640 repository social preview |

## Construction

The mark is four shapes on a 64 × 64 grid: a lid drawn as a single arc, an
Ember knob, a half-ellipse bowl and a foot. It has no gradients and stays
readable at 16 px. Colors come from the
[palette](../../specs/BRANDING.md#palette-proposal).

The wordmark and the social preview set the name in the system font stack
([typography](../../specs/BRANDING.md#typography)), so their text renders
with the viewer's fonts. Before 1.0, convert the text to outlines so the
wordmark looks the same everywhere.

## Social preview

GitHub accepts PNG, JPG or GIF for the social preview, not SVG. Export
`social-preview.svg` to a 1280 × 640 PNG on a machine with a sans-serif
system font installed, check that the text rendered, and upload it under
**Settings → General → Social preview**. Do not commit the PNG.

## License and trademark

The artwork in this directory is licensed under
[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). The name
"Tureen" and the mark are not licensed for use that suggests an official
project; see the [trademark summary](../../specs/BRANDING.md#trademark-policy-summary).
Scale the mark freely; do not change its shapes or colors.

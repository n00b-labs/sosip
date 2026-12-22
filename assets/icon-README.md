# sosip icon

## Concept

A yellow telephone handset in front of a low-poly, flat-shaded planet with
an orange ring, on a black starry rounded square: mid-90s space web page
and early 3D console look, matching the window theme. The 16-32 px frames
drop the stars and thicken the handset.

## Palette

| Role | Colour |
| --- | --- |
| Background / frame | `#05041A` / `#5A52C8` |
| Planet facets | shades of `#3C5AFF` and `#9628EB` |
| Ring | `#FFC400`, `#FF5A1F` |
| Handset | `#FFE81F`, disc centres `#FF3B2A` |

## Files

| File | Role |
| --- | --- |
| `icon.svg` | Master vector icon, self-contained, 256x256 viewBox. Edit this first. |
| `icon.png` | Raster master, 256x256 RGBA PNG, rendered from the SVG geometry. |
| `sosip.ico` | Windows multi-size icon, PNG-compressed frames at 16, 24, 32, 48, 64, 128 and 256 px. Use for the executable / window icon. |

## Regenerating the PNG and ICO from the SVG

Preferred, with CairoSVG installed and its native `libcairo` library
available:

```sh
pip install cairosvg
python -m cairosvg icon.svg -o icon.png --output-width 256 --output-height 256
```

Then pack `icon.png` plus the same geometry rendered at 16, 24, 32, 48,
64 and 128 px into `sosip.ico` as PNG-compressed frames (ICONDIR header
plus one 16-byte ICONDIRENTRY per frame, 32 bpp, planes 1).

The committed PNG and ICO were drawn with Python + Pillow from the same
geometry as `icon.svg` (supersampled, downscaled with LANCZOS); that
script is scratch tooling in `.dev/` and is not part of the assets.

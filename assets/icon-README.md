# sosip icon

## Concept

A white telephone handset (curved receiver with round ear and mouth discs)
on a dark rounded square, with three cyan signal arcs above it for the
SIP signalling / voice-wave side of the phone. Flat, two foreground
colours, no gradients. At 16x16 the dark square, cyan arcs and white
handset still read as one shape; at 256x256 the handset discs and arcs
are distinct.

## Palette

| Role | Colour |
| --- | --- |
| Background | `#0E3442` (dark teal) |
| Handset | `#FFFFFF` (white) |
| Signal arcs and disc centres | `#2EC5D6` (cyan) |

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

Fallback actually used for the committed PNG/ICO: `cairosvg` was
installed but failed to load the native `libcairo-2.dll` on this
machine, so the raster was drawn with Python + Pillow from the same
coordinates and colours as `icon.svg` (4x supersampling, downscaled with
LANCZOS; handset stroke stamped as discs along its cubic curve; ICO
packed by hand with `struct`). That renderer was kept as scratch tooling
in `.dev/` and is not part of the shipped assets.

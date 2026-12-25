#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Make the app's pictures from Infinity's artwork: app/icon.jpg and app/romfs/{background.jpg,logo.png}.

    make_assets.py --background <picture> --logo <picture>

The results are kept in the project, so this runs only when the artwork changes. The originals are only read.
"""
import argparse
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
ap = argparse.ArgumentParser()
ap.add_argument("--background", required=True)
ap.add_argument("--logo", required=True)
a = ap.parse_args()
romfs = ROOT / "app" / "romfs"
romfs.mkdir(parents=True, exist_ok=True)

Image.open(a.background).convert("RGB").resize((1920, 1080), Image.LANCZOS).save(romfs / "background.jpg", quality=92)
logo = Image.open(a.logo).convert("RGB")
# The menu's icon has square corners and a fixed size, and must be a plain JPEG.
logo.resize((256, 256), Image.LANCZOS).save(ROOT / "app" / "icon.jpg", quality=92)

# On the app's own background only the ring and what is inside it: cut along the ring's outer edge.
size, big = logo.size[0], 4
mask = Image.new("L", (size * big, size * big))
box = [v * size / 1254 * big for v in (20, 20.5, 1227.5, 1228)]
ImageDraw.Draw(mask).ellipse(box, fill=255)
logo.putalpha(mask.resize((size, size), Image.LANCZOS))
logo.crop((10, 10, size - 10, size - 10)).resize((360, 360), Image.LANCZOS).save(romfs / "logo.png", optimize=True)
for path in (romfs / "background.jpg", romfs / "logo.png", ROOT / "app" / "icon.jpg"):
    print(f"assets: {path.relative_to(ROOT)} {path.stat().st_size} bytes")

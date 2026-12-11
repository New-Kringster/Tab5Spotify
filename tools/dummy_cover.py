#!/usr/bin/env python3
"""The dummy build's cover (TAB5_DUMMY): assets/dummy/stackchan.webp, M5Stack's own product picture
of StackChan (https://docs.m5stack.com/en/StackChan), cropped square to 600x600 RGB565 little-endian
in assets/dummy/stackchan-600.rgb565. tools/prebuild.py makes include/dummy_cover.h from that file.
Needs Pillow; run it by hand after changing the picture or the crop.
    python3 tools/dummy_cover.py"""
import os, struct
from PIL import Image

root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
N = 600
im = Image.open(os.path.join(root, "assets/dummy/stackchan.webp")).convert("RGB")
im = im.crop((80, 90, 1100, 1110)).resize((N, N), Image.LANCZOS)
px = [(r >> 3) << 11 | (g >> 2) << 5 | (b >> 3) for r, g, b in im.getdata()]
with open(os.path.join(root, "assets/dummy/stackchan-600.rgb565"), "wb") as f:
    f.write(struct.pack("<%dH" % len(px), *px))

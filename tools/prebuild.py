# PlatformIO pre-build script for every env:
#  - lib/ui/src/fonts.c and icons.c are generated from assets/fonts (tools/embed_assets.py) when
#    missing or older than a font, so the 11 MB of font arrays stay out of git;
#  - include/dummy_cover.h, the dummy build's cover, from assets/dummy/stackchan-600.rgb565 the
#    same way (tools/dummy_cover.py makes that file from the picture);
#  - LVGL's LV_INV_BUF_SIZE goes from 32 to 96 (tools/patch_lvgl.py): the lyrics invalidate many
#    small areas a frame, and past 32 LVGL redraws the whole screen.
Import("env")  # noqa: F821  (provided by PlatformIO)
import os, subprocess, sys

root = env.subst("$PROJECT_DIR")  # noqa: F821
fonts = os.path.join(root, "assets", "fonts")
outs = [os.path.join(root, "lib", "ui", "src", n) for n in ("fonts.c", "icons.c")]
newest = max(os.path.getmtime(os.path.join(fonts, f)) for f in os.listdir(fonts))
if any(not os.path.exists(o) or os.path.getmtime(o) < newest for o in outs):
    subprocess.check_call([sys.executable, os.path.join(root, "tools", "embed_assets.py")])

cover = os.path.join(root, "include", "dummy_cover.h")
raw = os.path.join(root, "assets", "dummy", "stackchan-600.rgb565")
if not os.path.exists(cover) or os.path.getmtime(cover) < os.path.getmtime(raw):
    import struct
    data = open(raw, "rb").read()
    px = struct.unpack("<%dH" % (len(data) // 2), data)
    with open(cover, "w") as f:
        f.write("// Made by tools/prebuild.py from assets/dummy/stackchan-600.rgb565 (tools/dummy_cover.py):\n"
                "// the dummy build's cover, M5Stack's product picture of StackChan, 600x600 RGB565.\n"
                "#pragma once\n#include <cstdint>\n\nstatic const uint16_t kDummyCover[600 * 600] = {\n")
        for i in range(0, len(px), 24):
            f.write(",".join("0x%04x" % v for v in px[i:i + 24]) + ",\n")
        f.write("};\n")

exec(open(os.path.join(root, "tools", "patch_lvgl.py")).read())

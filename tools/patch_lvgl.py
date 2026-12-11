# One change to the pinned LVGL (9.4.0) in .pio/libdeps, re-applied on every build so a fresh
# download gets it too (run from tools/prebuild.py). LV_INV_BUF_SIZE 32 -> 96: the lyrics
# invalidate many small areas a frame, and once there are more than LVGL keeps, it redraws the
# whole screen. Idempotent; stops the build if the upstream text it expects is gone.
import os

deps = os.path.join(env.subst("$PROJECT_LIBDEPS_DIR"), env.subst("$PIOENV"))  # noqa: F821
OLD = "#define LV_INV_BUF_SIZE 32 /**< Buffer size for invalid areas */"
NEW = "#define LV_INV_BUF_SIZE 96 /**< Buffer size for invalid areas (Tab5Spotify: tools/patch_lvgl.py) */"
for d in (sorted(os.listdir(deps)) if os.path.isdir(deps) else []):
    if not d.lower().startswith("lvgl"):
        continue
    path = os.path.join(deps, d, "src", "display", "lv_display_private.h")
    if not os.path.exists(path):
        print(f"patch_lvgl: {path} not there yet; the next build patches it")
        continue
    text = open(path, encoding="utf-8").read()
    if NEW in text:
        continue
    if OLD not in text:
        raise SystemExit("patch_lvgl: lv_display_private.h no longer has the expected text; update tools/patch_lvgl.py")
    open(path, "w", encoding="utf-8").write(text.replace(OLD, NEW, 1))
    print(f"patch_lvgl: patched {path}")

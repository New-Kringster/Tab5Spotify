#!/bin/sh
# The build to share (Flashdeck, a GitHub release): .env ignored, so no Wi-Fi or Client ID in it,
# checked for each .env value, then one image to write at 0x0: out/tab5-spotify.bin.
#   tools/release.sh           the app
#   tools/release.sh dummy     the dummy (no Wi-Fi or Spotify, one song): out/tab5-spotify-dummy.bin
set -e
cd "$(dirname "$0")/.."
E=tab5 OUT=out/tab5-spotify.bin
[ "$1" = dummy ] && E=tab5-dummy OUT=out/tab5-spotify-dummy.bin
NO_ENV=1 pio run -e $E -s
B=.pio/build/$E
if [ -f .env ]; then   # belt and braces: none of .env's values may be in the image
  python3 - "$B/firmware.bin" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
bad = []
for line in open(".env", encoding="utf-8"):
    line = line.strip()
    if not line or line.startswith("#") or "=" not in line: continue
    k, v = line.split("=", 1); v = v.strip().strip('"').strip("'")
    if len(v) >= 4 and v.encode() in data: bad.append(k.strip())
if bad: sys.exit("release.sh: firmware.bin contains .env values: " + ", ".join(bad))
PY
fi
mkdir -p out
"$HOME/.platformio/penv/bin/python" "$HOME/.platformio/packages/tool-esptoolpy/esptool.py" --chip esp32p4 merge_bin \
  -o $OUT --flash_mode dio --flash_freq 80m --flash_size 16MB \
  0x2000 $B/bootloader.bin 0x8000 $B/partitions.bin \
  0xe000 "$(ls "$HOME"/.platformio/packages/framework-arduinoespressif32*/tools/partitions/boot_app0.bin | head -1)" \
  0x10000 $B/firmware.bin
if [ $E = tab5 ]; then pio run -e tab5 -s >/dev/null; fi   # the everyday build (with .env defaults) back for tools/ship.sh
ls -la $OUT

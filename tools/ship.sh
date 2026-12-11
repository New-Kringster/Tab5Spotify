#!/bin/sh
# Build, then flash the Tab5 named in tools/local.env (here or on another machine over SSH), then
# echo its serial output for a few seconds.
#   tools/ship.sh [seconds-of-serial]        DEV=<name> picks the board (tools/lib.sh),
#                                            PIO_ENV=tab5-dummy the build
set -e
cd "$(dirname "$0")/.."
SECS="${1:-8}"
. tools/lib.sh
PORT=$(port)
[ -n "$PORT" ] || { echo "$DEV ($SERIAL) is not plugged in"; exit 1; }
LOG=$(mktemp)
E="${PIO_ENV:-tab5}"
if ! pio run -e "$E" > "$LOG" 2>&1; then grep -E "error|Error" "$LOG" | head -20; echo "BUILD FAILED: nothing flashed"; rm -f "$LOG"; exit 1; fi
grep -E "RAM:|Flash:" "$LOG"; rm -f "$LOG"
B=.pio/build/$E
S=$(mktemp -d)
cp $B/bootloader.bin $B/partitions.bin $B/firmware.bin "$S/"
cp "$(ls "$HOME"/.platformio/packages/framework-arduinoespressif32*/tools/partitions/boot_app0.bin | head -1)" "$S/"
cp tools/flash.sh "$S/"
printf '%s%s\n' "$(git rev-parse --short HEAD 2>/dev/null || echo new)" "$(git diff --quiet HEAD -- src lib platformio.ini 2>/dev/null || echo -dirty)" > "$S/COMMIT"
OUT=$(tar czf - -C "$S" . | on_mac "rm -rf ~/tab5-spotify-flash && mkdir -p ~/tab5-spotify-flash && tar xzf - -C ~/tab5-spotify-flash && sh ~/tab5-spotify-flash/flash.sh $PORT 2>&1 | grep -E 'Flashing|Wrote.*0x00010000|Hard resetting|rror|busy'")
rm -rf "$S"
echo "$OUT"
echo "$OUT" | grep -q "Hard resetting" || { echo "FLASH FAILED ($DEV)"; exit 1; }
tools/serial.sh "$SECS"

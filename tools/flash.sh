#!/bin/sh
# Runs where the Tab5 is plugged in. Flashes the bundle tools/ship.sh made.
#   ./flash.sh /dev/cu.usbmodemXXXX      (ship.sh picks the port by USB serial number)
set -e
cd "$(dirname "$0")"
PORT="$1"
[ -n "$PORT" ] || { echo "No USB serial port given."; exit 1; }
ESPTOOL="$HOME/.platformio/penv/bin/python $HOME/.platformio/packages/tool-esptoolpy/esptool.py"
echo "Flashing $(cat COMMIT 2>/dev/null) to $PORT"
# ESP32-P4: the bootloader lives at 0x2000.
$ESPTOOL --chip esp32p4 --port "$PORT" --baud 921600 --before default_reset --after hard_reset write_flash -z \
  --flash_mode dio --flash_freq 80m --flash_size 16MB \
  0x2000 bootloader.bin 0x8000 partitions.bin 0xe000 boot_app0.bin 0x10000 firmware.bin

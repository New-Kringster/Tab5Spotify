#!/bin/sh
# Render lyric styles to MP4 with the host build (src/host/lyricsvid.cpp).
#   tools/lyricsvid.sh song.json cover.rgb565 out_dir start_ms seconds [style...]
# song.json: a lyr message (the "expected" of a tests/lrclib case, or the device's) or fixture:1 /
# fixture:2 for the demo's made-up songs; cover: 480x480 RGB565 LE.
set -e
cd "$(dirname "$0")/.."
song=$1 cover=$2 out=$3 start=$4 secs=$5; shift 5
styles=${*:-Classic Bloom Paper Brutal Soft Marker Mix}
pio run -e lyricsvid -s
mkdir -p "$out"
for s in $styles; do
  tmp=$(mktemp -d)
  .pio/build/lyricsvid/program "$song" "$cover" "$tmp" "$s" "$start" "$secs"
  ffmpeg -v error -y -framerate 30 -i "$tmp/f%05d.ppm" -c:v libx264 -pix_fmt yuv420p -crf 18 "$out/lyrics-$s.mp4"
  rm -rf "$tmp"
done
ls -la "$out"

#!/bin/sh
# An exact screenshot of the Tab5 over USB serial (console "shot"), optionally after commands.
#   tools/shot.sh [out.png] [step ...]   a step is a console command ("demo on", "tap 640 360")
#                                        or "wait <seconds>"
set -e
cd "$(dirname "$0")/.."
OUT="${1:-logs/shot-$(date +%H%M%S).png}"; shift 2>/dev/null || true
mkdir -p "$(dirname "$OUT")"
. tools/lib.sh
PORT=$(port)
[ -n "$PORT" ] || { echo "$DEV ($SERIAL) is not plugged in"; exit 1; }
RAW=$(mktemp)
trap 'rm -f "$RAW"' EXIT
ARGS=""; for a in "$@"; do ARGS="$ARGS '$(printf %s "$a" | sed "s/'/'\\\\''/g")'"; done
on_mac "$PY - $PORT $ARGS" > "$RAW" <<'PY'
import serial, time, sys, re
port = sys.argv[1]; steps = sys.argv[2:]
s = serial.Serial(); s.port = port; s.baudrate = 115200; s.timeout = 0.1
s.dtr = True; s.rts = False; s.open(); s.dtr = False   # no reset on open: see serial.sh
log = b''
def pump(t):
    global log
    end = time.time() + t
    while time.time() < end: log += s.read(65536)
for st in steps:
    if st.startswith('wait '): pump(float(st[5:]))
    else: s.write((st + '\n').encode()); pump(0.3)
s.reset_input_buffer()
s.write(b'shot\n')
buf = b''; t0 = time.time(); need = None
while time.time() - t0 < 60:
    buf += s.read(1 << 16)
    m = re.search(rb'\nSHOT-BEGIN (\d+) (\d+)\n', buf)
    if m and need is None: need = m.end() + int(m.group(1)) * int(m.group(2)) * 2 + len(b'\nSHOT-END\n')
    if need is not None and len(buf) >= need: break
sys.stdout.buffer.write(log + buf)
PY
python3 -I - "$RAW" "$OUT" <<'PY'
import sys, re
from PIL import Image
raw = open(sys.argv[1], 'rb').read()
m = re.search(rb'\nSHOT-BEGIN (\d+) (\d+)\n', raw)
if not m: sys.stdout.write(raw[-2000:].decode(errors='replace')); sys.exit('no screenshot in the serial output')
w, h = int(m.group(1)), int(m.group(2))
px = raw[m.end():m.end() + w * h * 2]
assert len(px) == w * h * 2, (len(px), w * h * 2)
Image.frombytes('RGB', (w, h), px, 'raw', 'BGR;16').save(sys.argv[2])
print('saved', sys.argv[2], (w, h))
text = raw[:m.start()].decode(errors='replace').strip()
if text: print(text[-1500:])
PY

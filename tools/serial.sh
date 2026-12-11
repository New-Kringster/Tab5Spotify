#!/bin/sh
# Echo the Tab5's USB serial for N seconds, optionally typing console commands first.
# Write spaces in commands as "_" (demo_on); a step "wait<seconds>" pauses.
#   tools/serial.sh [seconds] [command ...]      e.g. tools/serial.sh 5 status
set -e
SECS="${1:-8}"; shift 2>/dev/null || true
. "$(dirname "$0")/lib.sh"
PORT=$(port)
[ -n "$PORT" ] || { echo "$DEV ($SERIAL) is not plugged in"; exit 1; }
on_mac "$PY - $PORT $SECS $*" <<'PY'
import serial, time, sys
port = sys.argv[1]; secs = float(sys.argv[2]); cmds = sys.argv[3:]
s = serial.Serial(); s.port = port; s.baudrate = 115200; s.timeout = 0.2
# The USB-Serial-JTAG resets the chip when DTR drops while RTS is high. The OS raises both on
# open; pyserial then sets DTR before RTS, so drop RTS while DTR stays up, then DTR.
s.dtr = True; s.rts = False
for _ in range(100):   # the port comes back a moment after a reset
    try:
        s.open(); break
    except Exception:
        time.sleep(0.05)
s.dtr = False
print('--- serial', port, 'for', secs, 's')
def pump(t):
    end = time.time() + t
    while time.time() < end:
        d = s.read(4096)
        if d: sys.stdout.write(d.decode(errors='replace')); sys.stdout.flush()
for c in cmds:
    if c.startswith('wait'): pump(float(c[4:] or 1)); continue
    s.write((c.replace('_', ' ') + '\n').encode()); pump(0.3)
pump(secs)
PY

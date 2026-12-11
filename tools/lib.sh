# Shared by the tools: which machine the Tab5 is plugged into, and which board. Source it; then
# $SSH_MAC, $MAC and `port` (prints the board's serial port on that machine) are available.
# The values live in tools/local.env (git-ignored, copy tools/local.env.example):
#   MAC_HOSTS  user@host of the machine with the board, tried in order ("local": this machine)
#   BOARDS     name=USB-serial pairs; DEV=<name> picks one
#   SSH_KEY    optional key for that machine
# Boards are told apart by USB serial number, never by "first port": opening another board's port
# resets it.
LOCAL_ENV="$(dirname "$0")/local.env"
[ -f "$LOCAL_ENV" ] || { echo "Missing $LOCAL_ENV (copy tools/local.env.example)" >&2; exit 1; }
. "$LOCAL_ENV"
SSH_MAC="ssh -o BatchMode=yes -o ConnectTimeout=8 -o ServerAliveInterval=5${SSH_KEY:+ -i $SSH_KEY -o IdentitiesOnly=yes}"
SERIAL=""
for b in $BOARDS; do [ "${b%%=*}" = "$DEV" ] && SERIAL="${b#*=}"; done
[ -n "$SERIAL" ] || { echo "DEV=$DEV is not in BOARDS ($BOARDS)" >&2; exit 1; }
if [ -z "$MAC" ]; then
  for h in $MAC_HOSTS; do
    if [ "$h" = local ] || $SSH_MAC "$h" true 2>/dev/null; then MAC=$h; break; fi
  done
  [ -n "$MAC" ] || { echo "None of MAC_HOSTS answers: $MAC_HOSTS" >&2; exit 1; }
fi
# on_mac <command>: run a shell command where the board is (stdin passes through).
on_mac() { if [ "$MAC" = local ]; then sh -c "$1"; else $SSH_MAC "$MAC" "$1"; fi; }
PY='~/.platformio/penv/bin/python'
port() {
  on_mac "$PY -c 'import serial.tools.list_ports as l; print(next((p.device for p in l.comports() if p.serial_number == \"$SERIAL\"), \"\"))'"
}

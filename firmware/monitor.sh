#!/usr/bin/env bash
#
# Watch one board's serial output.
#
#   ./monitor.sh bar             follow until interrupted
#   ./monitor.sh bar 30          stop after 30 seconds
#   ./monitor.sh bar 30 raw      keep the boot ROM and FastLED chatter
#   ./monitor.sh jaw 45          the servo remote
#
# Opening the port resets the board, so what you see always starts from its
# banner. That is usually what you want — the stages restart with you.
#
# By default the ESP boot ROM lines and FastLED's driver logging are filtered
# out. They matter exactly twice: when the board is crash-looping (the `rst:`
# reason changes) and when the RMT driver fails to claim the pin. Pass `raw`
# then.

set -euo pipefail

BOX="${SFX_BOX:-admin@sfx.local}"
BOX_KEY="${SFX_BOX_KEY:-$HOME/.ssh/sfxbox-dev}"
PY="${SFX_ESPTOOL_PY:-\$HOME/esptool-venv/bin/python}"

MAC_BAR="F0:9E:9E:B2:A8:28"
MAC_BRIDGE="F0:9E:9E:B2:3D:38"
MAC_JAW="44:B1:76:5F:B4:28"

target="${1:-}"
secs="${2:-0}"
raw="${3:-}"

case "$target" in
    bar)    mac="$MAC_BAR" ;;
    bridge) mac="$MAC_BRIDGE" ;;
    jaw)    mac="$MAC_JAW" ;;
    c3:*)   mac="${target#c3:}"; mac="${mac^^}"
            [[ "$mac" =~ ^([0-9A-F]{2}:){5}[0-9A-F]{2}$ ]] || {
                echo "not a MAC address: $mac" >&2; exit 2; } ;;
    *)      echo "usage: ./monitor.sh {bar|bridge|jaw|c3:<MAC>} [seconds] [raw]" >&2; exit 2 ;;
esac
port="/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_${mac}-if00"

ssh -i "$BOX_KEY" "$BOX" "$PY - '$port' '$secs' '$raw'" <<'PY'
import sys, time, serial

port, secs, raw = sys.argv[1], float(sys.argv[2]), sys.argv[3] == "raw"
NOISE = ("src/", "ESP-ROM", "Build:", "rst:", "Saved PC", "SPIWP", "mode:",
         "load:", "entry ", "clk_drv", "configsip")

# Control lines low BEFORE open, not after — pyserial asserts them during
# open(). This does not stop the reboot on its own (connecting at all resets
# the C3's native USB-JTAG) but it avoids the worse case of landing in the
# download stub, which looks exactly like a hang.
#
# Accept that opening this port reboots the board. For reading a banner that
# is fine. To observe LIVE state, ask over the radio instead — `send.sh bridge
# st` — because the bar is never interrupted by a command that arrives by air.
p = serial.Serial()
p.port = port
p.baudrate = 115200
p.timeout = 1
p.dtr = False
p.rts = False
p.open()

t0 = time.time()
try:
    while secs <= 0 or time.time() - t0 < secs:
        line = p.readline()
        if not line:
            continue
        s = line.decode("utf-8", "replace").rstrip()
        if not raw and s.startswith(NOISE):
            continue
        print(f"{time.time() - t0:6.1f}s  {s}", flush=True)
except KeyboardInterrupt:
    pass
finally:
    p.close()
PY

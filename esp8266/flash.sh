#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Flash tempsensor over USB:  ./flash.sh [--erase] [image.bin]   (default: newest out/tempsensor-*.bin)
#   --erase  wipe the whole flash first (old firmware's Wi-Fi login, settings): use it the first time
# The sensor sleeps almost all the time and D0 is wired to RST, so the USB adapter's automatic
# reset often does not reach it. esptool keeps trying here: press RESET on the D1 mini (again
# every ~2 s) until "Connected" appears; from then on it runs by itself.
# Needs esptool from the conda env `zbbridge`; PORT=/dev/ttyUSBx to override the port.
set -e
cd "$(dirname "$0")"
ERASE=""
[ "$1" = "--erase" ] && { ERASE="--erase-all"; shift; }
BIN=${1:-$(ls -t out/tempsensor-*.bin | head -1)}
PORT=${PORT:-/dev/ttyUSB0}
echo ">>> $BIN -> $PORT ${ERASE:+(whole flash erased first)}"
echo ">>> press RESET on the D1 mini now, repeat every ~2 s until it says 'Connected'"
conda run --no-capture-output -n zbbridge esptool --port "$PORT" --baud 460800 --connect-attempts 0 \
    write-flash $ERASE 0x0 "$BIN"
echo ">>> done. Serial log: conda run --no-capture-output -n zbbridge python -I monitor.py"

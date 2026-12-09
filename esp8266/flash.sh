#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Flash tempsensor over USB:  ./flash.sh [--erase] [image.bin]   (default: newest out/tempsensor-*.bin)
#   --erase  wipe the whole flash first (old firmware's Wi-Fi login, settings): use it the first time
# The sensor sleeps almost all the time and D0 is wired to RST, so the USB adapter's automatic
# reset often does not reach it. esptool keeps trying here: press RESET on the D1 mini (again
# every ~2 s) until "Connected" appears; from then on it runs by itself.
# Needs esptool from the conda env `zbbridge`; PORT=/dev/ttyUSBx to override the port.
# Stop at the first command that fails.
set -e
# Work in the folder of this script (the image is looked for in out/).
cd "$(dirname "$0")"
# Empty = do not erase. Stays empty unless --erase is given.
ERASE=""
# With --erase as first argument: tell esptool to wipe the whole flash first.
# 'shift' then removes that argument, so that an image name (if given) is $1.
[ "$1" = "--erase" ] && { ERASE="--erase-all"; shift; }
# The image to flash: the first argument, or else the newest file in out/
# (ls -t sorts by time, newest first; head -1 takes the first line).
BIN=${1:-$(ls -t out/tempsensor-*.bin | head -1)}
# The serial port of the USB adapter; set PORT=... to use another one.
PORT=${PORT:-/dev/ttyUSB0}
echo ">>> $BIN -> $PORT ${ERASE:+(whole flash erased first)}"
echo ">>> press RESET on the D1 mini now, repeat every ~2 s until it says 'Connected'"
# Run esptool from the conda environment 'zbbridge'.
#   --no-capture-output   show esptool's output while it runs, not only at the end
#   --port                the serial port from above
#   --baud 460800         transfer speed in bit/s
#   --connect-attempts 0  0 = keep trying without limit (you press RESET meanwhile)
#   write-flash ... 0x0   write the image starting at address 0 of the flash
# $ERASE is either empty or --erase-all (see above).
conda run --no-capture-output -n zbbridge esptool --port "$PORT" --baud 460800 --connect-attempts 0 \
    write-flash $ERASE 0x0 "$BIN"
# Reached only if esptool ended without an error (because of set -e).
echo ">>> done. Serial log: conda run --no-capture-output -n zbbridge python -I monitor.py"

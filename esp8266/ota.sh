#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Over-the-air update of one sensor:  ./ota.sh <sensor-id> [image.bin]   e.g.  ./ota.sh balcony
# 1. copies the image to the Pi, where tempview serves it at http://<pi>:8086/firmware/<file>
# 2. publishes the retained message cmnd/<id>/set = {"version":"<v>","ota":"/firmware/<file>"}
# The sensor sees it at its next command check (once an hour, at a send), downloads the image
# (MD5-checked), restarts and reports the new version on tele/<id>/STATE. The message may stay:
# a sensor that already runs <v> ignores it. PI=<ssh host> names the Pi (default raspberrypi).
set -e
cd "$(dirname "$0")"
[ -n "$1" ] || { echo "usage: $0 <sensor-id> [image.bin]"; exit 1; }
ID=$1
BIN=${2:-$(ls -t out/tempsensor-*.bin | head -1)}
PI=${PI:-raspberrypi}
NAME=$(basename "$BIN")
VER=$(echo "$NAME" | sed -n 's/^tempsensor-\(.*\)\.bin$/\1/p')
[ -n "$VER" ] || { echo "image name must be tempsensor-<version>.bin"; exit 1; }
ssh "$PI" mkdir -p .local/share/tempview/firmware
scp -q "$BIN" "$PI:.local/share/tempview/firmware/$NAME"
ssh "$PI" "mosquitto_pub \$(cat ~/.config/mosquitto_sub) -r -t cmnd/$ID/set -m '{\"version\":\"$VER\",\"ota\":\"/firmware/$NAME\"}'"
echo "update to $VER requested for '$ID'. Follow it with:"
echo "  ssh $PI 'mosquitto_sub \$(cat ~/.config/mosquitto_sub) -t tele/$ID/STATE -v'"

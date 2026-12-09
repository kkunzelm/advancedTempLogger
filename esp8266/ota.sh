#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Over-the-air update of one sensor:  ./ota.sh <sensor-id> [image.bin]   e.g.  ./ota.sh balcony
# 1. copies the image to the Pi, where tempview serves it at http://<pi>:8086/firmware/<file>
# 2. publishes the retained message cmnd/<id>/set = {"version":"<v>","ota":"/firmware/<file>"}
# The sensor sees it at its next command check (once an hour, at a send), downloads the image
# (MD5-checked), restarts and reports the new version on tele/<id>/STATE. The message may stay:
# a sensor that already runs <v> ignores it. PI=<ssh host> names the Pi (default raspberrypi).
# Stop at the first command that fails: if the copy to the Pi fails, no update
# request must be published for a file that is not there.
set -e
# Work in the folder of this script (the image is looked for in out/).
cd "$(dirname "$0")"
# The sensor id is required. Without it: print how to call the script and stop.
[ -n "$1" ] || { echo "usage: $0 <sensor-id> [image.bin]"; exit 1; }
# The sensor id is the middle part of its MQTT topics (cmnd/<id>/set).
ID=$1
# The image: the second argument, or else the newest file in out/.
BIN=${2:-$(ls -t out/tempsensor-*.bin | head -1)}
# The ssh name of the Pi. Set the variable PI to use another name.
PI=${PI:-raspberrypi}
# File name without the folder, e.g. tempsensor-1.0.1.bin
NAME=$(basename "$BIN")
# Cut the version out of the file name: the text between 'tempsensor-' and '.bin'.
# sed -n ... p prints only if the name has that form; otherwise VER stays empty.
VER=$(echo "$NAME" | sed -n 's/^tempsensor-\(.*\)\.bin$/\1/p')
# No version found = wrong file name. Stop, because the sensor compares this
# version with its own to decide whether it has to update.
[ -n "$VER" ] || { echo "image name must be tempsensor-<version>.bin"; exit 1; }
# Make sure the folder for images exists on the Pi (tempview serves it).
ssh "$PI" mkdir -p .local/share/tempview/firmware
# -q: no progress bar.
scp -q "$BIN" "$PI:.local/share/tempview/firmware/$NAME"
# Publish the update request on the Pi's broker.
#   \$(cat ~/.config/mosquitto_sub)  the MQTT login, read on the Pi (the backslash
#                                     keeps this machine from running it)
#   -r   retained: the broker keeps the message until the sleeping sensor asks
#   -t   the topic,  -m  the message (JSON with version and path of the image)
ssh "$PI" "mosquitto_pub \$(cat ~/.config/mosquitto_sub) -r -t cmnd/$ID/set -m '{\"version\":\"$VER\",\"ota\":\"/firmware/$NAME\"}'"
echo "update to $VER requested for '$ID'. Follow it with:"
echo "  ssh $PI 'mosquitto_sub \$(cat ~/.config/mosquitto_sub) -t tele/$ID/STATE -v'"

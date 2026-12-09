#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Download the Tasmota image, the CC2652 coordinator hex and the Berry flasher into firmware/.
# Stop at the first download that fails.
set -e
# Go to the folder firmware/ next to scripts/; everything is saved there.
# That folder is kept out of git (see .gitignore).
cd "$(dirname "$0")/../firmware"
# Start of the address of the Tasmota files on GitHub (development branch).
R=https://raw.githubusercontent.com/arendst/Tasmota/development
# The Tasmota image for the bridge (ESP32 part).
# curl options, used for all downloads here:
#   -f  treat an error page of the server as a failure
#   -s  no progress meter,  -S  but still show error messages
#   -L  follow redirects
#   -O  save under the file's own name
curl -fsSLO http://ota.tasmota.com/tasmota32/release/tasmota32-zbbrdgpro.factory.bin
# The firmware for the Zigbee chip (CC2652P) of the bridge.
curl -fsSLO $R/tools/fw_SonoffZigbeeBridgePro_cc2652/SonoffZBPro_coord_20240710.hex
# The three Berry scripts of the flasher for the Zigbee chip.
for f in cc2652_flasher.be intelhex.be sonoff_zb_pro_flasher.be; do
  curl -fsSLO $R/tasmota/berry/zigbee/$f
done
ls -l
# What kind of file each one is (a failed download would show as text).
file ./*

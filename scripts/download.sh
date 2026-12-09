#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Download the Tasmota image, the CC2652 coordinator hex and the Berry flasher into firmware/.
set -e
cd "$(dirname "$0")/../firmware"
R=https://raw.githubusercontent.com/arendst/Tasmota/development
curl -fsSLO http://ota.tasmota.com/tasmota32/release/tasmota32-zbbrdgpro.factory.bin
curl -fsSLO $R/tools/fw_SonoffZigbeeBridgePro_cc2652/SonoffZBPro_coord_20240710.hex
for f in cc2652_flasher.be intelhex.be sonoff_zb_pro_flasher.be; do
  curl -fsSLO $R/tasmota/berry/zigbee/$f
done
ls -l
file ./*

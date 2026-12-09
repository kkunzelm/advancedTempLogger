#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Compile tempsensor for the Wemos D1 mini; writes out/tempsensor-<version>.bin
#   ./build.sh            compile
#   ./build.sh upload     compile and flash over USB (/dev/ttyUSB0, or PORT=/dev/ttyUSBx)
# Uses the arduino-cli in build-env/ (extracted from the Arduino IDE AppImage, see README.md),
# the ESP8266 core in ~/.arduino15 and the libraries in build-env/user/libraries.
set -e
cd "$(dirname "$0")"
CLI="build-env/arduino-cli --config-file build-env/arduino-cli.yaml"
# Generic ESP8266 with a 2 MB layout although the D1 mini has 4 MB: the SDK keeps its Wi-Fi settings
# in the last sectors of the configured size, and on boards that ran an older firmware for years those sectors at the
# 4 MB end can be worn out (the old firmware rewrote them at every wake for years; 0x3FE000 no longer erases).
# With 2 MB they sit at 0x1FC000-0x1FFFFF, which the old firmware never wrote. ~990 KB for OTA images.
FQBN="esp8266:esp8266:generic:eesz=2M64,FlashMode=dio,ResetMethod=nodemcu,CrystalFreq=26,led=2,ip=lm2f"
VER=$(sed -n 's/^#define FW_VERSION "\(.*\)"/\1/p' tempsensor/tempsensor.ino)
mkdir -p out
$CLI compile --fqbn "$FQBN" ${DEBUG:+--build-property "compiler.cpp.extra_flags=-DDEBUG=$DEBUG"} \
    --output-dir build-env/build tempsensor
cp build-env/build/tempsensor.ino.bin "out/tempsensor-$VER.bin"
echo "-> out/tempsensor-$VER.bin ($(stat -c %s "out/tempsensor-$VER.bin") bytes)"
if [ "$1" = upload ]; then
    $CLI upload --fqbn "$FQBN" -p "${PORT:-/dev/ttyUSB0}" --input-dir build-env/build tempsensor
fi

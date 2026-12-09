#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Compile tempsensor for the Wemos D1 mini; writes out/tempsensor-<version>.bin
#   ./build.sh            compile
#   ./build.sh upload     compile and flash over USB (/dev/ttyUSB0, or PORT=/dev/ttyUSBx)
# Uses the arduino-cli in build-env/ (extracted from the Arduino IDE AppImage, see README.md),
# the ESP8266 core in ~/.arduino15 and the libraries in build-env/user/libraries.
# Stop at the first command that fails. Without this the script would go on
# and, for example, copy an old image although the compile step failed.
set -e
# Work in the folder of this script, so that the relative paths below
# (build-env/, tempsensor/, out/) are right from wherever it is called.
cd "$(dirname "$0")"
# The compiler front end and its settings file, kept in one variable because
# it is used twice below (compile and upload).
CLI="build-env/arduino-cli --config-file build-env/arduino-cli.yaml"
# Generic ESP8266 with a 2 MB layout although the D1 mini has 4 MB: the SDK keeps its Wi-Fi settings
# in the last sectors of the configured size, and on boards that ran an older firmware for years those sectors at the
# 4 MB end can be worn out (the old firmware rewrote them at every wake for years; 0x3FE000 no longer erases).
# With 2 MB they sit at 0x1FC000-0x1FFFFF, which the old firmware never wrote. ~990 KB for OTA images.
# FQBN = the full board name for arduino-cli: package:architecture:board,
# followed by the board options (the ones the Arduino IDE shows under Tools):
#   eesz=2M64            flash layout for 2 MB (reason: see above)
#   FlashMode=dio        how the flash chip is talked to
#   ResetMethod=nodemcu  reset circuit of the D1 mini type boards
#   CrystalFreq=26       crystal of 26 MHz
#   led=2                the built-in LED is on GPIO2
#   ip=lm2f              variant of the network library
FQBN="esp8266:esp8266:generic:eesz=2M64,FlashMode=dio,ResetMethod=nodemcu,CrystalFreq=26,led=2,ip=lm2f"
# Take the version number out of the sketch: the text between the quotes in
# the line  #define FW_VERSION "..."  . It becomes part of the file name,
# and ota.sh later reads the version back from that file name.
VER=$(sed -n 's/^#define FW_VERSION "\(.*\)"/\1/p' tempsensor/tempsensor.ino)
# Folder for the finished images (-p: no error if it is already there).
mkdir -p out
# Compile. If the variable DEBUG is set (e.g. DEBUG=0 ./build.sh) its value is
# handed to the compiler as -DDEBUG=<value>; DEBUG=0 switches the serial output
# of the sketch off. Without the variable the sketch uses its own default.
# --output-dir: where arduino-cli puts its results.
$CLI compile --fqbn "$FQBN" ${DEBUG:+--build-property "compiler.cpp.extra_flags=-DDEBUG=$DEBUG"} \
    --output-dir build-env/build tempsensor
cp build-env/build/tempsensor.ino.bin "out/tempsensor-$VER.bin"
# stat -c %s prints the size in bytes.
echo "-> out/tempsensor-$VER.bin ($(stat -c %s "out/tempsensor-$VER.bin") bytes)"
# Only with the word 'upload' as first argument: flash over USB as well.
# The port is /dev/ttyUSB0 unless the variable PORT names another one.
if [ "$1" = upload ]; then
    $CLI upload --fqbn "$FQBN" -p "${PORT:-/dev/ttyUSB0}" --input-dir build-env/build tempsensor
fi

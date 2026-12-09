#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Show the D1 mini's serial log (115200 baud) with time stamps; Ctrl+C ends.
   conda run --no-capture-output -n zbbridge python -I monitor.py [--port /dev/ttyUSB0] [--seconds N]
DTR/RTS are set inactive, but Linux still pulses them when the port opens: that resets an ESP that is
awake (e.g. running the setup portal) and wakes a sleeping one. Do not open it during portal setup."""
import argparse
import time

import serial

ap = argparse.ArgumentParser()
ap.add_argument("--port", default="/dev/ttyUSB0")
ap.add_argument("--seconds", type=float, default=0, help="stop after N s (0 = run until Ctrl+C)")
a = ap.parse_args()
s = serial.Serial()
s.port, s.baudrate, s.timeout = a.port, 115200, 0.2
s.dtr = s.rts = False
s.open()
t0, line = time.time(), b""
try:
    while not a.seconds or time.time() - t0 < a.seconds:
        line += s.read(256)
        while b"\n" in line:
            l, line = line.split(b"\n", 1)
            print(time.strftime("%H:%M:%S"), l.decode("utf-8", "replace").rstrip(), flush=True)
except KeyboardInterrupt:
    pass

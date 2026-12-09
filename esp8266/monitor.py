#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Show the D1 mini's serial log (115200 baud) with time stamps; Ctrl+C ends.
   conda run --no-capture-output -n zbbridge python -I monitor.py [--port /dev/ttyUSB0] [--seconds N]
DTR/RTS are set inactive, but Linux still pulses them when the port opens: that resets an ESP that is
awake (e.g. running the setup portal) and wakes a sleeping one. Do not open it during portal setup."""
# argparse: the options --port and --seconds
import argparse
# time: time stamps and the optional time limit
import time

# serial = the package pyserial (not part of Python itself)
import serial

ap = argparse.ArgumentParser()
ap.add_argument("--port", default="/dev/ttyUSB0")
ap.add_argument("--seconds", type=float, default=0, help="stop after N s (0 = run until Ctrl+C)")
a = ap.parse_args()
# Create the port object WITHOUT opening it yet: the control lines must be set first.
s = serial.Serial()
# Port name, 115200 bit/s (the speed the sensor prints at), and a read timeout
# of 0.2 s so that Ctrl+C and the time limit are noticed quickly.
s.port, s.baudrate, s.timeout = a.port, 115200, 0.2
# DTR and RTS are the two lines the adapter uses to reset the board. Set both
# inactive before opening, to disturb the board as little as possible
# (see the note at the top: a short pulse still happens).
s.dtr = s.rts = False
s.open()
# t0 = start time for --seconds; line = bytes received so far that do not end in a line break yet.
t0, line = time.time(), b""
# Read until the time is up (or for ever if --seconds is 0); Ctrl+C ends it quietly.
try:
    while not a.seconds or time.time() - t0 < a.seconds:
        # Add what arrived (at most 256 bytes, or nothing after 0.2 s).
        line += s.read(256)
        # Print every complete line with the PC's clock in front. A rest without
        # line break stays in `line` until its end arrives.
        while b"\n" in line:
            l, line = line.split(b"\n", 1)
            print(time.strftime("%H:%M:%S"), l.decode("utf-8", "replace").rstrip(), flush=True)
# Ctrl+C is the normal way to stop: no error message.
except KeyboardInterrupt:
    pass

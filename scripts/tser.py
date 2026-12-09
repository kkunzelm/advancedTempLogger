# SPDX-License-Identifier: GPL-2.0-or-later
"""Send Tasmota console commands over the serial line and print the log.

Usage: python -I scripts/tser.py [--wait SECONDS] "Cmd 1" ["Cmd 2" ...]
"""
import sys
import time

import serial

wait = 3.0
args = sys.argv[1:]
if args and args[0] == "--wait":
    wait = float(args[1])
    args = args[2:]

s = serial.Serial("/dev/ttyUSB0", 115200, timeout=0.2)
s.reset_input_buffer()
out = b""
for cmd in args:
    s.write(cmd.encode() + b"\r\n")
    t = time.time()
    while time.time() - t < wait:
        out += s.read(4096)
print(out.decode(errors="replace"))

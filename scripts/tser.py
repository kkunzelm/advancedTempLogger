# SPDX-License-Identifier: GPL-2.0-or-later
"""Send Tasmota console commands over the serial line and print the log.

Usage: python -I scripts/tser.py [--wait SECONDS] "Cmd 1" ["Cmd 2" ...]
"""
# sys: the command line arguments
import sys
# time: to wait a fixed number of seconds for the answer
import time

# serial = the package pyserial (not part of Python itself): talks to the USB adapter
import serial

# How long to listen after each command, in seconds. Tasmota answers in its log,
# there is no 'end of answer' sign, so the script simply listens for a while.
wait = 3.0
# Everything after the script name: an optional --wait and the commands.
args = sys.argv[1:]
# '--wait 10' as the first two arguments changes the listening time;
# the remaining arguments are the commands.
if args and args[0] == "--wait":
    wait = float(args[1])
    args = args[2:]

# Open the adapter: first USB serial port, 115200 bit/s (the speed of the Tasmota
# console). timeout=0.2: a read gives up after 0.2 s, so the loop below can check the clock.
s = serial.Serial("/dev/ttyUSB0", 115200, timeout=0.2)
# Throw away what arrived before we asked anything.
s.reset_input_buffer()
# Everything the bridge sends is collected here, as raw bytes.
out = b""
for cmd in args:
    # Send the command, ended with carriage return + line feed like the Enter key.
    s.write(cmd.encode() + b"\r\n")
    # Listen for `wait` seconds and collect whatever comes (up to 4096 bytes per read).
    t = time.time()
    while time.time() - t < wait:
        out += s.read(4096)
# Show the collected text. Bytes that are not valid text are shown as a
# replacement sign instead of stopping the script.
print(out.decode(errors="replace"))

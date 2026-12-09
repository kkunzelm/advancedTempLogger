#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Read or set the Zigbee reporting configuration of sleepy sensors through Tasmota (MQTT).

A battery sensor only listens for a few seconds after it has sent something. So this script
waits for a message from each sensor on tele/<topic>/SENSOR and then at once publishes the
ZbSend commands to cmnd/<topic>/ZbSend, one per cluster (Tasmota allows one cluster per
command). It prints every answer (ReadConfigResponse / ConfigResponse) and tries again on the
sensor's next message until every cluster has answered (or --tries is used up).

MQTT login is taken from ~/.config/mosquitto_sub (lines "-h host", "-u user", "-P password"),
the password is never printed. Standard library only.

  python3 -I zbconfig.py read  Livingroom Bedroom
  python3 -I zbconfig.py write Livingroom Bedroom
"""
# argparse: command line (read/write, sensor names, options)
import argparse
# json: MQTT messages of Tasmota are JSON text
import json
# subprocess: runs the programs mosquitto_sub and mosquitto_pub
import subprocess
# sys: exit code
import sys
# time: clock for the log lines, the timeout and the pauses
import time
# Path: the path of the login file
from pathlib import Path

# Desired reporting (values in Tasmota units: °C, %, %). Differs from Tasmota's
# pairing defaults (temperature 0.5 °C, humidity 1 %, battery about every 30 min).
# Meaning of the three numbers per value:
#   MinInterval       never report more often than this (seconds)
#   MaxInterval       report at least this often, even without a change (seconds)
#   ReportableChange  report when the value moved by this much
# So: temperature at a change of 0.2 °C, at most once a minute, at least hourly;
# humidity at 2 %; battery at 5 %, at most hourly, at least every 6 hours.
CONFIG = {
    "Temperature": {"MinInterval": 60, "MaxInterval": 3600, "ReportableChange": 0.2},
    "Humidity": {"MinInterval": 60, "MaxInterval": 3600, "ReportableChange": 2},
    "BatteryPercentage": {"MinInterval": 3600, "MaxInterval": 21600, "ReportableChange": 5},
}
# The login file of mosquitto_sub. Reading it here keeps the password out of
# this script and out of its command line.
OPTS = Path.home() / ".config/mosquitto_sub"


# Turn the login file into a list of arguments. A line '-h localhost' becomes
# the two arguments '-h' and 'localhost'; a line with only a flag becomes one.
# The same list is used for mosquitto_sub and mosquitto_pub.
def login_args():
    args = []
    for line in OPTS.read_text().splitlines():
        line = line.strip()
        if line:
            flag, _, value = line.partition(" ")
            args += [flag, value] if value else [flag]
    return args


# Print with the time in front, at once (flush), so the lines appear while it waits.
def log(*a):
    print(time.strftime("%H:%M:%S"), *a, flush=True)


def main():
    # action: 'read' shows the current settings, 'write' sets them to CONFIG.
    # devices: one or more sensor names as given with ZbName.
    # --topic: the MQTT topic of the bridge (another one for a second bridge).
    # --tries: how many wake-ups of a sensor are used before giving up on it.
    # --timeout: total time limit in seconds (default one hour: sensors may sleep long).
    ap = argparse.ArgumentParser()
    ap.add_argument("action", choices=["read", "write"])
    ap.add_argument("devices", nargs="+")
    ap.add_argument("--topic", default="zbbridge")
    ap.add_argument("--tries", type=int, default=4, help="attempts per device")
    ap.add_argument("--timeout", type=int, default=3600, help="give up after this many seconds")
    args = ap.parse_args()

    # Book-keeping per sensor:
    #   todo       the values that have not been answered yet
    #   tries      how often commands were sent to it
    #   last_sent  when (clock time in seconds) they were sent last
    login = login_args()
    todo = {d: set(CONFIG) for d in args.devices}   # clusters still without an answer
    tries = {d: 0 for d in args.devices}
    last_sent = {d: 0.0 for d in args.devices}
    # Listen to three topics of the bridge at once: the sensor messages, and the two
    # RESULT topics where errors and command replies appear. -v makes mosquitto_sub
    # print the topic in front of each message, so they can be told apart.
    # errors='replace': a broken character must not stop the script.
    sub = subprocess.Popen(["mosquitto_sub", *login, "-v", "-t", f"tele/{args.topic}/SENSOR",
                            "-t", f"tele/{args.topic}/RESULT", "-t", f"stat/{args.topic}/RESULT"],
                           stdout=subprocess.PIPE, text=True, errors="replace")
    # Start of the clock for --timeout.
    start = time.time()
    log(f"{args.action}: waiting for messages from {', '.join(args.devices)} …")
    # One loop turn per received message. The loop sleeps inside mosquitto_sub
    # until something arrives, so the timeout is only checked when a message comes.
    try:
        for line in sub.stdout:
            if time.time() - start > args.timeout:
                log("timeout")
                break
            topic, _, payload = line.partition(" ")
            # Not a sensor message: show it (shortened to 300 characters), except the plain
            # 'ZbSend Done' confirmations, which would only fill the screen.
            if not topic.endswith("/SENSOR"):
                if '"ZbSend":"Done"' not in payload:
                    log(f"{topic}: {payload.strip()[:300]}")  # errors, ZbResponse etc.
                continue
            # Sensor messages are wrapped in 'ZbReceived'. Anything that is not JSON is skipped.
            try:
                msg = json.loads(payload).get("ZbReceived") or {}
            except ValueError:
                continue
            for name, data in msg.items():
                # Prefer the friendly name; fall back to the key (the short address).
                name = data.get("Name") or name
                if name not in todo:
                    continue
                # An answer to our command has a key with 'Config' in it (ReadConfig... or Config...).
                # Show it, and tick off every value whose name appears in that answer.
                for key in [k for k in data if "Config" in k]:
                    if True:
                        log(f"{name} {key}: {json.dumps(data[key])}")
                        for attr in list(todo[name]):
                            if attr in json.dumps(data[key]):
                                todo[name].discard(attr)
                # A message that carries a '...Response' is the answer itself. The sensor is then
                # busy with us already; do not send the commands a second time.
                if key_found := [k for k in data if k.endswith("Response")]:
                    continue  # an answer, not a new wake-up
                # Nothing to send if: all values are answered, or the tries are used up, or we
                # sent less than 20 s ago (one wake-up often brings several messages).
                if not todo[name] or tries[name] >= args.tries or time.time() - last_sent[name] < 20:
                    continue
                # The sensor has just sent something, so it listens for a few seconds: send now.
                tries[name] += 1
                last_sent[name] = time.time()
                # Show what woke it (the keys of the message without the fixed ones, at most 60
                # characters) and what is sent.
                log(f"{name} awake ({', '.join(k for k in data if k not in ('Device', 'Name', 'Endpoint', 'LinkQuality'))[:60]}), "
                    f"sending {args.action} for {', '.join(sorted(todo[name]))} (try {tries[name]})")
                # One ZbSend command per value: Tasmota takes only one cluster per command.
                # read  : ask the sensor for its current reporting settings
                # write : send the settings from CONFIG
                # check=True: stop with an error if mosquitto_pub fails (e.g. wrong login).
                for attr in sorted(todo[name]):
                    if args.action == "read":
                        payload = {"Device": name, "ReadConfig": {attr: True}}
                    else:
                        payload = {"Device": name, "Config": {attr: CONFIG[attr]}}
                    subprocess.run(["mosquitto_pub", *login, "-t", f"cmnd/{args.topic}/ZbSend",
                                    "-m", json.dumps(payload)], check=True)
            # Finished when every sensor is either fully answered or out of tries, AND the last
            # command is more than 30 s old (late answers still get counted until then).
            if all(not t or tries[d] >= args.tries for d, t in todo.items()) and \
                    all(time.time() - last_sent[d] > 30 for d in todo):
                break
    # Always end the listening program, also after an error or Ctrl+C.
    finally:
        sub.terminate()
    # Summary per sensor. Note: a successful write is answered with an empty
    # ConfigResponse, which names no value and therefore ticks nothing off; a write
    # can thus report 'no answer' although it worked. Check with 'read'.
    for d, t in todo.items():
        log(f"{d}: " + ("all answered" if not t else f"no answer for {', '.join(sorted(t))}"))
    # Exit code 0 = every value answered, 1 = something is missing.
    return 0 if not any(todo.values()) else 1


if __name__ == "__main__":
    sys.exit(main())

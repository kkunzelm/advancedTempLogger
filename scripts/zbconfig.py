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
import argparse
import json
import subprocess
import sys
import time
from pathlib import Path

# Desired reporting (values in Tasmota units: °C, %, %). Differs from Tasmota's
# pairing defaults (temperature 0.5 °C, humidity 1 %, battery about every 30 min).
CONFIG = {
    "Temperature": {"MinInterval": 60, "MaxInterval": 3600, "ReportableChange": 0.2},
    "Humidity": {"MinInterval": 60, "MaxInterval": 3600, "ReportableChange": 2},
    "BatteryPercentage": {"MinInterval": 3600, "MaxInterval": 21600, "ReportableChange": 5},
}
OPTS = Path.home() / ".config/mosquitto_sub"


def login_args():
    args = []
    for line in OPTS.read_text().splitlines():
        line = line.strip()
        if line:
            flag, _, value = line.partition(" ")
            args += [flag, value] if value else [flag]
    return args


def log(*a):
    print(time.strftime("%H:%M:%S"), *a, flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("action", choices=["read", "write"])
    ap.add_argument("devices", nargs="+")
    ap.add_argument("--topic", default="zbbridge")
    ap.add_argument("--tries", type=int, default=4, help="attempts per device")
    ap.add_argument("--timeout", type=int, default=3600, help="give up after this many seconds")
    args = ap.parse_args()

    login = login_args()
    todo = {d: set(CONFIG) for d in args.devices}   # clusters still without an answer
    tries = {d: 0 for d in args.devices}
    last_sent = {d: 0.0 for d in args.devices}
    sub = subprocess.Popen(["mosquitto_sub", *login, "-v", "-t", f"tele/{args.topic}/SENSOR",
                            "-t", f"tele/{args.topic}/RESULT", "-t", f"stat/{args.topic}/RESULT"],
                           stdout=subprocess.PIPE, text=True, errors="replace")
    start = time.time()
    log(f"{args.action}: waiting for messages from {', '.join(args.devices)} …")
    try:
        for line in sub.stdout:
            if time.time() - start > args.timeout:
                log("timeout")
                break
            topic, _, payload = line.partition(" ")
            if not topic.endswith("/SENSOR"):
                if '"ZbSend":"Done"' not in payload:
                    log(f"{topic}: {payload.strip()[:300]}")  # errors, ZbResponse etc.
                continue
            try:
                msg = json.loads(payload).get("ZbReceived") or {}
            except ValueError:
                continue
            for name, data in msg.items():
                name = data.get("Name") or name
                if name not in todo:
                    continue
                for key in [k for k in data if "Config" in k]:
                    if True:
                        log(f"{name} {key}: {json.dumps(data[key])}")
                        for attr in list(todo[name]):
                            if attr in json.dumps(data[key]):
                                todo[name].discard(attr)
                if key_found := [k for k in data if k.endswith("Response")]:
                    continue  # an answer, not a new wake-up
                if not todo[name] or tries[name] >= args.tries or time.time() - last_sent[name] < 20:
                    continue
                tries[name] += 1
                last_sent[name] = time.time()
                log(f"{name} awake ({', '.join(k for k in data if k not in ('Device', 'Name', 'Endpoint', 'LinkQuality'))[:60]}), "
                    f"sending {args.action} for {', '.join(sorted(todo[name]))} (try {tries[name]})")
                for attr in sorted(todo[name]):
                    if args.action == "read":
                        payload = {"Device": name, "ReadConfig": {attr: True}}
                    else:
                        payload = {"Device": name, "Config": {attr: CONFIG[attr]}}
                    subprocess.run(["mosquitto_pub", *login, "-t", f"cmnd/{args.topic}/ZbSend",
                                    "-m", json.dumps(payload)], check=True)
            if all(not t or tries[d] >= args.tries for d, t in todo.items()) and \
                    all(time.time() - last_sent[d] > 30 for d in todo):
                break
    finally:
        sub.terminate()
    for d, t in todo.items():
        log(f"{d}: " + ("all answered" if not t else f"no answer for {', '.join(sorted(t))}"))
    return 0 if not any(todo.values()) else 1


if __name__ == "__main__":
    sys.exit(main())

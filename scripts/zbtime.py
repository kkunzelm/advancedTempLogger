#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Experiment (2026-11-29): complete Tasmota's answer to the sensors' time requests.

The AirGuard TH sensors read the Zigbee Time cluster (0x000A) every ~15 min, asking for Time,
TimeZone, LocalTime, DstStart, DstEnd and DstShift. Tasmota's auto-responder answers only Time,
TimeZone and LocalTime and silently leaves out the DST attributes. This service answers the
missing ones right after each request (ZbSend "Response" over MQTT), and logs every time
request to ~/.local/share/tempview/zbtime.log, to see whether the sensors then ask less often.

DST rule: EU (last Sunday of March 01:00 UTC to last Sunday of October 01:00 UTC); DstStart and
DstEnd are given for the DST period that has not ended yet, as seconds since 2000-01-01 UTC.

MQTT login from ~/.config/mosquitto_sub (never printed). Standard library only.

  python3 -I zbtime.py [--topic zbbridge] [--log-only]
"""
import argparse
import json
import subprocess
import sys
import time
from datetime import datetime, timedelta, timezone
from pathlib import Path

OPTS = Path.home() / ".config/mosquitto_sub"
LOG = Path.home() / ".local/share/tempview/zbtime.log"
ZIGBEE_EPOCH = datetime(2000, 1, 1, tzinfo=timezone.utc)
DST_SHIFT = 3600
ATTR = {3: "0003", 4: "0004", 5: "0005"}  # DstStart, DstEnd, DstShift


def login_args():
    args = []
    for line in OPTS.read_text().splitlines():
        line = line.strip()
        if line:
            flag, _, value = line.partition(" ")
            args += [flag, value] if value else [flag]
    return args


def last_sunday(year, month):
    d = datetime(year, month + 1, 1, 1, tzinfo=timezone.utc) - timedelta(days=1)
    return d - timedelta(days=(d.weekday() + 1) % 7)


def dst_period(now):
    for year in (now.year, now.year + 1):
        start, end = last_sunday(year, 3), last_sunday(year, 10)
        if now < end:
            return start, end
    raise RuntimeError("unreachable")


def zsec(dt):
    return int((dt - ZIGBEE_EPOCH).total_seconds())


def log(text):
    line = time.strftime("%Y-%m-%dT%H:%M:%S%z ") + text
    print(line, flush=True)
    with open(LOG, "a") as fh:
        fh.write(line + "\n")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--topic", default="zbbridge")
    ap.add_argument("--log-only", action="store_true", help="only log the requests, do not answer")
    args = ap.parse_args()
    login = login_args()
    LOG.parent.mkdir(parents=True, exist_ok=True)
    log(f"start ({'log only' if args.log_only else 'answering DST attributes'})")
    while True:
        sub = subprocess.Popen(["mosquitto_sub", *login, "-t", f"tele/{args.topic}/SENSOR", "-k", "60"],
                               stdout=subprocess.PIPE, text=True, errors="replace")
        for line in sub.stdout:
            try:
                msg = json.loads(line).get("ZbReceived") or {}
            except ValueError:
                continue
            for name, data in msg.items():
                if data.get("Cluster") != 10 or "Read" not in data:
                    continue
                wanted = [a for a in data["Read"] if a in ATTR]
                dev = data.get("Device") or name
                if not wanted or args.log_only:
                    log(f"{data.get('Name', name)} time request {data['Read']}, not answered")
                    continue
                start, end = dst_period(datetime.now(timezone.utc))
                values = {3: zsec(start), 4: zsec(end), 5: DST_SHIFT}
                payload = {"Device": dev, "Cluster": "0x000A", "Endpoint": data.get("Endpoint", 1),
                           "Response": {f"000A/{ATTR[a]}": values[a] for a in wanted}}
                subprocess.run(["mosquitto_pub", *login, "-t", f"cmnd/{args.topic}/ZbSend",
                                "-m", json.dumps(payload)], check=False)
                log(f"{data.get('Name', name)} time request {data['Read']}, answered "
                    f"DstStart={start:%Y-%m-%d %H:%M}Z DstEnd={end:%Y-%m-%d %H:%M}Z DstShift={DST_SHIFT}")
        sub.wait()
        time.sleep(10)


if __name__ == "__main__":
    sys.exit(main())

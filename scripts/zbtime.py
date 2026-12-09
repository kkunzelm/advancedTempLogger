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
# argparse: the options --topic and --log-only
import argparse
# json: MQTT messages of Tasmota are JSON text
import json
# subprocess: runs the programs mosquitto_sub and mosquitto_pub
import subprocess
# sys: exit code
import sys
# time: time stamps of the log, pause before reconnecting
import time
# datetime: the calendar arithmetic for the daylight saving dates
from datetime import datetime, timedelta, timezone
# Path: paths of the login file and the log file
from pathlib import Path

# The login file of mosquitto_sub (host, user, password); never printed.
OPTS = Path.home() / ".config/mosquitto_sub"
# Every time request is written to this file (and to the screen).
LOG = Path.home() / ".local/share/tempview/zbtime.log"
# Zigbee counts time in seconds since 1 January 2000, 00:00 UTC.
ZIGBEE_EPOCH = datetime(2000, 1, 1, tzinfo=timezone.utc)
# Summer time is one hour ahead: 3600 seconds.
DST_SHIFT = 3600
# The three attributes of the Time cluster that Tasmota does not answer:
# number in the request -> four-digit id used in the answer.
ATTR = {3: "0003", 4: "0004", 5: "0005"}  # DstStart, DstEnd, DstShift


# Turn the login file into a list of arguments: a line '-h localhost' becomes
# '-h' and 'localhost'. Used for mosquitto_sub and mosquitto_pub.
def login_args():
    args = []
    for line in OPTS.read_text().splitlines():
        line = line.strip()
        if line:
            flag, _, value = line.partition(" ")
            args += [flag, value] if value else [flag]
    return args


# The last Sunday of a month at 01:00 UTC (the moment the EU changes the clocks).
# Step 1: first day of the NEXT month at 01:00, minus one day = last day of the month.
# Step 2: go back to the Sunday. weekday() is 0 for Monday ... 6 for Sunday, so
# (weekday + 1) % 7 is the number of days since the last Sunday (0 on a Sunday).
# Only used with March and October, so month + 1 never runs past December.
def last_sunday(year, month):
    d = datetime(year, month + 1, 1, 1, tzinfo=timezone.utc) - timedelta(days=1)
    return d - timedelta(days=(d.weekday() + 1) % 7)


# Start and end of the summer time period that has not ended yet: this year's,
# or after the end of October already next year's.
def dst_period(now):
    for year in (now.year, now.year + 1):
        start, end = last_sunday(year, 3), last_sunday(year, 10)
        if now < end:
            return start, end
    raise RuntimeError("unreachable")


# A date as Zigbee time: whole seconds since the Zigbee epoch.
def zsec(dt):
    return int((dt - ZIGBEE_EPOCH).total_seconds())


# One line with local time and UTC offset in front, to the screen and to the log file.
def log(text):
    line = time.strftime("%Y-%m-%dT%H:%M:%S%z ") + text
    print(line, flush=True)
    with open(LOG, "a") as fh:
        fh.write(line + "\n")


def main():
    # --topic: the MQTT topic of the bridge. --log-only: watch and log, send nothing.
    ap = argparse.ArgumentParser()
    ap.add_argument("--topic", default="zbbridge")
    ap.add_argument("--log-only", action="store_true", help="only log the requests, do not answer")
    args = ap.parse_args()
    login = login_args()
    LOG.parent.mkdir(parents=True, exist_ok=True)
    log(f"start ({'log only' if args.log_only else 'answering DST attributes'})")
    # Run for ever: if mosquitto_sub ends (broker restarted, network gone), wait 10 s
    # and start it again.
    while True:
        # Listen to the sensor messages of the bridge. -k 60: keep-alive of 60 seconds,
        # so a dead connection is noticed.
        sub = subprocess.Popen(["mosquitto_sub", *login, "-t", f"tele/{args.topic}/SENSOR", "-k", "60"],
                               stdout=subprocess.PIPE, text=True, errors="replace")
        for line in sub.stdout:
            # Sensor messages are wrapped in 'ZbReceived'; anything that is not JSON is skipped.
            try:
                msg = json.loads(line).get("ZbReceived") or {}
            except ValueError:
                continue
            for name, data in msg.items():
                # Only requests to read the Time cluster matter here (cluster 10 = 0x000A).
                if data.get("Cluster") != 10 or "Read" not in data:
                    continue
                # Of the attributes the sensor asked for, the ones we answer (3, 4, 5).
                wanted = [a for a in data["Read"] if a in ATTR]
                # Address the answer to the device (short address), or to the name if there is none.
                dev = data.get("Device") or name
                # Nothing of ours was asked for, or we only watch: log it and go on.
                if not wanted or args.log_only:
                    log(f"{data.get('Name', name)} time request {data['Read']}, not answered")
                    continue
                start, end = dst_period(datetime.now(timezone.utc))
                values = {3: zsec(start), 4: zsec(end), 5: DST_SHIFT}
                # The answer as a Tasmota ZbSend command: a 'Response' in the Time cluster, to the
                # same endpoint the request came from (1 if not given), with only the asked-for
                # attributes, written as cluster/attribute, e.g. 000A/0003.
                payload = {"Device": dev, "Cluster": "0x000A", "Endpoint": data.get("Endpoint", 1),
                           "Response": {f"000A/{ATTR[a]}": values[a] for a in wanted}}
                # Send it at once: the sensor listens only for a moment after asking.
                # check=False: a failed send must not stop the service.
                subprocess.run(["mosquitto_pub", *login, "-t", f"cmnd/{args.topic}/ZbSend",
                                "-m", json.dumps(payload)], check=False)
                log(f"{data.get('Name', name)} time request {data['Read']}, answered "
                    f"DstStart={start:%Y-%m-%d %H:%M}Z DstEnd={end:%Y-%m-%d %H:%M}Z DstShift={DST_SHIFT}")
        # mosquitto_sub has ended: collect it, pause, then the outer loop starts it again.
        sub.wait()
        time.sleep(10)


if __name__ == "__main__":
    sys.exit(main())

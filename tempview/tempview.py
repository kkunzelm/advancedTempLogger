#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""tempview: log Tasmota Zigbee sensor readings from MQTT into CSV files and show them as graphs.

One CSV file per month (YYYY-MM.csv): time,sensor,metric,value  (time = local ISO 8601).

Standard library only. MQTT comes in through `mosquitto_sub`, which reads host, user and
password from its options file ~/.config/mosquitto_sub (one option per line), so no
password lives in this script or on its command line.

  python3 -I tempview.py [--port 8086] [--data DIR] [--topic 'tele/+/SENSOR']

Web page: http://<host>:8086/   JSON: /api/data?hours=24
Event log (Online/Offline, Zigbee joins/leaves, bridge log, restarts): DATA/events-YYYY-MM.log,
last lines as text at /events?lines=300
OTA images for the ESP8266 sensors: /firmware/<name>.bin from DATA/firmware/
"""
import argparse
import json
import os
import csv
import hashlib
from datetime import datetime
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

METRICS = ("Temperature", "Humidity", "Pressure", "BatteryPercentage", "Voltage", "LinkQuality")
TIME_SKEW = 300  # a "Time" more than this far in the future is not trusted
DEFAULT_DATA = Path.home() / ".local/share/tempview"
HERE = Path(__file__).resolve().parent


def log(*a):
    print(time.strftime("%Y-%m-%d %H:%M:%S"), *a, flush=True)


def month_file(data_dir, ts):
    return data_dir / time.strftime("%Y-%m.csv", time.localtime(ts))


def append_rows(data_dir, ts, rows):
    """Append (sensor, metric, value) rows, or (sensor, metric, value, own_ts) rows: readings that
    carry their own time (ESP8266 sensors sending their night readings in the morning) go into
    the month file of that time."""
    data_dir.mkdir(parents=True, exist_ok=True)
    by_ts = {}
    for row in rows:
        by_ts.setdefault(row[3] if len(row) > 3 and row[3] else ts, []).append(row[:3])
    for t, group in by_ts.items():
        f = month_file(data_dir, t)
        new = not f.exists()
        stamp = datetime.fromtimestamp(t).astimezone().isoformat(timespec="seconds")
        with open(f, "a", newline="") as fh:
            w = csv.writer(fh)
            if new:
                w.writerow(["time", "sensor", "metric", "value"])
            for sensor, metric, value in group:
                w.writerow([stamp, sensor, metric, f"{value:g}"])


def read_rows(data_dir, since):
    """Yield (ts, sensor, metric, value) for all rows newer than `since`."""
    first = time.strftime("%Y-%m", time.localtime(since))
    for f in sorted(data_dir.glob("????-??.csv")):
        if f.stem < first:
            continue
        with open(f, newline="") as fh:
            for row in csv.DictReader(fh):
                try:
                    ts = datetime.fromisoformat(row["time"]).timestamp()
                    v = float(row["value"])
                except (KeyError, TypeError, ValueError):
                    continue
                if ts >= since:
                    yield int(ts), row["sensor"], row["metric"], v


def parse_payload(payload, now=None):
    """Yield (sensor, metric, value, ts) from a Tasmota ZbReceived message.

    ts is the reading's own time if the sensor sent one ("Time": epoch seconds, ESP8266 sensors),
    otherwise None (= time of arrival). LinkQuality is measured by the bridge on *every* frame
    (time requests, vendor messages …), so it is only kept when the message also carries a
    real reading."""
    now = now or time.time()
    try:
        msg = json.loads(payload)
    except ValueError:
        return
    if not isinstance(msg, dict):
        return
    for name, data in (msg.get("ZbReceived") or {}).items():
        if not isinstance(data, dict):
            continue
        sensor = data.get("Name") or name
        found = [(m, float(data[m])) for m in METRICS
                 if isinstance(data.get(m), (int, float)) and not isinstance(data.get(m), bool)]
        t = data.get("Time")
        ts = int(t) if isinstance(t, (int, float)) and not isinstance(t, bool) \
            and 1.6e9 < t <= now + TIME_SKEW else None
        if any(m != "LinkQuality" for m, _ in found):
            for m, v in found:
                yield sensor, m, v, ts


def run_sub(args, handle, on_exit=None):
    """Run `mosquitto_sub <args>` forever and call handle(line) for each output line."""
    while True:
        cmd = ["mosquitto_sub", *args, "-k", "60"]
        log("starting:", " ".join(cmd))
        try:
            p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                 errors="replace")  # bad UTF-8 in a frame killed this thread once
        except FileNotFoundError:
            log("mosquitto_sub not found")
            time.sleep(60)
            continue
        for line in p.stdout:
            try:
                handle(line)
            except Exception as e:  # one bad message must not stop the logger
                log("skipped message:", repr(e), line[:200].strip())
        p.wait()
        msg = f"mosquitto_sub exited {p.returncode} {(p.stderr.read() or '').strip()}"
        log(msg)
        if on_exit:
            on_exit(msg)
        time.sleep(10)


def mqtt_loop(data_dir, lock, topic):
    """Store every reading."""
    def handle(line):
        rows = list(parse_payload(line))
        if not rows:
            return
        ts = int(time.time())
        with lock:
            append_rows(data_dir, ts, rows)
        own = {r[3] for r in rows if r[3]}
        log("stored", ", ".join(f"{r[0]} {r[1]}={r[2]:g}" for r in rows),
            *(f"(time {datetime.fromtimestamp(t):%H:%M:%S})" for t in own))
    run_sub(["-t", topic], handle)


# ---- event log: why did a sensor drop out? ---------------------------------------------------
# One text file per month, events-YYYY-MM.log, one line per event:
#   <local time of the Pi>  <device>  <what>
EVENT_TOPICS = ("tele/+/LWT", "tele/+/STATE", "tele/+/RESULT", "stat/+/RESULT", "stat/+/LOGGING")
EVENT_MAX = 1500  # characters per line (a ZbMap answer can be long)


def event_file(data_dir, ts):
    return data_dir / time.strftime("events-%Y-%m.log", time.localtime(ts))


def write_event(data_dir, device, text, ts=None):
    ts = ts or time.time()
    data_dir.mkdir(parents=True, exist_ok=True)
    text = " ".join(text.split())[:EVENT_MAX]
    with open(event_file(data_dir, ts), "a") as fh:
        fh.write(f"{time.strftime('%Y-%m-%d %H:%M:%S', time.localtime(ts))}  {device}  {text}\n")


def event_line(topic, payload, last_state):
    """Return the text to log for one MQTT message, or None to skip it.

    stat/<dev>/LOGGING is the bridge's own log (Tasmota `MqttLog 2`). Its "MQT: <topic> = …" lines
    only repeat what the bridge published, which is either a reading (in the CSV), a STATE (handled
    below) or a RESULT (subscribed directly), so they are dropped.
    A Tasmota STATE (every 5 min) is only logged when the device restarted or Wi-Fi/MQTT reconnected;
    any other STATE (the ESP8266 sensors, hourly) is logged as it is."""
    parts = topic.split("/")
    if len(parts) != 3:
        return None
    _, device, kind = parts
    if kind == "LOGGING":
        rest = payload.split(" ", 1)[1] if payload[:2].isdigit() and " " in payload else payload
        return None if rest.startswith("MQT: ") and " = " in rest else payload
    if kind == "STATE":
        try:
            st = json.loads(payload)
        except ValueError:
            return payload
        wifi = st.get("Wifi") if isinstance(st, dict) else None
        if not isinstance(wifi, dict):
            return "STATE " + payload  # ESP8266 sensor
        now = (st.get("UptimeSec"), wifi.get("LinkCount"), st.get("MqttCount"))
        prev = last_state.get(device)
        last_state[device] = now
        if prev and prev[1:] == now[1:] and (now[0] or 0) >= (prev[0] or 0):
            return None
        why = "first seen" if not prev else \
            "restarted" if (now[0] or 0) < (prev[0] or 0) else "reconnected"
        return (f"STATE ({why}) uptime {st.get('Uptime')}, Wi-Fi {wifi.get('SSId')} "
                f"{wifi.get('Signal')} dBm ch {wifi.get('Channel')}, LinkCount {wifi.get('LinkCount')}, "
                f"Wi-Fi downtime {wifi.get('Downtime')}, MqttCount {st.get('MqttCount')}")
    return f"{kind} {payload}"


def event_loop(data_dir):
    """Log bridge/sensor events (Online/Offline, Zigbee state, bridge log) to events-YYYY-MM.log.
    -R: no stale retained messages at start, so a restart of tempview does not repeat old events."""
    last_state = {}

    def handle(line):
        topic, _, payload = line.rstrip("\n").partition(" ")
        text = event_line(topic, payload, last_state)
        if text:
            write_event(data_dir, topic.split("/")[1] if "/" in topic else topic, text)

    args = ["-v", "-R"]
    for t in EVENT_TOPICS:
        args += ["-t", t]
    write_event(data_dir, "tempview", "event log started")
    run_sub(args, handle, on_exit=lambda msg: write_event(data_dir, "tempview", msg))


def read_events(data_dir, lines=300):
    """The last `lines` lines of this and last month's event files."""
    files = sorted(data_dir.glob("events-????-??.log"))[-2:]
    out = []
    for f in files:
        out += f.read_text(errors="replace").splitlines()
    return "\n".join(out[-lines:]) + "\n"


def summarize(rows, hours, now=None, extra=0):
    """Average `rows` (ts, sensor, metric, value) of the last `hours` (+ `extra` hours of margin,
    for pages that are shown a while after `now`) into at most ~800 buckets per line; also
    return the latest value per sensor and metric."""
    now = int(now or time.time())
    hours = max(1.0, min(hours, 24 * 400))
    since = int(now - (hours + extra) * 3600)
    bucket = max(60, int(hours * 3600 / 800))  # at most ~800 points per line
    sums = {}     # (metric, sensor, bucket) -> [sum, count]
    latest = {}
    for ts, sensor, metric, v in rows:
        latest.setdefault(sensor, {})[metric] = {"value": v, "ts": ts}
        if ts >= since:
            acc = sums.setdefault((metric, sensor, ts // bucket), [0.0, 0])
            acc[0] += v
            acc[1] += 1
    series = {}
    for (metric, sensor, b), (tot, n) in sorted(sums.items(), key=lambda kv: kv[0][2]):
        series.setdefault(metric, {}).setdefault(sensor, []).append([b * bucket + bucket // 2, round(tot / n, 2)])
    return {"now": now, "hours": hours, "bucket": bucket, "series": series, "latest": latest}


def query(data_dir, lock, hours):
    since = int(time.time() - max(1.0, min(hours, 24 * 400)) * 3600)
    with lock:
        rows = list(read_rows(data_dir, 0 if hours > 24 * 60 else since - 31 * 86400))
    return summarize(rows, hours)


def firmware_file(data_dir, name):
    """Path of an OTA image in DATA/firmware/, or None. Only plain '*.bin' names, no paths."""
    if not name.endswith(".bin") or "/" in name or name.startswith(".") or len(name) > 80:
        return None
    f = data_dir / "firmware" / name
    return f if f.is_file() else None


def make_handler(data_dir, lock):
    page = (HERE / "index.html").read_bytes()

    class Handler(BaseHTTPRequestHandler):
        def _send(self, code, body, ctype):
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            u = urlparse(self.path)
            if u.path == "/":
                self._send(200, page, "text/html; charset=utf-8")
            elif u.path == "/api/data":
                try:
                    hours = float(parse_qs(u.query).get("hours", ["24"])[0])
                except ValueError:
                    hours = 24
                body = json.dumps(query(data_dir, lock, hours)).encode()
                self._send(200, body, "application/json")
            elif u.path == "/events":  # the event log as plain text, newest at the bottom
                try:
                    n = max(1, min(int(parse_qs(u.query).get("lines", ["300"])[0]), 20000))
                except ValueError:
                    n = 300
                self._send(200, read_events(data_dir, n).encode(), "text/plain; charset=utf-8")
            elif u.path.startswith("/firmware/"):  # OTA images for the ESP8266 sensors
                f = firmware_file(data_dir, u.path[len("/firmware/"):])
                if not f:
                    self._send(404, b"not found", "text/plain")
                    return
                body = f.read_bytes()
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(body)))
                self.send_header("x-MD5", hashlib.md5(body).hexdigest())  # checked by ESPhttpUpdate
                self.end_headers()
                self.wfile.write(body)
                log("firmware sent:", f.name, "to", self.client_address[0])
            else:
                self._send(404, b"not found", "text/plain")

        def log_message(self, *a):
            pass

    return Handler


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8086)
    ap.add_argument("--data", type=Path, default=DEFAULT_DATA)
    ap.add_argument("--topic", default="tele/+/SENSOR",
                    help="MQTT topic, may contain wildcards (default: the bridge and all ESP8266 sensors)")
    ap.add_argument("--no-events", action="store_true",
                    help="do not write the event log events-YYYY-MM.log")
    args = ap.parse_args()

    lock = threading.Lock()
    threading.Thread(target=mqtt_loop, args=(args.data, lock, args.topic), daemon=True).start()
    if not args.no_events:
        threading.Thread(target=event_loop, args=(args.data,), daemon=True).start()
    srv = ThreadingHTTPServer(("0.0.0.0", args.port), make_handler(args.data, lock))
    log(f"tempview on http://0.0.0.0:{args.port}/  data={args.data}")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())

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
# ================================================================================================
# The code is the documentation. It is commented "very verbose" on purpose, so that it can still
# be understood and changed after a long pause.
#
# HOW THE PROGRAM FLOWS
#
# The program does three jobs at the same time. Each job runs in its own thread:
#
#   1. The reading logger (mqtt_loop)
#        starts the command line tool `mosquitto_sub`, which listens to the MQTT broker and
#        prints every message as one line of text. Each line is parsed (parse_payload) and
#        every reading in it is appended to the CSV file of its month (append_rows).
#
#   2. The event logger (event_loop)
#        starts a second `mosquitto_sub` on the status topics (Online/Offline, Zigbee results,
#        the bridge's own log) and writes one text line per event (write_event).
#        It can be switched off with --no-events.
#
#   3. The web server (main thread, make_handler)
#        answers requests of a browser:
#          /                 the page index.html (it lies next to this script)
#          /api/data?hours=N the readings of the last N hours as JSON (query, summarize)
#          /events?lines=N   the last N lines of the event log as plain text (read_events)
#          /firmware/x.bin   an update image for the ESP8266 sensors (firmware_file)
#
# WHAT COMES IN: one MQTT message, as mosquitto_sub prints it (one line, payload only)
#
#   {"ZbReceived":{"Livingroom":{"Device":"0x3F7C","Name":"Livingroom","Temperature":23.4,
#                                "Humidity":51,"Endpoint":1,"LinkQuality":200}}}
#
#   The Zigbee bridge (Tasmota) and the ESP8266 sensors both send this form, so the logger does
#   not need to know which kind of sensor is talking. An ESP8266 sensor may add "Time" (seconds
#   since 1970): then the reading is filed at that time and not at the time of arrival.
#
# WHAT IS STORED: DATA/YYYY-MM.csv, one file per month, one line per value
#
#   time,sensor,metric,value
#   2026-12-09T19:48:53+01:00,Livingroom,Temperature,23.4
#   2026-12-09T19:48:53+01:00,Livingroom,Humidity,51
#
#   No database: the files can be read with any editor or spreadsheet and backed up by copying.
#
# WHAT GOES OUT: the JSON of /api/data (the page draws its tiles and graphs from it)
#
#   {"now": <unix seconds>, "hours": 24, "bucket": 108,
#    "series": {"Temperature": {"Livingroom": [[<time>, 21.1], [<time>, 21.2], ...]}},
#    "latest": {"Livingroom": {"Temperature": {"value": 21.4, "ts": <time>}}}}
#
#   "series" = the points of every graph line, "latest" = the newest value for the tiles,
#   "bucket" = the width in seconds of the time slices the readings were averaged into.
#
# export.py imports this file and uses log(), summarize(), DEFAULT_DATA and datetime from it.
# ================================================================================================

import argparse
import json                          # MQTT messages come as JSON, /api/data answers in JSON
import os                            # (not used at the moment)
import csv                           # reading and writing the month files
import hashlib                       # MD5 check sum of a firmware image
from datetime import datetime        # time stamps with time zone for the CSV files
import subprocess                    # to run mosquitto_sub
import sys
import threading                     # the two logger threads and the lock for the CSV files
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

# The values that are kept from a message. Everything else in a message (Device, Endpoint,
# ModelId ...) is ignored. Units as the sensors send them:
#   Temperature [°C], Humidity [%], Pressure [hPa], BatteryPercentage [%],
#   Voltage [V] (supply voltage of an ESP8266 sensor), LinkQuality [0..255] (radio signal).
METRICS = ("Temperature", "Humidity", "Pressure", "BatteryPercentage", "Voltage", "LinkQuality")

# [s] A sensor's own "Time" may be at most this far ahead of the clock of this computer.
# Clocks never agree exactly; but a time far in the future must be an error.
TIME_SKEW = 300  # a "Time" more than this far in the future is not trusted

# Folder for the CSV files, the event log and the firmware images (changed with --data).
DEFAULT_DATA = Path.home() / ".local/share/tempview"

# index.html is expected in the folder of this script.
HERE = Path(__file__).resolve().parent


# ************************************************************************************************
# Small helpers
# ************************************************************************************************

# Print a line with date and time in front. When tempview runs as a service, these lines end up
# in the service's log. flush=True: show the line at once, do not wait until a buffer is full.
def log(*a):
    print(time.strftime("%Y-%m-%d %H:%M:%S"), *a, flush=True)


# The CSV file that a reading of time `ts` belongs into, e.g. DATA/2026-12.csv.
# The month is taken in local time, like the time stamps inside the file.
def month_file(data_dir, ts):
    return data_dir / time.strftime("%Y-%m.csv", time.localtime(ts))


# ************************************************************************************************
# The CSV files: writing and reading
# ************************************************************************************************

def append_rows(data_dir, ts, rows):
    """Append (sensor, metric, value) rows, or (sensor, metric, value, own_ts) rows: readings that
    carry their own time (ESP8266 sensors sending their night readings in the morning) go into
    the month file of that time."""
    data_dir.mkdir(parents=True, exist_ok=True)      # first start: the folder does not exist yet
    # Sort the rows by the time they belong to. A row with its own time keeps it, all the others
    # get `ts` (the time of arrival). Usually this gives just one group.
    by_ts = {}
    for row in rows:
        by_ts.setdefault(row[3] if len(row) > 3 and row[3] else ts, []).append(row[:3])
    for t, group in by_ts.items():
        f = month_file(data_dir, t)
        new = not f.exists()                         # a new month has begun: the file needs a header
        # Local time with UTC offset, to the second, e.g. 2026-12-09T19:48:53+01:00.
        # With the offset the time stays unambiguous when the clocks change in autumn.
        stamp = datetime.fromtimestamp(t).astimezone().isoformat(timespec="seconds")
        # "a" = append. The file is never rewritten, so a crash can at worst lose the last line.
        with open(f, "a", newline="") as fh:
            w = csv.writer(fh)
            if new:
                w.writerow(["time", "sensor", "metric", "value"])
            for sensor, metric, value in group:
                # :g writes the number without useless zeros (23.4, not 23.400000; 51, not 51.0)
                w.writerow([stamp, sensor, metric, f"{value:g}"])


def read_rows(data_dir, since):
    """Yield (ts, sensor, metric, value) for all rows newer than `since`."""
    # The file names sort by date (2026-11.csv < 2026-12.csv). So months that ended before
    # `since` can be skipped by their name alone, without opening them.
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
                    # A damaged or half written line (e.g. after a power cut) is skipped.
                    # One bad line must not make the whole page fail.
                    continue
                if ts >= since:
                    yield int(ts), row["sensor"], row["metric"], v


# ************************************************************************************************
# MQTT: understanding a message
# ************************************************************************************************

def parse_payload(payload, now=None):
    """Yield (sensor, metric, value, ts) from a Tasmota ZbReceived message.

    ts is the reading's own time if the sensor sent one ("Time": epoch seconds, ESP8266 sensors),
    otherwise None (= time of arrival). LinkQuality is measured by the bridge on *every* frame
    (time requests, vendor messages …), so it is only kept when the message also carries a
    real reading."""
    now = now or time.time()
    # Not everything on the topic is JSON, and not every JSON is an object. Such messages are
    # silently ignored (return without a yield = no readings).
    try:
        msg = json.loads(payload)
    except ValueError:
        return
    if not isinstance(msg, dict):
        return
    # {"ZbReceived": {"<name or address>": {...values...}, ...}}
    # Messages without "ZbReceived" (e.g. the answer to ZbInfo) give an empty loop.
    for name, data in (msg.get("ZbReceived") or {}).items():
        if not isinstance(data, dict):
            continue
        # The friendly name if there is one (Tasmota: SetOption83 1), else the key,
        # which is then the short address like 0x3F7C.
        sensor = data.get("Name") or name
        # Pick the known values that are real numbers. In Python True/False also count as
        # numbers (1/0), so they are excluded by hand. Text and null are left out as well.
        found = [(m, float(data[m])) for m in METRICS
                 if isinstance(data.get(m), (int, float)) and not isinstance(data.get(m), bool)]
        # The sensor's own time is only believed if it is a number, later than 1.6e9
        # (= September 2020; a sensor that does not know the time counts from a small number)
        # and not more than TIME_SKEW seconds in the future.
        t = data.get("Time")
        ts = int(t) if isinstance(t, (int, float)) and not isinstance(t, bool) \
            and 1.6e9 < t <= now + TIME_SKEW else None
        # Keep the message only if it holds something besides LinkQuality. Without this filter
        # the signal graph would be filled by frames that are no readings at all.
        if any(m != "LinkQuality" for m, _ in found):
            for m, v in found:
                yield sensor, m, v, ts


# ************************************************************************************************
# MQTT: listening
# ************************************************************************************************
# MQTT is not part of Python's standard library. Instead of installing an extra package, the
# program starts the ready-made tool `mosquitto_sub` (Debian package mosquitto-clients) as a
# child process and reads what it prints. Two more advantages:
#   - mosquitto_sub reads host, user and password from ~/.config/mosquitto_sub by itself,
#     so the password is neither in this script nor visible in the process list;
#   - if the connection breaks, mosquitto_sub ends, and the loop below simply starts it again.

def run_sub(args, handle, on_exit=None):
    """Run `mosquitto_sub <args>` forever and call handle(line) for each output line."""
    while True:
        # -k 60: keep-alive, a sign of life to the broker every 60 s, so that a dead
        # connection is noticed.
        cmd = ["mosquitto_sub", *args, "-k", "60"]
        log("starting:", " ".join(cmd))
        try:
            # stdout=PIPE: we read the messages. stderr=PIPE: the error text is kept for the log.
            # text=True: we get text lines, not bytes.
            # errors="replace": a byte that is not valid UTF-8 becomes a replacement sign.
            #                   Without it, reading the line would raise an error and end this
            #                   thread, while the web server keeps running: nothing would be
            #                   logged any more and nobody would notice.
            p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                 errors="replace")  # bad UTF-8 in a frame killed this thread once
        except FileNotFoundError:
            # mosquitto-clients is not installed. Try again in a minute.
            log("mosquitto_sub not found")
            time.sleep(60)
            continue
        # This loop waits for the next line and ends only when mosquitto_sub ends.
        for line in p.stdout:
            try:
                handle(line)
            except Exception as e:  # one bad message must not stop the logger
                log("skipped message:", repr(e), line[:200].strip())
        # We get here when mosquitto_sub has ended: broker not reachable, wrong password,
        # network gone ... Log why, tell the caller if it wants to know, and start again.
        p.wait()
        msg = f"mosquitto_sub exited {p.returncode} {(p.stderr.read() or '').strip()}"
        log(msg)
        if on_exit:
            on_exit(msg)
        time.sleep(10)       # [s] a pause, so that a broker that is down is not hammered


def mqtt_loop(data_dir, lock, topic):
    """Store every reading."""
    def handle(line):
        rows = list(parse_payload(line))
        if not rows:
            return
        ts = int(time.time())            # time of arrival, for rows without their own time
        # The lock makes sure that the web server does not read a month file while a line is
        # only half written (see query()).
        with lock:
            append_rows(data_dir, ts, rows)
        # For the log: what was stored and, if the sensor sent its own time(s), which.
        own = {r[3] for r in rows if r[3]}
        log("stored", ", ".join(f"{r[0]} {r[1]}={r[2]:g}" for r in rows),
            *(f"(time {datetime.fromtimestamp(t):%H:%M:%S})" for t in own))
    # Without -v mosquitto_sub prints the payload only, one message per line.
    run_sub(["-t", topic], handle)


# ---- event log: why did a sensor drop out? ---------------------------------------------------
# One text file per month, events-YYYY-MM.log, one line per event:
#   <local time of the Pi>  <device>  <what>
#
# The CSV files only show THAT readings are missing. This log is there to find out WHY:
# was the bridge offline, did it lose Wi-Fi or MQTT, did a sensor leave the Zigbee network?
#
# The topics that are listened to ("+" stands for any device name):
#   tele/+/LWT       "Online" / "Offline" of a device (its MQTT last will)
#   tele/+/STATE     the regular status message of a device
#   tele/+/RESULT    Zigbee state changes of the bridge (joins, leaves)
#   stat/+/RESULT    the answers to commands
#   stat/+/LOGGING   the bridge's own log, if switched on there with `MqttLog 2`
EVENT_TOPICS = ("tele/+/LWT", "tele/+/STATE", "tele/+/RESULT", "stat/+/RESULT", "stat/+/LOGGING")
EVENT_MAX = 1500  # characters per line (a ZbMap answer can be long)


# The event file of the month of time `ts`, e.g. DATA/events-2026-12.log.
def event_file(data_dir, ts):
    return data_dir / time.strftime("events-%Y-%m.log", time.localtime(ts))


# Append one event line. `device` is the middle part of the topic (e.g. zbbridge),
# or "tempview" for the logger's own events.
def write_event(data_dir, device, text, ts=None):
    ts = ts or time.time()
    data_dir.mkdir(parents=True, exist_ok=True)
    # Line breaks, tabs and rows of blanks become one blank, so that every event stays ONE line.
    # Then the text is cut to EVENT_MAX characters.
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
    # A topic looks like tele/zbbridge/STATE: <prefix>/<device>/<kind>. Anything else is ignored.
    parts = topic.split("/")
    if len(parts) != 3:
        return None
    _, device, kind = parts
    if kind == "LOGGING":
        # A log line of the bridge starts with its own clock time, then a blank, then the text.
        # `rest` is the text without that time, only to look at how it begins.
        rest = payload.split(" ", 1)[1] if payload[:2].isdigit() and " " in payload else payload
        # Drop the "MQT: <topic> = ..." copies, keep every other line as it came (with its time).
        return None if rest.startswith("MQT: ") and " = " in rest else payload
    if kind == "STATE":
        try:
            st = json.loads(payload)
        except ValueError:
            return payload
        # A Tasmota STATE has a "Wifi" block. If it is missing, the message is from another
        # kind of device and is logged as it is.
        wifi = st.get("Wifi") if isinstance(st, dict) else None
        if not isinstance(wifi, dict):
            return "STATE " + payload  # ESP8266 sensor
        # Three numbers tell whether something happened since the last STATE of this device:
        #   UptimeSec  seconds since the device started. Smaller than before = it restarted.
        #   LinkCount  how often it connected to the Wi-Fi.    Changed = Wi-Fi was lost.
        #   MqttCount  how often it connected to the broker.   Changed = MQTT was lost.
        now = (st.get("UptimeSec"), wifi.get("LinkCount"), st.get("MqttCount"))
        prev = last_state.get(device)
        last_state[device] = now
        # Both counters unchanged and the uptime not smaller: nothing happened, log nothing.
        # Otherwise the log would get a useless line every few minutes.
        if prev and prev[1:] == now[1:] and (now[0] or 0) >= (prev[0] or 0):
            return None
        # (now[0] or 0): a missing number counts as 0, so the comparison cannot fail.
        why = "first seen" if not prev else \
            "restarted" if (now[0] or 0) < (prev[0] or 0) else "reconnected"
        # A short, readable line instead of the whole JSON.
        return (f"STATE ({why}) uptime {st.get('Uptime')}, Wi-Fi {wifi.get('SSId')} "
                f"{wifi.get('Signal')} dBm ch {wifi.get('Channel')}, LinkCount {wifi.get('LinkCount')}, "
                f"Wi-Fi downtime {wifi.get('Downtime')}, MqttCount {st.get('MqttCount')}")
    # LWT and RESULT: log kind and content, e.g. "LWT Online".
    return f"{kind} {payload}"


def event_loop(data_dir):
    """Log bridge/sensor events (Online/Offline, Zigbee state, bridge log) to events-YYYY-MM.log.
    -R: no stale retained messages at start, so a restart of tempview does not repeat old events."""
    last_state = {}          # device -> (UptimeSec, LinkCount, MqttCount) of its last STATE

    def handle(line):
        # With -v mosquitto_sub prints "<topic> <payload>". Split at the first blank.
        topic, _, payload = line.rstrip("\n").partition(" ")
        text = event_line(topic, payload, last_state)
        if text:
            write_event(data_dir, topic.split("/")[1] if "/" in topic else topic, text)

    # -v: print the topic in front of the payload (needed to know which device it was).
    # -R: do not print retained messages the broker has stored from earlier.
    args = ["-v", "-R"]
    for t in EVENT_TOPICS:
        args += ["-t", t]
    write_event(data_dir, "tempview", "event log started")
    # on_exit: if the connection to the broker is lost, that is an event too. So a gap in the
    # event log can be told apart from "nothing happened".
    run_sub(args, handle, on_exit=lambda msg: write_event(data_dir, "tempview", msg))


def read_events(data_dir, lines=300):
    """The last `lines` lines of this and last month's event files."""
    # Two files, so that the page is not nearly empty on the first days of a month.
    files = sorted(data_dir.glob("events-????-??.log"))[-2:]
    out = []
    for f in files:
        out += f.read_text(errors="replace").splitlines()
    return "\n".join(out[-lines:]) + "\n"


# ************************************************************************************************
# From rows to graph lines
# ************************************************************************************************

def summarize(rows, hours, now=None, extra=0):
    """Average `rows` (ts, sensor, metric, value) of the last `hours` (+ `extra` hours of margin,
    for pages that are shown a while after `now`) into at most ~800 buckets per line; also
    return the latest value per sensor and metric."""
    now = int(now or time.time())
    hours = max(1.0, min(hours, 24 * 400))       # limit the request: 1 hour ... 400 days
    since = int(now - (hours + extra) * 3600)    # [s] the oldest time that is still wanted
    # A screen is at most a few hundred points wide. So the time span is cut into about 800
    # slices ("buckets") and all readings inside one slice are averaged into one point.
    # A year of readings then gives the same small answer as a day; without this the page
    # would have to load and draw every single reading.
    # Examples: 24 h -> 108 s per bucket, 6 h -> 60 s (the smallest), 1 year -> about 11 hours.
    bucket = max(60, int(hours * 3600 / 800))  # at most ~800 points per line
    sums = {}     # (metric, sensor, bucket) -> [sum, count]
    latest = {}
    for ts, sensor, metric, v in rows:
        # The newest value of every sensor, for the tiles. The rows come in the order of the
        # files, so the last one seen wins. This is NOT limited to `since`: a sensor that has
        # been silent for longer still shows its last value (and its age).
        latest.setdefault(sensor, {})[metric] = {"value": v, "ts": ts}
        if ts >= since:
            # ts // bucket = number of the time slice this reading falls into
            acc = sums.setdefault((metric, sensor, ts // bucket), [0.0, 0])
            acc[0] += v
            acc[1] += 1
    series = {}
    # Sorted by the bucket number, so that every line runs from old to new.
    for (metric, sensor, b), (tot, n) in sorted(sums.items(), key=lambda kv: kv[0][2]):
        # One point = [time in the middle of the bucket, average rounded to 2 decimals]
        series.setdefault(metric, {}).setdefault(sensor, []).append([b * bucket + bucket // 2, round(tot / n, 2)])
    return {"now": now, "hours": hours, "bucket": bucket, "series": series, "latest": latest}


# The answer to /api/data?hours=N: read the rows that are needed and summarize them.
def query(data_dir, lock, hours):
    since = int(time.time() - max(1.0, min(hours, 24 * 400)) * 3600)
    # Under the lock, so that no line is read while the logger is writing it.
    with lock:
        # Ranges of more than 60 days: read everything (0 = from the beginning).
        # Shorter ranges: read 31 days more than asked for. The graph does not need them, but
        # the tiles do: a sensor that last reported some days ago still gets its "latest" value.
        rows = list(read_rows(data_dir, 0 if hours > 24 * 60 else since - 31 * 86400))
    return summarize(rows, hours)


# ************************************************************************************************
# The web server
# ************************************************************************************************

def firmware_file(data_dir, name):
    """Path of an OTA image in DATA/firmware/, or None. Only plain '*.bin' names, no paths."""
    # The name comes from the URL, so from outside. It must not contain "/" and must not start
    # with ".", otherwise a request like /firmware/../../somefile could reach other files.
    if not name.endswith(".bin") or "/" in name or name.startswith(".") or len(name) > 80:
        return None
    f = data_dir / "firmware" / name
    return f if f.is_file() else None


# Build the class that answers the HTTP requests. It is made inside a function so that it
# knows data_dir and lock (http.server creates a new Handler object for every request and
# gives us no other way to pass them in).
def make_handler(data_dir, lock):
    # The page is read ONCE, at the start. After changing index.html restart tempview.
    page = (HERE / "index.html").read_bytes()

    class Handler(BaseHTTPRequestHandler):
        # Send one complete answer: status code, headers, content.
        def _send(self, code, body, ctype):
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            # no-store: the browser must not keep a copy, the data change all the time.
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        # Called for every GET request. u.path is the part before "?", u.query the part after.
        def do_GET(self):
            u = urlparse(self.path)
            if u.path == "/":
                self._send(200, page, "text/html; charset=utf-8")
            elif u.path == "/api/data":
                # ?hours=24 ; without it, or with nonsense, 24 hours are used.
                try:
                    hours = float(parse_qs(u.query).get("hours", ["24"])[0])
                except ValueError:
                    hours = 24
                body = json.dumps(query(data_dir, lock, hours)).encode()
                self._send(200, body, "application/json")
            elif u.path == "/events":  # the event log as plain text, newest at the bottom
                # ?lines=300 ; limited to 1 ... 20000 lines.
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
                # Not through _send(), because of the extra header x-MD5: the check sum of the
                # image. The sensor compares it with what it received and refuses a damaged
                # download.
                self.send_response(200)
                self.send_header("Content-Type", "application/octet-stream")
                self.send_header("Content-Length", str(len(body)))
                self.send_header("x-MD5", hashlib.md5(body).hexdigest())  # checked by ESPhttpUpdate
                self.end_headers()
                self.wfile.write(body)
                log("firmware sent:", f.name, "to", self.client_address[0])
            else:
                self._send(404, b"not found", "text/plain")

        # http.server would print a line for every request. With a page that reloads every
        # minute this would flood the log, so it is switched off.
        def log_message(self, *a):
            pass

    return Handler


# ************************************************************************************************
# Start
# ************************************************************************************************

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8086)             # port of the web page
    ap.add_argument("--data", type=Path, default=DEFAULT_DATA)    # folder of the CSV files
    # "+" in a topic stands for one level with any name. tele/+/SENSOR therefore catches
    # tele/zbbridge/SENSOR (the bridge) as well as tele/<id>/SENSOR of every ESP8266 sensor.
    ap.add_argument("--topic", default="tele/+/SENSOR",
                    help="MQTT topic, may contain wildcards (default: the bridge and all ESP8266 sensors)")
    ap.add_argument("--no-events", action="store_true",
                    help="do not write the event log events-YYYY-MM.log")
    args = ap.parse_args()

    # One lock for the CSV files, shared by the logger (writes) and the web server (reads).
    lock = threading.Lock()
    # daemon=True: these threads end together with the main program. Otherwise Ctrl+C would
    # not stop the program, because they wait for MQTT messages forever.
    threading.Thread(target=mqtt_loop, args=(args.data, lock, args.topic), daemon=True).start()
    if not args.no_events:
        threading.Thread(target=event_loop, args=(args.data,), daemon=True).start()
    # 0.0.0.0 = listen on all network interfaces, so that phones and PCs in the home network
    # can open the page, not only this computer itself.
    # Threading...Server: every request gets its own thread, so a slow request (a whole year)
    # does not block the others.
    srv = ThreadingHTTPServer(("0.0.0.0", args.port), make_handler(args.data, lock))
    log(f"tempview on http://0.0.0.0:{args.port}/  data={args.data}")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass                         # Ctrl+C: end quietly, without an error message
    return 0


if __name__ == "__main__":
    sys.exit(main())

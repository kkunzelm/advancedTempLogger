#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Export tempview data as static files and upload them to a web server by SFTP.

Writes into OUT (default ~/.cache/tempview-export):
  index.html          the tempview page, reading the JSON files below instead of /api/data
  data-<hours>.json   one file per range button (6, 24, 72, 168, 720, 8760 h), same content
                      as tempview's /api/data?hours=<hours> (plus MAX_AGE_H hours of margin)

then uploads them with OpenSSH `sftp` (key login, no password) and sets them to mode 644.

Like the sensors, it only sends when something changed: a run (every 5 min by the timer) uploads
only if a sensor has a new temperature, humidity or battery value since the last upload, the page
itself changed, or the last upload is MAX_AGE_H hours old. Signal values alone do not count.
State in OUT/state.json; --force uploads anyway.
The destination "user@host" is read from ~/.config/tempview/upload-dest (one line), so it is
not in the repository. "user@host:dir" uploads into that folder as it is (no place folder below
it). Standard library only.

With ~/.config/tempview/location (one line, the name of the place) the files go into the
folder of that place ("Home" -> home/) and the page shows the name. If several places are
listed in LOCATIONS, the page also gets links to the other places.

  python3 -I export.py [--data DIR] [--out DIR] [--no-upload] [--force] [--key ~/.ssh/tempview_upload_ed25519]
"""
# ================================================================================================
# The code is the documentation. It is commented "very verbose" on purpose, so that it can still
# be understood and changed after a long pause.
#
# WHY THIS PROGRAM EXISTS
#
# tempview.py shows the graphs inside the home network: the page asks the running program for
# data (/api/data). On an ordinary web space no program of ours can run; it only stores files
# and hands them out. So everything the page could ask for is computed here IN ADVANCE and
# stored as files. The page then loads a file instead of asking a program:
#
#     at home:        page  ->  /api/data?hours=24   (answered by tempview.py)
#     on web space:   page  ->  data-24.json         (a file written by this program)
#
# The page has six range buttons, so there are six data files, plus the page itself: 7 files.
#
# HOW ONE RUN FLOWS (main), started every 5 minutes by a timer
#
#   1. fingerprint()   What are the newest values? Is the page unchanged?
#                      Same as at the last upload and that upload is not too old -> stop here.
#   2. build()         Read the CSV files, write data-<hours>.json and index.html into OUT.
#   3. upload()        Send the 7 files with `sftp`.
#   4.                 Remember fingerprint and time in OUT/state.json for the next run.
#
# WHAT IS READ: the month files of tempview, DATA/YYYY-MM.csv
#
#   time,sensor,metric,value
#   2026-12-09T19:48:53+01:00,Livingroom,Temperature,23.4
#
# WHAT IS WRITTEN: data-<hours>.json, the same layout as tempview's /api/data
#
#   {"now": <unix seconds>, "hours": 24, "bucket": 108,
#    "series": {"Temperature": {"Livingroom": [[<time>, 21.1], [<time>, 21.2], ...]}},
#    "latest": {"Livingroom": {"Temperature": {"value": 21.4, "ts": <time>}}}}
#
# HOW IT STAYS FAST ON A SMALL COMPUTER
#
#   A year of readings is a lot of lines to read every 5 minutes. Two tricks:
#     - A month that is over does not change any more. It is summed up into hourly values once
#       and the result is kept in OUT/cache/agg-YYYY-MM.json (month_agg).
#     - Only the ranges up to 7 days need the single readings. They are read from the current
#       month (and the one before, if the 7 days reach back into it).
# ================================================================================================

import argparse
import csv
import hashlib                       # check sum of index.html (did the page change?)
import json                          # the data files, the cache and the state file are JSON
import subprocess                    # to run sftp
import sys                           # sys.exit with an error text, sys.path
import time
from pathlib import Path

# The folder of this script. tempview.py and index.html lie next to it.
HERE = Path(__file__).resolve().parent
# tempview.py is used as a module: its log(), summarize(), DEFAULT_DATA and datetime.
# This script is started with `python3 -I`. That option keeps Python from loading code out of
# the script's folder, so the folder has to be added to the search path by hand.
sys.path.insert(0, str(HERE))  # -I leaves the script directory out of sys.path
import tempview  # noqa: E402

# [h] The ranges of the buttons on the page: 6 h, 24 h, 3 days, 7 days, 30 days, 1 year.
# One data file is written per entry. The page has the same list; if the two differ, a button
# asks for a file that does not exist.
RANGES = (6, 24, 72, 168, 720, 8760)  # must match RANGES in index.html
# [h] Up to this range the graphs are made from the single readings, so every reading shows.
FINE_HOURS = 168   # ranges up to 7 days are computed from the raw rows
# [s] Width of the sums for the long ranges: 3600 s = one hour.
AGG = 3600         # longer ranges from hourly sums; finished months are cached
# [h] Two meanings: (1) after this time the files are uploaded even if nothing changed, so the
# page shows that the system is still alive; (2) the data files hold this many hours more than
# their range, so a copy that is up to MAX_AGE_H old still fills the whole graph.
MAX_AGE_H = 6      # upload at least this often, even without changes
# A new value of one of these makes a run upload. The other values (LinkQuality, Pressure,
# Voltage) do not: the radio signal, for example, differs a little from message to message,
# and a new signal value alone is no reason to send everything again.
TRIGGER = ("Temperature", "Humidity", "BatteryPercentage")  # changes of these cause an upload
# One line "user@host" (or "user@host:dir"): where to upload. Kept outside the repository.
DEST_FILE = Path.home() / ".config/tempview/upload-dest"
# Several places, one Pi each. Each Pi uploads its files into the folder of its place (name in
# LOCATION_FILE, one line, e.g. "Home" -> home/). List all places in LOCATIONS, e.g.
# ("Home", "Cabin"), and each page links to the other places; empty = no links.
# Without LOCATION_FILE everything goes into the top folder.
LOCATIONS = ()
LOCATION_FILE = Path.home() / ".config/tempview/location"
# The ONE line of index.html that decides where the page gets its data from.
# LIVE_LINE is how it stands in index.html (ask the running tempview.py).
# STATIC_LINE is what the exported page gets instead (load the file data-<hours>.json).
# "?" + Date.now() adds the current time to the address. The address is then new every time,
# so neither the browser nor a cache on the way can answer with an old copy of the file.
LIVE_LINE = 'const DATA_URL = h => "/api/data?hours=" + h;'
STATIC_LINE = 'const DATA_URL = h => "data-" + h + ".json?" + Date.now();'  # no stale cache


# ************************************************************************************************
# Reading the CSV files, fast
# ************************************************************************************************

def fast_rows(path, since=0):
    """Yield (ts, sensor, metric, value) from one month CSV, rows older than `since` skipped.
    Faster than tempview.read_rows on the Pi Zero: plain csv.reader, one timestamp parse per
    distinct time string, and a cheap string pre-filter (1 day margin for the UTC offset)."""
    # Turning a text like 2026-12-09T19:48:53+01:00 into a number is the slow part. Trick 1:
    # ISO times sort like text. So a row whose time TEXT is smaller than `floor` is certainly
    # too old and can be skipped without converting it. `floor` is set one day before `since`,
    # because the texts carry a UTC offset and comparing them as text is not exact to the hour.
    # The exact check (ts < since) follows below.
    floor = time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(since - 86400)) if since else ""
    # Trick 2: one message of a sensor gives several rows with the same time text
    # (temperature, humidity, ...). The text is converted only when it differs from the row before.
    last, ts = None, 0
    with open(path, newline="") as fh:
        r = csv.reader(fh)
        next(r, None)                    # skip the header line time,sensor,metric,value
        for row in r:
            if len(row) != 4 or row[0] < floor:
                continue                 # damaged line, or certainly too old
            if row[0] != last:
                try:
                    ts = int(tempview.datetime.fromisoformat(row[0]).timestamp())
                except ValueError:
                    continue             # not a time: skip the line
                last = row[0]
            if ts < since:
                continue
            try:
                yield ts, row[1], row[2], float(row[3])
            except ValueError:
                continue                 # the value is not a number: skip the line


# ************************************************************************************************
# Hourly sums for the long ranges
# ************************************************************************************************

def aggregate(rows):
    """Hourly sums: {"sums": [[metric, sensor, bucket, sum, count], ...], "latest": {...}}."""
    acc, latest = {}, {}
    for ts, sensor, metric, v in rows:
        # The newest value per sensor and metric, for the tiles of the page.
        latest.setdefault(sensor, {})[metric] = {"value": v, "ts": ts}
        # ts // AGG = number of the hour since 1970. Sum and count are kept, not the average:
        # sums of several hours can be added up later and still give a correct average
        # (see summarize_agg). Averages of averages would be wrong.
        a = acc.setdefault((metric, sensor, ts // AGG), [0.0, 0])
        a[0] += v
        a[1] += 1
    # A plain list instead of a dictionary, because JSON cannot store a key like
    # (metric, sensor, bucket). The sums are rounded to 4 decimals.
    return {"sums": [[m, s, b, round(t, 4), n] for (m, s, b), (t, n) in acc.items()], "latest": latest}


def month_agg(path, cache_dir):
    """aggregate() of a finished month file, cached in cache_dir (redone if the file changes)."""
    # The "key" tells whether the CSV file is still the one the cache was made from: its size
    # and the time of its last change. If somebody edits an old month file (e.g. to rename a
    # sensor), the key differs and the sums are computed again.
    st = path.stat()
    key = [st.st_size, int(st.st_mtime)]
    cache = cache_dir / f"agg-{path.stem}.json"
    try:
        c = json.loads(cache.read_text())
        if c.get("key") == key:
            return c                     # the cache is still valid: done, without reading the CSV
    except (FileNotFoundError, ValueError):
        pass                             # no cache yet, or a damaged one: make it new
    c = aggregate(fast_rows(path))
    c["key"] = key
    cache_dir.mkdir(parents=True, exist_ok=True)
    # separators=(",", ":") writes JSON without blanks: smaller files.
    cache.write_text(json.dumps(c, separators=(",", ":")))
    return c


def summarize_agg(aggs, hours, now, latest):
    """Like tempview.summarize, but from hourly sums (for the long ranges); buckets are whole hours."""
    since = now - (hours + MAX_AGE_H) * 3600     # [s] oldest time wanted, with the margin
    # About 800 points per line, as in tempview.summarize, but the bucket is a whole number of
    # hours and at least one hour, because hourly sums cannot be cut finer.
    # Examples: 30 days -> 3240 s, rounded down to 0 h, so 1 h; 1 year -> 39420 s -> 10 h.
    bucket = max(AGG, int(hours * 3600 / 800) // AGG * AGG)
    sums = {}
    for a in aggs:                       # one entry per month
        for m, s, b, tot, n in a["sums"]:
            t = b * AGG + AGG // 2       # [s] the middle of that hour
            if t >= since:
                x = sums.setdefault((m, s, t // bucket), [0.0, 0])
                x[0] += tot
                x[1] += n
    series = {}
    # Sorted by the bucket number, so that every line runs from old to new.
    for (m, s, b), (tot, n) in sorted(sums.items(), key=lambda kv: kv[0][2]):
        # One point = [time in the middle of the bucket, average rounded to 2 decimals]
        series.setdefault(m, {}).setdefault(s, []).append([b * bucket + bucket // 2, round(tot / n, 2)])
    return {"now": now, "hours": hours, "bucket": bucket, "series": series, "latest": latest}


# ************************************************************************************************
# Places (only used when there is a LOCATION_FILE)
# ************************************************************************************************

def folder(place):
    """Folder name of a place: lower case, umlauts spelled out ("Home" -> "home")."""
    # The folder name becomes part of the web address, so it should have no capital letters,
    # no umlauts and no blanks.
    return place.lower().translate(str.maketrans({"ä": "ae", "ö": "oe", "ü": "ue", "ß": "ss", " ": "-"}))


def place_nav(place):
    """Line on a place's page linking the other places (paths relative to its folder)."""
    # LOCATIONS empty (the default), or this place not in it: no line at all.
    if place not in LOCATIONS:
        return ""
    # The own place in bold, every other place as a link to its neighbour folder (../name/).
    links = [f"<b>{p}</b>" if p == place else f'<a href="../{folder(p)}/">{p}</a>' for p in LOCATIONS]
    return ('<nav style="margin:0 0 10px; font-size:14px; color:var(--muted)">'
            + " · ".join(links) + "</nav>")


# ************************************************************************************************
# Writing the files
# ************************************************************************************************

# Write the data files and the page into `out`. Returns the list of the file names.
def build(data_dir, out, place=None):
    out.mkdir(parents=True, exist_ok=True)
    now = int(time.time())
    # Month names like "2026-12" sort like dates, so they can be compared as text.
    cur = time.strftime("%Y-%m", time.localtime(now))
    # The oldest month that can matter: the longest range, plus 31 days so that the month in
    # which that range begins is taken completely.
    first_long = time.strftime("%Y-%m", time.localtime(now - max(RANGES) * 3600 - 31 * 86400))
    # [s] From here on the single readings are needed (7 days plus the margin) ...
    fine_since = now - (FINE_HOURS + MAX_AGE_H) * 3600
    # ... and the month in which that point of time lies.
    first_fine = time.strftime("%Y-%m", time.localtime(fine_since))
    # aggs   = hourly sums, one entry per month       (for the ranges longer than 7 days)
    # fine   = single readings of the last 7 days     (for the ranges up to 7 days)
    # latest = newest value per sensor and metric     (for the tiles, the same in every file)
    aggs, fine, latest = [], [], {}
    for f in sorted(data_dir.glob("????-??.csv")):
        if f.stem < first_long:
            continue                     # older than a year: not shown on any range
        if f.stem < cur:
            # A finished month: take its hourly sums from the cache (computed once).
            a = month_agg(f, out / "cache")
            # Early in a month the last 7 days reach back into the month before. Then its
            # single readings are needed too.
            if f.stem >= first_fine:
                fine += list(fast_rows(f, fine_since))
        else:  # the current month changes all the time: read it raw
            rows = list(fast_rows(f))
            a = aggregate(rows)
            fine += [r for r in rows if r[0] >= fine_since]
        aggs.append(a)
        # The files come from old to new, so a newer month overwrites the older values.
        for sensor, metrics in a["latest"].items():
            latest.setdefault(sensor, {}).update(metrics)
    names = []
    for h in RANGES:
        if h <= FINE_HOURS:
            # Short range: the same function the live page uses, fed with the single readings.
            d = tempview.summarize(fine, h, now, extra=MAX_AGE_H)
            # `fine` holds only the last days. A sensor that has been silent for longer would
            # lose its tile, so the "latest" values of the whole year are put in instead.
            d["latest"] = latest
        else:
            d = summarize_agg(aggs, h, now, latest)
        name = f"data-{h}.json"
        (out / name).write_text(json.dumps(d, separators=(",", ":")))
        names.append(name)
    # ---- the page -------------------------------------------------------------------------
    # The exported page is index.html with a few fixed pieces of text replaced. Each piece is
    # looked for exactly. If somebody changes index.html so that a piece is no longer there
    # (exactly once), the program stops with an error instead of uploading a page that does
    # not work.
    page = (HERE / "index.html").read_text()
    if page.count(LIVE_LINE) != 1:
        sys.exit("export: DATA_URL line not found in index.html")
    # 1. Load the data from the files instead of from the running tempview.py.
    page = page.replace(LIVE_LINE, STATIC_LINE)
    # 2. Ask search engines not to list the page (it is on the public web now).
    page = page.replace('<meta charset="utf-8">', '<meta charset="utf-8">\n<meta name="robots" content="noindex">', 1)
    # 3. The error text: on a web space there is no "server" of ours, only data files.
    #    (German, like the other labels of the page: "Server not reachable." ->
    #    "Data not reachable.")
    page = page.replace("Server nicht erreichbar.", "Daten nicht erreichbar.")
    if place:
        # 4. With a place: its name into the title of the browser tab and into the headline,
        #    and the line with the links to the other places (empty if there are none)
        #    right after <body>.
        for old, new in (("<title>Raumklima</title>", f"<title>Raumklima {place}</title>"),
                         ("<h1>Raumklima ", f"<h1>Raumklima {place} "),
                         ("<body>\n", "<body>\n" + place_nav(place) + "\n")):
            if page.count(old) != 1:
                sys.exit(f"export: {old!r} not found in index.html")
            page = page.replace(old, new)
    (out / "index.html").write_text(page)
    names.append("index.html")
    return names


# ************************************************************************************************
# Uploading
# ************************************************************************************************
# The upload uses `sftp`, the file transfer program of OpenSSH.
# It is not typed into by hand here; it gets its commands as a list of lines (a "batch"):
#
#     -mkdir home          only with a place; "-" in front: no error if the folder exists
#     cd home              only with a place
#     lcd <OUT>            change the LOCAL folder to where the files were written
#     put data-6.json      upload one file ...
#     chmod 644 data-6.json    ... and make it readable for the web server
#     ...
#
# Login is by key, never by password. If the key is not accepted, sftp must fail at once and
# must not sit there asking for a password that nobody types: that is what BatchMode does.

def upload(out, names, dest, key, place=None):
    batch = []
    # A destination "user@host:dir" names the folder itself (an SFTP user locked into the folder
    # of its place uses "user@host:."); then no place folder is created below it.
    if place and ":" not in dest:  # into the folder of the place ("-": no error if it exists)
        batch += [f"-mkdir {folder(place)}", f"cd {folder(place)}"]
    batch.append(f"lcd {out}")
    for n in names:
        batch += [f"put {n}", f"chmod 644 {n}"]
    # -b -              read the batch from the standard input (given below with input=)
    # -q                quiet: no progress display
    # BatchMode=yes     never ask for a password or anything else
    # ConnectTimeout    [s] give up if the server does not answer
    cmd = ["sftp", "-b", "-", "-q", "-o", "BatchMode=yes", "-o", "ConnectTimeout=30"]
    if key:
        # -i <file>           log in with this key
        # IdentitiesOnly=yes  offer ONLY this key, not every key that happens to be around
        cmd += ["-o", "IdentitiesOnly=yes", "-i", str(key)]
    # timeout=300: [s] the whole upload may take at most 5 minutes; then the run is stopped,
    # so that runs cannot pile up on a hanging connection.
    r = subprocess.run(cmd + [dest], input="\n".join(batch) + "\n", text=True, capture_output=True, timeout=300)
    # A return code other than 0 means that something failed. In batch mode sftp stops at the
    # first failing command (except those with "-" in front). Show what sftp said.
    if r.returncode:
        sys.exit(f"export: sftp failed ({r.returncode}): {(r.stderr or r.stdout).strip()}")


def read_place():
    """The place of this Pi from LOCATION_FILE, or None if the file is missing or empty."""
    try:
        place = LOCATION_FILE.read_text().strip()
    except FileNotFoundError:
        return None
    # If LOCATIONS is filled in, the name must be one of them: a typing error would otherwise
    # create a new folder on the web space that no page links to.
    if place and LOCATIONS and place not in LOCATIONS:
        sys.exit(f"export: {LOCATION_FILE} says {place!r}, known places: {', '.join(LOCATIONS)}")
    return place or None


# ************************************************************************************************
# Is there anything new?
# ************************************************************************************************

def fingerprint(data_dir, place=None):
    """Latest temperature/humidity/battery value per sensor (from the newest month files) plus a
    hash of index.html: if this is unchanged since the last upload, there is nothing new to send."""
    vals = {}
    # The two newest month files: on the first days of a month a sensor may not have
    # reported in the new month yet.
    for f in sorted(data_dir.glob("????-??.csv"))[-2:]:
        for _, sensor, metric, v in fast_rows(f):
            if metric in TRIGGER:
                vals.setdefault(sensor, {})[metric] = v      # the last one in the file wins
    # A short check sum of the page: after a change of index.html the new page must go up,
    # even if no value changed.
    page = hashlib.sha256((HERE / "index.html").read_bytes()).hexdigest()[:16]
    fp = {"values": vals, "page": page}
    if place:  # moving to another place also needs an upload
        fp["place"] = place
    return fp


# ************************************************************************************************
# Start
# ************************************************************************************************

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", type=Path, default=tempview.DEFAULT_DATA)    # folder of the CSV files
    ap.add_argument("--out", type=Path, default=Path.home() / ".cache/tempview-export")   # OUT
    ap.add_argument("--key", type=Path, default=Path.home() / ".ssh/tempview_upload_ed25519")
    ap.add_argument("--no-upload", action="store_true", help="only write the files into --out")
    ap.add_argument("--force", action="store_true", help="upload even if nothing changed")
    args = ap.parse_args()

    t0 = time.time()                             # start time, to report how long the run took
    state_file = args.out / "state.json"         # {"fingerprint": ..., "uploaded": <unix seconds>}
    place = read_place()
    fp = fingerprint(args.data, place)
    # ---- step 1: is there anything to do? ---------------------------------------------------
    if not args.no_upload and not args.force:
        try:
            state = json.loads(state_file.read_text())
        except (FileNotFoundError, ValueError):
            state = {}                           # first run, or a damaged file: upload
        age = t0 - state.get("uploaded", 0)      # [s] since the last upload
        # The 150 s are half of the timer's 5 minutes: a run that comes up to half a period
        # before the 6 hours are over already uploads, instead of waiting one more period.
        if state.get("fingerprint") == fp and age < MAX_AGE_H * 3600 - 150:
            tempview.log(f"export: nothing new, last upload {age / 60:.0f} min ago, skipped")
            return 0
    # ---- step 2: write the files -------------------------------------------------------------
    names = build(args.data, args.out, place)
    if args.no_upload:
        # For testing: look at the files in OUT. The state file is NOT touched, so the next
        # normal run still uploads.
        tempview.log(f"export: wrote {len(names)} files to {args.out} in {time.time() - t0:.1f} s (no upload)")
        return 0
    # ---- step 3: upload ----------------------------------------------------------------------
    try:
        dest = DEST_FILE.read_text().strip()
    except FileNotFoundError:
        sys.exit(f"export: {DEST_FILE} missing (one line: user@host)")
    # If the key file does not exist, no key is named and ssh uses its own defaults
    # (e.g. an entry in ~/.ssh/config).
    upload(args.out, names, dest, args.key if args.key.exists() else None, place)
    # ---- step 4: remember what was sent ------------------------------------------------------
    # Only reached if the upload worked (otherwise upload() has ended the program). After a
    # failed upload the state is still the old one, so the next run tries again.
    state_file.write_text(json.dumps({"fingerprint": fp, "uploaded": int(t0)}))
    where = f"{folder(place)}/" if place and ":" not in dest else "top folder"
    tempview.log(f"export: uploaded {len(names)} files to {where} in {time.time() - t0:.1f} s")
    return 0


if __name__ == "__main__":
    sys.exit(main())

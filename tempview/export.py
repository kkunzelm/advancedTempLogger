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
import argparse
import csv
import hashlib
import json
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))  # -I leaves the script directory out of sys.path
import tempview  # noqa: E402

RANGES = (6, 24, 72, 168, 720, 8760)  # must match RANGES in index.html
FINE_HOURS = 168   # ranges up to 7 days are computed from the raw rows
AGG = 3600         # longer ranges from hourly sums; finished months are cached
MAX_AGE_H = 6      # upload at least this often, even without changes
TRIGGER = ("Temperature", "Humidity", "BatteryPercentage")  # changes of these cause an upload
DEST_FILE = Path.home() / ".config/tempview/upload-dest"
# Several places, one Pi each. Each Pi uploads its files into the folder of its place (name in
# LOCATION_FILE, one line, e.g. "Home" -> home/). List all places in LOCATIONS, e.g.
# ("Home", "Cabin"), and each page links to the other places; empty = no links.
# Without LOCATION_FILE everything goes into the top folder.
LOCATIONS = ()
LOCATION_FILE = Path.home() / ".config/tempview/location"
LIVE_LINE = 'const DATA_URL = h => "/api/data?hours=" + h;'
STATIC_LINE = 'const DATA_URL = h => "data-" + h + ".json?" + Date.now();'  # no stale cache


def fast_rows(path, since=0):
    """Yield (ts, sensor, metric, value) from one month CSV, rows older than `since` skipped.
    Faster than tempview.read_rows on the Pi Zero: plain csv.reader, one timestamp parse per
    distinct time string, and a cheap string pre-filter (1 day margin for the UTC offset)."""
    floor = time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(since - 86400)) if since else ""
    last, ts = None, 0
    with open(path, newline="") as fh:
        r = csv.reader(fh)
        next(r, None)
        for row in r:
            if len(row) != 4 or row[0] < floor:
                continue
            if row[0] != last:
                try:
                    ts = int(tempview.datetime.fromisoformat(row[0]).timestamp())
                except ValueError:
                    continue
                last = row[0]
            if ts < since:
                continue
            try:
                yield ts, row[1], row[2], float(row[3])
            except ValueError:
                continue


def aggregate(rows):
    """Hourly sums: {"sums": [[metric, sensor, bucket, sum, count], ...], "latest": {...}}."""
    acc, latest = {}, {}
    for ts, sensor, metric, v in rows:
        latest.setdefault(sensor, {})[metric] = {"value": v, "ts": ts}
        a = acc.setdefault((metric, sensor, ts // AGG), [0.0, 0])
        a[0] += v
        a[1] += 1
    return {"sums": [[m, s, b, round(t, 4), n] for (m, s, b), (t, n) in acc.items()], "latest": latest}


def month_agg(path, cache_dir):
    """aggregate() of a finished month file, cached in cache_dir (redone if the file changes)."""
    st = path.stat()
    key = [st.st_size, int(st.st_mtime)]
    cache = cache_dir / f"agg-{path.stem}.json"
    try:
        c = json.loads(cache.read_text())
        if c.get("key") == key:
            return c
    except (FileNotFoundError, ValueError):
        pass
    c = aggregate(fast_rows(path))
    c["key"] = key
    cache_dir.mkdir(parents=True, exist_ok=True)
    cache.write_text(json.dumps(c, separators=(",", ":")))
    return c


def summarize_agg(aggs, hours, now, latest):
    """Like tempview.summarize, but from hourly sums (for the long ranges); buckets are whole hours."""
    since = now - (hours + MAX_AGE_H) * 3600
    bucket = max(AGG, int(hours * 3600 / 800) // AGG * AGG)
    sums = {}
    for a in aggs:
        for m, s, b, tot, n in a["sums"]:
            t = b * AGG + AGG // 2
            if t >= since:
                x = sums.setdefault((m, s, t // bucket), [0.0, 0])
                x[0] += tot
                x[1] += n
    series = {}
    for (m, s, b), (tot, n) in sorted(sums.items(), key=lambda kv: kv[0][2]):
        series.setdefault(m, {}).setdefault(s, []).append([b * bucket + bucket // 2, round(tot / n, 2)])
    return {"now": now, "hours": hours, "bucket": bucket, "series": series, "latest": latest}


def folder(place):
    """Folder name of a place: lower case, umlauts spelled out ("Home" -> "home")."""
    return place.lower().translate(str.maketrans({"ä": "ae", "ö": "oe", "ü": "ue", "ß": "ss", " ": "-"}))


def place_nav(place):
    """Line on a place's page linking the other places (paths relative to its folder)."""
    if place not in LOCATIONS:
        return ""
    links = [f"<b>{p}</b>" if p == place else f'<a href="../{folder(p)}/">{p}</a>' for p in LOCATIONS]
    return ('<nav style="margin:0 0 10px; font-size:14px; color:var(--muted)">'
            + " · ".join(links) + "</nav>")


def build(data_dir, out, place=None):
    out.mkdir(parents=True, exist_ok=True)
    now = int(time.time())
    cur = time.strftime("%Y-%m", time.localtime(now))
    first_long = time.strftime("%Y-%m", time.localtime(now - max(RANGES) * 3600 - 31 * 86400))
    fine_since = now - (FINE_HOURS + MAX_AGE_H) * 3600
    first_fine = time.strftime("%Y-%m", time.localtime(fine_since))
    aggs, fine, latest = [], [], {}
    for f in sorted(data_dir.glob("????-??.csv")):
        if f.stem < first_long:
            continue
        if f.stem < cur:
            a = month_agg(f, out / "cache")
            if f.stem >= first_fine:
                fine += list(fast_rows(f, fine_since))
        else:  # the current month changes all the time: read it raw
            rows = list(fast_rows(f))
            a = aggregate(rows)
            fine += [r for r in rows if r[0] >= fine_since]
        aggs.append(a)
        for sensor, metrics in a["latest"].items():
            latest.setdefault(sensor, {}).update(metrics)
    names = []
    for h in RANGES:
        if h <= FINE_HOURS:
            d = tempview.summarize(fine, h, now, extra=MAX_AGE_H)
            d["latest"] = latest
        else:
            d = summarize_agg(aggs, h, now, latest)
        name = f"data-{h}.json"
        (out / name).write_text(json.dumps(d, separators=(",", ":")))
        names.append(name)
    page = (HERE / "index.html").read_text()
    if page.count(LIVE_LINE) != 1:
        sys.exit("export: DATA_URL line not found in index.html")
    page = page.replace(LIVE_LINE, STATIC_LINE)
    page = page.replace('<meta charset="utf-8">', '<meta charset="utf-8">\n<meta name="robots" content="noindex">', 1)
    page = page.replace("Server nicht erreichbar.", "Daten nicht erreichbar.")
    if place:
        for old, new in (("<title>Raumklima</title>", f"<title>Raumklima {place}</title>"),
                         ("<h1>Raumklima ", f"<h1>Raumklima {place} "),
                         ("<body>\n", "<body>\n" + place_nav(place) + "\n")):
            if page.count(old) != 1:
                sys.exit(f"export: {old!r} not found in index.html")
            page = page.replace(old, new)
    (out / "index.html").write_text(page)
    names.append("index.html")
    return names


def upload(out, names, dest, key, place=None):
    batch = []
    # A destination "user@host:dir" names the folder itself (an SFTP user locked into the folder
    # of its place uses "user@host:."); then no place folder is created below it.
    if place and ":" not in dest:  # into the folder of the place ("-": no error if it exists)
        batch += [f"-mkdir {folder(place)}", f"cd {folder(place)}"]
    batch.append(f"lcd {out}")
    for n in names:
        batch += [f"put {n}", f"chmod 644 {n}"]
    cmd = ["sftp", "-b", "-", "-q", "-o", "BatchMode=yes", "-o", "ConnectTimeout=30"]
    if key:
        cmd += ["-o", "IdentitiesOnly=yes", "-i", str(key)]
    r = subprocess.run(cmd + [dest], input="\n".join(batch) + "\n", text=True, capture_output=True, timeout=300)
    if r.returncode:
        sys.exit(f"export: sftp failed ({r.returncode}): {(r.stderr or r.stdout).strip()}")


def read_place():
    """The place of this Pi from LOCATION_FILE, or None if the file is missing or empty."""
    try:
        place = LOCATION_FILE.read_text().strip()
    except FileNotFoundError:
        return None
    if place and LOCATIONS and place not in LOCATIONS:
        sys.exit(f"export: {LOCATION_FILE} says {place!r}, known places: {', '.join(LOCATIONS)}")
    return place or None


def fingerprint(data_dir, place=None):
    """Latest temperature/humidity/battery value per sensor (from the newest month files) plus a
    hash of index.html: if this is unchanged since the last upload, there is nothing new to send."""
    vals = {}
    for f in sorted(data_dir.glob("????-??.csv"))[-2:]:
        for _, sensor, metric, v in fast_rows(f):
            if metric in TRIGGER:
                vals.setdefault(sensor, {})[metric] = v
    page = hashlib.sha256((HERE / "index.html").read_bytes()).hexdigest()[:16]
    fp = {"values": vals, "page": page}
    if place:  # moving to another place also needs an upload
        fp["place"] = place
    return fp


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--data", type=Path, default=tempview.DEFAULT_DATA)
    ap.add_argument("--out", type=Path, default=Path.home() / ".cache/tempview-export")
    ap.add_argument("--key", type=Path, default=Path.home() / ".ssh/tempview_upload_ed25519")
    ap.add_argument("--no-upload", action="store_true", help="only write the files into --out")
    ap.add_argument("--force", action="store_true", help="upload even if nothing changed")
    args = ap.parse_args()

    t0 = time.time()
    state_file = args.out / "state.json"
    place = read_place()
    fp = fingerprint(args.data, place)
    if not args.no_upload and not args.force:
        try:
            state = json.loads(state_file.read_text())
        except (FileNotFoundError, ValueError):
            state = {}
        age = t0 - state.get("uploaded", 0)
        if state.get("fingerprint") == fp and age < MAX_AGE_H * 3600 - 150:
            tempview.log(f"export: nothing new, last upload {age / 60:.0f} min ago, skipped")
            return 0
    names = build(args.data, args.out, place)
    if args.no_upload:
        tempview.log(f"export: wrote {len(names)} files to {args.out} in {time.time() - t0:.1f} s (no upload)")
        return 0
    try:
        dest = DEST_FILE.read_text().strip()
    except FileNotFoundError:
        sys.exit(f"export: {DEST_FILE} missing (one line: user@host)")
    upload(args.out, names, dest, args.key if args.key.exists() else None, place)
    state_file.write_text(json.dumps({"fingerprint": fp, "uploaded": int(t0)}))
    where = f"{folder(place)}/" if place and ":" not in dest else "top folder"
    tempview.log(f"export: uploaded {len(names)} files to {where} in {time.time() - t0:.1f} s")
    return 0


if __name__ == "__main__":
    sys.exit(main())

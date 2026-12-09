# CLAUDE.md: start here

This file is the starting point for an AI coding agent (written for Claude Code, usable by any
agent that reads project instructions) and for the person working with it. Open this folder in
the agent and say what you want, for example: *"Help me set up this project. I have a Sonoff
Zigbee Bridge Pro, two sensors and a Raspberry Pi Zero W."* The agent then follows the workflow
below.

## Context: what this project is

A small room-climate station without cloud, smart-home system or database:

```
Zigbee sensors ─> Sonoff Zigbee Bridge Pro (Tasmota) ─┐
                                                      ├─ MQTT ─> Raspberry Pi Zero W ─ SFTP ─> static web page
ESP8266 Wi-Fi sensors (own firmware) ─────────────────┘         (Mosquitto, logger, export)
```

- The bridge is reflashed with Tasmota so that it works only inside the home network.
- Both kinds of sensors publish the same JSON on `tele/<topic>/SENSOR`.
- On the Pi: Mosquitto (broker), `tempview/tempview.py` (logger to one CSV per month, local web
  page on port 8086), `tempview/export.py` (JSON files + `index.html`, uploaded by SFTP with a
  key to any web space). The browser draws the graphs; the server only stores files.

Read in this order: `README.md` (how it works), `HOWTO.md` (setup in plain words, the order of
the steps), `docs/flashing.md` (exact flashing commands and every problem met),
`docs/operations.md` (reference: Tasmota settings, MQTT topics, sensors, logger, export),
`esp8266/README.md` and `case/README.md` (extras).

Tested environment: Debian 13 on the PC, Claude Code CLI, Raspberry Pi OS 13 (32-bit) on the Pi,
Tasmota 16.0.0, Mosquitto 2.0.

## Rules

1. **Credentials belong to the person.** Never ask for the Wi-Fi, MQTT, web or SFTP password,
   never read them back, never write them into a file of this repository. The person types them
   into the device, the setup script or the provider's menu. The only place on the Pi with the
   MQTT password is `~/.config/mosquitto_sub` (mode 600); use it as
   `mosquitto_pub $(cat ~/.config/mosquitto_sub) …` without printing it.
2. **Nothing personal goes into git:** no passwords, keys, addresses, host names, Wi-Fi names,
   device addresses, measured data, firmware backups. `.gitignore` covers the usual files; check
   `git status` before every commit. Notes about the person's own setup go into a file that is
   ignored (`private/` or `notes-private.md`), not into the docs.
3. **Keep it minimal.** Python standard library, shell scripts, plain files. No database, no
   smart-home system, no web framework, no JavaScript library, no extra services. If a wish
   seems to need one of these, say so and offer the simple way first.
4. **Hardware steps are the person's.** Wires, buttons, batteries, power. Say exactly what to do
   and wait for the answer. Before any step with wires, repeat the two safety rules: 3.3 V only,
   never 5 V; never the adapter's 3.3 V and the bridge's USB power together.
5. **Commands for the person: one line each**, ready to paste, with a sentence on what it does.
   Anything with `sudo` is run by the person in a normal terminal (it asks for a password).
6. **Check, do not assume.** After each step, look at the result (a reply on MQTT, a new row in
   the CSV, the service status) before going on. Report what you saw, also when it failed.
7. **Ask before anything hard to undo:** flashing, erasing, deleting data files, changing
   settings on the bridge, uploading to the web space.
8. License: GPL-2.0-or-later (`LICENSE`). Every new source file starts with the line
   `SPDX-License-Identifier: GPL-2.0-or-later` in a comment. Do not copy in code under a licence
   that does not fit.
9. Keep `README.md`, `HOWTO.md` and `docs/` true when something changes. `HOWTO.md` is written
   for non-programmers: plain words, short sentences.

## Workflow

Do the phases in order. At the start, ask which hardware is there and which phases are wanted
(4 to 6 are optional). At the end of each phase, run its check and tell the person the result.

### 0. Take stock

- Which parts are at hand (bridge **Pro**? sensors? Pi? USB-serial adapter with 3.3 V?).
- On the PC: operating system, is the adapter visible (`/dev/ttyUSB0` on Linux, user in group
  `dialout`), is Python there. Is the Pi reachable by `ssh`?
- Agree on names: host name of the Pi, room names for the sensors (no spaces), MQTT topic
  (`zbbridge` unless there is a second bridge).

### 1. Raspberry Pi (HOWTO Part 1)

- The person writes the SD card (Raspberry Pi OS Lite **32-bit**, SSH on) and boots the Pi;
  the first boot can take ten minutes.
- Copy this repository to the Pi. The person runs `scripts/setup-mosquitto.sh` and
  `sudo loginctl enable-linger <user>`, then `tempview/install.sh`.
- Remind the person to give the Pi a fixed address in the router.
- **Check:** `systemctl --user status tempview` is active; `http://<pi>:8086` answers;
  `mosquitto_sub -t 'tele/#' -v -W 5` connects without an error.

### 2. Bridge: Tasmota (HOWTO Part 2, `docs/flashing.md`)

- `scripts/download.sh` fetches the firmware files into `firmware/`.
- Set up esptool (a Python environment), identify the chip, offer a backup of the stock firmware
  (115200 baud; it stays out of git), write `tasmota32-zbbrdgpro.factory.bin`.
- The person moves the bridge to its own USB power and enters the Wi-Fi through the
  `tasmota-…` access point.
- Coordinator firmware for the CC2652P: upload the `.hex`, then `cc.check()` and `cc.flash()`
  as in `docs/flashing.md`, step 8. It takes about ten minutes; do not interrupt it.
- The person sets the web password and the MQTT settings in the bridge's web page. Then set
  `SetOption83 1` and `MqttLog 2`.
- Known traps: garbage on the serial line = bridge still on the adapter's power; the HTTP API
  `/cm` is switched off in this Tasmota build, so talk to the bridge by MQTT, the web Console or
  the serial line (`scripts/tser.py`); a second bridge nearby needs its own channel and PanID.
- **Check:** `tele/<topic>/LWT` says `Online`; the bridge's log shows `Started as coordinator`.

### 3. Sensors (HOWTO Part 3)

- For each sensor: `ZbPermitJoin 1`, the person inserts the batteries or holds the button,
  read the short address from the reply, `ZbName` at once. `ZbProbe` if the interview was
  incomplete.
- Set the reporting with `scripts/zbconfig.py write <names>`, confirm with `read`.
- Watch `LinkQuality` at the final place of each sensor. Below about 40 propose a mains-powered
  Zigbee router (smart plug) in between; battery sensors do not relay.
- **Check:** new rows for every sensor in `~/.local/share/tempview/YYYY-MM.csv` on the Pi and a
  tile on the local page.

### 4. Public web page (HOWTO Part 4, optional)

- The person creates an extra SFTP user at the web space, limited to its own folder.
- Create the key on the Pi (`~/.ssh/tempview_upload_ed25519`, no passphrase). The person puts
  the public half in place and makes the first connection by hand (host key).
- The person writes `user@host` into `~/.config/tempview/upload-dest`; optional place name in
  `~/.config/tempview/location`.
- Try `tempview/export.py --no-upload` first, look at the files in `~/.cache/tempview-export/`,
  then `tempview/install-export.sh`.
- Tell the person plainly: the page is unlisted, not secret.
- **Check:** the timer is listed (`systemctl --user list-timers`), the public address shows the
  page with fresh values.

### 5. ESP8266 sensors (optional, `esp8266/README.md`)

Build tools, `build.sh`, `flash.sh`, the person fills in the setup page. Read the notes on
worn-out flash and on the D0–RST resistor first. **Check:** `tele/<id>/STATE` and a tile.

### 6. Case (optional, `case/README.md`)

STL files are ready to print. Changing sizes needs FreeCAD and a board model that is not
included.

### 7. Wrap up

- Fixed addresses for Pi and bridge set? Web password on the bridge set?
- Pull the power of the Pi once (with the person's consent) and check that everything comes
  back by itself.
- Show how to back up: copy `~/.local/share/tempview/` from the Pi.
- If the person keeps their own fork: `git status` clean of personal files.

## When something fails

Look first at `http://<pi>:8086/events` (the event log), then at the table "Problems met" in
`docs/flashing.md` and "If something does not work" in `HOWTO.md`. Change one thing at a time
and say what you changed.

## Changing the code

- Test the logger with `--data /tmp/tempview-test`, the export with `--no-upload`.
- `RANGES` must match in `tempview/export.py` and `tempview/index.html`; `export.py` replaces
  fixed lines of `index.html` and stops if it does not find them.
- The service files contain `@HERE@`; the install scripts fill in the real path. Run the
  install script again after moving the folder.
- ESP8266: raising `CFG_MAGIC` or changing the `Config` struct resets the stored settings of
  every sensor at its next update.

# Operating the bridge, the sensors and tempview

Reference for daily use. Overview in `../README.md`, setup in `../HOWTO.md`, flashing in
`flashing.md`. In the examples `<bridge>` is the address of the bridge, `<pi>` the address or
name of the Raspberry Pi, and the room names are examples.

## 1. Talking to Tasmota

Tasmota commands (e.g. `Status 0`, `ZbInfo`, `ZbPermitJoin 1`) can be sent four ways:

| Way | How | Notes |
|---|---|---|
| Web Console | http://\<bridge\> -> Tools -> Console | easiest by hand |
| MQTT | `mosquitto_pub $(cat ~/.config/mosquitto_sub) -t cmnd/zbbridge/<Command> -m '<args>'` | reply on `stat/zbbridge/RESULT` (or `tele/…/SENSOR` for Zigbee data) |
| Serial (adapter TX/RX/GND attached) | `python -I scripts/tser.py [--wait S] "Cmd 1" "Cmd 2"` (needs pyserial) | prints the log for S seconds per command (default 3) |
| HTTP API `/cm?cmnd=` | **does not work**: disabled in the Tasmota 16.0.0 zbbrdgpro build (`Status 5` shows `"HTTP_API":0`, the main page shows "HTTP API Disabled"). The server closes the connection without data. | `scripts/tasmota-cmd.sh` is kept for builds that have it |

`scripts/tser.py` notes: it opens `/dev/ttyUSB0` at 115200 baud; nothing else may hold the port
(`fuser /dev/ttyUSB0`). Old log lines sometimes come out of the adapter's buffer first. The
serial console only works with the bridge on its own USB power (see `flashing.md`, power).

## 2. Tasmota settings (non-default)

| Setting | Value |
|---|---|
| Module / template | `Sonoff Zigbee Pro` (set by the factory zbbrdgpro image) |
| Wi-Fi | your network; a second one can be entered as AP2 (Tasmota tries both) |
| WebPassword | set one under Configuration -> Other (user `admin`) |
| MQTT | host = the Pi, port 1883, user `zbbridge`, topic `zbbridge` (Configuration -> MQTT) |
| `ZbName` | one name per sensor, e.g. `ZbName 0x3F7C,Livingroom` |
| `SetOption83 1` | Zigbee friendly names instead of short addresses in messages |
| `MqttLog 2` | the bridge sends its log (errors + info) to `stat/zbbridge/LOGGING`; tempview writes it to the event log (section 5). Lines from while MQTT was down arrive after the reconnect |
| `SetOption19` | OFF (default): no Home Assistant discovery |

Zigbee pairings and names live in the bridge's file system and survive restarts.

**Router plug** (mains-powered Zigbee device, e.g. Sonoff S60ZBTPF): pair it like a sensor. It
relays Zigbee also with its relay off. To make the relay come back as it was after a power cut:
`ZbSend {"Device":"<name>","Endpoint":1,"Write":{"StartUpOnOff":255}}` (Tasmota shows 255 as
`null` when read back). `ZbMap` shows which device talks through which. A battery sensor picks
a new parent only after its battery was out for ~10 s; a short button press does not do it.

## 3. MQTT

Broker: Mosquitto 2.0 on the Pi, installed by `scripts/setup-mosquitto.sh`:
`/etc/mosquitto/conf.d/lan.conf` = `listener 1883`, `allow_anonymous false`,
`password_file /etc/mosquitto/passwd` (user `zbbridge`, owner root:mosquitto, mode 640).
Change the password: `sudo mosquitto_passwd /etc/mosquitto/passwd zbbridge && sudo systemctl restart mosquitto`,
then update the bridge (Configuration -> MQTT), `~/.config/mosquitto_sub` and every ESP8266
sensor (setup page).

Client login file `~/.config/mosquitto_sub` (mode 600, written by `tempview/install.sh`), read
automatically by `mosquitto_sub`:
```
-h localhost
-u zbbridge
-P <password>
```
With it, `mosquitto_sub -t 'tele/#' -v` needs no further options. For `mosquitto_pub` pass the
options by hand: `mosquitto_pub $(cat ~/.config/mosquitto_sub) -t … -m …`. This file is the
only place on the Pi where the MQTT password is in plain text (the broker keeps a hash).

Topics (topic name `zbbridge`):

| Topic | Content |
|---|---|
| `tele/zbbridge/LWT` | `Online` / `Offline` (retained, last will) |
| `tele/zbbridge/STATE` | uptime, Wi-Fi signal etc., every 5 min (TelePeriod 300) |
| `tele/zbbridge/SENSOR` | **Zigbee readings**: `{"ZbReceived":{"Livingroom":{"Device":"0x3F7C","Name":"Livingroom","Temperature":23.4,"Humidity":51,"Endpoint":1,"LinkQuality":200}}}` |
| `tele/zbbridge/RESULT` | Zigbee state changes (`ZbState`) |
| `stat/zbbridge/RESULT` | replies to commands |
| `cmnd/zbbridge/<Command>` | send commands here |
| `tele/<id>/SENSOR`, `tele/<id>/STATE`, `cmnd/<id>/set` | the ESP8266 sensors, see `../esp8266/README.md` |

Test message: publish `ZbInfo` -> one `tele/zbbridge/SENSOR` message `{"ZbInfo":{…}}` per sensor
with the last known values.

## 4. Sensors

Sonoff AirGuard TH, Zigbee model `SNZB-02DR2`, battery powered (sleepy end devices). Clusters:
0x0000 Basic, 0x0001 Power, 0x0003 Identify, 0x0402 Temperature, 0x0405 Humidity, 0x0020 Poll,
0xFC57, 0xFC11.

Reporting, as set by `scripts/zbconfig.py`:

| Attribute | Min | Max | Change | Pairing default |
|---|---|---|---|---|
| Temperature (0402/0000) | 60 s | 3600 s | 0.2 °C | 30 s / 3600 s / 0.5 °C |
| Humidity (0405/0000) | 60 s | 3600 s | 2 % | 30 s / 3600 s / 1 % |
| BatteryPercentage (0001/0021) | 3600 s | 21600 s | 5 | 1620 s / 1740 s / 2 (= every 29 min) |

Why: with the defaults, room temperature rarely crossed the 0.5 °C threshold (steps were
0.1-0.4 °C), so temperature came only hourly, while the battery reported every 29 min.

Read or set it with `python3 -I scripts/zbconfig.py read|write <name> [<name> …]` on the Pi
(values in its `CONFIG`; `--topic` for another bridge topic). It waits for each sensor's next
message (they only listen for a few seconds after sending) and sends one `ZbSend` per cluster at
once. Answers: `ReadConfig` with the values; a write answers `ConfigResponse: {}` (= accepted;
the script does not count that as an answer and keeps retrying, check with `read`). `ZbConfirm`
status 240 = the message expired before the sleeping sensor fetched it; the next try usually
works. By hand:
`ZbSend {"Device":"Livingroom","Config":{"Temperature":{"MinInterval":60,"MaxInterval":3600,"ReportableChange":0.2}}}`

**Other messages from the sensors:** besides readings and battery, each sensor sends a **time
request** (Time cluster 0x000A: Time, TimeZone, LocalTime, DstStart, DstEnd, DstShift) every
~15 min, and 2-3 Sonoff `FC11` messages per hour (vendor cluster; Tasmota shows nonsense
attribute ids with `null`). The bridge adds `LinkQuality` to every received frame; the sensor
does not send it. Tasmota 16.0.0's auto-responder answers only Time, TimeZone and LocalTime and
drops the DST attributes. `scripts/zbtime.py` was an experiment to answer those too: the sensors
kept asking every ~15 min, so the interval is fixed in the sensor firmware. The script is kept
for reference and is not needed.

**Pairing a new sensor:** `ZbPermitJoin 1` (opens 60 s), hold the sensor's button ~5 s until it
blinks (new sensors pair on their own when the batteries go in). The log shows `ZbState`
Status 34/30/32/33, then `ZbReceived` with `ModelId`. If the interview was incomplete (no
`ModelId`, no `auto-bind` lines): `ZbProbe 0x....` while the sensor is awake. Then
`ZbName 0x....,Room`. To tell identical sensors apart: breathe on one, its humidity jumps.

Readings that arrive between pairing and `ZbName` are logged under the short address and show
as an extra sensor. Name the sensor at once, or rename those rows in the month's CSV file.

**Removing a sensor:** `ZbForget <name>`.

**A sleeping sensor cannot be made to send from the bridge** (`ZbSend … Read` ends with
`ZbConfirm` status 240); press its button or re-insert the battery.

**Range:** link quality (`LinkQuality`, 0-255) is in every message; > 100 very good, 50-100 fine,
< 30-40 unreliable. Next to the bridge sensors read ~200. Indoors typically 10-20 m through 1-2
walls; concrete and metal cut it hard. Battery sensors do not relay; a mains-powered Zigbee
device (e.g. a smart plug) acts as a router and extends the mesh automatically.

## 5. tempview (logger + web graphs)

`tempview/tempview.py`: Python standard library only, no database.
- Runs `mosquitto_sub -t 'tele/+/SENSOR' -k 60` (login from `~/.config/mosquitto_sub`;
  restarts it 10 s after it exits), parses `ZbReceived`, keeps `Temperature`, `Humidity`,
  `Pressure`, `BatteryPercentage`, `Voltage`, `LinkQuality`. The topic is a wildcard so the
  ESP8266 sensors are logged too; a reading with its own `"Time"` (epoch s, not in the future)
  is filed at that time (readings that a sensor buffered and sent later), in the month file of
  that time.
- Bad UTF-8 in a message is replaced, and a message that fails to parse is skipped and logged
  ("skipped message"), so one broken frame cannot stop the logging.
- `LinkQuality` is only kept from messages that also carry a temperature, humidity or battery
  value (the bridge measures it on every frame, also on time requests).
- Appends to one CSV per month: `~/.local/share/tempview/YYYY-MM.csv`,
  columns `time,sensor,metric,value`, time = local ISO 8601 with offset. Readable with `less`
  or a spreadsheet; back up by copying.
- Serves `tempview/index.html` and `/api/data?hours=N` on port 8086 (all interfaces, so phones
  on the LAN can use `http://<pi>:8086`). The API averages readings into at most ~800 buckets
  per line. The page shows a tile per sensor (temperature, humidity, battery, link, age) and
  graphs of temperature, humidity, pressure, signal (0-255), battery (0-100 %) and ESP8266
  supply voltage for 6 h / 24 h / 3 d / 7 d / 30 d / 1 year, and follows the system's dark mode.
  Lines break at gaps > 2 h (battery: dots only). Temperature and humidity lines carry a dot for
  each reading in the ranges up to 7 days (beyond that the points are hourly or longer averages).
  Made for phones too: tiles two per row, large range buttons; tapping a graph (or mouse hover)
  shows the time and every sensor's value there. Reloads every 60 s only while the page is
  visible, at once when it becomes visible again.
- The one-year view of the *local* page reads all CSV files each time; on a Pi Zero that can
  take up to ~2 min with a full year. The exported page is fast (it uses cached files).
- Serves OTA images for the ESP8266 sensors: `/firmware/<name>.bin` from
  `~/.local/share/tempview/firmware/` (plain `*.bin` names only, with an `x-MD5` header).
- **Event log:** a second `mosquitto_sub -v -R` on `tele/+/LWT`, `tele/+/STATE`,
  `tele/+/RESULT`, `stat/+/RESULT`, `stat/+/LOGGING` writes one line per event to
  `~/.local/share/tempview/events-YYYY-MM.log` (`<Pi time>  <device>  <text>`): Online/Offline,
  Zigbee results (`ZbState` joins/leaves, `ZbMap` …), command replies, the bridge's own log
  (`MqttLog 2`: Wi-Fi/MQTT connects and failures, `ZIG:` lines), the hourly ESP8266 `STATE`,
  the bridge's 5-min `STATE` only when it restarted or Wi-Fi/MQTT reconnected, and the logger's
  own MQTT drop-outs. A few KB per day. Read it with `less`, or `http://<pi>:8086/events`
  (last 300 lines, `?lines=N`). `--no-events` turns it off. Look here first when a sensor drops
  out: Tasmota's own log is RAM only and a few minutes long.

Run by hand: `python3 -I tempview/tempview.py [--port 8086] [--data DIR] [--topic T]`
(stop with Ctrl+C; `--data /tmp/tempview-test` keeps test data apart).

As a service: `tempview/install.sh` (creates `~/.config/mosquitto_sub` if missing, asking for
the password; writes `tempview.service` into `~/.config/systemd/user/`; enables and starts it).
Status: `systemctl --user status tempview`. User services only run while the user is logged in,
unless `sudo loginctl enable-linger <user>` was run once.

## 6. Web export and upload (`tempview/export.py`)

- Every 5 minutes (user timer `tempview-export.timer` -> `tempview-export.service`) it writes
  into `~/.cache/tempview-export/` on the Pi: `data-<hours>.json` for each range button (6, 24,
  72, 168, 720, 8760 h; same format as tempview's `/api/data`) and `index.html` (the tempview
  page, reading those files, `noindex` for search engines), then uploads them with OpenSSH
  `sftp` and sets them to mode 644.
- **Destination:** `~/.config/tempview/upload-dest` on the Pi, one line `user@host` (mode 600).
  It is not in this repository. `user@host:dir` uploads into that folder as it is.
- **Login:** key `~/.ssh/tempview_upload_ed25519` on the Pi (no passphrase, so the timer can use
  it; `--key` names another file). The public key is in `.ssh/authorized_keys` of the SFTP
  user at the web space (`.ssh` mode 700, the file 600), or entered in the provider's menu.
  No password is stored. The server's host key must be in the Pi's `~/.ssh/known_hosts`
  (connect once by hand).
- Use an **extra SFTP user locked into the upload folder**. Revoke by deleting that user or the
  key line. Note: if the SFTP user's start folder is itself published on the web, `.ssh` lies
  inside the web folder. It holds only a public key, and with mode 700 the web server cannot
  read it; if your provider lets you choose, give the user a start folder one level above the
  published one and use `user@host:published-folder`.
- **One folder per place:** with `~/.config/tempview/location` (one line, e.g. `Home`) the files
  go into the folder of that name in lower case (`home/`, created if missing; not with the
  `user@host:dir` form) and the page shows the name in its title. With several Pis in several
  places, list the names in `LOCATIONS` in `export.py`; each page then links to the others.
- **Uploads only on change:** the timer checks every 5 min, but a run sends only if a sensor has
  a new temperature, humidity or battery value since the last upload, `index.html` changed, or
  the last upload is 6 h old (`MAX_AGE_H`). Signal values alone do not count. State:
  `~/.cache/tempview-export/state.json`; `export.py --force` sends anyway. The JSON files carry
  6 h extra data and the page ends its time axis at the browser's clock, so a copy up to 6 h old
  still fills the graphs; the tile age turns red only after 7 h (3 h on the local page).
- **Speed on the Pi Zero:** finished months are summed into hourly buckets once and cached in
  `~/.cache/tempview-export/cache/agg-YYYY-MM.json`; only the current month (and for the 7-day
  view the previous one) is read raw. Without that a year of CSV takes minutes.
- Test without upload: `python3 -I tempview/export.py --no-upload`.
- Install the timer: `tempview/install-export.sh` (needs `upload-dest`).
  Status: `systemctl --user status tempview-export`, `systemctl --user list-timers`.
- Files are overwritten in place (no temp file + rename), so a visitor can rarely catch a half
  written JSON; the page simply loads again after 60 s.

JSON format (both `/api/data` and the files):
```json
{"now": 1796300000, "hours": 24, "bucket": 108,
 "series": {"Temperature": {"Livingroom": [[1796213654, 21.1], [1796213762, 21.2]]}},
 "latest": {"Livingroom": {"Temperature": {"value": 21.4, "ts": 1796299900}}}}
```
`now` and all times are Unix seconds, `bucket` is the averaging step in seconds, each point is
`[middle of the bucket, average]`.

## 7. ESP32 GPIO map of the bridge (from `Gpio 255`)

| GPIO | Function |
|---|---|
| 0 | boot pin, header "GP100" |
| 1 / 3 | UART0 TX0 / RX0, header (serial console) |
| 2 | LedLink_i (status LED, inverted) |
| 4 | Buzzer (per template) |
| 6-11 | internal SPI flash, **never use** |
| 12 | strapping pin (flash voltage), avoid |
| 15 | Zigbee Rst1 = CC2652P reset |
| 16 / 17 | PSRAM |
| 19 | Zigbee Tx (ESP32 -> CC2652P) |
| 21 | Led_i1 (second LED, inverted) |
| 22 | Zigbee Rst2 = CC2652P BSL/boot pin (used by the flasher) |
| 23 | Zigbee Rx (CC2652P -> ESP32) |
| 25 / 26 | I2C SDA / SCL (template; unknown if anything is connected) |
| 27 | Button1 |
| 13, 14, 33 | the only ones Tasmota offers as free; probably not routed to a pad |
| 34-39 | input only |

## 8. Security notes

- Tasmota stores the Wi-Fi password in plain text in its flash; anyone with physical access
  and a serial adapter can read it. The settings backup download also contains it.
- Without a WebPassword anyone on the LAN can reconfigure or reflash the bridge. Set one.
- The web UI of the bridge, tempview's local page and MQTT are plain (unencrypted) inside the LAN.
- Anybody who can publish on the broker (password needed) can send Tasmota commands and trigger
  an ESP8266 firmware update. Keep the MQTT password to your own devices.
- The upload goes out from the Pi; no port forwarding and nothing listening towards the internet.
- The stock firmware backup of the bridge may contain device keys: do not publish it.

## 9. The Raspberry Pi

Pi Zero W, Raspberry Pi OS Lite 13 (32-bit; the Zero W is ARMv6, 64-bit images do not boot).
On first boot the Pi answers ping minutes before sshd is up ("connection refused" until about
7 min after power-on).

- Root steps: `scripts/setup-mosquitto.sh` (installs `mosquitto` + `mosquitto-clients`, MQTT
  user `zbbridge`) and `sudo loginctl enable-linger <user>`.
- Everything else runs as the normal user: `tempview/install.sh`, `tempview/install-export.sh`.
- Give the Pi and the bridge fixed DHCP leases in the router: the bridge has the Pi's address
  as its MQTT host.
- Send a command from the Pi: `mosquitto_pub $(cat ~/.config/mosquitto_sub) -t cmnd/zbbridge/ZbInfo -n`

**Moving everything to another network:** Zigbee pairings, names, the CSV data, the upload key
and the upload need nothing. To redo: the bridge's Wi-Fi (enter the new network beforehand as
AP2, or use the `tasmota-…` access point it opens when it finds no known Wi-Fi), the Pi's Wi-Fi
(`sudo nmcli connection add type wifi ifname wlan0 con-name <name> ssid '<SSID>' wifi-sec.key-mgmt wpa-psk wifi-sec.psk '<password>'`
beforehand), fixed leases in the new router, and the bridge's MQTT host.

## 10. Ideas

- Daily min/max on the page.
- **Buffer on the bridge for Wi-Fi outages** (not written): when the Wi-Fi is gone, Tasmota
  drops every Zigbee reading, while the ESP8266 sensors keep theirs. A Berry script
  (`autoexec.be`) on the bridge could keep readings with their time while MQTT is down, write
  them to the bridge's file system in batches (every 30 min or 50 readings, to spare the
  flash), and publish them with `"Time"` when MQTT is back; tempview already files such
  readings at their own time. Flash wear is no concern with batching: LittleFS spreads writes
  over all free blocks, and 12-25 writes per night come to well under 1 % of the usual
  100,000 erase cycles in five years.

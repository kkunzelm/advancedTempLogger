# ESP8266 sensors (Wemos D1 mini) for tempview

Firmware `tempsensor` for battery-powered Wemos D1 mini sensors. It sends the **same JSON as the
Tasmota Zigbee bridge**, so tempview on the Pi logs and graphs these sensors like the Zigbee ones.

A printable case for such a sensor (D1 mini, cell and sensor) is in the older project
https://github.com/kkunzelm/simpleTempLogger/tree/master/CAD , where these boards come from.

## Would you start with an ESP8266 today? Probably not

The ESP8266 boards used here were **recycled from an earlier project**; that is the only reason
for this chip. For a new battery sensor, a board with an **ESP32-C3** is currently the better
choice. The arguments:

- **Waking up needs no extra wire.** The ESP8266 can only wake from deep sleep by pulling its own
  reset pin (D0 wired to RST). That wire causes the flashing trouble and the unreliable wake-ups
  described below. The ESP32-C3 has a real sleep timer inside and simply continues.
- **It knows why it woke up.** The ESP8266 cannot tell a press on the reset button from its
  timer; the ESP32-C3 reports timer, button or power-on separately. The awkward "press reset
  while the LED is lit" trick for the setup page would not be needed.
- **Lower sleep current of the chip** (a few microamperes instead of about 20), and it can sleep
  for many hours in one go; the ESP8266 is limited to about three and a half hours.
- **USB is built into the chip.** No separate USB-serial chip on the board that draws current
  all the time, and flashing works without pressing buttons at the right moment.
- **It can measure the battery properly** with a normal analogue input, and it has more memory
  and built-in encryption hardware, enough to use encrypted MQTT (TLS) if wanted.
- **It also speaks Bluetooth Low Energy**, which makes other ways of setup possible.
- **It is the current product.** The ESP8266 is from 2014 and gets little further development;
  the ESP32-C3 costs about the same.

What stays the same: the board decides the battery life as much as the chip. A cheap development
board with a wasteful voltage regulator or a power LED eats the advantage; look for a board made
for battery use. Note that this has **not been built or tested here**. The program in this
folder is written for the ESP8266; the sleep, clock-memory and voltage-measuring parts would have
to be rewritten for an ESP32-C3, the rest (sensors, MQTT, setup page, updates) carries over.

| Board | Sensor | Wiring | Values |
|---|---|---|---|
| A | DS18B20 | data on D3 (GPIO0) or D4 (GPIO2, shared with the LED: it flickers when the sensor is read), 4.7 kΩ to 3.3 V, VCC 3.3 V | Temperature |
| B | BME280 | SCL D1 (GPIO5), SDA D2 (GPIO4), 3.3 V | Temperature, Humidity, Pressure |

The firmware finds out which sensor is attached by itself (BMP280 works too, without humidity).
Every board also reports its supply voltage (`ESP.getVcc()`, i.e. after the regulator; needs A0
floating; cut the A0 divider trace if the board has one) and Wi-Fi signal.
**D0 (GPIO16) must be connected to RST** (D1 mini v3: the `SLEEP` pads), otherwise it never wakes up.

## What it does

- **Measuring** every `interval` (300 s) with the radio **off** (woken with `WAKE_RF_DISABLED`,
  ~0.1–0.2 s awake). The DS18B20 converts while the ESP sleeps (started before sleeping, read at
  the next wake), so there is no 750 ms wait; the BME280 runs one forced measurement (~10 ms) and
  sleeps itself.
- **Sending only on change**, like the Zigbee sensors: a reading is queued if temperature moved by
  `dT` (0.2 °C), humidity by `dH` (2 %), pressure by `dP` (1 hPa), or `maxInterval` (3600 s) passed.
  Only then the ESP reboots with the radio on, connects with the remembered access point, channel
  and IP address (no scan, no DHCP; real DHCP every 12 h), publishes, and sleeps.
- **Night** (`nightStart`–`nightEnd`, default 23:00–07:00, local time): made for homes where the
  router switches its Wi-Fi off at night, so the sensor does not even try (set both times equal,
  e.g. `23:00`–`23:00`, for no night window). Readings are kept in RTC memory (up to 48) and sent with their
  time stamps (`"Time"`) at the first wake after `nightEnd`; tempview files them at that time, so
  the graph has no night gap. Readings that failed in the daytime are kept the same way.
- **Clock**: NTP from the router (gateway), else `pool.ntp.org`, every 6 h; in between it counts
  its sleep times and learns the error of the sleep timer (`Ppm` in the state message).
- **Wi-Fi and settings are not in the firmware.** The access point `Sensor-<id>` (open, page
  http://192.168.4.1) opens
  - when nothing is stored (first start), for 10 min;
  - after 3 failed Wi-Fi attempts in a row in the daytime, for 3 min, at most every 2 h, **never
    in the night window** and never while the clock is unknown (e.g. right after a battery change,
    it could be night), not with a low battery;
  - when asked for by hand, for 10 min, also at night:
    - **power on** (battery in, or USB without battery): the blue LED lights for 3 s; **press reset
      while it is lit** -> portal. The same works with a reset while the ESP happens to be awake.
      A reset while it sleeps (nearly always) cannot be told apart from its timer wake-up (the
      ESP8266 reports both as "deep-sleep wake"), so the reset button alone does not do it.
    - **by MQTT**, without touching it: `{"portal":"<any new word>"}` on `cmnd/<id>/set` (retained),
      e.g. `mosquitto_pub $(cat ~/.config/mosquitto_sub) -r -t cmnd/balcony/set -m '{"portal":"again-1"}'`.
      The sensor opens the portal after its next hourly check, once per new word.
  The page asks for: Wi-Fi, sensor **name** (e.g. `Balcony`; it is shown in tempview and gives the
  MQTT id `balcony`, umlauts spelled out), MQTT server/port/user/password, intervals, thresholds,
  night window, switch-off voltage, altitude (for sea-level pressure; 0 = station pressure),
  NTP server. The MQTT password field stays empty; leave it empty to keep the stored one.
  The portal also offers a firmware upload in the browser (menu "Update").
- **Altitude = altitude of the place where the sensor hangs**, in metres above sea level.
  With it the sensor sends sea-level pressure (as in weather reports; standard-atmosphere formula,
  a few hPa off in cold weather); with 0 it sends the pressure at its location. Careful: a
  retained `cmnd/<id>/set` with `"altitude"` on the Pi is applied again at every hourly check and
  overrides a value typed into the portal, so change it there too, e.g.
  `mosquitto_pub $(cat ~/.config/mosquitto_sub) -r -t cmnd/balcony/set -m '{"altitude":520}'`.
- **Low battery**: after 3 readings below `lowMv` (3000 mV) it sends a last message
  (`"BatteryLow":1`) and switches off completely (`deepSleep(0)`) until reset, to protect the cell.
  0 = never.
- **OTA**: see below.

## MQTT

| Topic | Content |
|---|---|
| `tele/<id>/SENSOR` | `{"ZbReceived":{"Balcony":{"Name":"Balcony","Device":"balcony","Temperature":3.25,"Humidity":81.5,"Pressure":1013.2,"Voltage":3.31,"Time":1764500000,"LinkQuality":180,"RSSI":-62,"Version":"1.0.0"}}}` |
| `tele/<id>/STATE` | retained, once an hour: version, sensor type, IP, RSSI, Vcc, all settings, clock error |
| `cmnd/<id>/set` | retained, read once an hour: settings and OTA request (JSON, see below) |

`LinkQuality` = Wi-Fi RSSI mapped to 0–255 (-100 dBm -> 0, -30 dBm -> 255) so tempview's signal
graph works; `RSSI` is the raw value. Only the newest reading of a batch carries them.

MQTT login: the Pi's broker has no anonymous access. Either use the existing user `zbbridge`, or
(better) give the ESP sensors their own user, on the Pi (needs sudo):
`sudo mosquitto_passwd /etc/mosquitto/passwd esp && sudo systemctl restart mosquitto`

Change settings without the portal (on the Pi; keys may be left out):
`mosquitto_pub $(cat ~/.config/mosquitto_sub) -r -t cmnd/balcony/set -m '{"interval":300,"maxInterval":3600,"dT":0.2,"nightStart":"23:00","nightEnd":"07:00"}'`
Other keys: `dH`, `dP`, `lowMv`, `altitude`, `ntp`, `portal` (above), `version`/`ota` (below). Applied at the next hourly check, confirmed
in `tele/<id>/STATE`. Publishing a new retained message replaces the old one (keys that are left
out keep their current value in the sensor).

## Building and flashing

The DS18B20 is looked for on D3, then on D4 (since 1.0.1).

- Tools: `build-env/arduino-cli` (v1.5.1, copied out of the Arduino IDE 2 AppImage
  with `--appimage-extract`; any arduino-cli works), config `build-env/arduino-cli.yaml`: ESP8266 core 3.1.2 from
  `~/.arduino15`, libraries in `build-env/user/libraries` (WiFiManager 2.0.17, PubSubClient 2.8,
  OneWire 2.3.8, DallasTemperature 4.0.6 (unused), ArduinoJson 7.4.3). `build-env/` and `out/` are not in git.
  Recreate: extract the AppImage as above, then
  `build-env/arduino-cli --config-file build-env/arduino-cli.yaml lib install WiFiManager PubSubClient OneWire ArduinoJson`
- `./build.sh` -> `out/tempsensor-<FW_VERSION>.bin` (board **generic ESP8266 with a 2 MB layout**
  `eesz=2M64`, DIO, although the D1 mini has 4 MB; ~990 KB for OTA images, the image is ~410 KB; see
  "Worn-out flash" below). `DEBUG=0 ./build.sh` builds without serial output.
- `./flash.sh --erase` the first time (wipes the old firmware's stored Wi-Fi and data), later
  `./flash.sh`. **Press RESET on the board, again every ~2 s, until esptool says "Connected"**
  (see "Flashing problem" below). Uses esptool from the conda env `zbbridge`
  (a Python environment with esptool, see `../docs/flashing.md`, step 2).
- Serial log: `conda run --no-capture-output -n zbbridge python -I monitor.py` (115200 baud). Opening
  the port pulses reset: it wakes a sleeping board and **kills an open setup portal**, so start it
  before, not during, the portal setup.
- New version: raise `FW_VERSION` in `tempsensor/tempsensor.ino`, `./build.sh`, then OTA.

### Worn-out flash on boards that ran an older firmware

After `flash.sh --erase` one six-year-old board (Winbond 4 MB) boot-looped with
`sys param error` / `sec 3fe error`. Sectors 0x3FD000–0x3FFFFF, where the Espressif SDK keeps its
Wi-Fi settings at the end of a 4 MB layout, **no longer erased** (0x3FE000 read all zero after
erasing; the others had stuck bits); everything below erased fine. Cause: its old firmware called
`WiFi.begin(ssid, password)` with persistence on at every wake, every 30 s for six years, and the
SDK rewrote those sectors each time (flash lasts ~100 000 erase cycles). Fix: the image is built for
a 2 MB layout, so the SDK uses 0x1FC000–0x1FFFFF instead (erase that area once with
`esptool erase-region 0x1F0000 0x10000` before the first flash on such a board).
tempsensor writes flash only when a setting changes, so it does not wear the chip.
**Do not use `--erase` with an image built for 4 MB on such boards.** A board with more dead
sectors (it never woke from deep sleep again after the first send) had to be thrown away.

### Flashing problem with D0–RST

With D0 bridged to RST, GPIO16 holds RST high while the ESP sleeps, against the USB adapter's
reset transistor, so the automatic reset of esptool mostly does not get through; and the ESP is
asleep >99 % of the time. `flash.sh` therefore retries endlessly while you press reset.
**Better: remove the solder bridge and put a resistor between D0 and RST**; esptool
then connects at once without pressing reset, and the wake-up works (RST is pulled to ~0.3 V
against the board's 10 kΩ pull-up). Alternative: replace the solder bridge on the `SLEEP` pads by a **Schottky diode**
(e.g. 1N5819, BAT43, BAT85): **cathode (ring) to D0, anode to RST**. GPIO16 can then still pull
RST low to wake up, but no longer fight the adapter (or the reset button). **Use 470 Ω, not 1 kΩ**: with 1 kΩ a board woke only sometimes,
the ESP then hung in deep sleep for hours; with 470 Ω it woke 30 of 30 times in a test, and esptool still connects without pressing reset. Once the firmware runs, updates go over the air.

## OTA

`./ota.sh <id>` (e.g. `PI=<ssh name of the Pi> ./ota.sh balcony`) copies the newest `out/tempsensor-*.bin` to the Pi
(`~/.local/share/tempview/firmware/`, served by tempview at `http://<pi>:8086/firmware/<file>`
with an `x-MD5` header that the ESP checks) and publishes the retained
`cmnd/<id>/set = {"version":"1.0.1","ota":"/firmware/tempsensor-1.0.1.bin"}`. At its next hourly
command check the sensor downloads it (a path is taken relative to `http://<MQTT host>:8086`),
restarts, and reports the new version in `tele/<id>/STATE` and in every reading (`Version`).
A sensor that already runs that version ignores the message; a version that failed 3 times is not
tried again until a different version is offered. No OTA with a low battery. After an update the
sensor starts with a fresh RTC state (clock unknown until its first NTP sync a moment later),
because the boot loader's update command lives in the same RTC memory.
Security: anybody who can publish on the broker (password needed) can trigger an update with any
image the sensor can reach; inside the home LAN that is accepted.

## Energy estimate (D1 mini, 18650 cell on the 5V pin)

| Part | Old firmware (30 s, Wi-Fi + DHCP + NTP each time) | tempsensor |
|---|---|---|
| measuring wakes | — | ~0.2 s × ~20 mA every 5 min ≈ 0.3 mAh/day |
| sending wakes | ~4 s × ~75 mA every 30 s ≈ 240 mAh/day | ~1 s × ~75 mA, ~24–40×/day ≈ 0.5–0.8 mAh/day |
| deep sleep | | D1 mini board: ~0.1–0.2 mA (regulator, USB chip) ≈ 2.5–5 mAh/day |

Estimates, not measured. The radio is no longer the main consumer; the board's own sleep current
is. A 2500 mAh cell should last many months instead of ~10 days. To verify: measure the current
in deep sleep with a multimeter in series with the cell. Further savings would be hardware (a
bare ESP-12 module with a low-quiescent regulator such as an MCP1700/HT7333).

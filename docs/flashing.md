# Flashing the Sonoff Zigbee Bridge Pro with Tasmota

The procedure as it was done on two bridges, on a Linux PC, with every problem that came up.
For the plain-words version see `../HOWTO.md`; for everyday use see `operations.md`.

## Goal

Replace the stock eWeLink firmware on the ESP32 with Tasmota, then replace the stock Zigbee
firmware on the CC2652P with the Z-Stack coordinator firmware Tasmota expects, so the bridge
works locally without any cloud.

## Hardware

- Bridge Pro = **ESP32** (runs Tasmota; ESP32-D0WD-V3 rev 3.1, 4 MB flash, 2 MB PSRAM)
  + **TI CC2652P** (Zigbee radio with power amplifier).
  Not to be confused with the old non-Pro ZBBridge (ESP8266 + EFR32, different firmware).
- Service header on the board: `3.3V, TX0, RX0, GP100, GND`. **"GP100" is GPIO0**, the ESP32
  boot-mode pin (the silkscreen reads like "GP100").
- USB-TTL adapter with 3.3 V levels (here a CP2102 board) and jumper wires. On Linux it appears
  as `/dev/ttyUSB0`; the user must be in the group `dialout`.

### Wiring (TX/RX crossed)

| Adapter | Bridge Pro |
|---|---|
| 3.3V | 3.3V (**only until Tasmota runs**, see power) |
| TXD | RX0 |
| RXD | TX0 |
| GND | GND |
| GND (2nd wire) | GPIO0 ("GP100"), **only at power-on** = enter bootloader |

- Never 5 V. Never the adapter's 3.3 V and the bridge's own USB power at the same time.
- **Power:** the adapter's 3.3 V pin is weak (~100 mA). It was enough for esptool (bootloader,
  no Wi-Fi), but once Tasmota started Wi-Fi the bridge misbehaved: unreadable serial output,
  slow pings, HTTP oddities. Fix: remove the 3.3 V wire and power the bridge from its own USB
  socket; keep only TX/RX/GND on the adapter. That is mandatory for the CC2652 flash (step 8).

### When exactly GPIO0 goes to GND

Only to enter the ESP32 bootloader, i.e. **only in step 4** (identify, backup, flash).
1. Adapter unplugged from the PC, and the bridge's own USB unplugged.
2. Connect GPIO0 to GND.
3. Plug the adapter into the PC (this powers the bridge while GPIO0 is low).
4. Wait about 1 s, then remove the GPIO0 wire. The chip stays in the bootloader until the next reset.

Repeat 1-4 whenever esptool reset the chip or cannot connect. **Never** for step 5 or later:
then GPIO0 must be free, otherwise Tasmota does not start.

## Steps and results

1. **Checks.** `groups` contains `dialout`; `/dev/ttyUSB0` appears when the adapter is plugged in.
2. **Tools.** A Python environment with esptool v5 (pyserial included), e.g.
   `conda create -y -n zbbridge python=3.12 pip && conda run -n zbbridge pip install esptool`
   (the helper scripts in this repository expect that environment name).
   esptool v5 uses hyphens (`read-flash`, `write-flash`, `--after no-reset`).
3. **Downloads** into `firmware/` with `scripts/download.sh`:
   - `http://ota.tasmota.com/tasmota32/release/tasmota32-zbbrdgpro.factory.bin`
     (4 MB factory image; 0x0000-0x0FFF is 0xFF padding, the bootloader header 0xE9 is at 0x1000)
   - `SonoffZBPro_coord_20240710.hex` (newest CC2652 coordinator at the time of writing) from
     `https://raw.githubusercontent.com/arendst/Tasmota/development/tools/fw_SonoffZigbeeBridgePro_cc2652/`
   - Berry flasher `cc2652_flasher.be`, `intelhex.be`, `sonoff_zb_pro_flasher.be` from
     `https://raw.githubusercontent.com/arendst/Tasmota/development/tasmota/berry/zigbee/`
     (they turned out to be already in the zbbrdgpro file system, so not needed).
4. **ESP32: identify, back up, flash** (bootloader entered as above).
   - Chip: `ESP32-D0WD-V3 (revision v3.1)`, flash 4 MB.
   - Backup of the stock firmware (optional, takes about 6 min):
     `esptool --port /dev/ttyUSB0 --baud 115200 --after no-reset read-flash 0 ALL backup/zbbridge-pro-stock-backup.bin`
     **At 460800 baud the read failed** ("No more data to read") and the chip left the
     bootloader; 115200 worked. **Do not publish the backup**: it is a binary that may hold
     device keys (`.gitignore` keeps it out of git). Keep a copy somewhere safe.
   - Flash: `esptool --port /dev/ttyUSB0 --baud 115200 write-flash 0x0 firmware/tasmota32-zbbrdgpro.factory.bin`
     169 s, "Hash of data verified".
   - Restore the stock firmware if ever needed: same command with the backup file at 0x0.
5. **Wi-Fi.** The serial console showed garbage at first (power problem, see above), so
   Tasmota's access point was used instead: join `tasmota-XXXX`, open http://192.168.4.1,
   choose the SSID, enter the password, Save.
6. **Template.** Was already active after the first boot: Module `Sonoff Zigbee Pro`, GPIO list
   `[0,0,576,0,480,0,0,0,0,1,1,5792,0,0,0,3552,0,320,5793,3584,0,640,608,32,0,0,0,0,0,1,0,0,0,0,0,0]`.
   (Otherwise: Configuration -> Auto-configuration -> "Sonoff Zigbee Bridge Pro".)
7. **Power switch.** 3.3 V wire removed, bridge on its own USB power. TX/RX/GND stayed connected
   for the serial console.
8. **CC2652P coordinator flash.**
   - Before: stock CC2652 firmware = ZNP 2.7.20; Tasmota booted it but aborted with
     `ZbState 99 Abort` while "Resetting configuration". So the flash was needed.
   - `SonoffZBPro_coord_20240710.hex` uploaded via Tools -> Manage File System
     (file system 1344 KB, 908 KB free before).
   - Berry over the serial console (`scripts/tser.py`; the web Console works too):
     `Br import sonoff_zb_pro_flasher as cc; cc.load('SonoffZBPro_coord_20240710.hex'); cc.check()`
     -> `Verification of HEX file OK` (includes the check that BSL is DIO_8), then `Br cc.flash()`.
     The log:
     ```
     CMD: Br cc.flash()
     FLH: cc2652_flasher rx=23 tx=19 rst=15 bsl=22
     FLH: Flashing started (takes 5-8 minutes during which Tasmota is unresponsive)
     FLH: Flashing completed: OK                                   (10 minutes later)
     FLH: Flash crc32 0x000000 - 0x2FFFF = bytes('D0D7B0AA')
     ```
   - After `Restart 1`: `MaintRel 1, Revision 20240710`, `Started as coordinator`, `Zigbee started`.
9. **Sensors and MQTT.**
   - Two Sonoff AirGuard TH (model `SNZB-02DR2`) paired: one with `ZbPermitJoin 1` + button,
     the other joined on its own when its batteries went in (14 s after the window closed; its
     interview was incomplete, so `ZbProbe 0x....` was run, which did the binding and reporting
     configuration).
   - Identified by breathing on one sensor (humidity 41 % -> 79 %). `ZbName` set,
     `SetOption83 1` (names in messages).
   - Mosquitto broker (`scripts/setup-mosquitto.sh`), bridge MQTT user `zbbridge`, topic
     `zbbridge`. `tele/zbbridge/LWT Online` and sensor messages verified with `mosquitto_sub`.

## A second bridge

Same recipe. With the first bridge running nearby, Zigbee on the second one aborted with a PanID
clash: both come with the same Zigbee defaults (channel 11, PanID `0x0001`). Fixed by giving the
second bridge its own channel and PanID (table below). Give the second bridge its own MQTT topic
too (e.g. `zbbridge2`); the scripts then need `--topic zbbridge2`.

## Problems met and their causes

| Symptom | Cause | Fix |
|---|---|---|
| `read-flash` at 460800 aborts, chip leaves bootloader | baud rate too high for this adapter/wiring | 115200 baud |
| serial console shows garbage after Tasmota boots, then silence | bridge on the adapter's weak 3.3 V while Wi-Fi starts | bridge on own USB power |
| `/cm?cmnd=…` returns an empty reply (curl 52, browser ERR_EMPTY_RESPONSE), web pages fine | this Tasmota 16.0.0 build has the HTTP API disabled (`"HTTP_API":0` in `Status 5`) | use the serial console, the web Console, or MQTT |
| `ZbStatus` "Unknown", `ZbState 99 Abort` | stock CC2652 firmware not usable by Tasmota | coordinator flash (step 8) |
| 2nd bridge: `ZbState 40 Failed to start in coordinator mode, try changing PanID`, then `99 Abort` | 1st bridge running nearby with the same defaults | right after `Restart 1` (the `Zb*` commands exist only until the abort, ~20 s): `ZbConfig {"Channel":20,"PanID":"0x1A2B","ExtPanID":"0xCCCCCCCC00001A2B"}` (any free channel and your own PanID) |
| serial console returns masses of repeating garbage once, later fine | first opening of the port right after Wi-Fi setup; cause unclear | open again; send an empty line first (`tser.py "" "Cmd"`) |

## Sources

- Template/pinout: https://templates.blakadder.com/sonoff_ZBBridge-P.html
- Guide with photos: https://notenoughtech.com/home-automation/tasmota-on-sonoff-zb-bridge-pro/
- Guide with wiring photos: https://www.stephengrier.com/flashing-tasmota-on-a-sonoff-zigbee-bridge/
- Web installer (alternative to esptool, Chrome/Edge only): https://tasmota.github.io/install/
- CC2652 firmware: https://github.com/arendst/Tasmota/tree/development/tools/fw_SonoffZigbeeBridgePro_cc2652
- Discussion: https://github.com/arendst/Tasmota/discussions/14419
- Tasmota Zigbee docs: https://tasmota.github.io/docs/Zigbee/

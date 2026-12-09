// SPDX-License-Identifier: GPL-2.0-or-later
/* tempsensor: battery-powered ESP8266 (Wemos D1 mini) room/weather sensor for tempview.
 *
 * The code is the documentation. To make later changes easy, it is commented "vv" (= very
 * verbose): the comments say not only what a line does but why it is there.
 *
 * Hardware: Wemos D1 mini (ESP8266) with a DS18B20 or a BME280/BMP280.
 *
 * Purpose: measure temperature (and humidity and air pressure, depending on the sensor) and
 * publish the readings to an MQTT topic, using as little energy as possible.
 *
 * Message format:
 *   The readings are sent in the same JSON form as the Tasmota Zigbee bridge uses, so tempview on
 *   the Pi logs them without knowing the difference:
 *     topic tele/<id>/SENSOR
 *     {"ZbReceived":{"Balcony":{"Name":"Balcony","Device":"balcony","Temperature":3.25,"Humidity":81.5,
 *      "Pressure":1013.2,"Voltage":3.31,"Time":1764500000,"LinkQuality":180,"RSSI":-62,"Version":"1.0.0"}}}
 *   The message contains
 *     - Name:        the name typed in on the setup page (shown in the graphs)
 *     - Device:      the MQTT id made from the name (lower case, no special characters)
 *     - Temperature: °C
 *     - Humidity:    %          (BME280 only)
 *     - Pressure:    hPa        (BME280 / BMP280 only)
 *     - Voltage:     supply voltage in V, measured inside the ESP8266
 *     - Time:        when it was measured, Unix time in seconds (only if the clock is known)
 *     - LinkQuality: Wi-Fi signal mapped to 0..255, RSSI: the same in dBm,
 *       Version: firmware version   (these three only in the newest reading of a batch)
 *
 * Hookup guide:
 *   - To wake up from deep sleep: connect D0 (GPIO16) to RST. GPIO16 belongs to the timer that
 *     keeps running in deep sleep; it pulls RST low when the time is over. Without this
 *     connection the ESP never wakes up again.
 *   - DS18B20:
 *      + VDD to 3.3 V, GND to GND
 *      + data pin (DQ) to D3 (GPIO0), or to D4 (GPIO2). Both are tried, D3 first.
 *        On D4 the sensor shares the pin with the on-board LED: the LED flickers when the sensor
 *        is read.
 *      + a 4.7k resistor between DQ and 3.3 V
 *   - BME280 / BMP280 (I2C): VCC to 3.3 V, GND to GND, SCL to D1 (GPIO5), SDA to D2 (GPIO4).
 *     The addresses 0x76 and 0x77 are both tried.
 *   - Which sensor is connected is found out automatically. Connect only one.
 *   - A0 must be left floating (nothing connected, no voltage divider): the analog converter is
 *     switched to measure the chip's own supply voltage, see ADC_MODE(ADC_VCC) below.
 *   - Power, e.g. from a single Li-ion cell: connect it to the board's supply input in front of
 *     the 3.3 V regulator. Note that the voltage reported is the one AFTER the regulator.
 *
 * How the program runs (one pass from wake-up to sleep, there is no endless loop):
 *   Deep sleep switches nearly everything off. Waking up is a reset: the program starts at
 *   setup() again and has forgotten all variables. What must be remembered is kept in the RTC
 *   memory (struct Rtc in state.h); the settings are in flash (struct Config).
 *   1. Wake up. Load the RTC state and the settings, look at WHY we started (timer, power-on,
 *      reset button).
 *   2. Ordinary wake, every `interval` seconds, with the radio OFF (~0.1-0.2 s awake): read the
 *      sensor. Put the reading into the send queue only if it changed by more than the thresholds
 *      (dT, dH, dP), or if `maxInterval` has passed (like the reporting of the Zigbee sensors).
 *   3. Nothing to send: sleep until the next measurement.
 *   4. Something to send: the radio cannot be switched on in a wake that started without it. So
 *      the ESP notes "send" in the RTC memory, sleeps for 10 ms and wakes again WITH the radio.
 *      Then it connects (with the remembered access point, channel and IP address, which saves
 *      the scan and DHCP), publishes everything in the queue, and sleeps again.
 *   The DS18B20 needs up to 750 ms for a conversion. It is started just before sleeping and read
 *   at the next wake, so the ESP does not have to wait for it.
 *
 * Night: between `nightStart` and `nightEnd` (default 23:00-07:00, local time) the radio stays
 * off entirely. This is for homes where the router switches its Wi-Fi off at night. Readings are
 * kept in RTC memory and sent with their time stamps in the morning. The same happens with
 * readings that could not be sent in the daytime.
 *
 * Wi-Fi + settings: no credentials in the firmware. If none are stored, or Wi-Fi fails 3 times in
 * a row in the daytime (at most every 2 h), the sensor opens the access point "Sensor-<id>"
 * (http://192.168.4.1) for 3 minutes. Never during the night window or while the clock is unknown,
 * unless asked for: power-on -> the LED lights for 3 s -> press reset while it is lit -> portal;
 * or the retained MQTT command {"portal":"<new word>"} on cmnd/<id>/set. (A reset during deep sleep
 * is reported as an ordinary deep-sleep wake, so it cannot be used.)
 *
 * OTA (update over the air): retained MQTT message on cmnd/<id>/set, e.g.
 * {"version":"1.0.1","ota":"/firmware/tempsensor-1.0.1.bin"} (a path is fetched from
 * http://<mqtt host>:8086). The same message may change settings: interval, maxInterval, dT, dH,
 * dP, nightStart, nightEnd, lowMv, altitude, ntp, portal. Checked hourly.
 * The sensor answers with a retained status on tele/<id>/STATE.
 *
 * Low battery: after 3 measurements below `lowMv` the sensor sends one last message with
 * "BatteryLow":1 and then sleeps without a timer, until someone presses reset.
 */
// The version of this firmware. It is sent in every message and compared with the version
// in an OTA command. build.sh reads this line to name the image file.
#define FW_VERSION "1.0.1"

// DEBUG 1 = print a log on the serial port (115200 baud). `DEBUG=0 ./build.sh` builds without it.
#ifndef DEBUG
#define DEBUG 1
#endif

#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>  // HTTP download (used by the OTA update)
#include <ESP8266httpUpdate.h>  // OTA: fetch a firmware image and flash it
#include <WiFiUdp.h>  // UDP, for the NTP time query
#include <EEPROM.h>  // settings in flash
#include <Wire.h>  // I2C bus (BME280 / BMP280)
#include <OneWire.h>  // 1-Wire bus (DS18B20)
#include <PubSubClient.h>  // MQTT
#include <ArduinoJson.h>  // to read the JSON command message
#include <WiFiManager.h>  // setup portal: access point with a web page
#include <time.h>  // local time, for the night window
extern "C" {
#include <user_interface.h>  // Espressif SDK: stored Wi-Fi login, reset reasons
}
#include "sensors.h"  // the two sensor drivers
#include "state.h"  // Config, Rtc, Reading, Sample

ADC_MODE(ADC_VCC);  // ESP.getVcc() = supply voltage after the regulator (A0 must be floating)

// DBG(...) works like printf() on the serial port; with DEBUG 0 it compiles to nothing.
#if DEBUG
#define DBG(...) Serial.printf(__VA_ARGS__)
#else
#define DBG(...) \
  do {           \
  } while (0)
#endif

// ------------------------------------------------------------------ fixed settings
static const uint8_t PIN_ONEWIRE = 0;   // D3 on the D1 mini
// Second place for the DS18B20: D4, the LED pin. Sharing works: the LED only pulls the bus low
// (a long 1-Wire reset) while it is lit, and nothing is measured then; it flickers when read.
static const uint8_t PIN_ONEWIRE_ALT = 2;  // D4 on the D1 mini
static const uint8_t PIN_LED = 2;       // D4, LED on when LOW
static const char *TZ_INFO = "CET-1CEST,M3.5.0,M10.5.0/3";  // Central European Time; change for another time zone
static const uint32_t WINDOW_MS = 3000;            // after power-on/reset: press reset again -> portal
static const uint32_t PORTAL_TIMEOUT_S = 180;      // automatic portal
static const uint32_t PORTAL_USER_TIMEOUT_S = 600; // portal asked for by hand
static const uint32_t PORTAL_MIN_GAP_S = 2 * 3600; // automatic portal at most this often
static const uint8_t PORTAL_AFTER_FAILS = 3;       // consecutive Wi-Fi failures before the portal
static const uint32_t DHCP_REFRESH_S = 12 * 3600;  // reuse the DHCP address this long, then ask again
static const uint32_t SYNC_EVERY_S = 6 * 3600;     // NTP
static const uint32_t CMD_CHECK_S = 3600;          // look at cmnd/<id>/set
static const uint32_t MAX_BACKOFF_S = 3600;        // retry interval cap after failures
static const uint32_t BOOT_OVERHEAD_MS = 80;       // wake-up to millis()==0, for the time estimate
static const uint8_t LOW_BATTERY_COUNT = 3;        // readings below lowMv before switching off
static const uint16_t WEB_PORT = 8086;             // tempview on the MQTT host serves /firmware/

// ------------------------------------------------------------------ global variables
// They live only for one wake: after deep sleep the program starts from the beginning.
// cfg is loaded from flash and rtc from the RTC memory at the start of setup().
Config cfg;
Rtc rtc;
uint64_t bootMs;    // estimated epoch ms at this boot
char gId[32];       // MQTT client id and topic part
OneWire owD3(PIN_ONEWIRE), owD4(PIN_ONEWIRE_ALT);  // one bus object per possible DS18B20 pin
// The bus the DS18B20 was found on; for a DS18B20 rtc.bmeAddr holds its GPIO number.
OneWire &dsBus() { return rtc.bmeAddr == PIN_ONEWIRE_ALT ? owD4 : owD3; }

// ------------------------------------------------------------------ helpers

// CRC-32 checksum, calculated bit by bit: slow, but small, and it only runs over a few hundred
// bytes. It is used to tell valid settings / RTC state from garbage, and to turn the word of a
// "portal" command into a number.
uint32_t crc32(const uint8_t *d, size_t n) {
  uint32_t c = 0xFFFFFFFF;
  while (n--) {
    c ^= *d++;
    for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320 & (0 - (c & 1)));
  }
  return ~c;
}

// The clock. millis() starts at 0 at every wake, so it cannot tell the time by itself.
// bootMs is the (estimated) Unix time in ms at which this wake started; it is taken from the
// RTC memory, where it was written just before sleeping. Unix time = time since 1970 (UTC).
uint64_t nowMs() { return bootMs + millis(); }
uint32_t nowS() { return (uint32_t)(nowMs() / 1000); }
// The clock is "valid" once it has been set from an NTP server. Before that, all times count
// from power-on and nothing that depends on the time of day (night window) can work.
bool timeValid() { return rtc.lastSync != 0; }

// The on-board LED is wired "inverted": it lights when the pin is LOW.
void led(bool on) {
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, on ? LOW : HIGH);
}

// Read the state from RTC memory. False if it is not ours or damaged, e.g. after power was
// off: then the memory holds random values. The checksum covers everything after the crc
// field itself (hence the + 4 / - 4).
bool rtcLoad() {
  ESP.rtcUserMemoryRead(0, (uint32_t *)&rtc, sizeof(rtc));
  return rtc.magic == RTC_MAGIC && rtc.crc == crc32((uint8_t *)&rtc + 4, sizeof(rtc) - 4);
}

// Write the state to RTC memory. Called before every sleep and whenever something must not
// be lost if the ESP is reset in the next moment.
void rtcSave() {
  rtc.crc = crc32((uint8_t *)&rtc + 4, sizeof(rtc) - 4);
  ESP.rtcUserMemoryWrite(0, (uint32_t *)&rtc, sizeof(rtc));
}

// A fresh state: nothing queued, no Wi-Fi data remembered, clock unknown.
void rtcInit() {
  memset(&rtc, 0, sizeof(rtc));
  rtc.magic = RTC_MAGIC;
  rtc.nowMs = 1000000;  // unknown time: count from 1000 s, so that 0 can mean "never"
  rtc.qH = 0xFFFF;  // no humidity queued yet
}

// The settings of a sensor that was never set up. The name stays empty, so cfgComplete() fails
// and the setup page opens.
void cfgDefaults() {
  memset(&cfg, 0, sizeof(cfg));
  cfg.magic = CFG_MAGIC;
  strcpy(cfg.mqttHost, "192.168.1.10");  // only a placeholder; set on the setup page
  cfg.mqttPort = 1883;
  cfg.interval = 300;  // s: measure every 5 minutes
  cfg.maxInterval = 3600;  // s: send at least once an hour
  cfg.dT = 20;    // 0.2 °C
  cfg.dH = 200;   // 2 %
  cfg.dP = 10;    // 1 hPa
  cfg.nightStart = 23 * 60;  // 23:00
  cfg.nightEnd = 7 * 60;  // 07:00
  cfg.lowMv = 3000;  // mV
}

// Load the settings from flash. False (and defaults) if there are none or they are damaged.
// Reading does not wear the flash.
bool cfgLoad() {
  EEPROM.begin(sizeof(Config));
  EEPROM.get(0, cfg);
  EEPROM.end();
  if (cfg.magic == CFG_MAGIC && cfg.crc == crc32((uint8_t *)&cfg, offsetof(Config, crc))) return true;
  cfgDefaults();
  return false;
}

// Write the settings to flash. This is the only place where the firmware writes its settings,
// and it is only called when a setting really changed: flash wears out with every write.
void cfgSave() {
  cfg.magic = CFG_MAGIC;
  cfg.crc = crc32((uint8_t *)&cfg, offsetof(Config, crc));
  EEPROM.begin(sizeof(Config));
  EEPROM.put(0, cfg);
  EEPROM.end();
}

// Without a name and a broker address there is nothing useful to do: ask on the setup page.
bool cfgComplete() { return cfg.name[0] && cfg.mqttHost[0]; }

// MQTT id from the name: lower case, umlauts spelled out, anything else -> '-'.
void makeId() {
  size_t o = 0;
  const uint8_t *s = (const uint8_t *)cfg.name;
  auto put = [&](char c) { if (o < sizeof(gId) - 1) gId[o++] = c; };
  while (*s) {
    uint8_t c = *s++;
    if (isalnum(c)) put(tolower(c));
    // 0xC3 starts a two-byte (UTF-8) letter. ä ö ü Ä Ö Ü ß become ae oe ue ss; any other
    // letter of that kind becomes '-'.
    else if (c == 0xC3 && *s) {
      uint8_t d = *s++;
      const char *r = d == 0xA4 || d == 0x84 ? "ae" : d == 0xB6 || d == 0x96 ? "oe" : d == 0xBC || d == 0x9C ? "ue" : d == 0x9F ? "ss" : "-";
      while (*r) put(*r++);
    } else if (o && gId[o - 1] != '-') put('-');
  }
  // No '-' at the end.
  while (o && gId[o - 1] == '-') o--;
  gId[o] = 0;
  // Nothing usable left (or no name yet): use the chip's serial number, so the id is never empty.
  if (!o) snprintf(gId, sizeof(gId), "esp-%06x", ESP.getChipId());
}

// "HH:MM" -> minutes after midnight; `dflt` if the text is not a valid time.
uint16_t parseHHMM(const char *s, uint16_t dflt) {
  int h, m;
  if (sscanf(s, "%d:%d", &h, &m) == 2 && h >= 0 && h < 24 && m >= 0 && m < 60) return h * 60 + m;
  return dflt;
}

// Are we inside the night window? Always "no" while the clock is unknown or if no window is set
// (start == end).
bool isNight() {
  if (!timeValid() || cfg.nightStart == cfg.nightEnd) return false;
  time_t t = nowS();
  struct tm lt;
  localtime_r(&t, &lt);
  uint16_t m = lt.tm_hour * 60 + lt.tm_min;
  // Two cases: a window inside one day (e.g. 01:00-05:00), or one that crosses midnight
  // (e.g. 23:00-07:00).
  return cfg.nightStart < cfg.nightEnd ? (m >= cfg.nightStart && m < cfg.nightEnd)
                                       : (m >= cfg.nightStart || m < cfg.nightEnd);
}

// The automatic setup portal keeps the radio on for minutes. To protect the battery it may
// open only every PORTAL_MIN_GAP_S.
bool portalAllowed() { return rtc.lastPortal == 0 || nowS() - rtc.lastPortal >= PORTAL_MIN_GAP_S; }

// Wi-Fi name and password are not part of Config: WiFiManager lets the Espressif SDK store them
// in its own flash area. Here they are only read back. False if no network is stored.
bool storedSsid(char *ssid, char *pass) {
  struct station_config sc;
  memset(&sc, 0, sizeof(sc));
  wifi_station_get_config_default(&sc);  // stored by WiFiManager in the SDK's flash area
  memcpy(ssid, sc.ssid, 32);
  ssid[32] = 0;
  memcpy(pass, sc.password, 64);
  pass[64] = 0;
  return ssid[0] != 0;
}

// ------------------------------------------------------------------ sleeping

// Deep sleep. Nearly the whole chip is switched off; only a timer runs. When it ends, GPIO16
// (D0) pulls RST low and the ESP starts again at setup(), as after a reset.
// `mode` decides whether the radio will be ON or OFF after that wake. A wake without radio is
// much shorter and cheaper; it is used for measuring.
// This function never returns.
void sleepMs(uint64_t ms, RFMode mode) {
  // The sleep timer runs (1 + ppm) slow/fast: ask for less/more so that `ms` real time passes.
  uint64_t req = ms * 1000000LL / (1000000LL + rtc.ppm);
  // Where the clock will stand when we wake up. setup() takes this over as bootMs.
  rtc.nowMs = nowMs() + ms + BOOT_OVERHEAD_MS;
  // Note for the next wake whether it has the radio.
  if (mode == WAKE_RF_DISABLED) rtc.flags &= ~F_RF;
  else rtc.flags |= F_RF;
  rtcSave();
  DBG("sleep %llu ms (%s), awake %lu ms\n", ms, mode == WAKE_RF_DISABLED ? "radio off" : "radio on", millis());
  ESP.deepSleep(req * 1000ULL, mode);  // deepSleep() wants microseconds
  // Going to sleep takes a moment. Wait here so that no further code runs.
  for (;;) delay(100);
}

// The radio can only be switched on by a new wake-up. So: write down what to do (`action`),
// sleep for 10 ms and come back with the radio on.
void rebootWithRadio(uint32_t action) {
  rtc.flags |= action;
  sleepMs(10, WAKE_RF_DEFAULT);
}

// Sleep with the radio off until the next measurement is due (rtc.nextMeasureMs), but at
// least 100 ms and at most one interval, whatever the clock says.
void sleepUntilNextMeasure() {
  int64_t ms = (int64_t)rtc.nextMeasureMs - (int64_t)nowMs() - BOOT_OVERHEAD_MS;
  if (ms < 100) ms = 100;  // already due: sleep only briefly
  if (ms > (int64_t)cfg.interval * 1000) ms = (int64_t)cfg.interval * 1000;  // never longer than one interval
  sleepMs(ms, WAKE_RF_DISABLED);
}

// Low battery: switch off for good, so that the cell is not discharged too deeply.
// Sleep time 0 means "no timer": only the reset button (or new power) starts the ESP again.
void batteryOff() {
  DBG("battery low: switching off until reset\n");
  rtc.lastSync = 0;  // it may stay off for days: the clock estimate is worthless afterwards
  rtc.lastPortal = 0;
  rtcSave();
  ESP.deepSleep(0);  // no timer: only RST wakes it
  for (;;) delay(100);
}

// Power-on or reset button: the LED lights for WINDOW_MS; another reset in that time -> portal.
void resetWindow() {
  // The flag is stored in RTC memory: that is how the next start can know that the reset
  // button was pressed while the LED was lit.
  rtc.flags |= F_WINDOW;
  rtcSave();
  led(true);
  delay(WINDOW_MS);
  led(false);
  rtc.flags &= ~F_WINDOW;
  rtcSave();
}

// ------------------------------------------------------------------ measuring


// Find out which sensor is connected: first a BME280/BMP280 on I2C, then a DS18B20 on D3, then
// on D4. The result is kept in rtc.sensor, so this runs only once (and again after 3 failed
// measurements in a row).
void detectSensor() {
  Wire.begin();  // D1 mini: SDA = D2 (GPIO4), SCL = D1 (GPIO5)
  uint8_t addr = 0, id = bme280::detect(addr);
  if (id) {
    rtc.sensor = id == 0x60 ? S_BME280 : S_BMP280;
    rtc.bmeAddr = addr;
  } else if (ds18b20::present(owD3) || ds18b20::present(owD4)) {
    rtc.sensor = S_DS18B20;
    rtc.bmeAddr = ds18b20::present(owD3) ? PIN_ONEWIRE : PIN_ONEWIRE_ALT;
    rtc.convAt = 0;
  } else {
    rtc.sensor = S_NONE;
  }
  DBG("sensor: %d (addr/pin %d)\n", rtc.sensor, rtc.bmeAddr);
}

// Take one measurement into s. False if no sensor answered or the values are not plausible.
// Values a sensor does not have stay at "none": humidity 0xFFFF, pressure 0.
bool measure(Sample &s) {
  if (rtc.sensor == S_NONE) detectSensor();
  s.h = 0xFFFF;  // no humidity (yet)
  s.p = 0;  // no pressure (yet)
  bool ok = false;
  if (rtc.sensor == S_BME280 || rtc.sensor == S_BMP280) {
    Wire.begin();
    Wire.setClock(400000);  // fast I2C: less time awake
    float t, p, h;
    ok = bme280::measure(rtc.bmeAddr, rtc.sensor == S_BME280, t, p, h);
    if (ok) {
      // With an altitude set, convert the pressure measured here to sea level (the value weather
      // reports use). Altitude 0 = keep the pressure at the sensor's location.
      if (cfg.altitude) p = p / pow(1.0 - cfg.altitude / 44330.0, 5.255);
      // Store as whole numbers: 1/100 °C, 1/10 hPa, 1/100 %.
      s.t = (int16_t)lround(t * 100);
      s.p = (uint16_t)lround(p * 10);
      if (!isnan(h)) s.h = (uint16_t)lround(h * 100);
      s.at = nowS();
    }
  } else if (rtc.sensor == S_DS18B20) {
    OneWire &ow = dsBus();
    // Normally the conversion was started before the last sleep and is long finished.
    if (rtc.convAt && ds18b20::read(ow, s.t)) {
      ok = true;
      s.at = rtc.convAt;
    // No conversion was running (first measurement after power-on), or the read failed: start
    // one now and wait for it. This is the slow path.
    } else if (ds18b20::start(ow)) {
      delay(800);  // ms; a conversion takes up to 750 ms
      ok = ds18b20::read(ow, s.t);
      s.at = nowS();
    }
    rtc.convAt = ds18b20::start(ow) ? nowS() : 0;  // the next one runs while we sleep
  }
  if (ok) rtc.sensorFails = 0;
  else if (++rtc.sensorFails >= 3) rtc.sensor = S_NONE;  // look again next time
  return ok;
}

// Pack the supply voltage (mV) into one byte: steps of 10 mV above 2000 mV.
// 0 is reserved for "no value", so the smallest result is 1.
uint8_t mvByte(uint16_t mv) { return mv < 2010 ? 1 : mv > 4540 ? 255 : (mv - 2000) / 10; }

// Decide whether this measurement is worth sending and, if so, append it to the queue in RTC
// memory. This is what saves the battery: most measurements are NOT sent.
// A reading is due if
//   - `force` is set (low battery: the warning must go out),
//   - nothing was queued yet, or the clock was set back,
//   - maxInterval has passed since the last queued reading (sign of life),
//   - or temperature, humidity or pressure moved by at least dT / dH / dP since then.
bool queueIfDue(const Sample &s, uint16_t mv, bool force) {
  bool due = force || rtc.lastQueued == 0 || s.at < rtc.lastQueued || s.at - rtc.lastQueued >= cfg.maxInterval ||
             abs(s.t - rtc.qT) >= cfg.dT ||
             (s.h != 0xFFFF && (rtc.qH == 0xFFFF || abs((int)s.h - (int)rtc.qH) >= cfg.dH)) ||
             (s.p && (!rtc.qP || abs((int)s.p - (int)rtc.qP) >= cfg.dP));
  if (!due) return false;
  // The first reading in an empty queue sets the time base for the Reading.min values.
  if (rtc.n == 0) rtc.bufBase = s.at;
  uint32_t at = max(s.at, rtc.bufBase);  // the estimate may step back a little (crash, NTP correction)
  if ((at - rtc.bufBase) / 60 > 65000) {  // weeks unsent: start over
    rtc.n = 0;
    rtc.bufBase = at = s.at;
  }
  if (rtc.n == BUF_N) {  // full: drop the oldest
    memmove(&rtc.buf[0], &rtc.buf[1], sizeof(Reading) * (BUF_N - 1));
    rtc.n--;
  }
  // Pack the reading into the next free place (see struct Reading for the units).
  Reading &r = rtc.buf[rtc.n++];
  r.min = (at - rtc.bufBase) / 60;
  r.t = s.t;
  r.p = s.p;
  r.h = s.h == 0xFFFF ? 255 : (s.h + 25) / 50;  // 1/100 % -> 1/2 %, rounded; 255 = none
  r.mv = mvByte(mv);
  // Remember time and values: the next measurements are compared with these.
  rtc.lastQueued = s.at;
  rtc.qT = s.t;
  rtc.qH = s.h;
  rtc.qP = s.p;
  DBG("queued #%d: %.2f C\n", rtc.n, s.t / 100.0);
  return true;
}

// ------------------------------------------------------------------ network

// Wait until Wi-Fi is connected, at most `ms`. Gives up early when the access point says no.
bool waitConnected(uint32_t ms) {
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    wl_status_t st = WiFi.status();
    if (st == WL_CONNECTED) return true;
    if (st == WL_CONNECT_FAILED || st == WL_WRONG_PASSWORD) return false;  // no use in waiting longer
    delay(10);
  }
  return false;
}

// Remember the access point (its MAC address = BSSID and its channel) and, after a DHCP
// answer, the IP settings. With these the next connect needs neither a scan nor DHCP.
void rememberConnection(bool dhcp) {
  memcpy(rtc.bssid, WiFi.BSSID(), 6);
  rtc.channel = WiFi.channel();
  if (dhcp) {
    rtc.ip = (uint32_t)WiFi.localIP();
    rtc.gw = (uint32_t)WiFi.gatewayIP();
    rtc.mask = (uint32_t)WiFi.subnetMask();
    rtc.dns = (uint32_t)WiFi.dnsIP(0);
    rtc.dhcpAt = nowS();
  }
}

// 0 = connected, 1 = no Wi-Fi stored, 2 = failed
// Connect to the stored Wi-Fi.
// Fast path: with a known channel and BSSID the ESP connects directly instead of scanning all
// channels, and with a recent IP address it skips DHCP. This shortens the time with the radio
// on a lot, and the radio is what empties the battery.
// If the fast path fails (router changed its channel, address no longer valid), everything
// cached is dropped and one normal, slow connect is tried.
int wifiConnect() {
  char ssid[33], pass[65];
  if (!storedSsid(ssid, pass)) return 1;
  // Do not let the SDK write the Wi-Fi login to flash at every connect (it is stored already).
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);  // station only, no access point
  WiFi.hostname(gId);
  bool haveAp = rtc.channel != 0;
  // The cached IP address is only used if DHCP gave it less than DHCP_REFRESH_S ago.
  bool fastIp = haveAp && rtc.ip && timeValid() && nowS() - rtc.dhcpAt < DHCP_REFRESH_S;
  if (fastIp) WiFi.config(IPAddress(rtc.ip), IPAddress(rtc.gw), IPAddress(rtc.mask), IPAddress(rtc.dns));
  if (haveAp) WiFi.begin(ssid, pass, rtc.channel, rtc.bssid, true);
  else WiFi.begin(ssid, pass);
  bool ok = waitConnected(haveAp ? 4000 : 15000);  // the fast path gets a short timeout
  if (!ok && haveAp) {  // the router may have changed channel or address: full connect with DHCP
    DBG("fast connect failed, full connect\n");
    rtc.channel = 0;
    rtc.ip = 0;
    fastIp = false;
    WiFi.disconnect();
    WiFi.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0));
    WiFi.begin(ssid, pass);
    ok = waitConnected(15000);
  }
  if (!ok) {
    DBG("wifi failed, status %d\n", WiFi.status());
    // The caller decides when to retry.
    WiFi.mode(WIFI_OFF);
    return 2;
  }
  rememberConnection(!fastIp);
  DBG("wifi ok %s ch %d rssi %d after %lu ms%s\n", WiFi.localIP().toString().c_str(), WiFi.channel(),
      WiFi.RSSI(), millis(), fastIp ? " (cached IP)" : "");
  return 0;
}

// Ask one NTP server for the time, by hand (one UDP packet out, one back).
// epochMs = Unix time in ms. False if no usable answer came within timeoutMs.
bool ntpQuery(IPAddress ip, uint32_t timeoutMs, uint64_t &epochMs) {
  WiFiUDP u;
  if (!u.begin(12300)) return false;  // any free local UDP port
  uint8_t pk[48] = {0x23};  // LI 0, version 4, client
  uint32_t t0 = millis();
  u.beginPacket(ip, 123);
  u.write(pk, sizeof(pk));
  u.endPacket();
  bool ok = false;
  while (millis() - t0 < timeoutMs) {
    if (u.parsePacket() >= 48) {
      u.read(pk, 48);
      // Bytes 40..47 of the answer: the server's time, as seconds since 1900 and a binary fraction
      // of a second.
      uint32_t secs = (uint32_t)pk[40] << 24 | (uint32_t)pk[41] << 16 | pk[42] << 8 | pk[43];
      uint32_t frac = (uint32_t)pk[44] << 24 | (uint32_t)pk[45] << 16 | pk[46] << 8 | pk[47];
      // 2208988800 = seconds from 1900 to 1970. Only a time later than 1600000000 (the year 2020)
      // is believed. Half of the time the answer took is added for the way back.
      if (secs > 2208988800UL + 1600000000UL) {
        epochMs = (uint64_t)(secs - 2208988800UL) * 1000 + (((uint64_t)frac * 1000) >> 32) + (millis() - t0) / 2;
        ok = true;
      }
      break;
    }
    delay(2);
  }
  u.stop();
  return ok;
}

// Shift all times kept while the clock was unknown (counted from power-on) to real time.
void shiftTimes(int64_t dMs) {
  int32_t d = (int32_t)(dMs / 1000);
  for (uint32_t *f : {&rtc.dhcpAt, &rtc.lastPortal, &rtc.lastCmdCheck, &rtc.lastQueued, &rtc.convAt, &rtc.bufBase})
    if (*f) *f += d;
  rtc.nextTry = 0;  // the retry time was on the old clock: try right away
  rtc.nextMeasureMs += dMs;
}

// Set the clock from NTP and learn how wrong the sleep timer is.
// Server: the one from the settings; if none is set, first the router, then pool.ntp.org.
void ntpSync() {
  uint64_t real = 0;
  IPAddress ip;
  bool ok = false;
  if (cfg.ntp[0]) {
    ok = WiFi.hostByName(cfg.ntp, ip) && ntpQuery(ip, 1000, real);
  } else {
    ok = ntpQuery(WiFi.gatewayIP(), 300, real) ||
         (WiFi.hostByName("pool.ntp.org", ip) && ntpQuery(ip, 1000, real));
  }
  if (!ok) {
    DBG("ntp failed\n");
    return;
  }
  // err = how far our estimate was off (positive: our clock was behind).
  int64_t err = (int64_t)(real - nowMs());
  uint32_t realS = real / 1000;
  // First sync after power-on: everything noted so far counted from power-on. Move it to
  // real time. Later syncs: compare the error with the time since the last sync. That gives
  // the error of the sleep timer in parts per million (ppm), which sleepMs() then corrects.
  if (!timeValid()) {
    shiftTimes(err);
  } else if (realS - rtc.lastSync >= 3600) {  // learn the deep-sleep clock error
    double e = (double)err / ((realS - rtc.lastSync) * 1000.0);
    if (fabs(e) < 0.03) {  // larger: not drift but a disturbed estimate (reset during sleep, crash)
      int32_t p = rtc.ppm + (int32_t)(e * 1e6 * 0.5);  // take only half of the new error: smooths out noise
      rtc.ppm = constrain(p, -50000, 50000);
    }
  }
  DBG("ntp: clock was off by %lld ms, ppm now %ld\n", err, (long)rtc.ppm);
  // Correct the clock of this wake.
  bootMs += err;
  rtc.lastSync = realS;
}

// Defined further down (section "portal"); mqttSend() already needs it.
bool runPortal(bool user, uint16_t mv);

// Filled by the MQTT callback in mqttSend() when the retained command message arrives.
String commandPayload;
bool commandArrived;
bool portalWanted;  // set by {"portal":"<new token>"} on cmnd/<id>/set

// Publish the status of the sensor on tele/<id>/STATE: version, sensor type, IP address,
// signal, supply voltage, all settings, the clock correction and the number of failed sends.
// It is "retained": the broker keeps it and hands it to anyone who subscribes later.
void publishState(PubSubClient &mq, uint16_t mv) {
  static const char *names[] = {"none", "DS18B20", "BME280", "BMP280"};
  char topic[64], msg[400];
  snprintf(topic, sizeof(topic), "tele/%s/STATE", gId);
  snprintf(msg, sizeof(msg),
           "{\"Version\":\"%s\",\"Name\":\"%s\",\"Sensor\":\"%s\",\"IP\":\"%s\",\"RSSI\":%d,\"Vcc\":%.2f,"
           "\"Interval\":%u,\"MaxInterval\":%u,\"dT\":%.2f,\"dH\":%.1f,\"dP\":%.1f,\"Night\":\"%02u:%02u-%02u:%02u\","
           "\"LowMv\":%u,\"Altitude\":%u,\"Ppm\":%ld,\"Time\":%lu,\"Fails\":%u}",
           FW_VERSION, cfg.name, names[rtc.sensor & 3], WiFi.localIP().toString().c_str(), WiFi.RSSI(), mv / 1000.0,
           cfg.interval, cfg.maxInterval, cfg.dT / 100.0, cfg.dH / 100.0, cfg.dP / 10.0, cfg.nightStart / 60,
           cfg.nightStart % 60, cfg.nightEnd / 60, cfg.nightEnd % 60, cfg.lowMv, cfg.altitude, (long)rtc.ppm,
           timeValid() ? (unsigned long)nowS() : 0UL, rtc.fails);
  mq.publish(topic, msg, true);  // true = retained
}

// Apply settings from cmnd/<id>/set; returns the OTA URL if an update is wanted.
String applyCommands(const String &json) {
  JsonDocument doc;
  if (deserializeJson(doc, json)) {
    DBG("bad command json\n");
    return "";
  }
  bool changed = false;
  // Helper for number settings: if `key` is in the message, limit the value to lo..hi,
  // multiply by `scale` (the units of Config are whole numbers) and note if it differs.
  auto num = [&](const char *key, uint16_t &field, float scale, float lo, float hi) {
    JsonVariant v = doc[key];
    if (!v.is<float>()) return;
    float x = constrain(v.as<float>(), lo, hi);
    uint16_t nv = (uint16_t)lround(x * scale);
    if (nv != field) {
      field = nv;
      changed = true;
    }
  };
  num("interval", cfg.interval, 1, 30, 3600);  // s
  num("maxInterval", cfg.maxInterval, 1, 300, 43200);  // s
  num("dT", cfg.dT, 100, 0.05, 10);  // °C, stored as 1/100 °C
  num("dH", cfg.dH, 100, 0.5, 50);  // %, stored as 1/100 %
  num("dP", cfg.dP, 10, 0.1, 50);  // hPa, stored as 1/10 hPa
  num("lowMv", cfg.lowMv, 1, 0, 3600);  // mV
  num("altitude", cfg.altitude, 1, 0, 5000);  // m
  // The night window comes as text "HH:MM".
  for (auto f : {std::make_pair("nightStart", &cfg.nightStart), std::make_pair("nightEnd", &cfg.nightEnd)}) {
    const char *s = doc[f.first];
    if (s) {
      uint16_t v = parseHHMM(s, *f.second);
      if (v != *f.second) {
        *f.second = v;
        changed = true;
      }
    }
  }
  const char *ntp = doc["ntp"];
  if (ntp && strcmp(ntp, cfg.ntp)) {
    strlcpy(cfg.ntp, ntp, sizeof(cfg.ntp));
    changed = true;
  }
  if (changed) DBG("settings changed by MQTT\n");
  const char *tok = doc["portal"];  // one-shot: a token not seen before opens the portal once
  if (tok && *tok) {
    // Only a hash of the word is kept. "| 1" makes sure it is never 0, the value in a Config
    // that has not seen a portal command yet.
    uint16_t h = (crc32((const uint8_t *)tok, strlen(tok)) & 0xFFFF) | 1;
    if (h != cfg.portalToken) {
      cfg.portalToken = h;
      changed = true;
      portalWanted = true;
    }
  }
  if (changed) cfgSave();  // one flash write, and only if something changed
  // Update wanted? Not if we already run that version, and not with a weak battery.
  const char *ver = doc["version"], *url = doc["ota"];
  if (!ver || !url || !strcmp(ver, FW_VERSION) || rtc.lowCount) return "";
  // A version not seen before starts with a fresh count of attempts.
  if (strncmp(rtc.otaVer, ver, sizeof(rtc.otaVer))) {
    strlcpy(rtc.otaVer, ver, sizeof(rtc.otaVer));
    rtc.otaTries = 0;
  }
  if (rtc.otaTries >= 3) return "";  // this version failed 3 times: wait for a new one
  rtc.otaTries++;
  // A path instead of a full address means: on the MQTT host, port WEB_PORT (tempview).
  if (url[0] == '/') return String("http://") + cfg.mqttHost + ":" + WEB_PORT + url;
  return url;
}

// Download a new firmware and restart with it. If it fails, we simply carry on; the next
// hourly command check tries again (at most 3 times per version, see applyCommands()).
void doOta(const String &url) {
  DBG("OTA from %s\n", url.c_str());
  rtcSave();  // store the state (count of attempts) before the risky part
  WiFiClient c;
  ESPhttpUpdate.rebootOnUpdate(false);  // we restart ourselves, see below
  ESPhttpUpdate.setLedPin(PIN_LED, LOW);  // the LED shows the download
  t_httpUpdate_return r = ESPhttpUpdate.update(c, url, FW_VERSION);
  if (r == HTTP_UPDATE_OK) {
    // Do NOT rtcSave() here: the update left the boot loader's command in the first 128 bytes of
    // RTC user memory (same place as our struct). The new firmware starts with a fresh RTC state
    // (time unknown until its first NTP sync); the queue was already sent.
    DBG("OTA ok, restarting\n");
    ESP.restart();
  }
  DBG("OTA failed: %s\n", ESPhttpUpdate.getLastErrorString().c_str());
  led(false);
}

// Build the JSON message for one queued reading into `out`. Values the sensor does not have
// are left out. `last` marks the newest reading of a batch: only that one carries the signal
// strength and the version.
size_t payload(char *out, size_t size, const Reading &r, bool last, int rssi) {
  size_t o = snprintf(out, size, "{\"ZbReceived\":{\"%s\":{\"Name\":\"%s\",\"Device\":\"%s\",\"Temperature\":%.2f",
                      cfg.name, cfg.name, gId, r.t / 100.0);
  // Helper: append formatted text, as long as there is room.
  auto add = [&](const char *fmt, auto... a) { if (o < size) o += snprintf(out + o, size - o, fmt, a...); };
  if (r.h != 255) add(",\"Humidity\":%.1f", r.h / 2.0);
  if (r.p) add(",\"Pressure\":%.1f", r.p / 10.0);
  if (r.mv) add(",\"Voltage\":%.2f", (r.mv * 10 + 2000) / 1000.0);
  // Without a known clock no time is sent; the receiver then has to use the time of arrival.
  if (timeValid()) add(",\"Time\":%lu", (unsigned long)(rtc.bufBase + r.min * 60UL));
  if (last) {
    int lq = constrain((rssi + 100) * 255 / 70, 0, 255);  // -100 dBm -> 0, -30 dBm -> 255
    add(",\"LinkQuality\":%d,\"RSSI\":%d,\"Version\":\"%s\"", lq, rssi, FW_VERSION);
    if (rtc.lowCount >= LOW_BATTERY_COUNT) add(",\"BatteryLow\":1");
  }
  add("}}}");
  return o;
}

// Publish the queued readings (oldest first), check commands once an hour.
bool mqttSend(uint16_t mv) {
  WiFiClient net;
  PubSubClient mq(net);
  mq.setServer(cfg.mqttHost, cfg.mqttPort);
  mq.setBufferSize(512);  // bytes; our messages are up to 400 bytes long
  mq.setSocketTimeout(5);  // s
  bool c = cfg.mqttUser[0] ? mq.connect(gId, cfg.mqttUser, cfg.mqttPass) : mq.connect(gId);
  if (!c) {
    DBG("mqtt connect failed, state %d\n", mq.state());
    return false;
  }
  char topic[64], msg[400];
  snprintf(topic, sizeof(topic), "tele/%s/SENSOR", gId);
  int rssi = WiFi.RSSI();
  // Publish reading by reading. If one fails, the unsent rest stays in the queue for later.
  for (uint8_t i = 0; i < rtc.n; i++) {
    payload(msg, sizeof(msg), rtc.buf[i], i == rtc.n - 1, rssi);
    if (!mq.publish(topic, msg)) {
      DBG("publish failed\n");
      memmove(&rtc.buf[0], &rtc.buf[i], sizeof(Reading) * (rtc.n - i));  // keep only the unsent ones
      rtc.n -= i;
      mq.disconnect();
      return false;
    }
    DBG("%s %s\n", topic, msg);
  }
  // Everything went out: the queue is empty.
  rtc.n = 0;
  String ota;
  // Once per CMD_CHECK_S: subscribe to cmnd/<id>/set and wait a moment. A retained message is
  // delivered right after subscribing, so a short wait (300 ms) is enough. Then publish
  // our status.
  if (rtc.lastCmdCheck == 0 || nowS() - rtc.lastCmdCheck >= CMD_CHECK_S) {
    commandArrived = false;
    commandPayload = "";
    mq.setCallback([](char *, uint8_t *p, unsigned int len) {
      commandPayload.concat((const char *)p, len);
      commandArrived = true;
    });
    char ct[64];
    snprintf(ct, sizeof(ct), "cmnd/%s/set", gId);
    mq.subscribe(ct);
    uint32_t t0 = millis();
    while (!commandArrived && millis() - t0 < 300) {  // a retained message comes right away
      mq.loop();
      delay(5);
    }
    rtc.lastCmdCheck = nowS();
    if (commandArrived) ota = applyCommands(commandPayload);
    publishState(mq, mv);
  }
  // Let the last packets go out, then close the connection properly.
  mq.loop();
  mq.disconnect();
  net.flush(200);
  // The update comes last, after everything was sent and the broker connection is closed.
  if (ota.length()) doOta(ota);
  // Setup page asked for by MQTT. Not with a weak battery: the portal costs a lot of energy.
  if (portalWanted && rtc.lowCount < LOW_BATTERY_COUNT) {
    portalWanted = false;
    WiFi.mode(WIFI_OFF);
    runPortal(true, mv);
  }
  return true;
}

// After a send attempt failed: back off; after several Wi-Fi failures in the daytime, open the portal.

// Each failure doubles the waiting time: interval, 2x, 4x ... up to 64x, but never more than
// MAX_BACKOFF_S. Measuring goes on in the meantime; the readings wait in the queue.
void sendFailed(bool wifiProblem, uint16_t mv) {
  if (rtc.fails < 255) rtc.fails++;
  uint32_t backoff = (uint32_t)cfg.interval << min<uint8_t>(rtc.fails - 1, 6);
  rtc.nextTry = nowS() + min(backoff, MAX_BACKOFF_S) - 10;
  DBG("send failed (%u in a row), next try in %lu s\n", rtc.fails, (unsigned long)min(backoff, MAX_BACKOFF_S));
  // Battery low and the last message cannot be delivered: switch off anyway.
  if (rtc.lowCount >= LOW_BATTERY_COUNT && rtc.fails >= PORTAL_AFTER_FAILS) batteryOff();
  // Not while the time is unknown: it might be night with the router's Wi-Fi off (battery changed at 23:30)
  if (wifiProblem && rtc.fails >= PORTAL_AFTER_FAILS && timeValid() && !isNight() && portalAllowed())
    runPortal(false, mv);
}

// One wake with the radio on: connect, set the clock if needed, send the queue.
void runSend(uint16_t mv) {
  int w = wifiConnect();
  if (w == 1) {  // nothing stored
    if (!isNight() && portalAllowed()) runPortal(false, mv);
    return;
  }
  if (w == 2) {
    sendFailed(true, mv);
    return;
  }
  if (!timeValid() || nowS() - rtc.lastSync >= SYNC_EVERY_S) ntpSync();
  bool ok = mqttSend(mv);
  WiFi.mode(WIFI_OFF);
  if (!ok) {
    sendFailed(false, mv);
    return;
  }
  rtc.fails = 0;
  rtc.nextTry = 0;
  // The message with "BatteryLow" has gone out: now switch off.
  if (rtc.lowCount >= LOW_BATTERY_COUNT) batteryOff();
}

// ------------------------------------------------------------------ portal

// The setup portal: the ESP opens its own Wi-Fi network "Sensor-<id>" with a web page for the
// Wi-Fi login and all settings (library WiFiManager). `user` = asked for by hand (reset button
// or MQTT), then it stays open longer. Returns true if the sensor is connected afterwards.
bool runPortal(bool user, uint16_t mv) {
  DBG("portal (%s)\n", user ? "asked for" : "automatic");
  // Note when the portal was opened, for the "at most every 2 h" rule.
  rtc.lastPortal = nowS();
  rtcSave();
  led(true);

  // The current settings as text, to pre-fill the form.
  char sPort[6], sInt[6], sMax[6], sDT[8], sDH[8], sDP[8], sNs[8], sNe[8], sLow[6], sAlt[6];
  snprintf(sPort, sizeof(sPort), "%u", cfg.mqttPort);
  snprintf(sInt, sizeof(sInt), "%u", cfg.interval);
  snprintf(sMax, sizeof(sMax), "%u", cfg.maxInterval);
  snprintf(sDT, sizeof(sDT), "%.2f", cfg.dT / 100.0);
  snprintf(sDH, sizeof(sDH), "%.1f", cfg.dH / 100.0);
  snprintf(sDP, sizeof(sDP), "%.1f", cfg.dP / 10.0);
  snprintf(sNs, sizeof(sNs), "%02u:%02u", cfg.nightStart / 60, cfg.nightStart % 60);
  snprintf(sNe, sizeof(sNe), "%02u:%02u", cfg.nightEnd / 60, cfg.nightEnd % 60);
  snprintf(sLow, sizeof(sLow), "%u", cfg.lowMv);
  snprintf(sAlt, sizeof(sAlt), "%u", cfg.altitude);

  // The fields of the form (the labels are German). The password field is always shown empty.
  WiFiManagerParameter pHead("<p><b>Sensor</b></p>");
  WiFiManagerParameter pName("name", "Name (z.B. Balkon; ergibt auch das MQTT-Topic)", cfg.name, sizeof(cfg.name) - 1);
  WiFiManagerParameter pHost("host", "MQTT-Server", cfg.mqttHost, sizeof(cfg.mqttHost) - 1);
  WiFiManagerParameter pPort("port", "MQTT-Port", sPort, 5, "type='number'");
  WiFiManagerParameter pUser("user", "MQTT-Benutzer", cfg.mqttUser, sizeof(cfg.mqttUser) - 1);
  WiFiManagerParameter pPass("pass", cfg.mqttPass[0] ? "MQTT-Passwort (leer = unverändert)" : "MQTT-Passwort", "",
                             sizeof(cfg.mqttPass) - 1, "type='password'");
  WiFiManagerParameter pHead2("<p><b>Messen und Senden</b></p>");
  WiFiManagerParameter pInt("int", "Messintervall [s]", sInt, 5, "type='number'");
  WiFiManagerParameter pMax("max", "Spätestens senden nach [s]", sMax, 5, "type='number'");
  WiFiManagerParameter pDT("dt", "Senden ab Änderung Temperatur [°C]", sDT, 7);
  WiFiManagerParameter pDH("dh", "Senden ab Änderung Feuchte [%]", sDH, 7);
  WiFiManagerParameter pDP("dp", "Senden ab Änderung Druck [hPa]", sDP, 7);
  WiFiManagerParameter pNs("ns", "Nachtruhe (WLAN aus) von [HH:MM]", sNs, 5);
  WiFiManagerParameter pNe("ne", "Nachtruhe bis [HH:MM] (gleich = keine)", sNe, 5);
  WiFiManagerParameter pLow("low", "Abschalten unter [mV] (0 = nie)", sLow, 5, "type='number'");
  WiFiManagerParameter pAlt("alt", "Höhe über NN [m] (0 = Stationsdruck)", sAlt, 5, "type='number'");
  WiFiManagerParameter pNtp("ntp", "NTP-Server (leer = Router)", cfg.ntp, sizeof(cfg.ntp) - 1);

  WiFiManager wm;
  wm.setDebugOutput(DEBUG);
  wm.setTitle("Sensor");
  // Stay open longer if asked for by hand or if the sensor was never set up.
  wm.setConfigPortalTimeout(user || !cfgComplete() ? PORTAL_USER_TIMEOUT_S : PORTAL_TIMEOUT_S);
  wm.setConnectTimeout(20);  // s to try the Wi-Fi that was typed in
  wm.setBreakAfterConfig(true);  // return after "save" even if the connection fails, keep the settings
  for (WiFiManagerParameter *p : {&pHead, &pName, &pHost, &pPort, &pUser, &pPass, &pHead2, &pInt, &pMax, &pDT,
                                  &pDH, &pDP, &pNs, &pNe, &pLow, &pAlt, &pNtp})
    wm.addParameter(p);
  // Menu of the page; "update" allows uploading a firmware file from the browser.
  std::vector<const char *> menu = {"wifi", "info", "update", "exit"};
  wm.setMenu(menu);
  char ap[40];
  snprintf(ap, sizeof(ap), "Sensor-%s", gId);
  // This call returns only after "save", "exit" or the timeout.
  bool connected = wm.startConfigPortal(ap);

  // take over whatever was entered (also if the connection failed or the portal timed out)
  Config old = cfg;
  // Helper: copy a text field, leaving out quotes, backslashes and control characters. The
  // texts go into JSON messages later and must not break them.
  auto txt = [](char *dst, size_t n, const char *src) {
    size_t o = 0;
    for (; *src && o < n - 1; src++)
      if (*src != '"' && *src != '\\' && (uint8_t)*src >= 0x20) dst[o++] = *src;
    dst[o] = 0;
  };
  // Helper: whole number within lo..hi; `dflt` if the field holds no number.
  auto u16 = [](const char *s, uint16_t lo, uint16_t hi, uint16_t dflt) -> uint16_t {
    char *e;
    long v = strtol(s, &e, 10);
    return e == s ? dflt : (uint16_t)constrain(v, (long)lo, (long)hi);
  };
  // Helper: decimal number within lo..hi, multiplied by `scale`; `dflt` if no number.
  auto fx = [](const char *s, float scale, float lo, float hi, uint16_t dflt) -> uint16_t {
    char *e;
    float v = strtof(s, &e);
    return e == s ? dflt : (uint16_t)lround(constrain(v, lo, hi) * scale);
  };
  txt(cfg.name, sizeof(cfg.name), pName.getValue());
  txt(cfg.mqttHost, sizeof(cfg.mqttHost), pHost.getValue());
  txt(cfg.mqttUser, sizeof(cfg.mqttUser), pUser.getValue());
  // An empty password field means "keep the stored password".
  if (pPass.getValue()[0]) txt(cfg.mqttPass, sizeof(cfg.mqttPass), pPass.getValue());
  txt(cfg.ntp, sizeof(cfg.ntp), pNtp.getValue());
  cfg.mqttPort = u16(pPort.getValue(), 1, 65535, cfg.mqttPort);
  cfg.interval = u16(pInt.getValue(), 30, 3600, cfg.interval);
  cfg.maxInterval = u16(pMax.getValue(), 300, 43200, cfg.maxInterval);
  cfg.lowMv = u16(pLow.getValue(), 0, 3600, cfg.lowMv);
  cfg.altitude = u16(pAlt.getValue(), 0, 5000, cfg.altitude);
  cfg.dT = fx(pDT.getValue(), 100, 0.05, 10, cfg.dT);
  cfg.dH = fx(pDH.getValue(), 100, 0.5, 50, cfg.dH);
  cfg.dP = fx(pDP.getValue(), 10, 0.1, 50, cfg.dP);
  cfg.nightStart = parseHHMM(pNs.getValue(), cfg.nightStart);
  cfg.nightEnd = parseHHMM(pNe.getValue(), cfg.nightEnd);
  // Write to flash only if something really changed.
  if (memcmp(&old, &cfg, sizeof(cfg))) {
    cfgSave();
    makeId();
    DBG("settings saved, id %s\n", gId);
  }
  led(false);
  WiFi.persistent(false);
  // No connection (wrong password, timeout, "exit"): radio off, try again later.
  if (!connected) {
    WiFi.mode(WIFI_OFF);
    return false;
  }
  // Fresh connection, maybe a new network: forget the cached access point and address.
  rtc.fails = 0;
  rtc.nextTry = 0;
  rtc.lastCmdCheck = 0;  // publish the state right away
  rememberConnection(true);
  if (!timeValid() || nowS() - rtc.lastSync >= SYNC_EVERY_S) ntpSync();
  if (cfgComplete()) mqttSend(mv);
  WiFi.mode(WIFI_OFF);
  return true;
}

// ------------------------------------------------------------------ main

// setup() is the whole program: it runs once per wake and always ends in deep sleep.
void setup() {
#if DEBUG
  Serial.begin(115200);
  Serial.println();
#endif
  // Why did we start? Timer wake from deep sleep, power-on, reset button, software restart ...
  uint32_t reason = ESP.getResetInfoPtr()->reason;
  // No valid state (power was off): start with a fresh one.
  if (!rtcLoad()) rtcInit();
  // The clock estimate that was written before sleeping.
  bootMs = rtc.nowMs;
  cfgLoad();  // defaults if nothing valid is stored; cfgComplete() then fails -> portal
  makeId();
  // Time zone, for the local time of the night window.
  setenv("TZ", TZ_INFO, 1);
  tzset();
  DBG("tempsensor %s id %s reset %lu flags %lu queued %u time %s\n", FW_VERSION, gId, (unsigned long)reason,
      (unsigned long)rtc.flags, rtc.n, timeValid() ? "ok" : "unknown");

  // What kind of wake is this?
  //   deepWake: woken by the sleep timer. Only then the notes in rtc.flags can be trusted.
  //   radio:    the radio is on if we asked for it before sleeping, and after power-on or a
  //             software restart.
  //   action:   a send or the portal was planned before the last sleep.
  //   user:     the portal was asked for by hand.
  bool deepWake = reason == REASON_DEEP_SLEEP_AWAKE;
  bool radio = (deepWake && (rtc.flags & F_RF)) || reason == REASON_DEFAULT_RST || reason == REASON_SOFT_RESTART;
  uint32_t action = deepWake ? rtc.flags & (F_ACT_SEND | F_ACT_PORTAL) : 0;
  bool user = deepWake && (rtc.flags & F_USER_PORTAL);
  // The reset button was pressed while the LED of the reset window was lit: open the portal.
  if (!deepWake && reason == REASON_EXT_SYS_RST && (rtc.flags & F_WINDOW)) {
    action = F_ACT_PORTAL;  // second press inside the window
    user = true;
  }
  // The notes are used up.
  rtc.flags &= ~(F_ACT_SEND | F_ACT_PORTAL | F_WINDOW | F_USER_PORTAL);
  // Power-on or reset button, and nothing planned: light the LED for 3 s. A reset in that time
  // lands in the case above.
  if (!action && (reason == REASON_DEFAULT_RST || reason == REASON_EXT_SYS_RST)) resetWindow();

  uint16_t mv = ESP.getVcc();  // supply voltage in mV (after the regulator)
  // A planned action. If this wake has no radio, come back with it (10 ms sleep). Afterwards
  // go to sleep until the next measurement; that call does not return.
  if (action) {
    if (!radio) rebootWithRadio(action | (user ? (uint32_t)F_USER_PORTAL : 0u));
    if (action & F_ACT_PORTAL) runPortal(user, mv);
    else runSend(mv);
    sleepUntilNextMeasure();
  }

  // ---- ordinary wake: measure with the radio off
  // Plan the next measurement first, so the rhythm does not depend on what follows.
  rtc.nextMeasureMs = nowMs() + (uint64_t)cfg.interval * 1000;
  // Count measurements in a row with too low a supply voltage; one good value resets it.
  if (cfg.lowMv && mv < cfg.lowMv) {
    if (rtc.lowCount < 255) rtc.lowCount++;
  } else {
    rtc.lowCount = 0;
  }
  bool low = rtc.lowCount >= LOW_BATTERY_COUNT;
  Sample s;
  bool ok = measure(s);
  DBG("measure %s: %.2f C %.1f %% %.1f hPa, %u mV\n", ok ? "ok" : "FAILED", ok ? s.t / 100.0 : 0.0,
      ok && s.h != 0xFFFF ? s.h / 100.0 : 0.0, ok ? s.p / 10.0 : 0.0, mv);
  char ssid[33], pass[65];
  bool night = isNight();
  // With a low battery (and not at night) force the reading into the queue, so that the
  // "BatteryLow" message really goes out.
  if (ok) queueIfDue(s, mv, low && !night);
  // Not set up yet: open the portal, in the daytime and not too often. Otherwise: send if
  // something is queued, it is not night, and we are not waiting after a failure.
  if (!cfgComplete() || !storedSsid(ssid, pass)) {
    if (!night && portalAllowed()) rebootWithRadio(F_ACT_PORTAL);
  } else if (rtc.n && !night && (rtc.nextTry == 0 || nowS() >= rtc.nextTry)) {
    rebootWithRadio(F_ACT_SEND);
  }
  sleepUntilNextMeasure();
}

// Never reached: setup() always ends in deep sleep.
void loop() {}

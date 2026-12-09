// SPDX-License-Identifier: GPL-2.0-or-later
/* tempsensor: battery-powered ESP8266 (Wemos D1 mini) room/weather sensor for tempview.
 *
 * Sends its readings by MQTT in the same JSON form as the Tasmota Zigbee bridge, so tempview on
 * the Pi logs them without knowing the difference:
 *   topic tele/<id>/SENSOR
 *   {"ZbReceived":{"Balcony":{"Name":"Balcony","Device":"balcony","Temperature":3.25,"Humidity":81.5,
 *    "Pressure":1013.2,"Voltage":3.31,"Time":1764500000,"LinkQuality":180,"RSSI":-62,"Version":"1.0.0"}}}
 *
 * Sensors (detected automatically):
 *   DS18B20 on D3 (GPIO0) or D4 (GPIO2), 4.7k pull-up to 3.3 V -> Temperature
 *   BME280 / BMP280 on I2C, SCL D1 (GPIO5), SDA D2 (GPIO4) -> Temperature, Humidity, Pressure
 * D0 (GPIO16) must be wired to RST, otherwise the ESP never wakes from deep sleep.
 *
 * Energy: every `interval` seconds it wakes with the radio OFF (~0.1-0.2 s awake), reads the sensor
 * and only queues the reading if it changed by more than the thresholds, or `maxInterval` passed
 * (like the Zigbee sensors' reporting). Only then it reboots with the radio on, connects with cached
 * BSSID/channel/IP, publishes, and sleeps again. The DS18B20 converts while the ESP sleeps.
 *
 * Night: between `nightStart` and `nightEnd` (default 23:00-07:00, local time; the router switches Wi-Fi off) the radio
 * stays off entirely. Readings are kept in RTC memory and sent with their time stamps in the morning.
 *
 * Wi-Fi + settings: no credentials in the firmware. If none are stored, or Wi-Fi fails 3 times in a
 * row in the daytime (at most every 2 h), the sensor opens the access point "Sensor-<id>"
 * (http://192.168.4.1) for 3 minutes. Never during the night window or while the clock is unknown,
 * unless asked for: power-on -> the LED lights for 3 s -> press reset while it is lit -> portal;
 * or the retained MQTT command {"portal":"<new word>"} on cmnd/<id>/set. (A reset during deep sleep
 * is reported as an ordinary deep-sleep wake, so it cannot be used.)
 *
 * OTA: retained MQTT message on cmnd/<id>/set, e.g. {"version":"1.0.1","ota":"/firmware/tempsensor-1.0.1.bin"}
 * (a path is fetched from http://<mqtt host>:8086). The same message may change settings:
 * interval, maxInterval, dT, dH, dP, nightStart, nightEnd, lowMv, altitude, ntp, portal. Checked hourly.
 * The sensor answers with a retained status on tele/<id>/STATE.
 */
#define FW_VERSION "1.0.1"

#ifndef DEBUG
#define DEBUG 1
#endif

#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#include <ESP8266httpUpdate.h>
#include <WiFiUdp.h>
#include <EEPROM.h>
#include <Wire.h>
#include <OneWire.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <WiFiManager.h>
#include <time.h>
extern "C" {
#include <user_interface.h>
}
#include "sensors.h"
#include "state.h"

ADC_MODE(ADC_VCC);  // ESP.getVcc() = supply voltage after the regulator (A0 must be floating)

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
static const uint8_t PIN_ONEWIRE_ALT = 2;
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

Config cfg;
Rtc rtc;
uint64_t bootMs;    // estimated epoch ms at this boot
char gId[32];       // MQTT client id and topic part
OneWire owD3(PIN_ONEWIRE), owD4(PIN_ONEWIRE_ALT);
// The bus the DS18B20 was found on; for a DS18B20 rtc.bmeAddr holds its GPIO number.
OneWire &dsBus() { return rtc.bmeAddr == PIN_ONEWIRE_ALT ? owD4 : owD3; }

// ------------------------------------------------------------------ helpers

uint32_t crc32(const uint8_t *d, size_t n) {
  uint32_t c = 0xFFFFFFFF;
  while (n--) {
    c ^= *d++;
    for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320 & (0 - (c & 1)));
  }
  return ~c;
}

uint64_t nowMs() { return bootMs + millis(); }
uint32_t nowS() { return (uint32_t)(nowMs() / 1000); }
bool timeValid() { return rtc.lastSync != 0; }

void led(bool on) {
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, on ? LOW : HIGH);
}

bool rtcLoad() {
  ESP.rtcUserMemoryRead(0, (uint32_t *)&rtc, sizeof(rtc));
  return rtc.magic == RTC_MAGIC && rtc.crc == crc32((uint8_t *)&rtc + 4, sizeof(rtc) - 4);
}

void rtcSave() {
  rtc.crc = crc32((uint8_t *)&rtc + 4, sizeof(rtc) - 4);
  ESP.rtcUserMemoryWrite(0, (uint32_t *)&rtc, sizeof(rtc));
}

void rtcInit() {
  memset(&rtc, 0, sizeof(rtc));
  rtc.magic = RTC_MAGIC;
  rtc.nowMs = 1000000;  // unknown time: count from 1000 s, so that 0 can mean "never"
  rtc.qH = 0xFFFF;
}

void cfgDefaults() {
  memset(&cfg, 0, sizeof(cfg));
  cfg.magic = CFG_MAGIC;
  strcpy(cfg.mqttHost, "192.168.1.10");  // only a placeholder; set on the setup page
  cfg.mqttPort = 1883;
  cfg.interval = 300;
  cfg.maxInterval = 3600;
  cfg.dT = 20;    // 0.2 °C
  cfg.dH = 200;   // 2 %
  cfg.dP = 10;    // 1 hPa
  cfg.nightStart = 23 * 60;
  cfg.nightEnd = 7 * 60;
  cfg.lowMv = 3000;
}

bool cfgLoad() {
  EEPROM.begin(sizeof(Config));
  EEPROM.get(0, cfg);
  EEPROM.end();
  if (cfg.magic == CFG_MAGIC && cfg.crc == crc32((uint8_t *)&cfg, offsetof(Config, crc))) return true;
  cfgDefaults();
  return false;
}

void cfgSave() {
  cfg.magic = CFG_MAGIC;
  cfg.crc = crc32((uint8_t *)&cfg, offsetof(Config, crc));
  EEPROM.begin(sizeof(Config));
  EEPROM.put(0, cfg);
  EEPROM.end();
}

bool cfgComplete() { return cfg.name[0] && cfg.mqttHost[0]; }

// MQTT id from the name: lower case, umlauts spelled out, anything else -> '-'.
void makeId() {
  size_t o = 0;
  const uint8_t *s = (const uint8_t *)cfg.name;
  auto put = [&](char c) { if (o < sizeof(gId) - 1) gId[o++] = c; };
  while (*s) {
    uint8_t c = *s++;
    if (isalnum(c)) put(tolower(c));
    else if (c == 0xC3 && *s) {
      uint8_t d = *s++;
      const char *r = d == 0xA4 || d == 0x84 ? "ae" : d == 0xB6 || d == 0x96 ? "oe" : d == 0xBC || d == 0x9C ? "ue" : d == 0x9F ? "ss" : "-";
      while (*r) put(*r++);
    } else if (o && gId[o - 1] != '-') put('-');
  }
  while (o && gId[o - 1] == '-') o--;
  gId[o] = 0;
  if (!o) snprintf(gId, sizeof(gId), "esp-%06x", ESP.getChipId());
}

uint16_t parseHHMM(const char *s, uint16_t dflt) {
  int h, m;
  if (sscanf(s, "%d:%d", &h, &m) == 2 && h >= 0 && h < 24 && m >= 0 && m < 60) return h * 60 + m;
  return dflt;
}

bool isNight() {
  if (!timeValid() || cfg.nightStart == cfg.nightEnd) return false;
  time_t t = nowS();
  struct tm lt;
  localtime_r(&t, &lt);
  uint16_t m = lt.tm_hour * 60 + lt.tm_min;
  return cfg.nightStart < cfg.nightEnd ? (m >= cfg.nightStart && m < cfg.nightEnd)
                                       : (m >= cfg.nightStart || m < cfg.nightEnd);
}

bool portalAllowed() { return rtc.lastPortal == 0 || nowS() - rtc.lastPortal >= PORTAL_MIN_GAP_S; }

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

void sleepMs(uint64_t ms, RFMode mode) {
  // The sleep timer runs (1 + ppm) slow/fast: ask for less/more so that `ms` real time passes.
  uint64_t req = ms * 1000000LL / (1000000LL + rtc.ppm);
  rtc.nowMs = nowMs() + ms + BOOT_OVERHEAD_MS;
  if (mode == WAKE_RF_DISABLED) rtc.flags &= ~F_RF;
  else rtc.flags |= F_RF;
  rtcSave();
  DBG("sleep %llu ms (%s), awake %lu ms\n", ms, mode == WAKE_RF_DISABLED ? "radio off" : "radio on", millis());
  ESP.deepSleep(req * 1000ULL, mode);
  for (;;) delay(100);
}

void rebootWithRadio(uint32_t action) {
  rtc.flags |= action;
  sleepMs(10, WAKE_RF_DEFAULT);
}

void sleepUntilNextMeasure() {
  int64_t ms = (int64_t)rtc.nextMeasureMs - (int64_t)nowMs() - BOOT_OVERHEAD_MS;
  if (ms < 100) ms = 100;
  if (ms > (int64_t)cfg.interval * 1000) ms = (int64_t)cfg.interval * 1000;
  sleepMs(ms, WAKE_RF_DISABLED);
}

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
  rtc.flags |= F_WINDOW;
  rtcSave();
  led(true);
  delay(WINDOW_MS);
  led(false);
  rtc.flags &= ~F_WINDOW;
  rtcSave();
}

// ------------------------------------------------------------------ measuring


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

bool measure(Sample &s) {
  if (rtc.sensor == S_NONE) detectSensor();
  s.h = 0xFFFF;
  s.p = 0;
  bool ok = false;
  if (rtc.sensor == S_BME280 || rtc.sensor == S_BMP280) {
    Wire.begin();
    Wire.setClock(400000);
    float t, p, h;
    ok = bme280::measure(rtc.bmeAddr, rtc.sensor == S_BME280, t, p, h);
    if (ok) {
      if (cfg.altitude) p = p / pow(1.0 - cfg.altitude / 44330.0, 5.255);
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
    } else if (ds18b20::start(ow)) {
      delay(800);
      ok = ds18b20::read(ow, s.t);
      s.at = nowS();
    }
    rtc.convAt = ds18b20::start(ow) ? nowS() : 0;  // the next one runs while we sleep
  }
  if (ok) rtc.sensorFails = 0;
  else if (++rtc.sensorFails >= 3) rtc.sensor = S_NONE;  // look again next time
  return ok;
}

uint8_t mvByte(uint16_t mv) { return mv < 2010 ? 1 : mv > 4540 ? 255 : (mv - 2000) / 10; }

bool queueIfDue(const Sample &s, uint16_t mv, bool force) {
  bool due = force || rtc.lastQueued == 0 || s.at < rtc.lastQueued || s.at - rtc.lastQueued >= cfg.maxInterval ||
             abs(s.t - rtc.qT) >= cfg.dT ||
             (s.h != 0xFFFF && (rtc.qH == 0xFFFF || abs((int)s.h - (int)rtc.qH) >= cfg.dH)) ||
             (s.p && (!rtc.qP || abs((int)s.p - (int)rtc.qP) >= cfg.dP));
  if (!due) return false;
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
  Reading &r = rtc.buf[rtc.n++];
  r.min = (at - rtc.bufBase) / 60;
  r.t = s.t;
  r.p = s.p;
  r.h = s.h == 0xFFFF ? 255 : (s.h + 25) / 50;
  r.mv = mvByte(mv);
  rtc.lastQueued = s.at;
  rtc.qT = s.t;
  rtc.qH = s.h;
  rtc.qP = s.p;
  DBG("queued #%d: %.2f C\n", rtc.n, s.t / 100.0);
  return true;
}

// ------------------------------------------------------------------ network

bool waitConnected(uint32_t ms) {
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    wl_status_t st = WiFi.status();
    if (st == WL_CONNECTED) return true;
    if (st == WL_CONNECT_FAILED || st == WL_WRONG_PASSWORD) return false;
    delay(10);
  }
  return false;
}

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
int wifiConnect() {
  char ssid[33], pass[65];
  if (!storedSsid(ssid, pass)) return 1;
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.hostname(gId);
  bool haveAp = rtc.channel != 0;
  bool fastIp = haveAp && rtc.ip && timeValid() && nowS() - rtc.dhcpAt < DHCP_REFRESH_S;
  if (fastIp) WiFi.config(IPAddress(rtc.ip), IPAddress(rtc.gw), IPAddress(rtc.mask), IPAddress(rtc.dns));
  if (haveAp) WiFi.begin(ssid, pass, rtc.channel, rtc.bssid, true);
  else WiFi.begin(ssid, pass);
  bool ok = waitConnected(haveAp ? 4000 : 15000);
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
    WiFi.mode(WIFI_OFF);
    return 2;
  }
  rememberConnection(!fastIp);
  DBG("wifi ok %s ch %d rssi %d after %lu ms%s\n", WiFi.localIP().toString().c_str(), WiFi.channel(),
      WiFi.RSSI(), millis(), fastIp ? " (cached IP)" : "");
  return 0;
}

bool ntpQuery(IPAddress ip, uint32_t timeoutMs, uint64_t &epochMs) {
  WiFiUDP u;
  if (!u.begin(12300)) return false;
  uint8_t pk[48] = {0x23};  // LI 0, version 4, client
  uint32_t t0 = millis();
  u.beginPacket(ip, 123);
  u.write(pk, sizeof(pk));
  u.endPacket();
  bool ok = false;
  while (millis() - t0 < timeoutMs) {
    if (u.parsePacket() >= 48) {
      u.read(pk, 48);
      uint32_t secs = (uint32_t)pk[40] << 24 | (uint32_t)pk[41] << 16 | pk[42] << 8 | pk[43];
      uint32_t frac = (uint32_t)pk[44] << 24 | (uint32_t)pk[45] << 16 | pk[46] << 8 | pk[47];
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
  rtc.nextTry = 0;
  rtc.nextMeasureMs += dMs;
}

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
  int64_t err = (int64_t)(real - nowMs());
  uint32_t realS = real / 1000;
  if (!timeValid()) {
    shiftTimes(err);
  } else if (realS - rtc.lastSync >= 3600) {  // learn the deep-sleep clock error
    double e = (double)err / ((realS - rtc.lastSync) * 1000.0);
    if (fabs(e) < 0.03) {  // larger: not drift but a disturbed estimate (reset during sleep, crash)
      int32_t p = rtc.ppm + (int32_t)(e * 1e6 * 0.5);
      rtc.ppm = constrain(p, -50000, 50000);
    }
  }
  DBG("ntp: clock was off by %lld ms, ppm now %ld\n", err, (long)rtc.ppm);
  bootMs += err;
  rtc.lastSync = realS;
}

bool runPortal(bool user, uint16_t mv);

String commandPayload;
bool commandArrived;
bool portalWanted;  // set by {"portal":"<new token>"} on cmnd/<id>/set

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
  mq.publish(topic, msg, true);
}

// Apply settings from cmnd/<id>/set; returns the OTA URL if an update is wanted.
String applyCommands(const String &json) {
  JsonDocument doc;
  if (deserializeJson(doc, json)) {
    DBG("bad command json\n");
    return "";
  }
  bool changed = false;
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
  num("interval", cfg.interval, 1, 30, 3600);
  num("maxInterval", cfg.maxInterval, 1, 300, 43200);
  num("dT", cfg.dT, 100, 0.05, 10);
  num("dH", cfg.dH, 100, 0.5, 50);
  num("dP", cfg.dP, 10, 0.1, 50);
  num("lowMv", cfg.lowMv, 1, 0, 3600);
  num("altitude", cfg.altitude, 1, 0, 5000);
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
    uint16_t h = (crc32((const uint8_t *)tok, strlen(tok)) & 0xFFFF) | 1;
    if (h != cfg.portalToken) {
      cfg.portalToken = h;
      changed = true;
      portalWanted = true;
    }
  }
  if (changed) cfgSave();
  const char *ver = doc["version"], *url = doc["ota"];
  if (!ver || !url || !strcmp(ver, FW_VERSION) || rtc.lowCount) return "";
  if (strncmp(rtc.otaVer, ver, sizeof(rtc.otaVer))) {
    strlcpy(rtc.otaVer, ver, sizeof(rtc.otaVer));
    rtc.otaTries = 0;
  }
  if (rtc.otaTries >= 3) return "";  // this version failed 3 times: wait for a new one
  rtc.otaTries++;
  if (url[0] == '/') return String("http://") + cfg.mqttHost + ":" + WEB_PORT + url;
  return url;
}

void doOta(const String &url) {
  DBG("OTA from %s\n", url.c_str());
  rtcSave();
  WiFiClient c;
  ESPhttpUpdate.rebootOnUpdate(false);
  ESPhttpUpdate.setLedPin(PIN_LED, LOW);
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

size_t payload(char *out, size_t size, const Reading &r, bool last, int rssi) {
  size_t o = snprintf(out, size, "{\"ZbReceived\":{\"%s\":{\"Name\":\"%s\",\"Device\":\"%s\",\"Temperature\":%.2f",
                      cfg.name, cfg.name, gId, r.t / 100.0);
  auto add = [&](const char *fmt, auto... a) { if (o < size) o += snprintf(out + o, size - o, fmt, a...); };
  if (r.h != 255) add(",\"Humidity\":%.1f", r.h / 2.0);
  if (r.p) add(",\"Pressure\":%.1f", r.p / 10.0);
  if (r.mv) add(",\"Voltage\":%.2f", (r.mv * 10 + 2000) / 1000.0);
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
  mq.setBufferSize(512);
  mq.setSocketTimeout(5);
  bool c = cfg.mqttUser[0] ? mq.connect(gId, cfg.mqttUser, cfg.mqttPass) : mq.connect(gId);
  if (!c) {
    DBG("mqtt connect failed, state %d\n", mq.state());
    return false;
  }
  char topic[64], msg[400];
  snprintf(topic, sizeof(topic), "tele/%s/SENSOR", gId);
  int rssi = WiFi.RSSI();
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
  rtc.n = 0;
  String ota;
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
  mq.loop();
  mq.disconnect();
  net.flush(200);
  if (ota.length()) doOta(ota);
  if (portalWanted && rtc.lowCount < LOW_BATTERY_COUNT) {
    portalWanted = false;
    WiFi.mode(WIFI_OFF);
    runPortal(true, mv);
  }
  return true;
}

// After a send attempt failed: back off; after several Wi-Fi failures in the daytime, open the portal.

void sendFailed(bool wifiProblem, uint16_t mv) {
  if (rtc.fails < 255) rtc.fails++;
  uint32_t backoff = (uint32_t)cfg.interval << min<uint8_t>(rtc.fails - 1, 6);
  rtc.nextTry = nowS() + min(backoff, MAX_BACKOFF_S) - 10;
  DBG("send failed (%u in a row), next try in %lu s\n", rtc.fails, (unsigned long)min(backoff, MAX_BACKOFF_S));
  if (rtc.lowCount >= LOW_BATTERY_COUNT && rtc.fails >= PORTAL_AFTER_FAILS) batteryOff();
  // Not while the time is unknown: it might be night with the router's Wi-Fi off (battery changed at 23:30)
  if (wifiProblem && rtc.fails >= PORTAL_AFTER_FAILS && timeValid() && !isNight() && portalAllowed())
    runPortal(false, mv);
}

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
  if (rtc.lowCount >= LOW_BATTERY_COUNT) batteryOff();
}

// ------------------------------------------------------------------ portal

bool runPortal(bool user, uint16_t mv) {
  DBG("portal (%s)\n", user ? "asked for" : "automatic");
  rtc.lastPortal = nowS();
  rtcSave();
  led(true);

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
  wm.setConfigPortalTimeout(user || !cfgComplete() ? PORTAL_USER_TIMEOUT_S : PORTAL_TIMEOUT_S);
  wm.setConnectTimeout(20);
  wm.setBreakAfterConfig(true);  // return after "save" even if the connection fails, keep the settings
  for (WiFiManagerParameter *p : {&pHead, &pName, &pHost, &pPort, &pUser, &pPass, &pHead2, &pInt, &pMax, &pDT,
                                  &pDH, &pDP, &pNs, &pNe, &pLow, &pAlt, &pNtp})
    wm.addParameter(p);
  std::vector<const char *> menu = {"wifi", "info", "update", "exit"};
  wm.setMenu(menu);
  char ap[40];
  snprintf(ap, sizeof(ap), "Sensor-%s", gId);
  bool connected = wm.startConfigPortal(ap);

  // take over whatever was entered (also if the connection failed or the portal timed out)
  Config old = cfg;
  auto txt = [](char *dst, size_t n, const char *src) {
    size_t o = 0;
    for (; *src && o < n - 1; src++)
      if (*src != '"' && *src != '\\' && (uint8_t)*src >= 0x20) dst[o++] = *src;
    dst[o] = 0;
  };
  auto u16 = [](const char *s, uint16_t lo, uint16_t hi, uint16_t dflt) -> uint16_t {
    char *e;
    long v = strtol(s, &e, 10);
    return e == s ? dflt : (uint16_t)constrain(v, (long)lo, (long)hi);
  };
  auto fx = [](const char *s, float scale, float lo, float hi, uint16_t dflt) -> uint16_t {
    char *e;
    float v = strtof(s, &e);
    return e == s ? dflt : (uint16_t)lround(constrain(v, lo, hi) * scale);
  };
  txt(cfg.name, sizeof(cfg.name), pName.getValue());
  txt(cfg.mqttHost, sizeof(cfg.mqttHost), pHost.getValue());
  txt(cfg.mqttUser, sizeof(cfg.mqttUser), pUser.getValue());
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
  if (memcmp(&old, &cfg, sizeof(cfg))) {
    cfgSave();
    makeId();
    DBG("settings saved, id %s\n", gId);
  }
  led(false);
  WiFi.persistent(false);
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

void setup() {
#if DEBUG
  Serial.begin(115200);
  Serial.println();
#endif
  uint32_t reason = ESP.getResetInfoPtr()->reason;
  if (!rtcLoad()) rtcInit();
  bootMs = rtc.nowMs;
  cfgLoad();  // defaults if nothing valid is stored; cfgComplete() then fails -> portal
  makeId();
  setenv("TZ", TZ_INFO, 1);
  tzset();
  DBG("tempsensor %s id %s reset %lu flags %lu queued %u time %s\n", FW_VERSION, gId, (unsigned long)reason,
      (unsigned long)rtc.flags, rtc.n, timeValid() ? "ok" : "unknown");

  bool deepWake = reason == REASON_DEEP_SLEEP_AWAKE;
  bool radio = (deepWake && (rtc.flags & F_RF)) || reason == REASON_DEFAULT_RST || reason == REASON_SOFT_RESTART;
  uint32_t action = deepWake ? rtc.flags & (F_ACT_SEND | F_ACT_PORTAL) : 0;
  bool user = deepWake && (rtc.flags & F_USER_PORTAL);
  if (!deepWake && reason == REASON_EXT_SYS_RST && (rtc.flags & F_WINDOW)) {
    action = F_ACT_PORTAL;  // second press inside the window
    user = true;
  }
  rtc.flags &= ~(F_ACT_SEND | F_ACT_PORTAL | F_WINDOW | F_USER_PORTAL);
  if (!action && (reason == REASON_DEFAULT_RST || reason == REASON_EXT_SYS_RST)) resetWindow();

  uint16_t mv = ESP.getVcc();
  if (action) {
    if (!radio) rebootWithRadio(action | (user ? (uint32_t)F_USER_PORTAL : 0u));
    if (action & F_ACT_PORTAL) runPortal(user, mv);
    else runSend(mv);
    sleepUntilNextMeasure();
  }

  // ---- ordinary wake: measure with the radio off
  rtc.nextMeasureMs = nowMs() + (uint64_t)cfg.interval * 1000;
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
  if (ok) queueIfDue(s, mv, low && !night);
  if (!cfgComplete() || !storedSsid(ssid, pass)) {
    if (!night && portalAllowed()) rebootWithRadio(F_ACT_PORTAL);
  } else if (rtc.n && !night && (rtc.nextTry == 0 || nowS() >= rtc.nextTry)) {
    rebootWithRadio(F_ACT_SEND);
  }
  sleepUntilNextMeasure();
}

void loop() {}

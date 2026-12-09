// SPDX-License-Identifier: GPL-2.0-or-later
/* state.h: the data structures of tempsensor.ino.
 *
 * The code is the documentation, so this file is commented "vv" (= very verbose).
 *
 * The ESP8266 forgets almost everything when it goes into deep sleep: waking up is a reset, and
 * the program starts again at setup(). Only two places keep data:
 *
 *   1. The flash ("EEPROM"): keeps data also without power. Used for the SETTINGS (struct Config).
 *      Flash wears out when it is written very often, so it is only written when a setting changes.
 *   2. The RTC memory: 512 bytes that survive deep sleep, but not a loss of power. It can be
 *      written as often as we like. Used for the STATE (struct Rtc): the clock, the cached Wi-Fi
 *      data and the readings that wait to be sent.
 *
 * The types are in a header (and not in the .ino file) so that the function prototypes which the
 * Arduino build generates at the top of the sketch already know them.
 */
#pragma once
#include <Arduino.h>

// ------------------------------------------------------------------ settings (EEPROM)
// Everything the user can set, on the setup page or by MQTT.
// `magic` and `crc` tell a valid block from an empty or damaged flash: if they do not fit,
// the firmware starts with its defaults and asks for the settings on the setup page.
struct Config {
  uint32_t magic;  // CFG_MAGIC if this block is valid
  char name[24];      // shown name, e.g. "Balcony"; also gives the MQTT id
  char mqttHost[40];  // name or address of the MQTT broker
  uint16_t mqttPort;  // MQTT port, normally 1883
  char mqttUser[24];  // MQTT user; empty = connect without login
  char mqttPass[48];
  char ntp[40];       // empty: ask the router (gateway), then pool.ntp.org
  uint16_t interval;     // s between measurements
  uint16_t maxInterval;  // s, send at least this often
  uint16_t dT;           // 1/100 °C change that triggers a send
  uint16_t dH;           // 1/100 %
  uint16_t dP;           // 1/10 hPa
  uint16_t nightStart;   // minutes after local midnight; == nightEnd: no night
  uint16_t nightEnd;  // minutes after local midnight
  uint16_t lowMv;        // switch off below this supply voltage; 0 = never
  uint16_t altitude;     // m; > 0: pressure reduced to sea level
  uint16_t portalToken;  // hash of the last {"portal":"<token>"} command handled
  uint32_t crc;  // CRC-32 over all fields before this one
};
// Marks a valid Config block. If the layout of struct Config ever changes, change this number
// too: every sensor then drops its old (now unreadable) settings at the next update and asks
// for them again, instead of using garbage.
static const uint32_t CFG_MAGIC = 0x54535631;  // "TSV1"

// ------------------------------------------------------------------ state across deep sleep (RTC memory)
// One reading that waits to be sent. It is packed into 8 bytes so that BUF_N of them fit into
// the small RTC memory. That is why the values are stored in coarse steps and why the time is
// only a number of minutes after a common start time (rtc.bufBase).
struct Reading {      // 8 bytes; times in minutes after rtc.bufBase
  uint16_t min;
  int16_t t;          // 1/100 °C
  uint16_t p;         // 1/10 hPa, 0 = none
  uint8_t h;          // 1/2 %, 255 = none
  uint8_t mv;         // (mV - 2000) / 10, 0 = none
};

// Bits in rtc.flags. The F_ACT_... bits are messages from one wake to the next one: the radio
// can only be switched on by going to sleep and waking up again, so "what to do with the radio"
// has to be written down before that short sleep.
enum : uint32_t {
  F_ACT_SEND = 1,     // next wake: connect and send
  F_ACT_PORTAL = 2,   // next wake: open the portal
  F_RF = 4,           // this wake has the radio on
  F_WINDOW = 8,       // reset window open
  F_USER_PORTAL = 16, // portal was asked for by hand
};
// Which sensor was found (kept in rtc.sensor, so the search runs only once).
enum : uint8_t { S_NONE = 0, S_DS18B20 = 1, S_BME280 = 2, S_BMP280 = 3 };

// How many readings can wait in RTC memory (a night without Wi-Fi, or a broker that is down).
// When the buffer is full, the oldest reading is dropped.
static const int BUF_N = 48;
// Everything that must survive deep sleep. Written to RTC memory before every sleep and read
// back at every wake. All "epoch s" values are seconds since 1970 (UTC); while the clock is
// still unknown they count from power-on instead and are shifted later (see shiftTimes()).
struct Rtc {
  uint32_t crc;  // CRC-32 over everything after this field
  uint32_t magic;  // RTC_MAGIC if this block is valid
  uint64_t nowMs;         // estimated UTC epoch ms at the next wake (set before sleeping)
  uint64_t nextMeasureMs; // when the next measurement is due
  uint32_t lastSync;      // epoch s of the last NTP sync, 0 = time unknown
  int32_t ppm;            // learned deep-sleep clock error
  uint32_t flags;  // F_... bits, see above
  uint32_t ip, gw, mask, dns;  // address, gateway, netmask and DNS server from the last DHCP answer (0 = none)
  uint32_t dhcpAt;  // epoch s of that DHCP answer
  uint32_t nextTry;       // earliest next send attempt after failures
  uint32_t lastPortal;  // epoch s when the setup portal was last opened, 0 = never
  uint32_t lastCmdCheck;  // epoch s of the last look at cmnd/<id>/set, 0 = never
  uint32_t lastQueued;    // time of the last queued reading and its values
  uint32_t convAt;        // DS18B20 conversion started at (0 = none running)
  uint32_t bufBase;  // epoch s that the Reading.min values count from
  int16_t qT;  // temperature of the last queued reading, 1/100 °C
  uint16_t qH, qP;  // its humidity (1/100 %, 0xFFFF = none) and pressure (1/10 hPa, 0 = none)
  uint8_t bssid[6];  // MAC address of the access point used last
  uint8_t channel;  // its Wi-Fi channel; 0 = not known, do a full connect
  uint8_t fails;  // failed send attempts in a row
  uint8_t lowCount;  // measurements in a row with the supply below cfg.lowMv
  uint8_t sensor;  // S_... value, see above
  uint8_t sensorFails;  // failed measurements in a row; after 3 the sensor is searched again
  uint8_t bmeAddr;  // I2C address of the BME280/BMP280; for a DS18B20: the GPIO it is on
  uint8_t otaTries;  // update attempts for the version in otaVer
  uint8_t n;  // number of readings waiting in buf
  char otaVer[12];  // firmware version last asked for by an OTA command
  Reading buf[BUF_N];  // the waiting readings, oldest first
};
// The compiler checks the size here, so a field added later cannot silently overflow the RTC
// memory or leave a half-written word.
static_assert(sizeof(Rtc) <= 512, "RTC user memory is 512 bytes");
static_assert(sizeof(Rtc) % 4 == 0, "RTC memory is written in 4-byte words");
// Marks a valid Rtc block. Change it when struct Rtc changes: a new firmware then starts with
// a fresh state instead of reading the old layout.
static const uint32_t RTC_MAGIC = 0x54535202;


// One fresh measurement in full resolution, as it comes from the sensor. queueIfDue() compares
// it with the last queued values and, if it is worth sending, packs it into a Reading.
struct Sample {
  int16_t t;       // 1/100 °C
  uint16_t h;      // 1/100 %, 0xFFFF = none
  uint16_t p;      // 1/10 hPa, 0 = none
  uint32_t at;     // epoch s
};

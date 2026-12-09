// SPDX-License-Identifier: GPL-2.0-or-later
// Types shared by tempsensor.ino (in a header so that Arduino's generated prototypes see them).
#pragma once
#include <Arduino.h>

// ------------------------------------------------------------------ settings (EEPROM)
struct Config {
  uint32_t magic;
  char name[24];      // shown name, e.g. "Balcony"; also gives the MQTT id
  char mqttHost[40];
  uint16_t mqttPort;
  char mqttUser[24];
  char mqttPass[48];
  char ntp[40];       // empty: ask the router (gateway), then pool.ntp.org
  uint16_t interval;     // s between measurements
  uint16_t maxInterval;  // s, send at least this often
  uint16_t dT;           // 1/100 °C change that triggers a send
  uint16_t dH;           // 1/100 %
  uint16_t dP;           // 1/10 hPa
  uint16_t nightStart;   // minutes after local midnight; == nightEnd: no night
  uint16_t nightEnd;
  uint16_t lowMv;        // switch off below this supply voltage; 0 = never
  uint16_t altitude;     // m; > 0: pressure reduced to sea level
  uint16_t portalToken;  // hash of the last {"portal":"<token>"} command handled
  uint32_t crc;
};
static const uint32_t CFG_MAGIC = 0x54535631;  // "TSV1"

// ------------------------------------------------------------------ state across deep sleep (RTC memory)
struct Reading {      // 8 bytes; times in minutes after rtc.bufBase
  uint16_t min;
  int16_t t;          // 1/100 °C
  uint16_t p;         // 1/10 hPa, 0 = none
  uint8_t h;          // 1/2 %, 255 = none
  uint8_t mv;         // (mV - 2000) / 10, 0 = none
};

enum : uint32_t {
  F_ACT_SEND = 1,     // next wake: connect and send
  F_ACT_PORTAL = 2,   // next wake: open the portal
  F_RF = 4,           // this wake has the radio on
  F_WINDOW = 8,       // reset window open
  F_USER_PORTAL = 16, // portal was asked for by hand
};
enum : uint8_t { S_NONE = 0, S_DS18B20 = 1, S_BME280 = 2, S_BMP280 = 3 };

static const int BUF_N = 48;
struct Rtc {
  uint32_t crc;
  uint32_t magic;
  uint64_t nowMs;         // estimated UTC epoch ms at the next wake (set before sleeping)
  uint64_t nextMeasureMs; // when the next measurement is due
  uint32_t lastSync;      // epoch s of the last NTP sync, 0 = time unknown
  int32_t ppm;            // learned deep-sleep clock error
  uint32_t flags;
  uint32_t ip, gw, mask, dns;
  uint32_t dhcpAt;
  uint32_t nextTry;       // earliest next send attempt after failures
  uint32_t lastPortal;
  uint32_t lastCmdCheck;
  uint32_t lastQueued;    // time of the last queued reading and its values
  uint32_t convAt;        // DS18B20 conversion started at (0 = none running)
  uint32_t bufBase;
  int16_t qT;
  uint16_t qH, qP;
  uint8_t bssid[6];
  uint8_t channel;
  uint8_t fails;
  uint8_t lowCount;
  uint8_t sensor;
  uint8_t sensorFails;
  uint8_t bmeAddr;
  uint8_t otaTries;
  uint8_t n;
  char otaVer[12];
  Reading buf[BUF_N];
};
static_assert(sizeof(Rtc) <= 512, "RTC user memory is 512 bytes");
static_assert(sizeof(Rtc) % 4 == 0, "RTC memory is written in 4-byte words");
static const uint32_t RTC_MAGIC = 0x54535202;


struct Sample {
  int16_t t;       // 1/100 °C
  uint16_t h;      // 1/100 %, 0xFFFF = none
  uint16_t p;      // 1/10 hPa, 0 = none
  uint32_t at;     // epoch s
};

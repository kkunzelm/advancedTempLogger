// SPDX-License-Identifier: GPL-2.0-or-later
// Minimal drivers for the two sensors used by tempsensor: DS18B20 (1-Wire) and BME280/BMP280 (I2C).
// Written by hand instead of using the Adafruit/Dallas libraries to keep the time awake short:
// no bus search, no waiting for a DS18B20 conversion (it runs while the ESP sleeps), BME280 in
// forced mode (one measurement of ~8 ms, then the sensor sleeps again by itself).
#pragma once
#include <Arduino.h>
#include <Wire.h>
#include <OneWire.h>

// ---------------------------------------------------------------- DS18B20
// Single sensor on the bus, powered from 3.3 V (not parasitic), so SKIP ROM works.

namespace ds18b20 {

inline bool present(OneWire &ow) { return ow.reset() == 1; }

// Start a temperature conversion (750 ms at 12 bit). It finishes on its own while the ESP sleeps.
inline bool start(OneWire &ow) {
  if (!ow.reset()) return false;
  ow.skip();
  ow.write(0x44, 0);  // Convert T, no strong pull-up
  return true;
}

// Read the result of the last conversion in 1/100 °C. False if no sensor, CRC error, or the
// power-on value 85.0 °C (= no conversion happened since power-up).
inline bool read(OneWire &ow, int16_t &centi) {
  uint8_t d[9];
  if (!ow.reset()) return false;
  ow.skip();
  ow.write(0xBE);  // Read Scratchpad
  for (uint8_t i = 0; i < 9; i++) d[i] = ow.read();
  if (OneWire::crc8(d, 8) != d[8]) return false;
  if ((d[4] & 0x9F) != 0x1F) return false;  // config register: catches an all-zero read (CRC 0)
  int16_t raw = (int16_t)((d[1] << 8) | d[0]);
  if (raw == 0x0550) return false;  // 85.0 °C power-on reset value
  long c = lround(raw * 6.25);       // raw is in 1/16 °C
  if (c < -5500 || c > 12500) return false;
  centi = (int16_t)c;
  return true;
}

}  // namespace ds18b20

// ---------------------------------------------------------------- BME280 / BMP280

namespace bme280 {

struct Calib {
  uint16_t T1; int16_t T2, T3;
  uint16_t P1; int16_t P2, P3, P4, P5, P6, P7, P8, P9;
  uint8_t H1; int16_t H2; uint8_t H3; int16_t H4, H5; int8_t H6;
};

inline bool readRegs(uint8_t addr, uint8_t reg, uint8_t *buf, uint8_t n) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(addr, n) != n) return false;
  for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

inline bool writeReg(uint8_t addr, uint8_t reg, uint8_t val) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

// Looks at 0x76 and 0x77. Returns the chip id (0x60 = BME280, 0x58 = BMP280) or 0; sets addr.
inline uint8_t detect(uint8_t &addr) {
  for (uint8_t a : {0x76, 0x77}) {
    uint8_t id;
    if (readRegs(a, 0xD0, &id, 1) && (id == 0x60 || id == 0x58)) {
      addr = a;
      return id;
    }
  }
  return 0;
}

inline bool readCalib(uint8_t addr, bool humidity, Calib &c) {
  uint8_t b[26];
  if (!readRegs(addr, 0x88, b, 26)) return false;
  auto u16 = [&](int i) { return (uint16_t)(b[i] | (b[i + 1] << 8)); };
  c.T1 = u16(0); c.T2 = (int16_t)u16(2); c.T3 = (int16_t)u16(4);
  c.P1 = u16(6); c.P2 = (int16_t)u16(8); c.P3 = (int16_t)u16(10); c.P4 = (int16_t)u16(12);
  c.P5 = (int16_t)u16(14); c.P6 = (int16_t)u16(16); c.P7 = (int16_t)u16(18);
  c.P8 = (int16_t)u16(20); c.P9 = (int16_t)u16(22);
  c.H1 = b[25];
  if (!humidity) return true;
  uint8_t h[7];
  if (!readRegs(addr, 0xE1, h, 7)) return false;
  c.H2 = (int16_t)(h[0] | (h[1] << 8));
  c.H3 = h[2];
  c.H4 = (int16_t)(((int8_t)h[3] * 16) | (h[4] & 0x0F));
  c.H5 = (int16_t)(((int8_t)h[5] * 16) | (h[4] >> 4));
  c.H6 = (int8_t)h[6];
  return true;
}

// One forced-mode measurement (oversampling x1, filter off: the Bosch "weather monitoring" setup).
// t in °C, p in hPa (station pressure), h in % (NAN for a BMP280).
inline bool measure(uint8_t addr, bool humidity, float &t, float &p, float &h) {
  Calib c;
  if (!readCalib(addr, humidity, c)) return false;
  if (humidity && !writeReg(addr, 0xF2, 0x01)) return false;          // osrs_h x1
  if (!writeReg(addr, 0xF4, (1 << 5) | (1 << 2) | 0x01)) return false;  // osrs_t x1, osrs_p x1, forced
  delay(8);
  uint8_t st = 0x08;
  for (uint8_t i = 0; i < 20 && (st & 0x08); i++) {  // wait while "measuring"
    if (!readRegs(addr, 0xF3, &st, 1)) return false;
    if (st & 0x08) delay(2);
  }
  uint8_t d[8];
  if (!readRegs(addr, 0xF7, d, humidity ? 8 : 6)) return false;
  int32_t adcP = ((int32_t)d[0] << 12) | ((int32_t)d[1] << 4) | (d[2] >> 4);
  int32_t adcT = ((int32_t)d[3] << 12) | ((int32_t)d[4] << 4) | (d[5] >> 4);
  if (adcT == 0x80000) return false;  // "skipped" value: no measurement

  // Compensation formulas, floating point version (BME280 datasheet, section 8.1).
  double v1 = (adcT / 16384.0 - c.T1 / 1024.0) * c.T2;
  double v2 = (adcT / 131072.0 - c.T1 / 8192.0);
  v2 = v2 * v2 * c.T3;
  double tFine = v1 + v2;
  t = tFine / 5120.0;

  v1 = tFine / 2.0 - 64000.0;
  v2 = v1 * v1 * c.P6 / 32768.0;
  v2 = v2 + v1 * c.P5 * 2.0;
  v2 = v2 / 4.0 + c.P4 * 65536.0;
  v1 = (c.P3 * v1 * v1 / 524288.0 + c.P2 * v1) / 524288.0;
  v1 = (1.0 + v1 / 32768.0) * c.P1;
  if (v1 == 0) return false;
  double pa = 1048576.0 - adcP;
  pa = (pa - v2 / 4096.0) * 6250.0 / v1;
  v1 = c.P9 * pa * pa / 2147483648.0;
  v2 = pa * c.P8 / 32768.0;
  pa = pa + (v1 + v2 + c.P7) / 16.0;
  p = pa / 100.0;

  h = NAN;
  if (humidity) {
    int32_t adcH = ((int32_t)d[6] << 8) | d[7];
    double vh = tFine - 76800.0;
    vh = (adcH - (c.H4 * 64.0 + c.H5 / 16384.0 * vh)) *
         (c.H2 / 65536.0 * (1.0 + c.H6 / 67108864.0 * vh * (1.0 + c.H3 / 67108864.0 * vh)));
    vh = vh * (1.0 - c.H1 * vh / 524288.0);
    h = vh > 100.0 ? 100.0 : (vh < 0.0 ? 0.0 : vh);
  }
  return t > -45 && t < 90 && p > 300 && p < 1100;
}

}  // namespace bme280

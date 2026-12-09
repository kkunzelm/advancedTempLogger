// SPDX-License-Identifier: GPL-2.0-or-later
/* sensors.h: minimal drivers for the two sensors used by tempsensor:
 *   DS18B20 (1-Wire bus)            -> temperature
 *   BME280 / BMP280 (I2C bus)       -> temperature, pressure, and (BME280 only) humidity
 *
 * The code is the documentation, so this file is commented "vv" (= very verbose).
 *
 * Why written by hand instead of using the usual Adafruit/Dallas libraries?
 * Every millisecond the ESP8266 is awake costs battery. These drivers do only what is needed:
 *   - no search on the bus (there is exactly one sensor),
 *   - no waiting for a DS18B20 conversion: it is started before the ESP goes to sleep, runs while
 *     the ESP sleeps, and the result is fetched at the next wake,
 *   - BME280 in "forced mode": one measurement of ~8 ms, then the sensor sleeps again by itself.
 *
 * Hookup:
 *   DS18B20: VDD to 3.3 V, GND to GND, data pin to the 1-Wire pin, and a 4.7k resistor between
 *            data and 3.3 V. (Not "parasitic" power through the data line.)
 *   BME280:  VCC to 3.3 V, GND to GND, SCL and SDA to the I2C pins of the board.
 * Which pins are used is decided in tempsensor.ino, not here.
 */
#pragma once
#include <Arduino.h>  // basic Arduino types and functions (delay, lround, ...)
#include <Wire.h>  // I2C bus (BME280 / BMP280)
#include <OneWire.h>  // 1-Wire bus (DS18B20)

// ---------------------------------------------------------------- DS18B20
// Single sensor on the bus, powered from 3.3 V (not parasitic), so SKIP ROM works.

// All functions take the OneWire bus object, so the caller chooses the pin.
namespace ds18b20 {

// A reset pulse on the bus; a sensor answers with a "presence" pulse. True = something is there.
inline bool present(OneWire &ow) { return ow.reset() == 1; }

// Start a temperature conversion (750 ms at 12 bit). It finishes on its own while the ESP sleeps.
inline bool start(OneWire &ow) {
  if (!ow.reset()) return false;
  // "Skip ROM": address the one sensor on the bus without sending its 64-bit serial number.
  ow.skip();
  ow.write(0x44, 0);  // Convert T, no strong pull-up
  return true;
}

// Read the result of the last conversion in 1/100 °C. False if no sensor, CRC error, or the
// power-on value 85.0 °C (= no conversion happened since power-up).
inline bool read(OneWire &ow, int16_t &centi) {
  uint8_t d[9];
  // The sensor keeps its result in 9 bytes, the "scratchpad": 8 data bytes and a checksum.
  if (!ow.reset()) return false;
  ow.skip();
  ow.write(0xBE);  // Read Scratchpad
  for (uint8_t i = 0; i < 9; i++) d[i] = ow.read();
  // Checksum over the 8 data bytes. A wrong one means the bytes were disturbed on the wire.
  if (OneWire::crc8(d, 8) != d[8]) return false;
  if ((d[4] & 0x9F) != 0x1F) return false;  // config register: catches an all-zero read (CRC 0)
  // Bytes 0 and 1 are the temperature (low byte first), a signed number in steps of 1/16 °C.
  int16_t raw = (int16_t)((d[1] << 8) | d[0]);
  if (raw == 0x0550) return false;  // 85.0 °C power-on reset value
  long c = lround(raw * 6.25);       // raw is in 1/16 °C
  // Outside -55..+125 °C the number cannot come from a DS18B20: treat it as a read error.
  if (c < -5500 || c > 12500) return false;
  centi = (int16_t)c;
  return true;
}

}  // namespace ds18b20

// ---------------------------------------------------------------- BME280 / BMP280

namespace bme280 {

// Every chip carries its own calibration numbers, written at the factory. The raw readings are
// meaningless without them. T.. are for temperature, P.. for pressure, H.. for humidity.
struct Calib {
  uint16_t T1; int16_t T2, T3;
  uint16_t P1; int16_t P2, P3, P4, P5, P6, P7, P8, P9;
  uint8_t H1; int16_t H2; uint8_t H3; int16_t H4, H5; int8_t H6;
};

// Read n bytes, starting at register `reg`. False if the chip does not answer.
// endTransmission(false) keeps the bus (a "repeated start"), so the read follows directly.
inline bool readRegs(uint8_t addr, uint8_t reg, uint8_t *buf, uint8_t n) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(addr, n) != n) return false;
  for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
  return true;
}

// Write one byte into register `reg`. False if the chip does not answer.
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
    // Register 0xD0 holds the chip id.
    if (readRegs(a, 0xD0, &id, 1) && (id == 0x60 || id == 0x58)) {
      addr = a;
      return id;
    }
  }
  return 0;
}

// Read the calibration numbers of the chip at `addr` into c.
// They are stored as 16-bit values with the low byte first, starting at register 0x88. The
// humidity numbers (BME280 only) are in a second block that starts at 0xE1.
// This is done at every measurement: between two wakes the ESP forgets everything, and reading
// a few bytes is quicker than it would be worth to store them.
inline bool readCalib(uint8_t addr, bool humidity, Calib &c) {
  uint8_t b[26];
  if (!readRegs(addr, 0x88, b, 26)) return false;
  // Helper: two bytes at position i, low byte first.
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
  // H4 and H5 are 12-bit numbers that share the byte h[4] (four bits each).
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
  // Start one measurement ("forced mode"). The chip measures once and then sleeps again by
  // itself, so nothing has to be switched off afterwards. The humidity setting (0xF2) is written
  // first; the write to 0xF4 sets temperature and pressure and starts the measurement.
  if (humidity && !writeReg(addr, 0xF2, 0x01)) return false;          // osrs_h x1
  if (!writeReg(addr, 0xF4, (1 << 5) | (1 << 2) | 0x01)) return false;  // osrs_t x1, osrs_p x1, forced
  delay(8);  // give the chip time to measure
  // Bit 3 of the status register 0xF3 is set while the chip is still measuring. Ask until it
  // is clear, but at most 20 times, so a broken chip cannot hold the ESP awake.
  uint8_t st = 0x08;
  for (uint8_t i = 0; i < 20 && (st & 0x08); i++) {  // wait while "measuring"
    if (!readRegs(addr, 0xF3, &st, 1)) return false;
    if (st & 0x08) delay(2);
  }
  // The raw results, starting at 0xF7: pressure (3 bytes), temperature (3 bytes) and, on a
  // BME280, humidity (2 bytes).
  uint8_t d[8];
  if (!readRegs(addr, 0xF7, d, humidity ? 8 : 6)) return false;
  // Pressure and temperature are 20-bit numbers, spread over three bytes each.
  int32_t adcP = ((int32_t)d[0] << 12) | ((int32_t)d[1] << 4) | (d[2] >> 4);
  int32_t adcT = ((int32_t)d[3] << 12) | ((int32_t)d[4] << 4) | (d[5] >> 4);
  if (adcT == 0x80000) return false;  // "skipped" value: no measurement

  // Compensation formulas, floating point version (BME280 datasheet, section 8.1).
  // Temperature. tFine is a fine-resolution temperature that the pressure and humidity formulas
  // below need as well, so temperature always has to be calculated first.
  double v1 = (adcT / 16384.0 - c.T1 / 1024.0) * c.T2;
  double v2 = (adcT / 131072.0 - c.T1 / 8192.0);
  v2 = v2 * v2 * c.T3;
  double tFine = v1 + v2;
  t = tFine / 5120.0;

  // Pressure, first in Pa.
  v1 = tFine / 2.0 - 64000.0;
  v2 = v1 * v1 * c.P6 / 32768.0;
  v2 = v2 + v1 * c.P5 * 2.0;
  v2 = v2 / 4.0 + c.P4 * 65536.0;
  v1 = (c.P3 * v1 * v1 / 524288.0 + c.P2 * v1) / 524288.0;
  v1 = (1.0 + v1 / 32768.0) * c.P1;
  // v1 is the divisor in the next step.
  if (v1 == 0) return false;
  double pa = 1048576.0 - adcP;
  pa = (pa - v2 / 4096.0) * 6250.0 / v1;
  v1 = c.P9 * pa * pa / 2147483648.0;
  v2 = pa * c.P8 / 32768.0;
  pa = pa + (v1 + v2 + c.P7) / 16.0;
  // Pa -> hPa.
  p = pa / 100.0;

  // Humidity (BME280 only; a BMP280 has no humidity part, so h stays "not a number").
  h = NAN;
  if (humidity) {
    int32_t adcH = ((int32_t)d[6] << 8) | d[7];
    double vh = tFine - 76800.0;
    vh = (adcH - (c.H4 * 64.0 + c.H5 / 16384.0 * vh)) *
         (c.H2 / 65536.0 * (1.0 + c.H6 / 67108864.0 * vh * (1.0 + c.H3 / 67108864.0 * vh)));
    vh = vh * (1.0 - c.H1 * vh / 524288.0);
    h = vh > 100.0 ? 100.0 : (vh < 0.0 ? 0.0 : vh);
  }
  // Last check: values outside these limits mean a faulty reading, not weather.
  return t > -45 && t < 90 && p > 300 && p < 1100;
}

}  // namespace bme280

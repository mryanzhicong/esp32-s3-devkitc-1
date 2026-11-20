#pragma once
#include <stdint.h>
#include <time.h>

// DS3231 on the dedicated I2C1 bus (7-bit address 0x68).
// The chip stores local wall-clock time (CST-8); the public API uses time_t.
namespace Ds3231 {
inline constexpr uint8_t ADDRESS = 0x68;
constexpr uint8_t toBcd(uint8_t value) {
  return static_cast<uint8_t>(((value / 10) << 4) | (value % 10));
}

constexpr bool fromBcd(uint8_t value, uint8_t &out) {
  const uint8_t high = static_cast<uint8_t>(value >> 4);
  const uint8_t low = static_cast<uint8_t>(value & 0x0f);
  if (high > 9 || low > 9) return false;
  out = static_cast<uint8_t>(high * 10 + low);
  return true;
}

constexpr bool leapYear(int year) {
  return (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
}

constexpr uint8_t daysInMonth(int year, int month) {
  return month == 2 ? (leapYear(year) ? 29 : 28)
      : (month == 4 || month == 6 || month == 9 || month == 11) ? 30 : 31;
}

constexpr bool validDateTime(int year, int month, int day, int hour, int minute,
                             int second) {
  return year >= 2000 && year <= 2199 && month >= 1 && month <= 12 &&
         day >= 1 && day <= daysInMonth(year, month) && hour >= 0 && hour <= 23 &&
         minute >= 0 && minute <= 59 && second >= 0 && second <= 59;
}

bool begin();
bool present();
bool stopped();
bool timeValid();
bool read(time_t &utc);
bool restoreSystemClock(time_t &restored);
bool write(time_t utc);
}

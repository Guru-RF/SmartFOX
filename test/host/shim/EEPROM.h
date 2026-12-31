// Host tests only: the last sector of the flash as arduino-pico's EEPROM
// library gives it to the firmware (libraries/EEPROM/src/EEPROM.cpp): begin()
// copies the flash into memory, read() and write() work on that copy, commit()
// erases and programs the sector when something changed, and says "true" even
// when the flash did not take it. shimSector is the flash: it is what is left
// after a power cycle.
#pragma once
#include <Arduino.h>
#include <vector>
struct ShimSector {
  uint8_t b[4096];
  ShimSector() { memset(b, 0xFF, sizeof(b)); }
  int erases = 0;
  bool dead = false; // the flash takes nothing any more
};
inline ShimSector shimSector;
class EEPROMClass {
public:
  void begin(size_t n) {
    _data.assign(shimSector.b, shimSector.b + ((n + 255) & ~(size_t)255));
    _dirty = false;
  }
  uint8_t read(int a) { return a < 0 || (size_t)a >= _data.size() ? 0 : _data[(size_t)a]; }
  void write(int a, uint8_t v) {
    if (a < 0 || (size_t)a >= _data.size() || _data[(size_t)a] == v)
      return;
    _data[(size_t)a] = v;
    _dirty = true;
  }
  bool commit() {
    if (_data.empty())
      return false;
    if (!_dirty)
      return true;
    _dirty = false;
    if (shimSector.dead)
      return true;
    memset(shimSector.b, 0xFF, sizeof(shimSector.b));
    memcpy(shimSector.b, _data.data(), _data.size());
    shimSector.erases++;
    return true;
  }

private:
  std::vector<uint8_t> _data;
  bool _dirty = false;
};
inline EEPROMClass EEPROM;

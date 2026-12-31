// Host tests only: the USB serial number, as arduino-pico's core keeps it
// (cores/rp2040/USB.cpp): the pointer it was given, read whenever a computer
// asks. Without one it is the chip's unique id.
#pragma once
#include <Arduino.h>
struct ShimUSB {
  const char *given = nullptr;
  bool begun = false;
  bool lateSerial = false; // set after the computer had already been told one
  void setSerialNumber(const char *s) {
    given = s;
    if (begun)
      lateSerial = true;
  }
  void begin() { begun = true; } // (the core, after initVariant() and before setup())
  std::string asked() const { return given ? given : rp2040.getChipID(); }
};
inline ShimUSB USB;

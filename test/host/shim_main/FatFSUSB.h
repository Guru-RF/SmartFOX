// Host tests only (test/host/main_tests.cpp): the USB disk as the firmware sets
// it up. A test calls the firmware's own callbacks as the USB stack would.
#pragma once
#include <cstdint>
struct ShimFatFSUSB {
  void (*unplug)(uint32_t) = nullptr;
  void (*plug)(uint32_t) = nullptr;
  bool (*ready)(uint32_t) = nullptr;
  bool begun = false;
  void onUnplug(void (*f)(uint32_t), uint32_t = 0) { unplug = f; }
  void onPlug(void (*f)(uint32_t), uint32_t = 0) { plug = f; }
  void driveReady(bool (*f)(uint32_t), uint32_t = 0) { ready = f; }
  void begin() { begun = true; }
};
inline ShimFatFSUSB FatFSUSB;

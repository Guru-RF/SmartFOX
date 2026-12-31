// Host tests only: the USB state the RF gate asks TinyUSB for.
#pragma once
#include <cstdint>
struct cdc_line_coding_t {
  uint32_t bit_rate;
  uint8_t stop_bits, parity, data_bits;
};
extern bool shimUsbConnected, shimUsbMounted, shimUsbSuspended;
// The RF gate asks this at every look it takes. A test may let time pass there:
// long work of the firmware that never waits (test/host/main_tests.cpp).
inline void (*shimLookHook)() = nullptr;
inline bool tud_connected() {
  if (shimLookHook)
    shimLookHook();
  return shimUsbConnected;
}
inline bool tud_mounted() { return shimUsbMounted; }
inline bool tud_suspended() { return shimUsbSuspended; }

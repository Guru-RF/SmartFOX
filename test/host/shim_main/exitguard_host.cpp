// Host tests only (test/host/main_tests.cpp): the fox's own src/exitguard.cpp,
// between a computer that opens the serial port and the core, which restarts
// the processor into update mode when that is at 1200 baud without DTR.
#include <Arduino.h>
#include <tusb.h>
#define ARDUINO_ARCH_RP2040
#include "../../../src/exitguard.cpp"

static uint32_t bps = 0;
static bool dtrNow = false;
static void coreActs() {
  if (bps == 1200 && !dtrNow)
    reset_usb_boot(0, 0);
}
extern "C" void __real_tud_cdc_line_coding_cb(uint8_t, cdc_line_coding_t const *c) {
  bps = c->bit_rate;
  coreActs();
}
extern "C" void __real_tud_cdc_line_state_cb(uint8_t, bool dtr, bool) {
  dtrNow = dtr;
  coreActs();
}

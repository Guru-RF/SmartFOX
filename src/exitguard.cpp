// Every firmware that can transmit (pico, pico_bench_rf, pico_classic; linked
// with --wrap for the two callbacks below).
//
// The Arduino core restarts the processor into the UF2 boot ROM by itself
// when a computer opens the serial port at 1200 baud and drops DTR (the
// "touch" upload tools use). It does that inside the USB callback, without
// the firmware being asked. With the transmitter on - an RF test, or "arm" and
// "signal" on the serial port - the radio chip would be left transmitting,
// with nothing running that could stop it.
//
// Here the touch is caught before the core sees it. While the exits are
// guarded (rfExitGuarded: always in the manual-RF bench firmware, otherwise
// while the output is on, and from the start of an RF test until its output
// was read back as off) it becomes a request to the main loop, which leaves
// through foxExit(): transmission ended, output off, read back from the chip,
// and only then the boot ROM. Not guarded, so with the output off: the core
// gets the callback and acts as it always did.
//
// A BOOTSEL or reset button that is pressed is outside the firmware: it
// cannot be caught here or anywhere else.
#include "rfgate.h"
#if !SMARTFOX_RF_INHIBIT && defined(ARDUINO_ARCH_RP2040)
#include <tusb.h>

static volatile uint32_t lineBps = 0;
static volatile bool lineDtr = false;

extern "C" void __real_tud_cdc_line_coding_cb(uint8_t itf, cdc_line_coding_t const *coding);
extern "C" void __wrap_tud_cdc_line_coding_cb(uint8_t itf, cdc_line_coding_t const *coding) {
  lineBps = coding->bit_rate;
  if (lineBps == 1200 && !lineDtr && rfExitGuarded()) {
    rfExitRequest(FOX_EXIT_BOOTSEL);
    return; // the core never gets to act on it
  }
  __real_tud_cdc_line_coding_cb(itf, coding);
}

extern "C" void __real_tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts);
extern "C" void __wrap_tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts) {
  lineDtr = dtr;
  if (lineBps == 1200 && !lineDtr && rfExitGuarded()) {
    rfExitRequest(FOX_EXIT_BOOTSEL);
    return;
  }
  __real_tud_cdc_line_state_cb(itf, dtr, rts);
}
#endif

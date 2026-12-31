#include "pots.h"
#include "pwm.h"
#include "rfgate.h"

// A pause that ends with the test or the run it is in (rfgate.h): the slot is
// over, the time of "arm" is up, somebody pressed Stop. False: it ended early.
static bool hold(uint32_t ms) {
  uint32_t start = millis();
  for (;;) {
    foxService();
    if (foxAbort())
      return false;
    uint32_t gone = millis() - start;
    if (gone >= ms)
      return true;
    uint32_t left = ms - gone;
    foxDelay(left > 20 ? 20 : left);
  }
}

// x times: the tone for 'on' ms, then silence for 'off' ms.
static void cadence(const char *name, int x, uint32_t on, uint32_t off) {
  for (int i = 0; i < x && !foxAbort(); i++) {
    Serial.println(name);
    audioTone(425);
    bool go = hold(on);
    audioIdle();
    if (!go || !hold(off))
      return;
  }
}

void ring(int x) { cadence("Ring", x, 1000, 3000); }
void busy(int x) { cadence("Busy", x, 500, 500); }
void congestion(int x) { cadence("Congestion", x, 167, 167); }

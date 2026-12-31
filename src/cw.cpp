#include "cw.h"
#include "leds.h"
#include "morse.h"
#include "pwm.h"
#include "rfgate.h"
#include <math.h>

// The LED shows the key, but not over the error pattern: a fox with a fault, which
// has no output any more, goes on spelling SOS while a command runs (leds.cpp).
void cwLED(bool on) {
  if (ledGetState() != LED_ERROR)
    digitalWrite(11, on ? HIGH : LOW);
}

// The waits of the keyer: foxDelay(), with SOS going on meanwhile.
void cwWait(unsigned long ms) {
  while (ledGetState() == LED_ERROR && ms > 10) {
    foxDelay(10);
    ledTick();
    ms -= 10;
  }
  foxDelay(ms);
}

static int cwVolumePct = 100;
static CwKeying cwMode = CW_KEY_TONE;
static uint32_t keyed = 0;
uint32_t cwKeyed() { return keyed; }
void cwKeyedReset() { keyed = 0; }

void cwSetVolume(int pct) {
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  cwVolumePct = pct;
}

void cwSetKeying(CwKeying mode) { cwMode = mode; }
CwKeying cwKeying() { return cwMode; }

void cw(bool state, int hz) {
  if (cwMode == CW_KEY_OUTPUT) {
    // 80M/HF: carrier itself is keyed — no sidetone on pin 15.
    // rfCarrier() is the gate: with RF held off only the LED keys.
    if (state)
      keyed++;
    rfCarrier(state);
    cwLED(state);
    return;
  }
  // 2M/VHF: sidetone on pin 15 FM-modulates the continuous carrier.
  if (state) {
    float v = cwVolumePct / 100.0f;
    if (v <= 0.0f) {
      audioIdle();
      cwLED(false);
      return;
    }
    float duty = asinf(v) / (float)PI;  // 0..0.5
    int d = (int)(duty * 1024.0f + 0.5f);
    keyed++;
    audioTone(hz, d);
    cwLED(true);
  } else {
    audioIdle();
    cwLED(false);
  }
}

//----------
void di(int hz, int duration) {
  cw(true, hz); // TX di
  cwWait(duration);

  cw(false, hz); // stop TX di
  cwWait(duration);
}
//----------
void dah(int hz, int duration) {
  cw(true, hz); // TX dah
  cwWait(3 * duration);

  cw(false, hz); // stop TX dah
  cwWait(duration);
}
//----------
void char_space(int duration) { // 3x, pause between letters
  cwWait(2 * duration); // 1x from end of character + 2x from the beginning of
                       // new character
}
//----------
void word_space(int duration) { // 7x, pause between words
  cwWait(6 * duration); // 1x from end of the word + 6x from the beginning of
                       // new word
}

//----------
void cw_char_proc(char m, int hz,
                  int duration) { // Processing characters to Morse symbols
  if (m == ' ') { // Pause between words
    word_space(duration);
    return;
  }

  // An RF test writes nothing to the serial port: a write can wait up to a
  // second for a computer that does not read, with the carrier on.
  bool quiet = rfTestQuiet();
  const char *s = morseFor(m);
  if (!s)
    return; // no Morse code for this character: skipped, no gap

  for (; *s; s++) {
    if (*s == '.') {
      if (!quiet)
        Serial.print(".");
      di(hz, duration);
    } else {
      if (!quiet)
        Serial.print("-");
      dah(hz, duration);
    }
  }
  if (!quiet)
    Serial.print(" ");
  char_space(duration);
}

// Morse looper
void cw_string_proc(String str, int hz, int duration) {
  if (!rfTestQuiet()) {
    Serial.println("Starting to transmit CW message: " + str);
    Serial.println("");
  }
  // (Before 2.0.0-rc.20 the counter had eight bits: a text of 256 characters
  // or more, which a config.txt from the drive can hold, never ended.)
  for (unsigned int j = 0; j < str.length(); j++) {
    // Between characters only, so that element timing is never disturbed.
    if (foxAbort()) {
      cw(false, hz);
      break;
    }
    foxService();
    cw_char_proc(str[j], hz, duration);
  }
}

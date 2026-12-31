#pragma once
#include <Arduino.h>

enum CwKeying {
  CW_KEY_TONE,   // 2M: carrier stays on, sidetone keyed on pin 15 for FM mod
  CW_KEY_OUTPUT, // 80M: carrier itself keyed via si5351 output_enable (OOK/CW)
};

void cw(bool state, int hz);
void cw_string_proc(String str, int hz, int duration);
void cwWait(unsigned long ms); // foxDelay() between the elements of a text
void cwSetVolume(int pct);
// Morse elements switched on since cwKeyedReset(): the tone (2 m) or the
// carrier (80 m) was asked for that many times.
uint32_t cwKeyed();
void cwKeyedReset();
void cwSetKeying(CwKeying mode);
CwKeying cwKeying();
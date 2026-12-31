#pragma once
#include <Arduino.h>

void runPayload(const char *payload);
// Tests, and commands typed on the serial port, run whatever the schedule says.
void payloadIgnoreSchedule(bool on);
void payloadWaitMs(unsigned long ms);
#include "radiocw.h"

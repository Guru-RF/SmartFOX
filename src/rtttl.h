#pragma once
#include <Arduino.h>

void playRTTTL(const char *path);
// How long the tune plays: the sum of its notes, read as the player reads them.
bool rtttlPlayMs(const char *path, uint64_t &ms, String &why);

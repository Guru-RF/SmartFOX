#pragma once
#include "api.h"

// The fox as the web API sees it, and the pieces of the main program the
// API and the CLI share.

FoxDevice &foxDevice();

// What the start-up found wrong with config.txt.
ConfigIssues &foxBootIssues();

// A test asked for by the web page or the CLI runs from the main loop.
// rf: an RF test (manual-RF bench firmware only; refused elsewhere).
bool foxTestRequest(const String &kind, uint32_t seconds, const String &text, bool rf, String &err);
bool foxTestKeepAlive(); // false: not taken, there is no RF test to keep alive
void foxTestStop();
bool foxTestPending();
void foxTestRun(); // main loop: runs a pending test, returns when it is over
const String &foxTestKind();

void foxRestartRequest();
#include "rfgate.h"
bool foxExit(FoxExitKind kind); // restart or UF2 update mode; returns only when refused
bool foxRfTestBusy();
void foxTick(); // main loop: a requested restart

// Saved configuration differs from the running one.
void foxMarkSaved();
bool foxRestartNeeded();

// config.txt of the running fox, re-read from the drive and saved back with
// one setting changed ("txenable on" on the CLI).
bool foxSetTxEnable(bool on, String &err);

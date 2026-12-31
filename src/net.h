#pragma once
#include "version.h"
#include <Arduino.h>

// USB network link (CDC-NCM): the fox is a small network adapter on its USB
// cable. It is 10.73.80.1, hands the computer an address next to its own
// with a DHCP server (no gateway, no DNS server, so the computer's internet
// connection is left alone), announces smartfox-2m.local or smartfox-80m.local,
// which leads to that address, and serves the web page. Built only with
// -DSMARTFOX_NET=1 (env:pico).

#ifndef SMARTFOX_NET
#define SMARTFOX_NET 0
#endif

void netBegin();
void netTick();
bool netActive();
// The computer has started the data interface: its NCM driver works.
bool netHostUp();
void netPrintStatus(Print &o);

// Is this address on the cable, 10.73.80.0/28? Only the fox and the computer it
// is plugged into are there. That computer may forward packets of other
// machines, or send from another address of its own: the web server answers
// neither (2.0.0-rc.20).
inline bool netOnCable(const IPAddress &a) {
  return a[0] == SMARTFOX_IP_A && a[1] == SMARTFOX_IP_B && a[2] == SMARTFOX_IP_C && (a[3] & 0xF0) == (SMARTFOX_IP_D & 0xF0);
}

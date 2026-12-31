// Host tests only: see WiFiClient.h in this directory.
#pragma once
#include "WiFiClient.h"

class WiFiServer {
public:
  WiFiServer(IPAddress, int) {}
  void begin() {}
  WiFiClient accept() {
    if (shimNet.waiting.empty())
      return WiFiClient();
    auto c = shimNet.waiting.front();
    shimNet.waiting.pop_front();
    c->accepted = true;
    c->acceptedAt = shimMillis;
    if (shimMillis - c->openedAt > shimNet.longestWaitMs)
      shimNet.longestWaitMs = shimMillis - c->openedAt;
    return WiFiClient(c);
  }
};

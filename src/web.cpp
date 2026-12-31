#include "httpcore.h"
#include "band.h"
#include "web.h"
#include "net.h"

#if SMARTFOX_NET

#include "device.h"
#include "httpconn.h"
#include "version.h"
#include "web_assets.h"
#include <WiFiClient.h>
#include <WiFiServer.h>
#include <lwip/tcp.h>
#if defined(ARDUINO_ARCH_RP2040)
#include <lwip_wrap.h>
#include <include/ClientContext.h>
#endif

// One browser tab uses one connection at a time (the page polls); a second
// tab or a download gets the other slots.
static const int SLOTS = 3;

// How long a write may wait for room in lwIP's memory. That is full when two
// long answers are under way and the computer acknowledges nothing any more:
// it sleeps, or its cable is out. Nothing else runs meanwhile, not even
// lwIP's own timers (net.cpp). In milliseconds, and never below 100: the core
// takes that for seconds (ClientContext::setTimeout()). The 20 that stood
// here up to 2.0.0-rc.19 was 20 s. One write can take twice this time, the
// core starts a second wait when the first ends on the dot.
static const int WRITE_WAIT_MS = 100;
static_assert(WRITE_WAIT_MS >= 100, "the core takes a time-out below 100 for seconds");

// arduino-pico exposes abort() on the client context only. It detaches
// the callbacks and calls tcp_abort() under the core's lwIP lock.
class WebClient : public WiFiClient {
public:
  using WiFiClient::operator=;
  void abort() {
    if (_client)
      _client->abort();
  }
};

struct Slot {
  WebClient c;
  HttpConn *conn = nullptr;
  unsigned long t = 0;
  bool draining = false;
};

static WiFiServer *server = nullptr;
static Slot slots[SLOTS];
static HttpPolicy policy;
static FoxApi *api = nullptr;

static bool olderThan(unsigned long t, unsigned long ms) { return (long)(millis() - t) > (long)ms; }

static void freeSlot(Slot &s, bool stalled = false) {
  if (s.conn) {
    s.conn->closed();
    delete s.conn;
    s.conn = nullptr;
  }
  // stop() leaves unacknowledged bytes in lwIP for retransmission. After
  // an unplug they can fill the heap that DHCP needs for its reply.
  if (stalled)
    s.c.abort();
  else
    s.c.stop(1); // without a number the core waits up to another 300 ms
  s.draining = false;
}

int webClients() {
  int n = 0;
  for (auto &s : slots)
    if (s.conn)
      n++;
  return n;
}

void webBegin() {
  // After band detection (setup order): the name of this fox's band only.
  httpPolicyHosts(policy, bandDetected() == BAND_80M);
  policy.port = 80;
  // Per start, from the ring oscillator: a page of another site cannot
  // guess it, and cannot read it either (no CORS headers are ever sent).
  char tok[20];
  snprintf(tok, sizeof(tok), "%08lx%08lx", (unsigned long)rp2040.hwrand32(), (unsigned long)rp2040.hwrand32());
  policy.token = tok;
  static const WebPage page = {WEB_INDEX_GZ, WEB_INDEX_GZ_LEN, WEB_ETAG, WEB_FAVICON, WEB_FAVICON_LEN, WEB_FAVICON_ETAG};
  api = new FoxApi(foxDevice(), page, policy.token);
  server = new WiFiServer(IPAddress(SMARTFOX_IP_A, SMARTFOX_IP_B, SMARTFOX_IP_C, SMARTFOX_IP_D), 80);
  server->begin();
}

// The next connection that waits, if it comes from the cable (net.h). Any other
// is dropped here: no answer, no slot, nothing of what it asks is read. So is
// one that was reset before the fox got to it: what it asked could still be
// read, but not who did.
static bool acceptFromCable(WebClient &c) {
  for (int looked = 0; looked < 8; looked++) { // (lwIP has five connections at most)
    c = server->accept();
    if (!c)
      return false;
    if (netOnCable(c.remoteIP()))
      return true;
    c.abort();
  }
  return false;
}

void webTick() {
  if (!server)
    return;
  unsigned long now = millis();

  // Every connection that waits, not one per call: during an RF test this
  // runs only a few times a second, and the page's reports ("I am still
  // here") must not queue behind its status requests.
  for (int taken = 0; taken < SLOTS; taken++) {
    // After the first, only into a free slot: nothing in progress is put
    // out for it (the rest waits for the next call).
    if (taken > 0 && webClients() >= SLOTS)
      break;
    WebClient nc;
    if (!acceptFromCable(nc))
      break;
    Slot *slot = nullptr;
    for (auto &s : slots)
      if (!s.conn) {
        slot = &s;
        break;
      }
    if (!slot) { // all busy: the one idle longest goes, never an upload
      for (auto &s : slots)
        if (!s.conn->uploading() && (!slot || s.t < slot->t))
          slot = &s;
      if (slot)
        freeSlot(*slot);
    }
    if (slot) {
      slot->c = nc;
      slot->c.setTimeout(WRITE_WAIT_MS);
      slot->conn = new HttpConn(*api, policy);
      slot->t = now;
      slot->draining = false;
    } else {
      nc.stop();
    }
  }

  static uint8_t buf[1024];
  for (auto &s : slots) {
    if (!s.conn)
      continue;
    if (s.draining) {
      // Everything is handed to TCP: wait for the browser's ACKs, then close.
      if (!s.c.connected() || s.c.availableForWrite() >= (int)TCP_SND_BUF)
        freeSlot(s);
      else if (olderThan(s.t, 3000))
        freeSlot(s, true);
      continue;
    }
    // in
    int budget = 4096;
    int n;
    while (budget > 0 && (n = s.c.available()) > 0) {
      if (n > (int)sizeof(buf))
        n = sizeof(buf);
      int r = s.c.read(buf, n);
      if (r <= 0)
        break;
      s.conn->feed(buf, (size_t)r);
      s.t = now;
      budget -= r;
    }
    // out
    if (s.conn->replying()) {
      for (int guard = 0; guard < 4; guard++) {
        int room = s.c.availableForWrite();
        if (room <= 0)
          break;
        if (room > (int)sizeof(buf))
          room = sizeof(buf);
        size_t m = s.conn->pull(buf, (size_t)room);
        if (m == 0)
          break;
        if (s.c.write(buf, m) != m) {
          // pull() is past the missing bytes. The reply cannot resume.
          freeSlot(s, true);
          break;
        }
        s.t = now;
      }
      if (!s.conn)
        continue;
    }
    if (s.conn->done()) {
      s.draining = true;
      s.t = now;
      continue;
    }
    if (!s.c.connected() && !s.c.available() && !s.conn->replying()) {
      freeSlot(s);
      continue;
    }
    if (olderThan(s.t, 10000))
      freeSlot(s, true);
  }
}

#else

void webBegin() {}
void webTick() {}
int webClients() { return 0; }

#endif

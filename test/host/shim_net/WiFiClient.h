// Host tests only (test/host/net_tests.cpp): the fox's TCP side as
// src/web.cpp uses it through arduino-pico's WiFiServer / WiFiClient, as a
// model on the test's clock. What is modelled, with the fox's own figures:
//
//   - a connection is set up by lwIP by itself (in interrupt context on the
//     fox) and then waits until the sketch calls accept(). At most
//     NET_BACKLOG wait at a time (WiFiServer's MAX_PENDING_CLIENTS_PER_PORT:
//     5); a SYN beyond that is dropped without an answer, and so is one when
//     all NET_PCBS connection blocks are in use (MEMP_NUM_TCP_PCB: 5, which
//     is the limit that is met first: connections being served count). The
//     browser side of the test sends it again, as a computer does: after
//     1 s, then 2 s, then 4 s.
//   - what the fox writes is taken up to the send buffer (TCP_SND_BUF: two
//     segments) and is acknowledged NET_ACK_MS later, if the other side is
//     still there; never if it is gone.
//   - bytes the browser sends are there for the fox NET_LINK_MS later.
//   - everything written and not yet acknowledged, on all connections
//     together and also on those the fox has closed, stands in lwIP's one
//     heap (MEM_SIZE: 8 KB). NET_HEAP is what fitted in it when the core's
//     own lwIP was run on a computer with the fox's memory options and two
//     connections that got no ACK: 2920 bytes of one, 2484 of the other, and
//     none of a third. availableForWrite() does not tell: it looks at the
//     connection's own send buffer (2.0.0-rc.20).
//   - write() is ClientContext's: it waits for room until all is taken, or
//     until nothing was for longer than the time of setTimeout(). It looks
//     again when this connection has an ACK, every 500 ms (lwIP's poll), and
//     after that time. A time below 100 is taken for seconds.
//   - stop() first waits for the ACKs, 300 ms or the time it is given.
//     ClientContext::abort() drops the queued bytes immediately.
//   - a computer that has gone to sleep, or whose cable is out:
//     NetConn::stalled. Nothing comes from it, no ACK either.
//   - a sender that ends its connection with a reset: NetConn::reset. lwIP has
//     let go of the connection block, and nothing tells any more who it was
//     (remoteIP() is 0.0.0.0). What came in before can still be read.
//
// What is not modelled: the USB link itself (NCM frames, their loss), lwIP's
// timers and retransmissions, the pbuf pool, and time spent in interrupt
// handlers. A connection block is taken to be free as soon as both sides
// have closed (lwIP recycles one in TIME_WAIT for a new SYN). Nor is routing:
// here every sender gets through to accept(), whatever its address.
#pragma once
#include <Arduino.h>
#include <algorithm>
#include <deque>
#include <memory>
#include <string>
#include <vector>
#include "lwip/tcp.h"

static const int NET_BACKLOG = 5;
static const int NET_PCBS = 5;
static const unsigned long NET_ACK_MS = 1, NET_LINK_MS = 1;
static const size_t NET_HEAP = 2920 + 2484;

struct NetConn {
  struct Seg { unsigned long at; std::string data; };
  std::deque<Seg> toFox;   // sent by the browser, not yet there
  std::string atFox;       // there for the fox to read
  std::string toBrowser;   // written by the fox, for the browser to read
  std::deque<std::pair<unsigned long, size_t>> unacked; // (written at, bytes)
  bool accepted = false, foxClosed = false, browserClosed = false, stalled = false, aborted = false, reset = false;
  IPAddress from{10, 73, 80, 2}; // the computer on the cable, unless a test says otherwise
  unsigned long openedAt = 0, acceptedAt = 0;
  void abort() {
    unacked.clear();
    aborted = foxClosed = true;
  }
  void settle() {
    if (stalled)
      return;
    while (!toFox.empty() && shimMillis - toFox.front().at >= NET_LINK_MS) {
      atFox += toFox.front().data;
      toFox.pop_front();
    }
    if (!browserClosed)
      while (!unacked.empty() && shimMillis - unacked.front().first >= NET_ACK_MS)
        unacked.pop_front();
  }
  size_t unackedBytes() {
    settle();
    size_t n = 0;
    for (auto &u : unacked)
      n += u.second;
    return n;
  }
};

struct NetModel {
  std::deque<std::shared_ptr<NetConn>> waiting; // set up, not yet accepted by the sketch
  std::vector<std::shared_ptr<NetConn>> all;
  int synDropped = 0, opened = 0, mostWaiting = 0, mostPcbs = 0;
  unsigned long longestWaitMs = 0; // from set up to accept()
  int pcbs() {
    int n = 0;
    for (auto &c : all)
      if (!c->aborted && !c->reset && !(c->foxClosed && c->browserClosed))
        n++;
    return n;
  }
  // (A browser that has closed its side answers with a reset: no longer held.)
  size_t heapFree() {
    size_t used = 0;
    for (auto &c : all)
      if (!c->browserClosed)
        used += c->unackedBytes();
    return used < NET_HEAP ? NET_HEAP - used : 0;
  }
  void tidy() {
    for (size_t i = 0; i < all.size();)
      if (all[i]->foxClosed && all[i]->browserClosed && all[i].use_count() == 1)
        all.erase(all.begin() + (long)i);
      else
        i++;
  }
  // The browser's SYN. nullptr: dropped, nothing comes back.
  std::shared_ptr<NetConn> connect() {
    tidy();
    if ((int)waiting.size() >= NET_BACKLOG || pcbs() >= NET_PCBS) {
      synDropped++;
      return nullptr;
    }
    auto c = std::make_shared<NetConn>();
    c->openedAt = shimMillis;
    waiting.push_back(c);
    all.push_back(c);
    opened++;
    if ((int)waiting.size() > mostWaiting)
      mostWaiting = (int)waiting.size();
    if (pcbs() > mostPcbs)
      mostPcbs = pcbs();
    return c;
  }
  void reset() { *this = NetModel(); }
};
inline NetModel shimNet;

class WiFiClient {
public:
  WiFiClient() {}
  explicit WiFiClient(std::shared_ptr<NetConn> c) : _client(c) {}
  explicit operator bool() { return available() || connected(); } // (as the core has it: false also for one that is gone)
  void setTimeout(unsigned long ms) { _timeout = ms; }
  bool connected() { return _client && !_client->foxClosed && !_client->browserClosed; }
  IPAddress remoteIP() { return _client && !_client->foxClosed && !_client->reset ? _client->from : IPAddress(); }
  int available() {
    if (!_client || _client->foxClosed)
      return 0;
    _client->settle();
    return (int)_client->atFox.size();
  }
  int read(uint8_t *buf, size_t n) {
    if (available() <= 0)
      return 0;
    if (n > _client->atFox.size())
      n = _client->atFox.size();
    memcpy(buf, _client->atFox.data(), n);
    _client->atFox.erase(0, n);
    return (int)n;
  }
  int availableForWrite() {
    if (!_client || _client->foxClosed)
      return 0;
    size_t u = _client->unackedBytes();
    return u >= TCP_SND_BUF ? 0 : (int)(TCP_SND_BUF - u);
  }
  size_t write(const uint8_t *buf, size_t n) {
    if (!_client || _client->foxClosed)
      return 0;
    const unsigned long most = _timeout < 100 ? _timeout * 1000 : _timeout;
    size_t done = 0;
    for (unsigned long since = shimMillis;;) {
      size_t take = std::min(n - done, std::min((size_t)availableForWrite(), shimNet.heapFree()));
      if (take > 0) {
        _client->toBrowser.append((const char *)buf + done, take);
        _client->unacked.push_back({shimMillis, take});
        done += take;
        since = shimMillis;
      }
      if (done == n || shimMillis - since > most || !connected())
        return done;
      const size_t held = _client->unackedBytes();
      for (unsigned long t0 = shimMillis; shimMillis - t0 < std::min(most, 500UL) && connected() && _client->unackedBytes() == held;)
        delay(1);
    }
  }
  void stop(unsigned int maxWaitMs = 0) {
    if (_client && !_client->foxClosed) {
      size_t last = _client->unackedBytes();
      for (unsigned long since = shimMillis; last > 0 && connected() && shimMillis - since <= (maxWaitMs ? maxWaitMs : 300);) {
        delay(1);
        size_t now = _client->unackedBytes();
        if (now != last)
          since = shimMillis;
        last = now;
      }
      _client->foxClosed = true;
    }
    _client.reset();
  }

protected:
  std::shared_ptr<NetConn> _client;

private:
  unsigned long _timeout = 5000; // (WiFiClient's own)
};

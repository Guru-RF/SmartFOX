// The fox's address server (src/dhcps.c, compiled as it is) against messages
// a computer sends, and against messages no computer should send
// (2.0.0-rc.20). It answers a request wherever its options stand and whatever
// padding is between them, and it never looks beyond the bytes it was given:
// not behind its buffer (the address sanitizer watches that), and not at what
// an earlier message left in it.
#include "dhcps.h"
#include "lwip/udp.h"
#include "pico/time.h"
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

typedef std::vector<uint8_t> Bytes;
uint32_t shimBootMs = 60000;

// ----------------------------------------------------------- lwIP, stubbed
struct udp_pcb {
  udp_recv_fn fn = nullptr;
  void *arg = nullptr;
  uint16_t port = 0;
};
static udp_pcb *server = nullptr;
static std::vector<Bytes> sent;
static ip_addr_t sentTo;
static uint16_t sentPort = 0;
static int buffers = 0; // allocated and not freed yet
extern "C" {
struct pbuf *pbuf_alloc(pbuf_layer, u16_t len, pbuf_type) {
  buffers++;
  return new pbuf{nullptr, malloc(len), len, len};
}
uint8_t pbuf_free(struct pbuf *p) {
  while (p) {
    struct pbuf *n = p->next;
    free(p->payload);
    delete p;
    buffers--;
    p = n;
  }
  return 1;
}
u16_t pbuf_copy_partial(const struct pbuf *p, void *to, u16_t len, u16_t offset) {
  u16_t done = 0;
  for (; p && done < len; p = p->next) {
    if (offset >= p->len) {
      offset = (u16_t)(offset - p->len);
      continue;
    }
    u16_t n = (u16_t)std::min<int>(p->len - offset, len - done);
    memcpy((uint8_t *)to + done, (const uint8_t *)p->payload + offset, n);
    done = (u16_t)(done + n);
    offset = 0;
  }
  return done;
}
struct udp_pcb *udp_new(void) { return server = new udp_pcb; }
void udp_remove(struct udp_pcb *pcb) {
  delete pcb;
  server = nullptr;
}
void udp_recv(struct udp_pcb *pcb, udp_recv_fn fn, void *arg) {
  pcb->fn = fn;
  pcb->arg = arg;
}
err_t udp_bind(struct udp_pcb *pcb, const ip_addr_t *, u16_t port) {
  pcb->port = port;
  return ERR_OK;
}
void udp_bind_netif(struct udp_pcb *, const struct netif *) {}
err_t udp_sendto(struct udp_pcb *, struct pbuf *p, const ip_addr_t *to, u16_t port) {
  Bytes b(p->tot_len);
  pbuf_copy_partial(p, b.data(), p->tot_len, 0);
  sent.push_back(b);
  sentTo = *to;
  sentPort = port;
  return ERR_OK;
}
static int leases = 0;
static Bytes leased;
void fox_dhcps_leased(struct netif *, const uint8_t ip[4]) {
  leases++;
  leased.assign(ip, ip + 4);
}
}

static int checks = 0, failures = 0;
#define CHECK(c)                                                                                                     \
  do {                                                                                                               \
    checks++;                                                                                                        \
    if (!(c)) {                                                                                                      \
      failures++;                                                                                                    \
      if (failures < 30)                                                                                             \
        std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  " << #c << "\n";                                   \
    }                                                                                                                \
  } while (0)

// ------------------------------------------------------------ a computer
enum { DISCOVER = 1, OFFER = 2, REQUEST = 3, DECLINE = 4, ACK = 5, RELEASE = 7, INFORM = 8 };
static const size_t FIXED = 236; // up to the magic cookie
static Bytes cat(std::initializer_list<Bytes> parts) {
  Bytes b;
  for (auto &p : parts)
    b.insert(b.end(), p.begin(), p.end());
  return b;
}
static Bytes message(uint8_t computer, const Bytes &options, const Bytes &ciaddr = {0, 0, 0, 0}) {
  Bytes b(FIXED, 0);
  b[0] = 1; // a request
  b[1] = 1;
  b[2] = 6;
  b[4] = 0xDE, b[5] = 0xAD, b[6] = computer, b[7] = 1;
  std::copy(ciaddr.begin(), ciaddr.end(), b.begin() + 12);
  const uint8_t mac[6] = {0x02, 0x11, 0x22, 0x33, 0x44, computer};
  std::copy(mac, mac + 6, b.begin() + 28);
  b.insert(b.end(), {0x63, 0x82, 0x53, 0x63});
  b.insert(b.end(), options.begin(), options.end());
  return b;
}
static Bytes ofType(uint8_t t) { return {53, 1, t}; }
static Bytes wants(uint8_t last) { return {50, 4, 10, 73, 80, last}; }
static Bytes named(const std::string &s) {
  Bytes b = {12, (uint8_t)s.size()};
  b.insert(b.end(), s.begin(), s.end());
  return b;
}
static const Bytes PAD = {0}, END = {255}, LIST = {55, 6, 1, 3, 6, 15, 31, 33}, CLIENT = {61, 7, 1, 2, 0x11, 0x22, 0x33, 0x44, 1};

struct Answer {
  bool any = false;
  uint8_t type = 0;
  Bytes ip;
  std::vector<std::pair<uint8_t, Bytes>> options;
  const Bytes *option(uint8_t code) const {
    for (auto &o : options)
      if (o.first == code)
        return &o.second;
    return nullptr;
  }
};
// Hands the server a message, in one buffer or in several, each exactly as
// large as what is in it.
static Answer send(const Bytes &m, size_t piece = 0) {
  sent.clear();
  struct pbuf *first = nullptr, **at = &first;
  if (!piece)
    piece = m.size() ? m.size() : 1;
  size_t done = 0;
  do {
    size_t n = std::min(piece, m.size() - done);
    struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)n, PBUF_RAM);
    if (n)
      memcpy(p->payload, m.data() + done, n);
    p->tot_len = (u16_t)(m.size() - done);
    *at = p;
    at = &p->next;
    done += n;
  } while (done < m.size());
  ip_addr_t from;
  IP_ADDR4(&from, 0, 0, 0, 0);
  server->fn(server->arg, server, first, &from, 68);
  CHECK(buffers == 0); // everything given back, answered or not
  CHECK(sent.size() <= 1);
  Answer a;
  if (sent.empty())
    return a;
  const Bytes &r = sent[0];
  a.any = true;
  CHECK(sentTo.addr == 0xffffffff && sentPort == 68);
  CHECK(r.size() > FIXED + 4 && !memcmp(&r[FIXED], "\x63\x82\x53\x63", 4) && !memcmp(&r[4], &m[4], 4) && !memcmp(&r[28], &m[28], 6));
  a.ip.assign(r.begin() + 16, r.begin() + 20);
  size_t i = FIXED + 4;
  while (i < r.size() && r[i] != 255) {
    CHECK(i + 1 < r.size() && i + 2 + r[i + 1] <= r.size());
    a.options.push_back({r[i], Bytes(r.begin() + (long)i + 2, r.begin() + (long)i + 2 + r[i + 1])});
    i += 2u + r[i + 1];
  }
  CHECK(i == r.size() - 1); // END, and nothing behind it
  if (a.option(53) && a.option(53)->size() == 1)
    a.type = (*a.option(53))[0];
  return a;
}
static Bytes addr(uint8_t last) { return {10, 73, 80, last}; }
static fox_dhcps_t d;
static struct netif link0 = {0};
static void start() {
  if (server)
    fox_dhcps_deinit(&d);
  ip_addr_t ip, nm;
  IP_ADDR4(&ip, 10, 73, 80, 1);
  IP_ADDR4(&nm, 255, 255, 255, 240);
  fox_dhcps_init(&d, &ip, &nm, &link0);
  leases = 0;
  leased.clear();
  CHECK(server && server->port == 67);
}

// The same reading of the options, written a second time: what a message of
// this form is to be answered with.
static const uint8_t *look(const Bytes &o, uint8_t code, size_t want) {
  for (size_t i = 0; i < o.size() && o[i] != 255;) {
    if (o[i] == 0) {
      i++;
      continue;
    }
    if (i + 1 >= o.size() || i + 2 + o[i + 1] > o.size())
      return nullptr;
    if (o[i] == code)
      return o[i + 1] == want ? &o[i + 2] : nullptr;
    i += 2u + o[i + 1];
  }
  return nullptr;
}

int main() {
  // A computer gets its address: asked, offered, requested, given.
  start();
  Answer a = send(message(1, cat({ofType(DISCOVER), LIST, END})));
  CHECK(a.any && a.type == OFFER && a.ip == addr(2) && leases == 0);
  a = send(message(1, cat({ofType(REQUEST), wants(2), LIST, END})));
  CHECK(a.any && a.type == ACK && a.ip == addr(2) && leases == 1 && leased == addr(2));
  // the fox's address, the network, how long; no router and no name server,
  // so the computer keeps its own way to the internet
  CHECK(a.option(54) && *a.option(54) == addr(1) && a.option(1) && *a.option(1) == Bytes({255, 255, 255, 240}) && a.option(51) && *a.option(51) == Bytes({0, 1, 0x51, 0x80}));
  CHECK(!a.option(3) && !a.option(6) && a.options.size() == 4);
  // the same computer again: the same address; another one: the next
  CHECK(send(message(1, cat({ofType(DISCOVER), END}))).ip == addr(2));
  a = send(message(2, cat({ofType(DISCOVER), END})));
  CHECK(a.type == OFFER && a.ip == addr(3));

  // The options in any order, with padding in front, in between and behind.
  // (RFC 2131 and 2132 leave both to the computer.)
  const std::vector<Bytes> asks = {cat({ofType(REQUEST), wants(2), END}),
                                   cat({wants(2), ofType(REQUEST), END}),
                                   cat({PAD, ofType(REQUEST), wants(2), END}),
                                   cat({ofType(REQUEST), PAD, wants(2), END}),
                                   cat({PAD, PAD, PAD, ofType(REQUEST), PAD, PAD, wants(2), PAD, END}),
                                   cat({CLIENT, named("bench"), LIST, wants(2), PAD, ofType(REQUEST), END, PAD, PAD}),
                                   cat({named(std::string(200, 'x')), ofType(REQUEST), wants(2), END}),
                                   cat({named(""), ofType(REQUEST), wants(2), END}),
                                   cat({ofType(REQUEST), wants(2)})}; // no END: the message ends there
  for (const Bytes &o : asks)
    for (size_t piece : {(size_t)0, (size_t)1, (size_t)7, (size_t)128, (size_t)241}) {
      start();
      a = send(message(1, o), piece);
      CHECK(a.any && a.type == ACK && a.ip == addr(2) && leases == 1);
    }
  for (const Bytes &o : {cat({LIST, CLIENT, PAD, ofType(DISCOVER), END}), cat({PAD, ofType(DISCOVER), END}), cat({named("a"), PAD, PAD, ofType(DISCOVER)})}) {
    start();
    a = send(message(1, o));
    CHECK(a.any && a.type == OFFER && a.ip == addr(2));
  }
  // Renewing: no option 50, the address is in the message itself.
  start();
  a = send(message(1, cat({PAD, ofType(REQUEST), END}), addr(5)));
  CHECK(a.type == ACK && a.ip == addr(5));

  // What it does not answer.
  start();
  CHECK(!send(message(1, cat({LIST, CLIENT, END}))).any);                                     // no message type
  CHECK(!send(message(1, cat({{53, 2, 1, 1}, END}))).any);                                    // ... of another size
  CHECK(!send(message(1, cat({{53, 0}, END}))).any);
  CHECK(!send(message(1, cat({END, ofType(DISCOVER)}))).any);                                 // behind the end
  CHECK(!send(message(1, cat({named("abc"), {53, 1, 9}, END}))).any);                         // unknown type
  for (uint8_t t : {OFFER, DECLINE, ACK, RELEASE, INFORM})
    CHECK(!send(message(1, cat({ofType(t), wants(2), END}))).any);
  for (size_t i = 0; i < 4; i++) { // no options at all: the four bytes that say so are others
    Bytes m = message(1, cat({ofType(DISCOVER), LIST, END}));
    m[FIXED + i] ^= 1;
    CHECK(!send(m).any);
  }
  CHECK(!send(message(1, cat({ofType(REQUEST), {50, 4, 192, 168, 1, 2}, END}))).any);         // another network
  CHECK(!send(message(1, cat({ofType(REQUEST), wants(1), END}))).any);                        // the fox's own
  CHECK(!send(message(1, cat({ofType(REQUEST), wants(10), END}))).any);                       // outside its eight
  CHECK(!send(message(1, cat({ofType(REQUEST), {50, 3, 10, 73, 80}, {2}, END}))).any);        // half an address
  CHECK(!send(Bytes()).any && !send(Bytes(100, 0)).any && !send(Bytes(242, 1)).any && leases == 0);

  // An option that claims more than the message has. The server's buffer still
  // holds the message before it, a complete request for .3 with the same
  // layout: none of that counts.
  const Bytes whole = message(3, cat({named("before"), wants(3), ofType(REQUEST), END}));
  for (size_t n = 0; n < whole.size(); n++) {
    start();
    CHECK(send(whole).type == ACK && leases == 1);
    start(); // every address free again, the buffer as it was
    a = send(Bytes(whole.begin(), whole.begin() + (long)n));
    if (n == whole.size() - 1) // all there but END: that is a whole request
      CHECK(a.type == ACK && a.ip == addr(3) && leases == 1);
    else
      CHECK(!a.any && leases == 0);
  }

  // The longest message it reads: 308 bytes of options. At the very end a code
  // without its length, a length without its value, a value one byte short.
  for (size_t extra : {(size_t)0, (size_t)1, (size_t)40}) // (longer ones are cut off there)
    for (const Bytes &tail : {Bytes{50}, Bytes{50, 4}, Bytes{50, 4, 10}, Bytes{50, 4, 10, 73, 80}, Bytes{53}, Bytes{12, 255}, Bytes{0}, Bytes{255}}) {
      Bytes o = ofType(DISCOVER);
      while (o.size() + tail.size() < 308) {
        size_t room = 308 - o.size() - tail.size();
        if (room < 2)
          o.push_back(0);
        else {
          size_t n = std::min<size_t>(room - 2, 60);
          o.push_back(43);
          o.push_back((uint8_t)n);
          o.insert(o.end(), n, 7);
        }
      }
      o.insert(o.end(), tail.begin(), tail.end());
      o.insert(o.end(), extra, 50);
      start();
      a = send(message(1, o));
      CHECK(a.type == OFFER && a.ip == addr(2));
      o[2] = REQUEST; // now it does look for option 50, up to the last byte
      a = send(message(1, o));
      CHECK(!a.any && leases == 0);
    }

  // Eight computers, eight addresses. A ninth gets none and takes none.
  start();
  for (uint8_t c = 1; c <= 8; c++) {
    CHECK(send(message(c, cat({ofType(DISCOVER), END}))).ip == addr((uint8_t)(c + 1)));
    CHECK(send(message(c, cat({ofType(REQUEST), wants((uint8_t)(c + 1)), END}))).type == ACK);
  }
  CHECK(!send(message(9, cat({ofType(DISCOVER), END}))).any);
  CHECK(!send(message(9, cat({ofType(REQUEST), wants(4), END}))).any && leases == 8);

  // Any bytes at all: answered exactly when a second reading of the options
  // finds a request in them.
  uint32_t r = 20260731;
  auto rnd = [&](uint32_t n) {
    r = r * 1664525u + 1013904223u;
    return (r >> 8) % n;
  };
  int answered = 0, silent = 0;
  for (int round = 0; round < 40000; round++) {
    if (round % 4 == 0)
      start();
    Bytes o;
    while (rnd(12)) {
      switch (rnd(9)) {
      case 0: o.push_back(0); break;
      case 1: o = cat({o, ofType((uint8_t)(1 + rnd(4)))}); break;
      case 2: o = cat({o, wants((uint8_t)rnd(12))}); break;
      case 3: o = cat({o, named(std::string(rnd(30), 'n'))}); break;
      case 4: o = cat({o, LIST}); break;
      case 5: o = cat({o, ofType(REQUEST), wants((uint8_t)(2 + rnd(8)))}); break;
      case 6: o = cat({o, {(uint8_t)rnd(256), (uint8_t)rnd(256)}}); break;
      case 7: o = cat({o, {(uint8_t)(rnd(2) ? 50 : 53), (uint8_t)rnd(7), 10, 73, 80, 3}}); break;
      default: o.push_back((uint8_t)rnd(256));
      }
    }
    if (rnd(3) == 0 && !o.empty())
      o.resize(rnd((uint32_t)o.size() + 1));
    Bytes m = message((uint8_t)(1 + rnd(3)), o, addr((uint8_t)rnd(12)));
    Bytes seen = o;
    if (seen.size() > 308)
      seen.resize(308);
    const uint8_t *type = m.size() >= 243 ? look(seen, 53, 1) : nullptr;
    const uint8_t *req = type && *type == REQUEST ? look(seen, 50, 4) : nullptr;
    if (type && *type == REQUEST && !req)
      req = &m[12];
    int had = leases;
    a = send(m, rnd(4) ? 0 : 1 + rnd(300));
    if (type && *type == DISCOVER)
      CHECK(a.type == OFFER);
    else if (req && req[0] == 10 && req[1] == 73 && req[2] == 80 && req[3] >= 2 && req[3] < 10)
      CHECK(a.any ? a.type == ACK && a.ip == addr(req[3]) && leases == had + 1 : leases == had); // (silent: another computer has it)
    else
      CHECK(!a.any && leases == had);
    a.any ? answered++ : silent++;
  }
  CHECK(answered > 5000 && silent > 5000);
  fox_dhcps_deinit(&d);
  std::cout << "address server: " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

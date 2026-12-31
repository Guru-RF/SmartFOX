// An RF test from the web page as the production firmware runs it, with the
// requests pumped the way the fox pumps them (2.0.0-rc.17):
//
//   the fox's own   src/web.cpp      (connections, slots, accept, draining)
//                   src/httpconn.cpp, src/httpcore.cpp, src/api.cpp
//                   src/device.cpp   (the request, the checks before any RF,
//                                     the run, the status)
//                   src/rfgate.cpp, src/rfpolicy.cpp, src/rfprogram.cpp
//                   src/radiocw.cpp, src/cw.cpp (the player and the keyer)
//                   src/pwm.cpp, src/mod.cpp + lib/micromod, src/rtttl.cpp,
//                   src/audiofile.cpp (the audio players)
//
// run in the order of the fox's main loop (src/main.cpp), with the web page
// served from inside the senders through the same hook (foxServiceHook), on
// simulated time. Under them:
//
//   shim_net/      the TCP side as web.cpp sees it, with the fox's limits
//                  (5 connection blocks, 2-segment send buffer, one small
//                  memory for all of it) and the core's own waits; see there
//                  for what it models and what it does not
//   shim_audio/    the drive in memory and the audio sink that keeps every
//                  sample that left the pin
//   this file      a browser: one connection per request, a SYN that gets no
//                  answer sent again after 1, 2, 4 s; the page's own logic
//                  for its test (a status every 2 s, one at a time, given up
//                  after 4 s; a report every second from the worker, given
//                  up after 2.5 s; the page's own timer behind it)
//
// What this shows: whether the fox, serving the page only from inside its
// senders, takes the page's reports often enough through every step and
// every change of step, and what its counters say when it does not.
// What it is not: a fox. No USB, no interrupt timing, no memory limit, no
// real browser; none of the times here is a measurement.
#include "audiodur.h"
#include "band.h"
#include "config.h"
#include "cw.h"
#include "demo_audio.h"
#include "device.h"
#include "ident.h"
#include "leds.h"
#include "loopmod.h"
#include "mod.h"
#include "net.h"
#include "payload.h"
#include "pwm.h"
#include "radiocw.h"
#include "rfgate.h"
#include "scheduler.h"
#include "sensors.h"
#include "si5351.h"
#include "storage.h"
#include "web.h"
#include <EEPROM.h>
#include <FatFS.h>
#include <WiFiClient.h>
#include <cmath>
#include <fstream>
#include <functional>
#include <iostream>
#include <sstream>
extern "C" {
#include "micromod.h"
}

unsigned long shimMillis = 0;
ShimSerial Serial;
bool shimUsbConnected = false, shimUsbMounted = false, shimUsbSuspended = false;
Si5351 si5351;
Config config;

// ---- what the fox's device glue needs of the rest of the firmware
static LEDState led = LED_IDLE;
void ledSetState(LEDState s) { led = s; }
LEDState ledGetState() { return led; }
void ledTick() {}
void schedulerNoteIDSent() {}
long long schedulerWallEpoch() { return -1; }
bool schedulerShouldTx() { return true; }
void schedulerSetWallEpoch(long long) {}
void runPayload(const char *) {}
void payloadIgnoreSchedule(bool) {}
float readBattery() { return 4.0f; }
float readTemp() { return 21.0f; }
BandMode bandDetected() { return BAND_2M; }
bool bandForced() { return false; }
bool bandStrapLow() { return false; }
// The drive: memory (shim_audio/FatFS.h). Writes are counted: an RF test
// writes nothing.
static int driveWrites = 0;
StorageOwner storageOwner() { return STORAGE_FOX; }
bool storageMine() { return true; }
bool storageUploading() { return false; }
bool storageList(std::vector<StorageFile> &out) {
  for (auto &f : shimFiles) {
    StorageFile s;
    s.name = f.first.substr(1).c_str();
    s.size = (uint32_t)f.second.size();
    out.push_back(s);
  }
  return true;
}
bool storageInfo(uint32_t &total, uint32_t &used) {
  total = 1500000;
  used = 0;
  for (auto &f : shimFiles)
    used += (uint32_t)f.second.size();
  return true;
}
bool storageReadConfig(String &) { return false; }
bool storageSaveConfig(const String &, const String &, String &) { driveWrites++; return false; }
bool storageSaveRefused(const String &, const String &, String &) { driveWrites++; return false; }
bool storageHandToComputer(String &) { driveWrites++; return false; }
bool storageUploadBegin(const String &, uint32_t, String &) { driveWrites++; return false; }
bool storageUploadWrite(const uint8_t *, size_t) { driveWrites++; return false; }
bool storageUploadCheck(String &) { return true; }
bool storageUploadCommit(String &) { driveWrites++; return false; }
void storageUploadAbort() {}
bool storageRemove(const String &name) {
  driveWrites++;
  return shimFiles.erase(std::string("/") + name.c_str()) > 0;
}
bool storagePresetIds(std::vector<String> &) { return true; }
bool storagePresetRead(const String &, String &) { return false; }
bool storagePresetWrite(const String &, const String &, String &) { driveWrites++; return false; }
bool storagePresetRemove(const String &) { driveWrites++; return false; }
bool storagePutIfAbsent(const String &, const uint8_t *, size_t, bool &, String &) { driveWrites++; return false; }

static int failures = 0, checks = 0;
#define CHECK(c)                                                                                  \
  do {                                                                                            \
    checks++;                                                                                     \
    if (!(c)) {                                                                                   \
      failures++;                                                                                 \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  " << #c << "\n";                 \
    }                                                                                             \
  } while (0)

// ------------------------------------------------------------ the browser
struct Xfer {
  std::string head, body, got;
  std::shared_ptr<NetConn> c;
  unsigned long start = 0, nextSyn = 0, giveUp = 0; // giveUp 0: never
  int synTry = 0;
  bool over = false, hold = false; // hold: a connection opened and left idle
  bool resets = false;             // the sender resets the connection when its request is there
  IPAddress from{10, 73, 80, 2};   // the sender's address
  std::function<void(int, const std::string &)> then;
};

struct Browser {
  std::vector<std::shared_ptr<Xfer>> xs;
  int synResent = 0;
  static std::string request(const char *method, const std::string &path, const std::string &token, const std::string &body) {
    std::string h = std::string(method) + " " + path + " HTTP/1.1\r\nHost: 10.73.80.1\r\n";
    if (strcmp(method, "GET") != 0) {
      h += "Origin: http://10.73.80.1\r\nSec-Fetch-Site: same-origin\r\nContent-Type: text/plain\r\nContent-Length: " + std::to_string(body.size()) + "\r\n";
      if (!token.empty())
        h += "X-Fox-Token: " + token + "\r\n";
    }
    return h + "\r\n";
  }
  std::shared_ptr<Xfer> send(const char *method, const std::string &path, const std::string &token, const std::string &body,
                             unsigned long giveUpMs, std::function<void(int, const std::string &)> then) {
    auto x = std::make_shared<Xfer>();
    x->head = request(method, path, token, body);
    x->body = body;
    x->start = x->nextSyn = shimMillis;
    x->giveUp = giveUpMs;
    x->then = then;
    xs.push_back(x);
    return x;
  }
  // A connection the browser opens in advance and sends nothing on.
  std::shared_ptr<Xfer> idle() {
    auto x = std::make_shared<Xfer>();
    x->hold = true;
    x->start = x->nextSyn = shimMillis;
    xs.push_back(x);
    return x;
  }
  void abort(std::shared_ptr<Xfer> x) {
    if (x->over)
      return;
    x->over = true;
    if (x->c)
      x->c->browserClosed = true;
  }
  void step() {
    for (size_t i = 0; i < xs.size(); i++) {
      auto x = xs[i];
      if (x->over || (x->c && x->c->stalled))
        continue;
      if (x->giveUp && shimMillis - x->start >= x->giveUp) {
        abort(x);
        if (x->then)
          x->then(0, "");
        continue;
      }
      if (!x->c) {
        if ((long)(shimMillis - x->nextSyn) < 0)
          continue;
        x->c = shimNet.connect();
        if (!x->c) { // no answer: again after 1, 2, 4 ... s
          x->nextSyn = shimMillis + (1000UL << (x->synTry > 5 ? 5 : x->synTry));
          x->synTry++;
          synResent++;
          continue;
        }
        x->c->from = x->from;
        if (!x->hold) {
          x->c->toFox.push_back({shimMillis, x->head});
          if (!x->body.empty()) // headers and body: two segments, as browsers send a POST
            x->c->toFox.push_back({shimMillis + 1, x->body});
        }
        continue;
      }
      if (x->resets && x->c->toFox.empty()) {
        x->c->reset = true;
        abort(x);
        continue;
      }
      if (x->resets)
        x->c->settle();
      if (x->hold) {
        if (x->c->foxClosed)
          abort(x);
        continue;
      }
      x->got += x->c->toBrowser;
      x->c->toBrowser.clear();
      size_t he = x->got.find("\r\n\r\n");
      bool whole = false;
      if (he != std::string::npos) {
        size_t cl = x->got.find("Content-Length: ");
        size_t want = cl != std::string::npos && cl < he ? (size_t)atol(x->got.c_str() + cl + 16) : 0;
        whole = x->got.size() >= he + 4 + want;
      }
      if (whole || x->c->foxClosed) {
        int status = x->got.size() > 12 ? atoi(x->got.c_str() + 9) : 0;
        std::string body = he == std::string::npos ? "" : x->got.substr(he + 4);
        x->over = true;
        x->c->browserClosed = true;
        if (!whole && getenv("NETDBG"))
          std::cerr << "  [closed by the fox] " << x->head.substr(0, 40) << " after " << (shimMillis - x->start) << " ms, accepted " << x->c->accepted << " left " << x->c->atFox.size() << "/" << x->c->toFox.size() << " got " << x->got.size() << ": " << x->got.substr(0, 200) << "\n";
        if (x->then)
          x->then(whole ? status : 0, body);
      }
    }
    for (size_t i = 0; i < xs.size();)
      if (xs[i]->over && xs[i].use_count() == 1)
        xs.erase(xs.begin() + (long)i);
      else
        i++;
  }
};
static Browser browser;

static long numberIn(const std::string &json, const char *key) {
  size_t at = json.find(std::string("\"") + key + "\":");
  return at == std::string::npos ? -1 : atol(json.c_str() + at + strlen(key) + 3);
}
static std::string textIn(const std::string &json, const char *key) {
  size_t at = json.find(std::string("\"") + key + "\":\"");
  if (at == std::string::npos)
    return "";
  at += strlen(key) + 4;
  return json.substr(at, json.find('"', at) - at);
}

// The page of 2.0.0-rc.17 (web/app.js), as far as its own RF test goes. Since
// rc.20 its reports carry the key from the "accepted" answer to its request.
struct Page {
  bool open = true;
  bool statusPolls = true;
  enum Worker { WORKS, UNREACHABLE, REFUSED } worker = WORKS; // what its worker's requests meet
  bool mainReports = true; // false: the page of rc.16 (its own timer never took over)
  std::string token, key, lastState;
  long seq = 0;
  bool mine = false, pollBusy = false, workerOn = false;
  long run = 0;
  unsigned long nextPoll = 0, nextBeat = 0, nextMain = 0, hbLast = 0;
  int started = 0, startStatus = -1, keeps200 = 0, keepsOther = 0;
  std::string startBody;
  std::vector<std::shared_ptr<Xfer>> mineXs;

  void poll() {
    if (!open || pollBusy)
      return;
    pollBusy = true;
    mineXs.push_back(browser.send("GET", "/api/state", "", "", 4000, [this](int st, const std::string &b) {
      pollBusy = false;
      if (st != 200)
        return;
      lastState = b;
      token = textIn(b, "token");
      seq = numberIn(b, "rfSeq");
    }));
  }
  void report(bool fromWorker) {
    long r = run;
    if (fromWorker && worker == UNREACHABLE) { // the request never leaves the browser
      keepsOther++;
      if (mainReports)
        report(false);
      return;
    }
    std::string tok = (fromWorker && worker == REFUSED) ? "not-the-token" : token;
    mineXs.push_back(browser.send("POST", "/api/test/keep", tok, "run=" + std::to_string(r) + "&key=" + key, 2500, [this, fromWorker, r](int st, const std::string &) {
      if (!mine || run != r)
        return;
      if (st == 200) {
        keeps200++;
        if (fromWorker)
          hbLast = shimMillis;
        return;
      }
      keepsOther++;
      if (fromWorker) {
        if (st && mainReports)
          workerOn = false; // refused: not used any more
        if (mainReports)
          report(false);
      } else if (st == 409 || st == 403) {
        mine = false;
      }
    }));
  }
  void start(const std::string &what) {
    long s = seq;
    started++;
    mineXs.push_back(browser.send("POST", "/api/test", token, what + "&rf=1&ack=antenna-v1&seq=" + std::to_string(s), 0, [this, s](int st, const std::string &b) {
      startStatus = st;
      startBody = b;
      if (st == 200) {
        mine = true;
        run = s;
        key = textIn(b, "key");
        workerOn = true;
        hbLast = shimMillis;
        nextBeat = shimMillis; // the worker reports at once
        nextMain = shimMillis + 1000;
      }
      poll();
    }));
  }
  void stop() { mineXs.push_back(browser.send("POST", "/api/test/stop", token, "", 4000, [](int, const std::string &) {})); }
  void close() {
    open = false;
    mine = false;
    for (auto &x : mineXs)
      browser.abort(x);
    mineXs.clear();
  }
  void step() {
    if (!open)
      return;
    if (statusPolls && (long)(shimMillis - nextPoll) >= 0) {
      nextPoll = shimMillis + 2000;
      poll();
    }
    if (mine && workerOn && (long)(shimMillis - nextBeat) >= 0) {
      nextBeat = shimMillis + 1000;
      report(true);
    }
    if (mine && mainReports && (long)(shimMillis - nextMain) >= 0) {
      nextMain = shimMillis + 1000;
      if (!workerOn || shimMillis - hbLast > 1800)
        report(false);
    }
    for (size_t i = 0; i < mineXs.size();)
      if (mineXs[i]->over)
        mineXs.erase(mineXs.begin() + (long)i);
      else
        i++;
  }
};

// ---------------------------------------------------------------- the fox
static std::vector<Page *> pages;
static std::function<void()> also; // a scenario's own events
static unsigned long rfMs = 0, lastHook = 0, carrierOffAt = 0, testFrom = 0, testTo = 0;
static bool testSeen = false;
static bool inHook = false;
static void hook() {
  unsigned long d = shimMillis - lastHook;
  lastHook = shimMillis;
  if (si5351.radiating())
    rfMs += d;
  else if (carrierOffAt == 0)
    carrierOffAt = shimMillis;
  if (si5351.radiating())
    carrierOffAt = 0;
  if (rfPolicy().rfTest() && !testSeen) {
    testSeen = true;
    testFrom = shimMillis;
  } else if (!rfPolicy().rfTest() && testSeen && testTo == 0) {
    testTo = shimMillis;
  }
  if (inHook)
    return;
  inHook = true;
  for (auto p : pages)
    p->step();
  browser.step();
  if (also)
    also();
  inHook = false;
}
static void tick() { delay(1); }

// How long the web server held everything else up: the longest turn of it, and
// all turns of more than 5 ms together.
static unsigned long turnFrom = 0, longestTurn = 0, heldMs = 0;
void netTick() { // (src/net.cpp also runs lwIP's timers: not modelled)
  unsigned long t0 = turnFrom = shimMillis;
  webTick();
  unsigned long d = shimMillis - t0;
  if (d > longestTurn)
    longestTurn = d;
  if (d > 5)
    heldMs += d;
}

// One turn of the fox's main loop (src/main.cpp), as far as a fox held by a
// computer goes.
static void loopOnce() {
  ledTick();
  netTick();
  foxTick();
  rfGateTick();
  if (foxTestPending()) {
    foxTestRun();
    return;
  }
  delay(2);
}
static void runFor(unsigned long ms) {
  unsigned long t0 = shimMillis;
  while (shimMillis - t0 < ms)
    loopOnce();
}
static bool runUntil(std::function<bool()> done, unsigned long most) {
  unsigned long t0 = shimMillis;
  while (shimMillis - t0 < most) {
    if (done())
      return true;
    loopOnce();
  }
  return done();
}

static std::string demo(const char *name) {
  for (size_t i = 0; i < DEMO_FILE_COUNT; i++)
    if (!strcmp(DEMO_FILES[i].name, name))
      return std::string((const char *)DEMO_FILES[i].data, DEMO_FILES[i].size);
  return "";
}
static std::string wavFile(uint32_t rate, const std::vector<int16_t> &pcm) {
  std::string d((const char *)pcm.data(), pcm.size() * 2);
  auto u32 = [](uint32_t v) { return std::string((const char *)&v, 4); };
  auto u16 = [](uint16_t v) { return std::string((const char *)&v, 2); };
  uint32_t n = (uint32_t)d.size();
  return "RIFF" + u32(36 + n) + "WAVEfmt " + u32(16) + u16(1) + u16(1) + u32(rate) + u32(rate * 2) + u16(2) + u16(16) + "data" + u32(n) + d;
}
static std::vector<int16_t> pcmOf(const std::string &wav) {
  std::vector<int16_t> v((wav.size() - 44) / 2);
  memcpy(v.data(), wav.data() + 44, v.size() * 2);
  return v;
}
static std::vector<int16_t> modReference(const std::string &file, int gain) {
  std::vector<signed char> buf(file.begin(), file.end());
  std::vector<int16_t> outv;
  if (micromod_initialise(buf.data(), 22050) < 0)
    return outv;
  micromod_set_gain(gain);
  long total = micromod_calculate_song_duration((long)MOD_MAX_SECONDS * 22050, nullptr);
  short st[256];
  for (long at = 0; at < total;) {
    long n = total - at > 128 ? 128 : total - at;
    memset(st, 0, sizeof(st));
    micromod_get_audio(st, n);
    for (long i = 0; i < n; i++) {
      int m = (int)st[i * 2] + (int)st[i * 2 + 1];
      outv.push_back((int16_t)(m > 32767 ? 32767 : m < -32768 ? -32768 : m));
    }
    at += n;
  }
  return outv;
}
// Where 'want' stands in 'all' as one unbroken run, at or after 'from'; -1: nowhere.
static long findRun(const std::vector<int16_t> &all, size_t from, const std::vector<int16_t> &want) {
  if (want.empty() || all.size() < want.size())
    return -1;
  for (size_t at = from; at + want.size() <= all.size(); at++)
    if (all[at] == want[0] && std::equal(want.begin(), want.end(), all.begin() + (long)at))
      return (long)at;
  return -1;
}
static bool nonSilent(const std::vector<int16_t> &v) {
  double s = 0;
  for (auto x : v)
    s += (double)x * x;
  return !v.empty() && std::sqrt(s / (double)v.size()) > 100;
}

static std::vector<int16_t> longWavPcm; // 8 s at 8 kHz, a tone that changes
static bool booted = false;
static void boot() {
  shimMillis += 60000; // (the clock never goes back: the web server keeps times of its own)
  si5351 = Si5351();
  shimUsbConnected = shimUsbMounted = true;
  shimUsbSuspended = false;
  shimNet.reset();
  browser = Browser();
  pages.clear();
  also = nullptr;
  shimFiles.clear();
  shimFiles["/demo.wav"] = demo("demo.wav");
  shimFiles["/demo.rtttl"] = demo("demo.rtttl");
  shimFiles["/demo.mod"] = demo("demo.mod");
  shimFiles["/long.wav"] = wavFile(8000, longWavPcm);
  shimFiles["/junk.wav"] = std::string(3000, 'x');
  shimFiles["/cut.mod"] = demo("demo.mod").substr(0, 1200);
  shimFiles["/notes.txt"] = "not an audio file";
  driveWrites = 0;
  pwm.reset();
  config = Config();
  configDefaults(config, BAND_2M, true);
  config.cwWPM = 8;
  config.cwFreq = "700";
  config.cwVolume = 100;
  config.idCallsign = "ON0FOX";
  config.cwMessage1 = "MOE MOE MOE"; // about 17 s at 8 wpm: well over the 5 s
  config.cwMessage2 = "E";
  config.txEnable = true;
  rfGateBegin();
  rfGateSetConfig(true, true);
  rfHwSetTxOffsetHz(0);
  rfHwPrepare(14545000000ULL);
  cwSetKeying(CW_KEY_TONE);
  foxServiceHook(netTick);
  shimDelayHook = hook;
  shimYieldHook = tick;
  if (!booted) {
    webBegin();
    booted = true;
  }
  lastHook = shimMillis;
  runFor(16000); // past the start-up hold, a computer on USB
  rfMs = 0;
  testSeen = false;
  testFrom = testTo = 0;
}
static std::string stateNow() {
  std::string got;
  bool have = false;
  browser.send("GET", "/api/state", "", "", 4000, [&](int, const std::string &b) { got = b; have = true; });
  runUntil([&] { return have; }, 5000);
  return got;
}
static bool idleNow() { return !foxRfTestBusy() && !rfPolicy().rfTest(); }

struct Result {
  std::string end, state;
  unsigned long tookMs = 0, startedAt = 0;
  long keeps = 0, gap = 0, age = 0;
};
// The page starts 'what' and the fox runs it to whatever end it finds.
static Result play(Page &pg, const std::string &what, unsigned long most = 400000) {
  Result r;
  runUntil([&] { return pg.seq > 0 && !pg.token.empty(); }, 6000);
  pg.start(what);
  // (the whole test runs inside one turn of the main loop, as on the fox)
  runUntil([&] { return pg.startStatus >= 0 && (pg.startStatus != 200 || testTo != 0) && idleNow(); }, most);
  r.startedAt = testFrom;
  r.tookMs = testTo - testFrom;
  r.end = rfTestEndText(rfPolicy().rfTestEnd());
  r.keeps = (long)rfPolicy().rfKeeps();
  r.gap = (long)rfPolicy().rfKeepGapMs();
  r.age = (long)rfPolicy().rfKeepAgeMs((uint32_t)shimMillis);
  runFor(300);
  r.state = stateNow();
  return r;
}

int main(int argc, char **argv) {
  // ---- the figures the model rests on are the fox's own
  if (argc > 2) {
    auto slurp = [](const char *p) { std::ifstream f(p); std::stringstream s; s << f.rdbuf(); return s.str(); };
    std::string ours = slurp(argv[1]), core = slurp(argv[2]), server = argc > 3 ? slurp(argv[3]) : "";
    CHECK(ours.find("#define TCP_SND_BUF (2 * TCP_MSS)") != std::string::npos && TCP_SND_BUF == 2 * 1460);
    if (!core.empty()) {
      CHECK(core.find("#define MEMP_NUM_TCP_PCB              (__LWIP_MEMMULT * 5)") != std::string::npos && NET_PCBS == 5);
      CHECK(core.find("#define TCP_MSS                       1460") != std::string::npos);
    }
    if (!server.empty())
      CHECK(server.find("MAX_PENDING_CLIENTS_PER_PORT=5") != std::string::npos && NET_BACKLOG == 5);
    // the core's own idea of a time-out, and what stop() waits
    std::string context = argc > 4 ? slurp(argv[4]) : "", client = argc > 5 ? slurp(argv[5]) : "";
    if (!context.empty())
      CHECK(context.find("if (timeout_ms < 100) {") != std::string::npos && context.find("timeout_ms *= 1000;") != std::string::npos &&
            context.find("return millis() - _op_start_time > _timeout_ms;") != std::string::npos);
    if (!client.empty())
      CHECK(client.find("#define WIFICLIENT_MAX_FLUSH_WAIT_MS 300") != std::string::npos);
  }

  for (int i = 0; i < 8 * 8000; i++)
    longWavPcm.push_back((int16_t)(12000 * std::sin(i * (0.2 + 0.00001 * i))));
  std::vector<int16_t> wavPcm = pcmOf(demo("demo.wav"));
  std::vector<int16_t> modPcm = modReference(demo("demo.mod"), 32);
  CHECK(nonSilent(wavPcm));
  CHECK(nonSilent(modPcm));
  CHECK(nonSilent(longWavPcm));
  uint64_t tuneMs = 0;
  CHECK(rtttlDurationMs(String(demo("demo.rtttl").c_str()), tuneMs) && tuneMs > 500);

  // Start and STOP in the same pass, before the loop can run the LED test.
  {
    boot();
    String err;
    CHECK(foxTestRequest("led", 5, "", false, err));
    CHECK(foxTestPending() && foxTestKind() == "led");
    foxTestStop();
    CHECK(!foxTestPending());
    loopOnce();
    std::string state = stateNow();
    CHECK(state.find("\"busy\":false") != std::string::npos);
    CHECK(state.find("\"test\":\"\"") != std::string::npos);
  }

  // ============ 1. CW (over the 5 s) -> WAV -> RTTTL -> MOD -> CW, to its end
  struct Order {
    const char *name, *payload;
    std::vector<const char *> files; // in the order they play
    uint32_t keyedMin;
  };
  const Order orders[] = {
      {"CW > WAV > RTTTL > MOD > CW", "cwmsg1\nplay demo.wav\nplay demo.rtttl\nplay demo.mod\nid\n", {"wav", "mod"}, 30},
      {"MOD > CW > WAV > RTTTL > CW", "play demo.mod\ncwmsg1\nplay demo.wav\nplay demo.rtttl\nid\n", {"mod", "wav"}, 30},
      {"RTTTL > WAV > MOD > WAV > CW", "play demo.rtttl\nplay demo.wav\nplay demo.mod\nplay demo.wav\ncwmsg2\n", {"wav", "mod", "wav"}, 1},
      {"long WAV (8 s) > MOD > CW", "play long.wav\nplay demo.mod\ncwmsg1\n", {"long", "mod"}, 15},
      {"CW > wait 7 s > MOD > wait 6 s > CW", "cwmsg2\nwait 7\nplay demo.mod\nwait 6\nid\n", {"mod"}, 10},
  };
  for (const Order &o : orders) {
    boot();
    Page pg;
    pages.push_back(&pg);
    config.payload = o.payload;
    // each step as it starts, as the status reports it
    std::vector<std::string> ops;
    rfTestStepHook(nullptr);
    also = [&] {
      RfProgress p = rfTestProgress();
      if (rfPolicy().rfTest() && p.step > 0 && (ops.size() < p.step))
        ops.push_back(p.op);
    };
    Result r = play(pg, "kind=payload&full=1&src=active");
    std::cout << "  " << o.name << ": " << r.end << " after " << r.tookMs << " ms; reports accepted " << r.keeps << ", longest gap " << r.gap
              << " ms; SYN sent again " << browser.synResent << ", most connections " << shimNet.mostPcbs << ", longest wait for accept "
              << shimNet.longestWaitMs << " ms\n";
    CHECK(pg.startStatus == 200);
    CHECK(r.end == "finished");
    // every file's samples, whole and in order, and nothing lost at an end
    size_t at = 0;
    for (const char *f : o.files) {
      const std::vector<int16_t> &want = !strcmp(f, "wav") ? wavPcm : !strcmp(f, "mod") ? modPcm : longWavPcm;
      long found = findRun(pwm.out, at, want);
      CHECK(found >= 0);
      if (found >= 0)
        at = (size_t)found + want.size();
    }
    CHECK(pwm.lostAtEnd == 0);
    // the last step is CW: keyed after the last sample
    CHECK(cwKeyed() >= o.keyedMin);
    CHECK(numberIn(r.state, "keyed") >= (long)o.keyedMin);
    // the lease: reported in about once a second, all the way
    CHECK(r.keeps >= (long)(r.tookMs / 1000) - 2);
    CHECK(r.gap < 2500);
    CHECK(browser.synResent == 0);
    // the status afterwards: where the player was, what it saw of the page
    CHECK(textIn(r.state, "rfEnd") == "finished");
    CHECK(numberIn(r.state, "keeps") == r.keeps && numberIn(r.state, "keepRefused") == 0);
    CHECK(numberIn(r.state, "step") == numberIn(r.state, "steps") && numberIn(r.state, "steps") >= 3);
    CHECK(!si5351.radiating() && rfOffConfirmed());
    CHECK(driveWrites == 0);
    also = nullptr;
  }

  // ============ 2. two more tabs, and connections opened in advance
  {
    boot();
    Page pg, other1, other2;
    pages = {&pg, &other1, &other2};
    config.payload = "cwmsg1\nplay demo.wav\nplay demo.rtttl\nplay demo.mod\nid\n";
    // Chromium opens connections it may not use; three stay open, and a new
    // one comes whenever the fox has closed one
    std::vector<std::shared_ptr<Xfer>> spare;
    also = [&] {
      for (size_t i = 0; i < spare.size();)
        if (spare[i]->over)
          spare.erase(spare.begin() + (long)i);
        else
          i++;
      while (spare.size() < 3)
        spare.push_back(browser.idle());
    };
    Result r = play(pg, "kind=payload&full=1&src=active");
    std::cout << "  three tabs and idle connections: " << r.end << " after " << r.tookMs << " ms; reports accepted " << r.keeps << ", longest gap "
              << r.gap << " ms; SYN sent again " << browser.synResent << ", longest wait for accept " << shimNet.longestWaitMs << " ms\n";
    CHECK(r.end == "finished");
    CHECK(r.gap < 4000);
    CHECK(findRun(pwm.out, 0, wavPcm) >= 0 && findRun(pwm.out, 0, modPcm) >= 0 && pwm.lostAtEnd == 0);
    // the other tabs never reported for it, and none was refused
    CHECK(other1.keeps200 + other2.keeps200 + other1.keepsOther + other2.keepsOther == 0);
    also = nullptr;
  }

  // ============ 3. the ways it ends early, each with its own name and figures
  // the page is closed in the first step, and in the MOD
  for (int where = 0; where < 2; where++) {
    boot();
    Page pg;
    pages.push_back(&pg);
    config.payload = "cwmsg1\nplay demo.wav\nplay demo.rtttl\nplay demo.mod\nid\n";
    unsigned long closedAt = 0;
    also = [&] {
      RfProgress p = rfTestProgress();
      bool now = where == 0 ? (rfPolicy().rfTest() && p.step == 1 && rfMs > 3000) : (rfPolicy().rfTest() && p.step == 4 && rfMs > 1000);
      if (pg.open && now && (where == 0 || !strcmp(p.op, "play"))) {
        pg.close();
        closedAt = shimMillis;
      }
    };
    Result r = play(pg, "kind=payload&full=1&src=active");
    std::cout << "  page closed in " << (where ? "the MOD" : "the first step") << ": " << r.end << ", carrier off " << (carrierOffAt - closedAt)
              << " ms after it went; last report " << r.age << " ms before the end\n";
    CHECK(closedAt != 0 && r.end == "stopped: the web page no longer reported in");
    CHECK(carrierOffAt - closedAt <= 5050 && carrierOffAt - closedAt >= 3900);
    CHECK(r.age >= 5000 && r.age < 5100);
    // (the MOD is shorter than the 5 s: the test ends in the MOD or in the step after it)
    if (where == 0)
      CHECK(numberIn(r.state, "step") == 1 && textIn(r.state, "op") == "cwmsg");
    else
      CHECK(numberIn(r.state, "step") >= 4 && numberIn(r.state, "keeps") >= 15);
    CHECK(!si5351.radiating() && rfOffConfirmed());
    also = nullptr;
  }
  // STOP in the WAV; the computer gone in the tune
  for (int which = 0; which < 2; which++) {
    boot();
    Page pg;
    pages.push_back(&pg);
    config.payload = "cwmsg2\nplay long.wav\nplay demo.rtttl\nwait 20\nid\n";
    unsigned long at = 0;
    also = [&] {
      RfProgress p = rfTestProgress();
      if (at == 0 && rfPolicy().rfTest() && p.step == (which ? 3 : 2) && rfMs > (which ? 9500UL : 3000UL)) {
        at = shimMillis;
        if (which)
          shimUsbSuspended = true;
        else
          pg.stop();
      }
    };
    Result r = play(pg, "kind=payload&full=1&src=active");
    std::cout << "  " << (which ? "computer gone in the tune" : "STOP in the WAV") << ": " << r.end << ", carrier off " << (carrierOffAt - at) << " ms later\n";
    CHECK(at != 0 && r.end == (which ? "stopped: the computer went away" : "stopped"));
    CHECK(carrierOffAt - at <= (which ? 10UL : 260UL));
    CHECK(textIn(r.state, "op") == "play" && numberIn(r.state, "step") == (which ? 3 : 2));
    shimUsbSuspended = false;
    also = nullptr;
  }
  // the fox accepts, the answer never reaches the page: not owned, 5 s
  {
    boot();
    Page pg;
    pages.push_back(&pg);
    config.payload = "cwmsg1\nplay demo.mod\nid\n";
    runUntil([&] { return pg.seq > 0; }, 6000);
    long s = pg.seq;
    auto x = browser.send("POST", "/api/test", pg.token, "kind=payload&full=1&src=active&rf=1&ack=antenna-v1&seq=" + std::to_string(s), 0, nullptr);
    pg.statusPolls = false;
    also = [&] {
      if (rfPolicy().rfTest())
        browser.abort(x); // the fox runs it; the page never hears so
    };
    runUntil([] { return testTo != 0 && idleNow(); }, 20000);
    also = nullptr;
    CHECK(testSeen && std::string(rfTestEndText(rfPolicy().rfTestEnd())) == "stopped: the web page no longer reported in");
    CHECK(testTo - testFrom >= 4900 && testTo - testFrom <= 5300 && rfPolicy().rfKeeps() == 0);
    std::string st = stateNow();
    // what the status says of it: nothing ever arrived
    CHECK(numberIn(st, "keeps") == 0 && numberIn(st, "keepRefused") == 0 && numberIn(st, "keepAgeMs") >= 5000 && numberIn(st, "step") == 1);
  }
  // the page of rc.16 with a worker that cannot reach the fox, and one that
  // the fox refuses: what the fox's counters say (told apart from "closed")
  for (int w = 0; w < 2; w++) {
    boot();
    Page pg;
    pages.push_back(&pg);
    pg.mainReports = false; // rc.16
    pg.worker = w ? Page::REFUSED : Page::UNREACHABLE;
    config.payload = "cwmsg1\nplay demo.mod\nid\n";
    Result r = play(pg, "kind=payload&full=1&src=active");
    std::cout << "  rc.16 page, worker " << (w ? "refused by the fox" : "cannot reach the fox") << ": " << r.end << " after " << r.tookMs << " ms; accepted "
              << r.keeps << ", refused at the door " << numberIn(r.state, "keepDenied") << "\n";
    CHECK(r.end == "stopped: the web page no longer reported in" && r.tookMs >= 4800 && r.tookMs <= 5400);
    CHECK(r.keeps == 0 && numberIn(r.state, "step") == 1);
    CHECK(numberIn(r.state, "keepDenied") == (w ? 5 : 0) || (w && numberIn(r.state, "keepDenied") >= 4));
  }
  // ... and the page of rc.17 in the same two browsers: to its end
  for (int w = 0; w < 2; w++) {
    boot();
    Page pg;
    pages.push_back(&pg);
    pg.worker = w ? Page::REFUSED : Page::UNREACHABLE;
    config.payload = "cwmsg1\nplay demo.mod\nid\n";
    Result r = play(pg, "kind=payload&full=1&src=active");
    std::cout << "  rc.17 page, worker " << (w ? "refused by the fox" : "cannot reach the fox") << ": " << r.end << "; accepted " << r.keeps
              << ", longest gap " << r.gap << " ms\n";
    CHECK(r.end == "finished" && r.gap < 2500 && findRun(pwm.out, 0, modPcm) >= 0 && pwm.lostAtEnd == 0);
  }

  // ============ 3b. whose report keeps it alive, and until when (rc.20)
  // Another tab with the same session: it knows the token and, from the
  // status, the number of the test. The page that started it goes away. The
  // other tab reports in once a second in every way it can make up: none of
  // it is taken, and the test ends as if nobody had.
  {
    boot();
    Page pg, other;
    pages = {&pg, &other};
    config.payload = "cwmsg1\ncwmsg1\nid\n";
    unsigned long closedAt = 0, nextKeep = 0;
    int refused = 0, taken = 0, tries = 0;
    std::string seen; // every status and refusal the other tab was given
    also = [&] {
      if (!rfPolicy().rfTest())
        return;
      if (pg.open && rfMs > 3000) {
        pg.close();
        closedAt = shimMillis;
        nextKeep = shimMillis;
      }
      if (closedAt && (long)(shimMillis - nextKeep) >= 0) {
        nextKeep = shimMillis + 900;
        long run = other.seq - 1; // what the status shows is the next one
        const std::string keys[] = {"", "&key=", "&key=0000000000000000", "&key=" + other.token, "&key=" + std::to_string(run)};
        std::string body = "run=" + std::to_string(run) + keys[tries++ % 5];
        browser.send("POST", "/api/test/keep", other.token, body, 2500, [&](int st, const std::string &b) {
          seen += b;
          if (st == 200)
            taken++;
          else if (st == 409)
            refused++;
        });
        browser.send("GET", "/api/state", "", "", 4000, [&](int, const std::string &b) { seen += b; });
      }
    };
    Result r = play(pg, "kind=payload&full=1&src=active");
    std::cout << "  another tab reports for it: " << r.end << ", carrier off " << (carrierOffAt - closedAt) << " ms after its page went; refused " << refused << "\n";
    CHECK(closedAt != 0 && r.end == "stopped: the web page no longer reported in");
    CHECK(carrierOffAt - closedAt <= 5050 && carrierOffAt - closedAt >= 3900);
    CHECK(taken == 0 && refused >= 4);
    CHECK(numberIn(r.state, "keepRefused") >= 4);
    // the key stands in the answer to the page that started it, and nowhere else
    CHECK(pg.key.size() == 16 && pg.key.find_first_not_of("0123456789abcdef") == std::string::npos);
    CHECK(seen.size() > 1000 && seen.find("was not started from this page") != std::string::npos);
    CHECK(seen.find(pg.key) == std::string::npos && r.state.find(pg.key) == std::string::npos && pg.lastState.find(pg.key) == std::string::npos);
    also = nullptr;
  }
  // Two tests in a row do not share a key, and the first one's keeps nothing.
  {
    boot();
    Page pg;
    pages.push_back(&pg);
    Result a = play(pg, "kind=cwmsg2&full=1");
    std::string first = pg.key;
    CHECK(a.end == "finished" && first.size() == 16);
    testSeen = false;
    testFrom = testTo = 0;
    pg.startStatus = -1;
    int old = -1;
    also = [&] {
      if (old < 0 && rfPolicy().rfTest() && rfMs > 500) {
        old = 0;
        browser.send("POST", "/api/test/keep", pg.token, "run=" + std::to_string(pg.run) + "&key=" + first, 2500, [&](int st, const std::string &) { old = st; });
      }
    };
    Result b = play(pg, "kind=cwmsg1&full=1");
    CHECK(b.end == "finished" && pg.key.size() == 16 && pg.key != first && old == 409);
    also = nullptr;
  }
  // The last look at the gate saw a silence just under the limit, and the web
  // server's own work crosses it before the page's report is dealt with: too
  // late. The report does not start a new five seconds. (Dealt with 3 ms
  // before the limit, by contrast, it is in time.)
  for (int late = 0; late < 2; late++) {
    boot();
    Page pg;
    pages.push_back(&pg);
    config.payload = "cwmsg1\ncwmsg1\nid\n";
    static unsigned long reportAt, turnAt, dealtAt;
    reportAt = turnAt = 0;
    dealtAt = late ? 5003 : 4997;
    int answer = -1;
    std::string why;
    std::shared_ptr<Xfer> x;
    also = [&] {
      if (!rfPolicy().rfTest())
        return;
      if (!reportAt && pg.keeps200 >= 3) { // no more by itself; one report, made to come at the limit
        pg.mine = false;
        pg.statusPolls = false;
        reportAt = 1;
      }
      if (reportAt == 1 && rfPolicy().rfKeepAgeMs((uint32_t)shimMillis) >= 4600) {
        reportAt = shimMillis;
        browser.send("POST", "/api/test/keep", pg.token, "run=" + std::to_string(pg.run) + "&key=" + pg.key, 4000, [&](int st, const std::string &b) {
          answer = st;
          why = b;
        });
      }
    };
    foxServiceHook([] {
      // The gate has just looked and seen less than the limit (foxDelay());
      // now it is the web server's turn, with the report waiting. The turn
      // takes until dealtAt before the report is dealt with.
      if (reportAt > 1 && !turnAt) {
        unsigned long age = rfPolicy().rfKeepAgeMs((uint32_t)shimMillis);
        if (age < 4750)
          return; // (not this turn: the report is still on its way)
        shimMillis += dealtAt - age;
        turnAt = shimMillis;
      }
      netTick();
    });
    Result r = play(pg, "kind=payload&full=1&src=active");
    std::cout << "  a report " << (late ? "just after" : "just before") << " the five seconds: " << answer << ", " << r.end << "\n";
    CHECK(reportAt > 1 && turnAt != 0 && answer == (late ? 409 : 200));
    CHECK(r.end == "stopped: the web page no longer reported in"); // the one in time gives another five seconds, no more
    if (late) {
      CHECK(why.find("is over") != std::string::npos && r.age >= 5000 && r.age < 5100);
      CHECK(carrierOffAt - turnAt <= 10);
    } else {
      CHECK(carrierOffAt - turnAt >= 4990 && carrierOffAt - turnAt <= 5050);
    }
    CHECK(!si5351.radiating() && rfOffConfirmed());
    foxServiceHook(netTick);
    also = nullptr;
  }

  // ============ 3c. what the provisioning bench reads (ident.h), on the status
  {
    boot();
    Page pg;
    pages.push_back(&pg);
    std::string st = stateNow();
    CHECK(textIn(st, "chip") == "E660000000000000" && textIn(st, "band") == "2m" && st.find("\"serial\":\"\"") != std::string::npos);
    identBegin(); // (the core, before USB: initVariant())
    CHECK(identSet("sfx-00001") == nullptr);
    st = stateNow();
    CHECK(textIn(st, "serial") == "SFX-00001" && textIn(st, "chip") == "E660000000000000");
    // read only: nothing the web server takes sets it, or the band
    for (const char *path : {"/api/serial", "/api/id", "/api/state", "/api/band"}) {
      int code = -1;
      browser.send("POST", path, pg.token, "serial=SFX-99999&band=80m", 4000, [&](int s, const std::string &) { code = s; });
      runUntil([&] { return code >= 0; }, 5000);
      CHECK(code >= 400 && code < 500);
    }
    st = stateNow();
    CHECK(textIn(st, "serial") == "SFX-00001" && textIn(st, "band") == "2m");
    CHECK(identClear());
    CHECK(textIn(stateNow(), "serial").empty());
  }

  // ============ 4. one audio file, by name ("Transmit" on the Audio files page)
  struct One {
    const char *name;
    const std::vector<int16_t> *pcm;
  };
  const One ones[] = {{"demo.wav", &wavPcm}, {"demo.mod", &modPcm}, {"long.wav", &longWavPcm}, {"demo.rtttl", nullptr}};
  for (const One &o : ones) {
    boot();
    Page pg;
    pages.push_back(&pg);
    config.payload = "cwmsg1\n"; // not what is sent
    std::map<std::string, std::string> before = shimFiles;
    // while it is on the air: nothing else is served, the file cannot be deleted or replaced
    int del = -1, put = -1, list = -1;
    std::string during;
    bool asked = false;
    also = [&] {
      if (!asked && rfPolicy().rfTest() && rfMs > 300) {
        asked = true;
        browser.send("DELETE", std::string("/api/files/") + o.name, pg.token, "", 4000, [&](int st, const std::string &) { del = st; });
        browser.send("PUT", std::string("/api/files/") + o.name, pg.token, "xx", 4000, [&](int st, const std::string &) { put = st; });
        browser.send("GET", "/api/files", "", "", 4000, [&](int st, const std::string &) { list = st; });
        browser.send("GET", "/api/state", "", "", 4000, [&](int, const std::string &b) { during = b; });
      }
    };
    uint32_t keyedBefore = cwKeyed();
    Result r = play(pg, std::string("kind=file&full=1&name=") + o.name);
    std::cout << "  file " << o.name << ": " << r.end << " after " << r.tookMs << " ms, carrier on " << rfMs << " ms; reports " << r.keeps << "\n";
    CHECK(pg.startStatus == 200 && r.end == "finished");
    if (o.pcm) {
      // exactly that file's samples and nothing else that is not silence
      long found = findRun(pwm.out, 0, *o.pcm);
      CHECK(found == 0);
      bool restSilent = true;
      for (size_t i = o.pcm->size(); i < pwm.out.size(); i++)
        if (pwm.out[i] != 0)
          restSilent = false;
      CHECK(restSilent && pwm.lostAtEnd == 0 && pwm.begins == 1);
    } else {
      // (2.0.0-rc.18: the tune is samples through the sink, like the others)
      std::vector<int16_t> want;
      RtttlTune tune;
      CHECK(rtttlOpen(String(demo("demo.rtttl").c_str()), tune));
      const char *p = tune.notes.c_str();
      long noteMs = 0;
      int hz = 0;
      while (rtttlNext(p, tune, noteMs, hz)) {
        long tone = 0, all = 0;
        rtttlNoteSamples(noteMs, hz, tone, all);
        RtttlVoice v;
        rtttlVoiceStart(v, hz, tone);
        for (long k = 0; k < all; k++)
          want.push_back(rtttlVoiceNext(v));
      }
      bool restSilent = true;
      for (size_t i = want.size(); i < pwm.out.size(); i++)
        restSilent = restSilent && pwm.out[i] == 0;
      CHECK(findRun(pwm.out, 0, want) == 0 && restSilent && pwm.lostAtEnd == 0 && pwm.begins == 1 && pwm.lastRate == (long)RTTTL_RATE);
      CHECK(rfMs + 200 >= tuneMs && rfMs <= tuneMs + 600);
    }
    CHECK(cwKeyed() == 0 || cwKeyed() == keyedBefore); // no Morse: not the payload, not the callsign
    CHECK(del == 409 && put == 409 && list == 409);
    CHECK(textIn(during, "test") == "file" && textIn(during, "testFile") == o.name && during.find("\"rfOn\":true") != std::string::npos);
    CHECK(textIn(r.state, "file") == o.name && textIn(r.state, "kind") == "file" && textIn(r.state, "op") == "play" && numberIn(r.state, "steps") == 1);
    CHECK(textIn(r.state, "testFile").empty() && textIn(r.state, "test").empty());
    CHECK(shimFiles == before && driveWrites == 0);
    CHECK(!si5351.radiating() && rfOffConfirmed());
    also = nullptr;
  }
  // refused before anything: each with its reason, nothing transmitted, nothing else started
  {
    boot();
    shimFiles["/loop.mod"] = loopMod(1, 2);                   // its song never ends (2.0.0-rc.20): the fox did not come back from this request
    shimFiles["/long.mod"] = loopMod(LOOPMOD_ORDERS_LONG, 0); // ... and one of 906 s
    Page pg;
    pages.push_back(&pg);
    struct No {
      const char *body;
      int code;
      const char *why;
    };
    const No nos[] = {
        {"kind=file&full=1&name=gone.wav", 404, "not on the fox"},
        {"kind=file&full=1&name=DEMO.WAV", 404, "not on the fox"},          // another spelling is another file
        {"kind=file&full=1&name=demo", 422, "5 to 32 characters"},          // no prefix
        {"kind=file&full=1&name=demo.w*", 422, "letters, digits"},          // no pattern
        {"kind=file&full=1&name=..%2Fconfig.txt", 422, ""},                 // no path
        {"kind=file&full=1&name=%2Fdemo.wav", 422, ""},
        {"kind=file&full=1&name=notes.txt", 422, "only .wav"},
        {"kind=file&full=1&name=config.txt", 422, ""},
        {"kind=file&full=1", 422, "name"},
        {"kind=file&full=1&name=junk.wav", 409, "not a WAV file"},          // read and checked before any RF
        {"kind=file&full=1&name=cut.mod", 409, "cut short"},
        {"kind=file&full=1&name=loop.mod", 409, "\\\"loop.mod\\\": its length cannot be told (its song does not end within 15 minutes"},
        {"kind=file&full=1&name=long.mod", 409, "does not end within 15 minutes"},
        {"kind=file&name=demo.wav", 422, "full=1"},
        {"kind=file&full=1&sec=10&name=demo.wav", 422, "removed"},
        {"kind=file&full=1&name=demo.wav&src=active", 200, ""},             // (src is not looked at: the file, not a payload)
    };
    for (const No &n : nos) {
      runUntil([&] { return !pg.pollBusy; }, 5000);
      pg.poll();
      runUntil([&] { return !pg.pollBusy; }, 5000);
      pg.startStatus = -1;
      size_t out0 = pwm.out.size();
      unsigned long rf0 = rfMs;
      pg.start(n.body);
      runUntil([&] { return pg.startStatus >= 0; }, 8000);
      if (pg.startStatus != n.code || pg.startBody.find(n.why) == std::string::npos)
        std::cerr << "  " << n.body << ": " << pg.startStatus << " " << pg.startBody << "\n";
      CHECK(pg.startStatus == n.code && pg.startBody.find(n.why) != std::string::npos);
      if (n.code != 200) {
        runFor(600);
        CHECK(idleNow() && pwm.out.size() == out0 && rfMs == rf0 && !si5351.radiating());
      } else {
        runUntil([] { return idleNow(); }, 20000);
        CHECK(findRun(pwm.out, out0, wavPcm) == (long)out0);
      }
    }
    // without the token, and a second request while one runs
    int st = -1;
    browser.send("POST", "/api/test", "", "kind=file&full=1&name=demo.wav&rf=1&ack=antenna-v1&seq=" + std::to_string(pg.seq), 4000, [&](int s, const std::string &) { st = s; });
    runUntil([&] { return st >= 0; }, 5000);
    CHECK(st == 403 && idleNow());
    CHECK(driveWrites == 0);
  }
  // STOP and a closed page during a file; a second tab cannot start another
  for (int which = 0; which < 2; which++) {
    boot();
    Page pg, other;
    pages = {&pg, &other};
    unsigned long at = 0;
    int second = -1;
    also = [&] {
      if (at == 0 && rfPolicy().rfTest() && rfMs > 2500) {
        at = shimMillis;
        browser.send("POST", "/api/test", other.token, "kind=file&full=1&name=demo.mod&rf=1&ack=antenna-v1&seq=" + std::to_string(other.seq), 4000,
                     [&](int s, const std::string &) { second = s; });
        if (which)
          pg.close();
        else
          other.stop(); // STOP from any page
      }
    };
    Result r = play(pg, "kind=file&full=1&name=long.wav");
    if (pg.startStatus != 200)
      std::cerr << "  start: " << pg.startStatus << " " << pg.startBody << "\n";
    std::cout << "  file, " << (which ? "page closed" : "STOP from another tab") << ": " << r.end << ", carrier off " << (carrierOffAt - at) << " ms later\n";
    CHECK(r.end == (which ? "stopped: the web page no longer reported in" : "stopped"));
    CHECK(carrierOffAt - at <= (which ? 5050UL : 260UL));
    CHECK(second == 409);
    // what was played is the start of that file and nothing of another
    std::vector<int16_t> head(longWavPcm.begin(), longWavPcm.begin() + 8000);
    CHECK(findRun(pwm.out, 0, head) == 0 && pwm.begins == 1);
    also = nullptr;
  }

  // ============ 5. a computer that stops answering (2.0.0-rc.20)
  // Two long answers are under way when it goes to sleep or its cable is
  // pulled. What it does not acknowledge fills the fox's network memory; the
  // next write waits for room that does not come. Up to rc.19 it did so for
  // 20 s, again and again, and the fox did nothing else in that time.
  const char *const LONG[] = {"/", "/api/files/long.wav"}; // the page itself, a file
  std::string whole[2];
  auto ask = [](const char *path) { return browser.send("GET", path, "", "", 0, nullptr); };
  auto stall = [](bool on) {
    for (auto &c : shimNet.all)
      c->stalled = on;
  };
  // what the fox has written of an answer: read by the browser, or not yet
  auto written = [](const std::shared_ptr<Xfer> &x) { return x->got + (x->c ? x->c->toBrowser : std::string()); };
  {
    boot();
    std::shared_ptr<Xfer> x[2];
    for (int i = 0; i < 2; i++) {
      x[i] = ask(LONG[i]);
      CHECK(runUntil([&] { return x[i]->over; }, 20000));
      whole[i] = x[i]->got;
      CHECK(whole[i].compare(0, 13, "HTTP/1.1 200 ") == 0 && whole[i].size() > 30000);
    }
    // both at once, from a computer that answers; and from one that is silent
    // for a moment in the middle of them (a wait is what the time is for)
    for (int pause = 0; pause < 2; pause++) {
      longestTurn = heldMs = 0;
      for (int i = 0; i < 2; i++)
        x[i] = ask(LONG[i]);
      CHECK(runUntil([&] { return x[0]->got.size() > 8000 && x[1]->got.size() > 8000; }, 5000));
      unsigned long from = shimMillis;
      if (pause) {
        stall(true);
        also = [&] {
          if (shimMillis - from >= 90)
            stall(false);
        };
      }
      CHECK(runUntil([&] { return x[0]->over && x[1]->over; }, 20000));
      also = nullptr;
      std::cout << "  two long answers" << (pause ? ", the computer silent for 90 ms in between" : "") << ": the web server's longest turn " << longestTurn << " ms\n";
      CHECK(x[0]->got == whole[0] && x[1]->got == whole[1]);
      CHECK(longestTurn <= (pause ? 100UL : 20UL));
    }
    // and from one that goes to sleep for a minute
    for (int i = 0; i < 2; i++)
      x[i] = ask(LONG[i]);
    CHECK(runUntil([&] { return x[0]->got.size() > 8000 && x[1]->got.size() > 8000; }, 5000));
    longestTurn = heldMs = 0;
    stall(true);
    runFor(60000);
    std::cout << "  two long answers, the computer asleep for a minute: the web server's longest turn " << longestTurn << " ms, " << heldMs << " ms held in all\n";
    CHECK(longestTurn <= 250 && heldMs <= 300);
    for (int i = 0; i < 2; i++) {
      // a beginning of the answer, without a hole in it; and it is closed
      std::string w = written(x[i]);
      CHECK(!x[i]->over && x[i]->c->foxClosed && w.size() > 8000 && w.size() < whole[i].size() && whole[i].compare(0, w.size(), w) == 0);
    }
    CHECK(webClients() == 0);
    // awake again: the browser knows that both were cut off, and the page works
    stall(false);
    unsigned long from = shimMillis;
    std::string st = stateNow();
    CHECK(textIn(st, "band") == "2m" && shimMillis - from < 50);
    CHECK(x[0]->over && x[1]->over && x[0]->got.size() < whole[0].size() && x[1]->got.size() < whole[1].size());
    CHECK(driveWrites == 0);
  }
  // A small reply fits in full. Only the final ACK is missing.
  for (bool unplug : {false, true}) {
    boot();
    auto x = ask("/api/presets");
    CHECK(runUntil([&] { return x->c != nullptr; }, 100));
    delay(NET_LINK_MS);
    x->c->settle();
    stall(unplug);
    netTick();
    CHECK(x->c->unackedBytes() > 0 && !x->c->foxClosed);
    runFor(3100);
    CHECK(x->c->foxClosed && x->c->aborted == unplug && shimNet.heapFree() == NET_HEAP);
    stall(false);
  }
  // Three of them: the third request has come in and waits to be accepted.
  // A short write on the second must give the third room to write.
  {
    boot();
    std::shared_ptr<Xfer> x[3];
    for (int i = 0; i < 2; i++)
      x[i] = ask("/");
    CHECK(runUntil([&] { return x[0]->got.size() > 8000 && x[1]->got.size() > 8000; }, 5000));
    x[2] = ask("/api/state");
    CHECK(runUntil([&] { return x[2]->c != nullptr; }, 100));
    delay(NET_LINK_MS);
    x[2]->c->settle();
    CHECK(!x[2]->c->accepted && !x[2]->c->atFox.empty() && !x[0]->over && !x[1]->over);
    longestTurn = heldMs = 0;
    stall(true);
    bool full = false;
    also = [&] { full = full || shimNet.heapFree() == 0; };
    netTick();
    also = nullptr;
    CHECK(full);
    runFor(60000);
    std::cout << "  three answers, the computer asleep: the web server's longest turn " << longestTurn << " ms, " << heldMs << " ms held in all\n";
    CHECK(longestTurn >= 100 && longestTurn <= 450 && heldMs <= 450 && webClients() == 0);
    CHECK(x[2]->c->accepted && x[2]->c->atFox.empty() && x[2]->c->foxClosed && !written(x[2]).empty());
    // DHCP allocates its reply from the same heap. All of it must be back
    // before the computer can acknowledge anything or close its end.
    CHECK(shimNet.heapFree() == NET_HEAP);
    stall(false);
    CHECK(textIn(stateNow(), "band") == "2m");
  }
  // The same on the air: two more tabs load the page as an RF test begins, and
  // the computer falls silent just before the web server's next turn. Nobody
  // looks at the gate during that turn; on the fox 2 s of it is a reset by the
  // watchdog. The USB bus is seen to be asleep 5 ms into that turn, or never.
  for (int asleep = 0; asleep < 2; asleep++) {
    boot();
    Page pg;
    pages.push_back(&pg);
    config.payload = "cwmsg1\ncwmsg1\nid\n";
    runUntil([&] { return pg.seq > 0 && !pg.token.empty() && !pg.pollBusy; }, 6000);
    pg.pollBusy = true; // no more status requests: a fourth connection would cost one of the two its place
    std::shared_ptr<Xfer> x[2] = {ask("/"), ask("/")};
    CHECK(runUntil([&] { return x[0]->got.size() > 0 && x[1]->got.size() > 0; }, 1000));
    unsigned long at = 0;
    bool underWay = false;
    also = [&] {
      if (at && asleep && (long)(turnFrom - at) > 0 && shimMillis - turnFrom >= 5)
        shimUsbSuspended = true;
      if (at || !rfPolicy().rfTest() || rfMs < 500 || shimMillis - turnFrom < RF_TEST_SERVICE_MS - 3)
        return;
      at = shimMillis;
      underWay = !x[0]->over && !x[0]->c->foxClosed && !x[1]->over && !x[1]->c->foxClosed;
      stall(true);
      pages.clear();
      longestTurn = heldMs = 0;
    };
    pg.start("kind=payload&full=1&src=active");
    runUntil([&] { return at != 0 && idleNow() && shimMillis - at > 3000; }, 60000);
    std::cout << "  the computer " << (asleep ? "asleep" : "silent") << " in an RF test, two tabs loading: " << rfTestEndText(rfPolicy().rfTestEnd())
              << ", carrier off " << (carrierOffAt - at) << " ms later, the web server's longest turn " << longestTurn << " ms\n";
    CHECK(at != 0 && underWay);
    CHECK(longestTurn > 5 && longestTurn <= 250); // (it did wait: this is the case)
    CHECK(std::string(rfTestEndText(rfPolicy().rfTestEnd())) == (asleep ? "stopped: the computer went away" : "stopped: the web page no longer reported in"));
    CHECK(carrierOffAt - at <= (asleep ? 260UL : 5050UL) && !si5351.radiating() && rfOffConfirmed());
    shimUsbSuspended = false;
    stall(false);
    also = nullptr;
  }

  // ============ 6. only the computer on the cable (2.0.0-rc.20)
  // A computer that forwards packets can lead another machine to the fox. The
  // fox and its computer are 10.73.80.0/28. Whoever comes from anywhere else
  // gets no answer and no slot, whatever it asks and whatever it knows.
  for (int d = 0; d < 256; d++)
    CHECK(netOnCable(IPAddress(10, 73, 80, (uint8_t)d)) == (d < 16));
  const IPAddress strangers[] = {{192, 168, 1, 50}, {169, 254, 7, 7}, {10, 73, 80, 16}, {10, 73, 80, 17}, {10, 73, 80, 130}, {10, 73, 81, 2}, {10, 74, 80, 2}, {11, 73, 80, 2}, {127, 0, 0, 1}, {0, 0, 0, 0}};
  {
    boot();
    Page pg;
    pages.push_back(&pg);
    runUntil([&] { return pg.seq > 0 && !pg.token.empty() && !pg.pollBusy; }, 6000);
    pages.clear();
    runFor(100);
    CHECK(webClients() == 0);
    int slotsUsed = 0;
    also = [&] { slotsUsed = std::max(slotsUsed, webClients()); };
    const std::string rfTest = "kind=cwmsg2&full=1&rf=1&ack=antenna-v1&seq=" + std::to_string(pg.seq);
    const struct {
      const char *method, *path;
      std::string body;
    } asks[] = {{"GET", "/", ""}, {"GET", "/api/state", ""}, {"POST", "/api/test", rfTest}, {"DELETE", "/api/files/demo.wav", ""}, {"GET", "/", ""}};
    for (const IPAddress &who : strangers)
      for (auto &a : asks) {
        CHECK(!netOnCable(who));
        int st = -1;
        auto x = browser.send(a.method, a.path, pg.token, a.body, 4000, [&](int s, const std::string &) { st = s; });
        x->from = who;
        CHECK(runUntil([&] { return st >= 0; }, 100));
        // closed at once, with nothing of it left in the fox's memory
        CHECK(st == 0 && x->got.empty() && x->c->aborted && shimNet.pcbs() == 0 && shimNet.heapFree() == NET_HEAP);
      }
    runFor(3000);
    CHECK(slotsUsed == 0 && rfMs == 0 && !testSeen && idleNow() && driveWrites == 0);
    // A request, and a reset right behind it, before the fox looks: it could
    // still be read, but not whose it is.
    for (int i = 0; i < 3; i++) {
      auto x = browser.send("POST", "/api/test", pg.token, rfTest, 0, nullptr);
      x->from = strangers[i];
      x->resets = true;
      for (int ms = 0; ms < 5; ms++)
        delay(1);
      CHECK(x->over && !x->c->accepted && x->c->atFox.find(rfTest) != std::string::npos);
      runFor(3000);
      CHECK(x->c->accepted && slotsUsed == 0 && rfMs == 0 && !testSeen && idleNow());
    }
    also = nullptr;
    // the same request from the cable, from any address on it: the page, and a test
    for (uint8_t d : {2, 9, 14}) {
      int st = -1;
      auto x = browser.send("GET", "/", "", "", 4000, [&](int s, const std::string &) { st = s; });
      x->from = IPAddress(10, 73, 80, d);
      CHECK(runUntil([&] { return st >= 0; }, 1000) && st == 200 && x->got == whole[0]);
    }
    int st = -1;
    browser.send("POST", "/api/test", pg.token, rfTest, 4000, [&](int s, const std::string &) { st = s; });
    CHECK(runUntil([&] { return st >= 0 && testTo != 0; }, 10000) && st == 200 && rfMs > 0);
  }
  // Three long answers fill the slots. A stranger costs none of them its place.
  {
    boot();
    std::shared_ptr<Xfer> x[3];
    for (int i = 0; i < 3; i++)
      x[i] = ask(LONG[i % 2]);
    CHECK(runUntil([&] { return x[0]->got.size() > 3000 && x[1]->got.size() > 3000 && x[2]->got.size() > 3000; }, 5000) && webClients() == 3);
    auto y = ask("/api/state");
    y->from = strangers[0];
    CHECK(runUntil([&] { return y->over; }, 1000) && y->got.empty());
    CHECK(!x[0]->over && !x[1]->over && !x[2]->over && webClients() == 3);
    CHECK(runUntil([&] { return x[0]->over && x[1]->over && x[2]->over; }, 20000));
    for (int i = 0; i < 3; i++)
      CHECK(x[i]->got == whole[i % 2]);
  }
  // The page on the cable runs a test; the second time strangers knock eight
  // times a second, with its token, and ask for STOP. It is the same test.
  Result alone;
  for (bool knocking : {false, true}) {
    boot();
    Page pg;
    pages.push_back(&pg);
    int knocks = 0, heard = 0;
    unsigned long next = 0;
    also = [&] {
      if (!knocking || !rfPolicy().rfTest() || (long)(shimMillis - next) < 0)
        return;
      next = shimMillis + 125;
      auto x = browser.send("POST", "/api/test/stop", pg.token, "", 2000, [&](int s, const std::string &) { heard += s != 0; });
      x->from = strangers[knocks++ % 10];
    };
    Result r = play(pg, "kind=cwmsg1&full=1");
    also = nullptr;
    if (!knocking) {
      alone = r;
      continue;
    }
    std::cout << "  an RF test with " << knocks << " attempts from outside the cable: " << r.end << " after " << r.tookMs << " ms (without them " << alone.tookMs
              << "), longest gap between the page's reports " << r.gap << " ms (" << alone.gap << ")\n";
    CHECK(r.end == rfTestEndText(RFT_DONE) && r.end == alone.end && r.tookMs == alone.tookMs && r.tookMs > 10000);
    CHECK(knocks > 80 && heard == 0);
    CHECK(r.keeps == alone.keeps && r.gap <= alone.gap + 300 && pg.keepsOther == 0);
  }

  // ============ 7. only under its address (2.0.0-rc.20)
  // A ".local" name is looked up by asking the network, and any machine there can
  // answer: first for a page of its own, then with the fox's address. The computer
  // on the cable then sends that page's requests here, with that name in them. Not
  // one of them gets the token or starts a test, not even with the right token in it.
  // The fox's own name (a 2 m fox) gets one answer: where the fox is.
  {
    boot();
    Page pg;
    pages.push_back(&pg);
    runUntil([&] { return pg.seq > 0 && !pg.token.empty() && !pg.pollBusy; }, 6000);
    pages.clear();
    runFor(100);
    const std::string rfTest = "kind=cwmsg2&full=1&rf=1&ack=antenna-v1&seq=" + std::to_string(pg.seq);
    auto under = [&](const std::string &name, const char *method, const char *path, const std::string &body) {
      int st = -1;
      auto x = browser.send(method, path, pg.token, body, 4000, [&](int s, const std::string &) { st = s; });
      for (size_t at = 0; (at = x->head.find("10.73.80.1", at)) != std::string::npos; at += name.size()) // Host and Origin
        x->head.replace(at, 10, name);
      CHECK(runUntil([&] { return st >= 0; }, 5000));
      return x->got;
    };
    for (const char *name : {"smartfox.local", "smartfox-2m.local", "SmartFOX-2M.local", "smartfox-80m.local", "evil.example"}) {
      const bool own = std::string(name).find("2") != std::string::npos;
      const struct {
        const char *method, *path;
        std::string body;
      } asks[] = {{"GET", "/", ""}, {"GET", "/api/state", ""}, {"GET", "/api/config", ""}, {"POST", "/api/test", rfTest}, {"POST", "/api/config", "junk"},
                  {"DELETE", "/api/files/demo.wav", ""}};
      for (auto &a : asks) {
        const std::string got = under(name, a.method, a.path, a.body);
        CHECK(got.find(pg.token) == std::string::npos && got.find("token\"") == std::string::npos && got.size() < 500);
        if (own)
          CHECK(got.compare(0, 20, "HTTP/1.1 302 Found\r\n") == 0 && got.find("\r\nLocation: http://10.73.80.1/\r\n") != std::string::npos &&
                got.find("\r\nContent-Length: 0\r\n") != std::string::npos && got.substr(got.size() - 4) == "\r\n\r\n");
        else
          CHECK(got.compare(0, 23, "HTTP/1.1 403 Forbidden\r") == 0 && got.find("Location") == std::string::npos);
      }
      runFor(3000);
      CHECK(rfMs == 0 && !testSeen && idleNow() && driveWrites == 0 && shimFiles.count("/demo.wav"));
    }
    // The same computer, at the address: the page, and that same test, which is still
    // to be had. Then a whole one from the page, to its end.
    CHECK(under("10.73.80.1", "GET", "/", "") == whole[0]);
    CHECK(under("10.73.80.1", "POST", "/api/test", rfTest).compare(0, 13, "HTTP/1.1 200 ") == 0);
    CHECK(runUntil([&] { return testTo != 0; }, 10000) && rfMs > 0);
    boot();
    Page at;
    pages.push_back(&at);
    Result r = play(at, "kind=cwmsg1&full=1");
    std::cout << "  the page at 10.73.80.1 after requests under other names: an RF test, " << r.end << " after " << r.tookMs << " ms\n";
    CHECK(r.end == rfTestEndText(RFT_DONE) && r.tookMs == alone.tookMs && r.tookMs > 10000);
  }

  std::cout << "An RF test through the fox's own web server, device glue and senders (regular firmware): " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

// The field payload, from Setup to the air (2.0.0-rc.15), once per firmware
// variant: a payload chosen through the real API (src/api.cpp) is written to
// config.txt; that file is read the way src/main.cpp reads it at start-up;
// and the fox's own interpreter (src/payload.cpp, runPayload) runs
// config.payload on the real RF gate and policy, with the real scheduler,
// under the conditions the main loop runs it. The Si5351, the USB stack,
// the drive and the audio players are fakes that record; time is simulated.
#include "api.h"
#include "band.h"
#include "config.h"
#include "cw.h"
#include "httpconn.h"
#include "leds.h"
#include "morse.h"
#include "payload.h"
#include "payloadcheck.h"
#include "pots.h"
#include "pwm.h"
#include "radiocw.h"
#include "rfgate.h"
#include "scheduler.h"
#include "sensors.h"
#include "si5351.h"
#include "storage.h"
#include "txfreq.h"
#include "mod.h"
#include "rtttl.h"
#include "simdevice.h"
#include <FatFS.h>
#include <iostream>

unsigned long shimMillis = 0;
ShimSerial Serial;
bool shimUsbConnected = false, shimUsbMounted = false, shimUsbSuspended = false;
Si5351 si5351;
Config config;

static int failures = 0, checks = 0;
#define CHECK(c)                                                                                  \
  do {                                                                                            \
    checks++;                                                                                     \
    if (!(c)) {                                                                                   \
      failures++;                                                                                 \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  " << #c << "\n";                 \
    }                                                                                             \
  } while (0)

// ---- what the interpreter needs besides the gate
static BandMode theBand = BAND_2M;
BandMode bandDetected() { return theBand; }
static LEDState led = LED_IDLE;
void ledSetState(LEDState s) { led = s; }
LEDState ledGetState() { return led; }
void ledTick() {}
static int rings = 0;
void ring(int) { rings++; delay(500); }
void busy(int) { delay(500); }
void congestion(int) { delay(500); }
static float batV = 3.9f, tempC = 24.6f;
float readBattery() { return batV; }
float readTemp() { return tempC; }
bool storageMine() { return true; }
static int toneHz = 0, toneDuty = 0; // pin 15, as src/pwm.cpp drives it
void audioIdle() { toneHz = toneDuty = 0; }
void audioTone(int hz, int duty) {
  toneHz = hz > 0 && duty > 0 ? hz : 0;
  toneDuty = toneHz ? duty : 0;
}
void audioTone(int hz) { audioTone(hz, 512); }
AudioTone audioToneNow() { return {toneHz, toneDuty}; }
// A file is a sound from its first sample to its last one. "quiet" has a second of
// silence after that, "gone" is not on the drive. The end of one is told to
// radiocw.cpp, as src/pwm.cpp does for every player.
static std::vector<std::string> played;
static bool fileSounds = false; // on pin 15, in the place of a tone
static void playFor(const char *path, unsigned long ms) {
  played.push_back(path);
  if (strstr(path, "gone"))
    return;
  audioIdle();
  auto until = [](unsigned long end) {
    while (shimMillis < end && !foxAbort())
      delay(5);
  };
  fileSounds = true;
  until(shimMillis + ms);
  fileSounds = false;
  const unsigned long quiet = strstr(path, "quiet") ? 1000 : 0;
  until(shimMillis + quiet);
  radioFileOver(quiet);
}
void playWAV(const char *p) { playFor(p, 2000); }
void playMOD(const char *p) { playFor(p, 2000); }
void playRTTTL(const char *p) { playFor(p, 2000); }
void playPWM() { playFor("/sample.wav", 2000); }
void radioPlayFile(const String &) {}
AudioEnd audioLastEnd() { return PLAYED_EOF; }

// Time on the air, and how much of it lay outside the slot or the window
// (looked at after every wait: a gate that is looked at every 5 ms may be that
// much late).
static unsigned long lastHook = 0, rfMs = 0, outsideMs = 0;
static unsigned long tone800Ms = 0;
static bool wasOpen = true;
static void hook() {
  unsigned long d = shimMillis - lastHook;
  lastHook = shimMillis;
  if (si5351.radiating()) {
    rfMs += d;
    if (toneHz == 800)
      tone800Ms += d;
    if (!wasOpen)
      outsideMs += d;
  }
  wasOpen = schedulerShouldTx();
}

// ---- the API, as tests.cpp drives it
static const uint8_t PAGE[] = {0x1f, 0x8b, 'p'};
struct Web {
  SimDevice dev;
  HttpPolicy policy;
  WebPage page{PAGE, sizeof(PAGE), "e", PAGE, sizeof(PAGE), "i"};
  FoxApi api;
  explicit Web(BandMode b) : dev(b), policy(pol(b)), api(dev, page, policy.token) {}
  static HttpPolicy pol(BandMode b) {
    HttpPolicy p;
    httpPolicyHosts(p, b == BAND_80M);
    p.port = 80;
    p.token = "synthetic-test-token";
    return p;
  }
  int post(const std::string &path, const std::string &body, std::string *out = nullptr) {
    std::string host = policy.hosts.size() ? std::string(policy.hosts[0].c_str()) : std::string("10.73.80.1");
    std::string req = "POST " + path + " HTTP/1.1\r\nHost: " + host + "\r\nOrigin: http://" + host + "\r\nX-Fox-Token: synthetic-test-token\r\nContent-Length: " +
                      std::to_string(body.size()) + "\r\n\r\n" + body;
    HttpConn c(api, policy);
    c.feed((const uint8_t *)req.data(), req.size());
    std::string got;
    uint8_t buf[512];
    size_t n;
    while ((n = c.pull(buf, sizeof(buf))) > 0)
      got.append((const char *)buf, n);
    if (out)
      *out = got;
    return got.size() > 12 ? atoi(got.c_str() + 9) : 0;
  }
};

static uint32_t fnv(const std::string &t) {
  uint32_t h = 2166136261UL;
  for (unsigned char c : t) {
    h ^= c;
    h *= 16777619UL;
  }
  return h;
}
static std::string sumOf(std::string t) {
  while (!t.empty() && isspace((unsigned char)t.back()))
    t.pop_back();
  char b[12];
  snprintf(b, sizeof(b), "%08lx", (unsigned long)fnv(t));
  return b;
}

// Morse timing as the senders make it.
struct Morse {
  unsigned long totalMs = 0, keyMs = 0;
  unsigned elements = 0;
};
static Morse morse(const String &t, unsigned long dit) {
  Morse m;
  for (int i = 0; i < (int)t.length(); i++) {
    if (t[i] == ' ')
      m.totalMs += 6 * dit;
    else if (const char *s = morseFor(t[i])) {
      for (; *s; s++) {
        m.totalMs += (*s == '.' ? dit : 3 * dit) + dit;
        m.keyMs += *s == '.' ? dit : 3 * dit;
        m.elements++;
      }
      m.totalMs += 2 * dit;
    }
  }
  return m;
}

static void setFreq(uint64_t centiHz) { rfHwTune(centiHz); }

// src/main.cpp, loadConfig() and setup(), as far as the transmitter goes.
static bool bootFrom(const std::string &configTxt, bool usb) {
  // A start clears the memory: what the senders know of a key that went up last
  // (radiocw.cpp) is gone after a text. Here the clock would come round to it.
  shimDelayHook = nullptr;
  radioText("E");
  shimMillis = 1000;
  si5351 = Si5351();
  shimUsbConnected = shimUsbMounted = usb;
  shimUsbSuspended = false;
  rfGateBegin();
  configDefaults(config, theBand, false);
  configParse(configTxt.c_str(), config);
  bool loaded = config.payload.length() > 0;
  ConfigIssues issues;
  bool sane = loaded && configRfSane(config, issues);
  rfGateSetConfig(config.txEnable, sane);
  long off = 0;
  if (!configTxOffset(config, off))
    off = 0;
  rfHwSetTxOffsetHz(off);
  cwSetKeying(theBand == BAND_80M ? CW_KEY_OUTPUT : CW_KEY_TONE);
  rfHwPrepare(mhzTextToCentiHz(config.fmFreq));
  ScheduleConfig sc;
  sc.ardfSlot = config.ardfSlot;
  sc.ardfCycleMin = config.ardfCycleMin;
  sc.idIntervalMin = config.idIntervalMin;
  sc.idCallsign = config.idCallsign;
  sc.runWindow = config.runWindow;
  sc.freqList = config.fmFreqList;
  sc.freqCycleSec = config.freqCycleSec;
  sc.currentTime = config.currentTime;
  schedulerSetWallEpoch(-1); // (a fox that starts has no clock but the one in its file)
  schedulerBegin(sc, setFreq);
  led = LED_IDLE;
  rings = 0;
  played.clear();
  toneHz = 0;
  shimDelayHook = hook;
  lastHook = shimMillis;
  rfMs = outsideMs = 0;
  wasOpen = schedulerShouldTx();
  cwKeyedReset();
  return sane;
}

// One turn of loop() in src/main.cpp, as far as the payload goes, with one
// pass of runField() in it. True: the payload was run. (The real main.cpp runs
// in main_tests.cpp; here one pass is looked at by itself.)
static bool slotOpenNow() { return rfPolicy().autonomous() && schedulerShouldTx(); }
static bool carrierDue = true;
static RfState lastState = RF_HOLD_BOOT;
static unsigned long armedSeenAt = 0; // when the loop first saw the field state (0: not yet)
static bool loopOnce() {
  schedulerTick();
  RfState state = rfGateTick();
  if (state == RF_ARMED_FIELD && !armedSeenAt)
    armedSeenAt = shimMillis;
  if (state != lastState) {
    if (!rfPolicy().outputAllowed())
      radioNoSignal();
    lastState = state;
    carrierDue = true;
  }
  if (state != RF_ARMED_FIELD) {
    delay(2);
    return false;
  }
  if (!schedulerShouldTx()) {
    rfCarrier(false);
    carrierDue = true;
    delay(200);
    return false;
  }
  rfRunBegin(slotOpenNow);
  if (carrierDue && theBand == BAND_2M)
    radioSignal();
  runPayload(config.payload.c_str());
  carrierDue = foxAbort() || rfCarrierWanted();
  radioNoSignal();
  rfRunEnd();
  return true;
}

// ------------------------------------------------ standing alone (rc.16)
// When a fox that is switched on starts to transmit by itself, and when it
// does not: the production gate, policy and scheduler, with the main loop's
// conditions. Times are the simulated clock's: bootFrom() starts at 1000, a
// second after power-on, and slots and a clock from config.txt count from
// power-on (2.0.0-rc.20).
static const unsigned long BOOT_AT = 1000;
struct Seen {
  bool armed = false, ran = false;
  unsigned long armedAt = 0, ranAt = 0, firstRfAt = 0;
};
static unsigned long firstRfAt = 0;
static void (*atEachStep)() = nullptr;
static void watchHook() {
  hook();
  if (!firstRfAt && si5351.radiating())
    firstRfAt = shimMillis;
  if (atEachStep)
    atEachStep();
}
// Runs the loop until the payload was run once, or until "until".
static Seen watch(unsigned long until) {
  Seen o;
  firstRfAt = 0;
  shimDelayHook = watchHook;
  lastState = RF_HOLD_BOOT;
  armedSeenAt = 0;
  while (shimMillis < until && !o.ran) {
    unsigned long t = shimMillis;
    if (loopOnce()) {
      o.ran = true;
      o.ranAt = t;
    }
  }
  o.armed = armedSeenAt != 0;
  o.armedAt = armedSeenAt;
  o.firstRfAt = firstRfAt;
  shimDelayHook = hook;
  atEachStep = nullptr;
  return o;
}
static std::string withKey(std::string t, const std::string &key, const std::string &value) {
  size_t at = t.find("\n" + key + ":");
  if (at == std::string::npos)
    return key + ": " + value + "\n" + t;
  t.replace(at + 1, t.find('\n', at + 1) - at - 1, key + ": " + value);
  return t;
}
static unsigned long eventAt = 0, event2At = 0;

// "saved": a configuration with transmitting enabled and a payload; "fresh":
// the config.txt a new fox has.
static void testStandalone(const std::string &saved, const std::string &fresh, bool is80) {
  const bool fieldCapable = !SMARTFOX_RF_INHIBIT && !SMARTFOX_RF_MANUAL;
  const RfState benchIdle = SMARTFOX_RF_INHIBIT ? RF_HOLD_INHIBIT : RF_HOLD_MANUAL;
  auto silent = [&](const Seen &o) { return !o.armed && !o.ran && o.firstRfAt == 0 && rfMs == 0 && si5351.enables == 0 && cwKeyed() == 0 && played.empty(); };
  const std::string quick = withKey(saved, "payload", "|\n  " + std::string(is80 ? "cwmsg2\n  wait 5\n  id" : "signal\n  cwmsg2\n  wait 5\n  id"));
  (void)quick;

  // ---- no computer at power-on: the start-up hold, and then the payload
  {
    CHECK(bootFrom(saved, false));
    Seen o = watch(600000);
    if (fieldCapable) {
      // armed when the 15 s are over, not before and not later; the payload
      // starts in that same turn of the loop
      CHECK(o.armed && o.armedAt >= BOOT_AT + RF_BOOT_HOLD_MS && o.armedAt <= BOOT_AT + RF_BOOT_HOLD_MS + 4);
      CHECK(o.ran && o.ranAt == o.armedAt);
      // on the air with the payload's first step: 0.3 s later (the pause the
      // senders begin with)
      CHECK(o.firstRfAt >= o.armedAt && o.firstRfAt <= o.armedAt + 400);
    } else
      CHECK(silent(o) && rfGateTick() == benchIdle);
  }
  // ---- a charger or power bank (power, no host): the same
  {
    CHECK(bootFrom(saved, false));
    shimUsbSuspended = true; // (and a bus that is suspended is no host either)
    Seen o = watch(600000);
    CHECK(fieldCapable ? o.ran && o.ranAt <= BOOT_AT + RF_BOOT_HOLD_MS + 4 : silent(o));
    shimUsbSuspended = false;
  }
  // ---- a sleeping computer on the cable from power-on on: no host
  {
    CHECK(bootFrom(saved, true));
    shimUsbSuspended = true;
    Seen o = watch(600000);
    CHECK(fieldCapable ? o.ran && o.ranAt <= BOOT_AT + RF_BOOT_HOLD_MS + 4 : silent(o));
    shimUsbSuspended = false;
  }
  // ---- a computer at power-on: held for as long as it is there...
  {
    CHECK(bootFrom(saved, true));
    Seen o = watch(900000);
    CHECK(silent(o) && rfGateTick() == (fieldCapable ? RF_HOLD_USB : benchIdle));
  }
  // ... and unplugged later: 10 s after the unplugging
  for (unsigned long unplug : {40000UL, 200000UL}) {
    CHECK(bootFrom(saved, true));
    eventAt = unplug;
    atEachStep = [] {
      if (shimMillis >= eventAt)
        shimUsbConnected = shimUsbMounted = false;
    };
    Seen o = watch(900000);
    if (fieldCapable) {
      // (10 s from the last moment the computer was seen: the loop looks every 2 ms)
      CHECK(o.ran && o.armedAt + 4 >= unplug + RF_USB_RELEASE_MS && o.armedAt <= unplug + RF_USB_RELEASE_MS + 10 && o.firstRfAt >= o.armedAt);
    } else
      CHECK(silent(o) && rfGateTick() == benchIdle);
  }
  // ... unplugged within the first seconds: both waits hold, the later one decides
  {
    CHECK(bootFrom(saved, true));
    eventAt = 3000;
    atEachStep = [] {
      if (shimMillis >= eventAt)
        shimUsbConnected = shimUsbMounted = false;
    };
    Seen o = watch(900000);
    if (fieldCapable)
      CHECK(o.ran && o.armedAt >= BOOT_AT + RF_BOOT_HOLD_MS && o.armedAt >= 3000 + RF_USB_RELEASE_MS && o.armedAt <= BOOT_AT + RF_BOOT_HOLD_MS + 10);
    else
      CHECK(silent(o));
  }
  // ---- a computer plugged in during the hold: nothing
  {
    CHECK(bootFrom(saved, false));
    eventAt = 9000;
    atEachStep = [] {
      if (shimMillis >= eventAt)
        shimUsbConnected = shimUsbMounted = true;
    };
    Seen o = watch(900000);
    CHECK(silent(o));
  }
  // ---- plugged in while it transmits, unplugged again: off at once, and
  // back 10 s after the unplugging, with the payload from its start
  if (fieldCapable) {
    CHECK(bootFrom(saved, false));
    eventAt = 40000;
    event2At = 100000;
    static unsigned long offAt, onAgainAt;
    offAt = onAgainAt = 0;
    atEachStep = [] {
      if (shimMillis >= eventAt && shimMillis < event2At)
        shimUsbConnected = shimUsbMounted = true;
      else if (shimMillis >= event2At)
        shimUsbConnected = shimUsbMounted = false;
      if (shimMillis >= eventAt && !offAt && !si5351.radiating())
        offAt = shimMillis;
      if (shimMillis >= event2At && !onAgainAt && si5351.radiating())
        onAgainAt = shimMillis;
    };
    Seen o = watch(900000); // the first pass, cut short by the computer
    CHECK(o.ran && shimMillis >= 40000 && shimMillis <= 40000 + 2000);
    void (*keep)() = [] {
      if (shimMillis >= eventAt && shimMillis < event2At)
        shimUsbConnected = shimUsbMounted = true;
      else if (shimMillis >= event2At)
        shimUsbConnected = shimUsbMounted = false;
      if (shimMillis >= eventAt && !offAt && !si5351.radiating())
        offAt = shimMillis;
      if (shimMillis >= event2At && !onAgainAt && si5351.radiating())
        onAgainAt = shimMillis;
    };
    atEachStep = keep;
    size_t keyedBefore = cwKeyed();
    Seen again = watch(900000);
    CHECK(offAt >= 40000 && offAt <= 40000 + 10);
    CHECK(again.ran && again.ranAt + 4 >= 100000 + RF_USB_RELEASE_MS && again.ranAt <= 100000 + RF_USB_RELEASE_MS + 210);
    CHECK(onAgainAt + 4 >= 100000 + RF_USB_RELEASE_MS && onAgainAt <= 100000 + RF_USB_RELEASE_MS + 600 && cwKeyed() > keyedBefore);
  }
  // ---- what keeps a fox silent for good: each of these alone
  {
    // transmitting not enabled
    CHECK(bootFrom(withKey(saved, "txEnable", "false"), false));
    Seen o = watch(900000);
    CHECK(silent(o) && rfGateTick() == (fieldCapable ? RF_HOLD_DISABLED : benchIdle));
    // a new fox: its own config.txt
    bootFrom(fresh, false);
    CHECK(!config.txEnable);
    o = watch(900000);
    CHECK(silent(o) && rfGateTick() == (fieldCapable ? RF_HOLD_DISABLED : benchIdle));
    // no config.txt at all (the defaults; nothing to send either)
    bootFrom("", false);
    o = watch(900000);
    CHECK(silent(o));
    // enabled, but a frequency outside the band
    CHECK(!bootFrom(withKey(saved, "fmFreq", is80 ? "\"7.0300\"" : "\"150.0000\""), false));
    o = watch(900000);
    CHECK(silent(o) && (rfGateTick() == (fieldCapable ? RF_HOLD_CONFIG : benchIdle) || (SMARTFOX_RF_MANUAL && rfGateTick() == RF_HOLD_CONFIG)));
    // the battery under its cutoff, seen during the hold
    CHECK(bootFrom(saved, false));
    eventAt = 5000;
    atEachStep = [] {
      if (shimMillis >= eventAt)
        rfGateBatteryCutoff();
    };
    o = watch(900000);
    CHECK(silent(o) && (rfGateTick() == (fieldCapable ? RF_HOLD_BATTERY : benchIdle) || (SMARTFOX_RF_MANUAL && rfGateTick() == RF_HOLD_BATTERY)));
  }
  // ... and the battery going under while it transmits: off, and it stays off
  if (fieldCapable) {
    CHECK(bootFrom(saved, false));
    eventAt = 40000;
    atEachStep = [] {
      if (shimMillis >= eventAt)
        rfGateBatteryCutoff();
    };
    Seen o = watch(900000);
    CHECK(o.ran && shimMillis >= 40000 && shimMillis <= 40000 + 2000 && !si5351.radiating());
    unsigned long rfBefore = rfMs;
    o = watch(900000);
    CHECK(!o.ran && rfMs == rfBefore && rfGateTick() == RF_HOLD_BATTERY);
  }
  // ---- the schedule: after the hold, it decides
  if (fieldCapable) {
    // a run window without a clock: the window cannot be kept, the fox transmits
    CHECK(bootFrom(withKey(saved, "runWindow", "\"10:00-11:00\""), false));
    Seen o = watch(900000);
    CHECK(o.ran && o.ranAt <= BOOT_AT + RF_BOOT_HOLD_MS + 4);
    // with the clock, a minute and a half before the window: armed after
    // the hold, silent until the window opens
    CHECK(bootFrom(withKey(withKey(saved, "runWindow", "\"10:00-11:00\""), "currentTime", "\"2026-06-01 09:58:30\""), false));
    o = watch(900000);
    CHECK(o.armed && o.armedAt <= BOOT_AT + RF_BOOT_HOLD_MS + 4 && o.ran);
    CHECK(o.ranAt >= 90000 && o.ranAt <= 90000 + 200 && o.firstRfAt >= 90000 && outsideMs == 0);
    // with the clock, after the window: nothing that day
    CHECK(bootFrom(withKey(withKey(saved, "runWindow", "\"10:00-11:00\""), "currentTime", "\"2026-06-01 11:00:30\""), false));
    o = watch(3600000);
    CHECK(o.armed && !o.ran && o.firstRfAt == 0 && rfMs == 0 && cwKeyed() == 0);
    // inside the window: at once
    CHECK(bootFrom(withKey(withKey(saved, "runWindow", "\"10:00-11:00\""), "currentTime", "\"2026-06-01 10:30:00\""), false));
    o = watch(900000);
    CHECK(o.ran && o.ranAt <= BOOT_AT + RF_BOOT_HOLD_MS + 4);
    // an ARDF slot: slots count from power-on; slot 1 of 5 starts after the
    // hold (15 s of its first minute are gone), slot 3 two minutes in
    CHECK(bootFrom(withKey(saved, "ardfSlot", "1"), false));
    o = watch(900000);
    CHECK(o.ran && o.ranAt <= BOOT_AT + RF_BOOT_HOLD_MS + 4 && shimMillis <= 60000 + 25 && outsideMs <= RF_GATE_SLICE_MS);
    CHECK(bootFrom(withKey(saved, "ardfSlot", "3"), false));
    o = watch(900000);
    CHECK(o.armed && o.armedAt <= BOOT_AT + RF_BOOT_HOLD_MS + 4 && o.ran && o.ranAt >= 120000 && o.ranAt <= 120000 + 200 && o.firstRfAt >= 120000 && outsideMs <= RF_GATE_SLICE_MS);
    // the hold of a computer outlasts the slot: free in slot 2, silent until
    // the fox's own slot comes round again
    CHECK(bootFrom(withKey(saved, "ardfSlot", "1"), true));
    eventAt = 55000;
    atEachStep = [] {
      if (shimMillis >= eventAt)
        shimUsbConnected = shimUsbMounted = false;
    };
    o = watch(900000);
    CHECK(o.armed && o.armedAt + 4 >= 65000 && o.armedAt <= 65000 + 10 && o.ran && o.ranAt >= 300000 && o.ranAt <= 300000 + 200 && o.firstRfAt >= 300000);
  }
  // ---- an RF test from the web page arms nothing: stopped, or lost, the
  // fox is where it was (held by the computer); only unplugging releases it
  if (rfTestCapable()) {
    for (int lost = 0; lost < 2; lost++) {
      CHECK(bootFrom(saved, true));
      Seen o = watch(30000);
      CHECK(silent(o));
      CHECK(rfTestStart(RFK_ID, 30) == RFR_OK && rfPolicy().rfTest());
      if (lost) {
        for (int i = 0; i < 4000 && rfPolicy().rfTest(); i++)
          delay(2), rfGateTick();
        CHECK(rfPolicy().rfTestEnd() == RFT_SILENT);
      } else {
        delay(1000);
        rfTestStop(RFT_STOPPED);
      }
      rfTestRunEnded();
      CHECK(!rfPolicy().rfTest());
      unsigned long rfBefore = rfMs;
      o = watch(900000);
      CHECK(!o.armed && !o.ran && o.firstRfAt == 0 && rfMs == rfBefore && rfGateTick() == (SMARTFOX_RF_MANUAL ? RF_HOLD_MANUAL : RF_HOLD_USB));
    }
  }
}

// The carrier in and after a text, on 80 m, where it is the keying. What the plan
// says of the pause after it is what goes on the air (2.0.0-rc.20):
// - a message without one character that has a Morse code ("+", "!"; saving it
//   says so) leaves no carrier on for the pause. It stayed on to the end of the
//   pause, up to an hour;
// - "cw1" is key down until the next step that sends Morse, also when that one
//   has nothing to send: an empty message, no callsign, no usable reading;
// - the first Morse element switches the carrier on, not the spaces and the
//   skipped characters before it.
// On 2 m the carrier stays on through a pause, after every one of these.
// A text with an element in it that follows "cw1" begins 700 ms later, on both
// bands: testTextAfterKeyDown().
static void testCarrierOfAText() {
  const bool is80 = theBand == BAND_80M;
  unsigned long took = 0;
  bool planRf = false; // what the plan says of "wait 20"
  // One pass of a payload with these messages, from the page to the air.
  auto pass = [&](const std::string &msg1, const std::string &msg2, const std::string &lines, const std::string &call = "ON0FOX") {
    Web web(theBand);
    shimMillis = 500000;
    std::string &file = web.dev.files["config.txt"];
    char rev[12];
    snprintf(rev, sizeof(rev), "%08lx", (unsigned long)fnv(file));
    // (without a callsign the page does not save "transmitting enabled": that
    // takes a config.txt written on the drive)
    std::string t = withKey(file, "txEnable", call.empty() ? "false" : "true");
    t = withKey(t, "cwWPM", "12");
    t = withKey(t, "idCallsign", "\"" + call + "\"");
    t = withKey(t, "idIntervalMin", "0");
    t = withKey(t, "cwMessage1", "\"" + msg1 + "\"");
    t = withKey(t, "cwMessage2", "\"" + msg2 + "\"");
    t = t.substr(0, t.find("\npayload:")) + "\npayload: |\n" + lines; // (the last key of the file)
    std::string reply;
    CHECK(web.post(std::string("/api/config?rev=") + rev, t, &reply) == 200 && reply.find("\"saved\":true") != std::string::npos);
    // what the page says: the warning, and the pause
    for (const std::string &m : {msg1, msg2})
      CHECK((reply.find("has no Morse code and is skipped: " + m + "\"") != std::string::npos) == (m == "+" || m == "!"));
    const std::string wait = "\"text\":\"wait 20\",\"kind\":\"wait\",\"ms\":20000,\"rf\":";
    planRf = reply.find(wait + "true") != std::string::npos;
    CHECK(planRf != (reply.find(wait + "false") != std::string::npos));
    // what the fox does
    CHECK(bootFrom(withKey(file, "txEnable", "true"), false));
    lastState = RF_HOLD_BOOT;
    tone800Ms = 0;
    bool ran = false;
    unsigned long t0 = 0;
    for (int i = 0; i < 60000 && !ran; i++) {
      t0 = shimMillis;
      ran = loopOnce();
    }
    took = shimMillis - t0;
    CHECK(ran && !si5351.radiating());
  };
  const Morse temp = morse("T 25 C", 100), bat = morse("B 3.9 V", 100), id = morse("ON0FOX", 100);
  struct {
    const char *msg1, *msg2, *lines;
    unsigned long ms, on80; // the pass, and the carrier in it on 80 m (12 wpm: a dit is 100 ms)
    unsigned keyed;
    bool planRf80 = false; // the plan has RF in "wait 20", on 80 m
    const char *call = "ON0FOX";
    bool readings = true;
  } passes[] = {
      {"+", "", "  cwmsg1\n  wait 20\n", 20000, 0, 0},
      {"!", "", "  cwmsg1\n  wait 20\n", 20000, 0, 0},
      // the shortest element there is: keyed as ever, by itself, twice, and
      // before and after a message that has none
      {"E", "", "  cwmsg1\n  wait 20\n", 20400, 100, 1},
      {"E", "+", "  cwmsg1\n  cwmsg1\n  cwmsg2\n  wait 20\n", 20800, 200, 2},
      {"+", "E", "  cwmsg1\n  cwmsg2\n  wait 20\n", 20400, 100, 1},
      // key down until the next text: one without an element, one with, ...
      {"+", "", "  cw1\n  cwmsg1\n  wait 20\n", 20000, 0, 1},
      {"E", "", "  cw1\n  cwmsg1\n  wait 20\n", 700 + 20400, 100, 2},
      {"E", "", "  cw1\n  id\n  wait 20\n", 700 + 20000 + id.totalMs, id.keyMs, 1 + id.elements},
      {"E", "", "  cw1\n  temp\n  wait 20\n", 700 + 20000 + temp.totalMs, temp.keyMs, 1 + temp.elements},
      {"E", "", "  cw1\n  bat\n  wait 20\n", 700 + 20000 + bat.totalMs, bat.keyMs, 1 + bat.elements},
      // ... and one with nothing in it
      {"E", "", "  cw1\n  cwmsg2\n  wait 20\n", 20000, 0, 1},
      {"E", "", "  cw1\n  id\n  wait 20\n", 20000, 0, 1, false, ""},
      {"E", "", "  cw1\n  temp\n  wait 20\n", 20000, 0, 1, false, "ON0FOX", false},
      {"E", "", "  cw1\n  bat\n  wait 20\n", 20000, 0, 1, false, "ON0FOX", false},
      // without a text after it, and up to a text after the pause
      {"E", "", "  cw1\n  wait 20\n", 20000, 20000, 1, true},
      {"E", "", "  cw1\n  wait 20\n  cwmsg2\n  wait 5\n", 25000, 20000, 1, true},
      // silent until the first element
      {"! E", "", "  cwmsg1\n  wait 20\n", 21000, 100, 1},
      {"+ +", "", "  cwmsg1\n  wait 20\n", 20600, 0, 0},
      {"+ + + + E", "", "  cwmsg1\n  wait 20\n", 22800, 100, 1},
      {"E E", "", "  cwmsg1\n  wait 20\n", 21400, 200, 2},
      {"E", "! E", "  cw1\n  cwmsg2\n  wait 20\n", 700 + 21000, 100, 2},
  };
  for (auto &p : passes) {
    if (!p.readings)
      batV = tempC = NAN;
    pass(p.msg1, p.msg2, p.lines, p.call);
    CHECK(took == p.ms && rfMs == (is80 ? p.on80 : p.ms) && cwKeyed() == p.keyed);
    CHECK(planRf == (!is80 || p.planRf80));
    batV = 3.9f, tempC = 24.6f;
  }
  // a reading, and the callsign, with the carrier off before them: off again after
  // them (2 m), for the fox and in the plan. (An RF test: cw_tests.cpp)
  if (!is80)
    for (auto &t : {std::make_pair("temp", temp), std::make_pair("bat", bat), std::make_pair("id", id)}) {
      pass("E", "", std::string("  nosignal\n  ") + t.first + "\n  wait 20\n");
      CHECK(took == t.second.totalMs + 20000 && rfMs == t.second.totalMs && !planRf);
    }
  // a tone after such a message: on the carrier that stayed on (2 m); 80 m
  // skips the line and stays silent
  pass("+", "", "  cwmsg1\n  tone 800 500\n  wait 20\n");
  CHECK(is80 ? took == 20000 && rfMs == 0 && tone800Ms == 0 : took == 20500 && rfMs == 20500 && tone800Ms == 500);
}

// A text that comes while the key is down, or the moment it went up (2.0.0-rc.20).
// "cw1" holds the key: the carrier on 80 m, a tone on it on 2 m. The first element
// was lost in that key-down, and ON0FOX went out as MN0FOX. What is on the air is
// read back here from nothing but how long it is on and off, as a listener has it.
static std::vector<std::pair<bool, unsigned long>> onOff;
static unsigned long onOffSince = 0;
static int lastToneHz = 0, lastToneDuty = 0;
static void listen() {
  const bool on = si5351.radiating() && (theBand == BAND_80M || toneHz > 0 || fileSounds);
  const unsigned long d = shimMillis - onOffSince;
  onOffSince = shimMillis;
  if (d && !onOff.empty() && onOff.back().first == on)
    onOff.back().second += d;
  else if (d)
    onOff.push_back({on, d});
  if (on && toneHz)
    lastToneHz = toneHz, lastToneDuty = toneDuty;
  hook();
}
static void listenFromHere() {
  onOff.clear();
  onOffSince = shimMillis;
  lastToneHz = lastToneDuty = 0;
  shimDelayHook = listen;
}
// At 12 wpm (a dit is 100 ms). "[5000]": on for longer than any element, "(5300)":
// off for longer than between two words, "~": a sign that is no letter.
static std::string heard() {
  std::string text, sign;
  auto letter = [&] {
    if (sign.empty())
      return;
    char is = '~';
    for (char c = 33; c < 96; c++)
      if (morseFor(c) && sign == morseFor(c))
        is = c;
    text += is;
    sign.clear();
  };
  for (auto &r : onOff) {
    if (r.first && r.second < 500) {
      sign += r.second < 200 ? '.' : '-';
      continue;
    }
    if (r.first || r.second > 200)
      letter();
    if (r.first)
      text += "[" + std::to_string(r.second) + "]";
    else if (r.second >= 2000)
      text += "(" + std::to_string(r.second) + ")";
    else if (r.second > 500)
      text += ' ';
  }
  letter();
  return text;
}

static void testTextAfterKeyDown() {
  const bool is80 = theBand == BAND_80M;
  const std::string fresh = Web(theBand).dev.files["config.txt"];
  unsigned long took = 0; // the first pass
  auto play = [&](const std::string &lines, int passes, const char *idEvery, const char *volume) {
    std::string t = withKey(fresh, "txEnable", "true");
    t = withKey(t, "cwWPM", "12");
    t = withKey(t, "cwFreq", "\"750\"");
    t = withKey(t, "cwVolume", volume);
    t = withKey(t, "idCallsign", "\"ON0FOX\"");
    t = withKey(t, "idIntervalMin", idEvery);
    t = withKey(t, "cwMessage1", "\"+\"");
    t = withKey(t, "cwMessage2", "\"MOE\"");
    t = withKey(t, "cwMessage3", "\"E\"");
    CHECK(bootFrom(t.substr(0, t.find("\npayload:")) + "\npayload: |\n" + lines, false));
    lastState = RF_HOLD_BOOT;
    while (rfGateTick() != RF_ARMED_FIELD)
      delay(2);
    listenFromHere();
    for (int i = 0; i < passes; i++) {
      const unsigned long t0 = shimMillis;
      CHECK(loopOnce());
      if (i == 0)
        took = shimMillis - t0;
    }
    shimDelayHook = hook;
    return heard();
  };
  const unsigned long id = morse("ON0FOX", 100).totalMs, moe = morse("MOE", 100).totalMs, e = 400;
  batV = 3.7f; // what the plan takes for "bat" and "temp"
  const struct {
    const char *lines;
    int passes;
    const char *onAir;
    unsigned long ms; // the first pass
  } heardAs[] = {
      // the key is down
      {"  cw1\n  wait 5\n  id\n  wait 5\n", 1, "[5000] ON0FOX(5300)", 10700 + id},
      {"  cw1\n  wait 5\n  cwmsg2\n  wait 5\n", 1, "[5000] MOE(5300)", 10700 + moe},
      {"  cw1\n  wait 5\n  cwmsg3\n  wait 5\n", 1, "[5000] E(5300)", 10700 + e},
      {"  cw1\n  wait 5\n  temp\n  wait 5\n", 1, "[5000] T 25 C(5300)", 10700 + morse("T 25 C", 100).totalMs},
      {"  cw1\n  wait 5\n  bat\n  wait 5\n", 1, "[5000] B 3.7 V(5300)", 10700 + morse("B 3.7 V", 100).totalMs},
      {"  repeat 2\n  id\n  cw1\n  wait 5\n  end\n  cw0\n  wait 5\n", 1, "ON0FOX[5000] ON0FOX[5000](5000)", 15700 + 2 * id},
      // it went up just now: with "cw0", with a message that has no Morse in it,
      // with "nosignal" (which 80 m skips), and because the pass was over
      {"  cw1\n  wait 5\n  cw0\n  id\n  wait 5\n", 1, "[5000] ON0FOX(5300)", 10700 + id},
      {"  cw1\n  wait 5\n  cwmsg1\n  id\n  wait 5\n", 1, "[5000] ON0FOX(5300)", 10700 + id},
      {"  cw1\n  wait 5\n  nosignal\n  id\n  signal\n  wait 5\n", 1, "[5000] ON0FOX(5300)", 10700 + id},
      {"  id\n  wait 5\n  cw1\n  wait 5\n", 3, "ON0FOX(5300)[5000] ON0FOX(5300)[5000] ON0FOX(5300)[5000]", 10000 + id},
      // everything else begins at once, as it did: no key was held, or it has been
      // up for a second
      {"  id\n  wait 5\n", 2, "ON0FOX(5300)ON0FOX(5300)", 5000 + id},
      {"  cwmsg2\n  id\n  wait 5\n", 1, "MOEON0FOX(5300)", 5000 + moe + id},
      {"  cw0\n  id\n  wait 5\n", 1, "ON0FOX(5300)", 5000 + id},
      {"  wait 5\n  id\n  wait 5\n", 1, "(5000)ON0FOX(5300)", 10000 + id},
      {"  cw1\n  wait 5\n  cw0\n  wait 1\n  id\n  wait 5\n", 1, "[5000] ON0FOX(5300)", 11000 + id},
      {"  cw1\n  wait 5\n  cw0\n  wait 3\n  id\n  wait 5\n", 1, "[5000](3000)ON0FOX(5300)", 13000 + id},
  };
  for (auto &h : heardAs) {
    const std::string got = play(h.lines, h.passes, "0", "100");
    if (got != h.onAir)
      std::cerr << "  " << (is80 ? "80 m" : "2 m") << ", on the air: " << got << "\n";
    CHECK(got == h.onAir && took == h.ms);
    // and the plan on the page has that time (a loop: as in its first round)
    PayloadPlan plan;
    ConfigIssues is;
    payloadAnalyze(config, theBand, plan, is);
    CHECK(!configHasErrors(is) && (unsigned long)plan.totalMs == (strstr(h.lines, "repeat") ? took - 700 : took));
  }
  // 2 m without a tone (cwVolume 0): "cw1" is a carrier like any other there
  play("  cw1\n  wait 5\n  id\n  wait 5\n", 1, "0", "0");
  CHECK(took == 10000 + id + (is80 ? 700 : 0));

  // The sound of "tone", "homing" and an audio file (2 m; 80 m skips these lines) is a
  // key-down that ends by itself. A text right after it lost its first element in it,
  // too: ON0FOX was heard as MN0FOX. One that follows silence begins at once, as it did.
  const struct {
    const char *lines;
    int passes;
    const char *on2;
    unsigned long ms2; // the first pass
    const char *on80;
    unsigned long ms80;
    unsigned long more = 0; // 2 m: longer than the plan has it ("homing" ends with a step of 180 ms, a loop is as in its first round, no file has a time there)
  } sounds[] = {
      {"  tone 800 2000\n  id\n  wait 5\n", 1, "[2000] ON0FOX(5300)", 7700 + id, "ON0FOX(5300)", 5000 + id},
      {"  tone 750 2000\n  id\n  wait 5\n", 1, "[2000] ON0FOX(5300)", 7700 + id, "ON0FOX(5300)", 5000 + id}, // (as high as the callsign)
      {"  tone 800 2000\n  cwmsg2\n  wait 5\n", 1, "[2000] MOE(5300)", 7700 + moe, "MOE(5300)", 5000 + moe},
      {"  tone 800 2000\n  temp\n  wait 5\n", 1, "[2000] T 25 C(5300)", 7700 + morse("T 25 C", 100).totalMs, "T 25 C(5300)", 5000 + morse("T 25 C", 100).totalMs},
      {"  tone 800 2000\n  bat\n  wait 5\n", 1, "[2000] B 3.7 V(5300)", 7700 + morse("B 3.7 V", 100).totalMs, "B 3.7 V(5300)", 5000 + morse("B 3.7 V", 100).totalMs},
      {"  homing 2\n  id\n  wait 5\n", 1, "[2160] ON0FOX(5300)", 7860 + id, "ON0FOX(5300)", 5000 + id, 160},
      {"  homing 2\n  cwmsg2\n  wait 5\n", 1, "[2160] MOE(5300)", 7860 + moe, "MOE(5300)", 5000 + moe, 160},
      {"  cw1\n  wait 5\n  tone 800 2000\n  id\n  wait 5\n", 1, "[7000] ON0FOX(5300)", 12700 + id, "[5000] ON0FOX(5300)", 10700 + id},
      {"  tone 800 2000\n  nosignal\n  id\n  signal\n  wait 5\n", 1, "[2000] ON0FOX(5300)", 7700 + id, "ON0FOX(5300)", 5000 + id},
      // the pass is over, or the round of a loop
      {"  id\n  wait 5\n  tone 800 2000\n", 3, "ON0FOX(5300)[2000] ON0FOX(5300)[2000] ON0FOX(5300)[2000]", 7000 + id, "ON0FOX(5300)ON0FOX(5300)ON0FOX(5300)", 5000 + id},
      {"  repeat 2\n  id\n  tone 800 2000\n  end\n  wait 5\n", 1, "ON0FOX[2000] ON0FOX[2000](5000)", 9700 + 2 * id, "ON0FOXON0FOX(5300)", 5000 + 2 * id, 700},
      // silence in between, or nothing but silence
      {"  tone 800 2000\n  wait 1\n  id\n  wait 5\n", 1, "[2000] ON0FOX(5300)", 8000 + id, " ON0FOX(5300)", 6000 + id},
      {"  tone 800 2000\n  wait 3\n  id\n  wait 5\n", 1, "[2000](3000)ON0FOX(5300)", 10000 + id, "(3000)ON0FOX(5300)", 8000 + id},
      {"  homing 2\n  wait 3\n  id\n  wait 5\n", 1, "[2160](3000)ON0FOX(5300)", 10160 + id, "(3000)ON0FOX(5300)", 8000 + id, 160},
      {"  nosignal\n  tone 800 2000\n  id\n  signal\n  wait 5\n", 1, "(2000)ON0FOX(5300)", 7000 + id, "ON0FOX(5300)", 5000 + id},
      {"  nosignal\n  homing 2\n  id\n  signal\n  wait 5\n", 1, "(2160)ON0FOX(5300)", 7160 + id, "ON0FOX(5300)", 5000 + id, 160},
      {"  tone 800 0\n  id\n  wait 5\n", 1, "ON0FOX(5300)", 5000 + id, "ON0FOX(5300)", 5000 + id},
      {"  homing 0\n  id\n  wait 5\n", 1, "ON0FOX(5300)", 5000 + id, "ON0FOX(5300)", 5000 + id},
      // an audio file, whatever plays it and whatever text comes next
      {"  play beep.wav\n  id\n  wait 5\n", 1, "[2000] ON0FOX(5300)", 7700 + id, "ON0FOX(5300)", 5000 + id, 2000},
      {"  play beep.mod\n  id\n  wait 5\n", 1, "[2000] ON0FOX(5300)", 7700 + id, "ON0FOX(5300)", 5000 + id, 2000},
      {"  play beep.rtttl\n  cwmsg2\n  wait 5\n", 1, "[2000] MOE(5300)", 7700 + moe, "MOE(5300)", 5000 + moe, 2000},
      {"  random *.wav\n  temp\n  wait 5\n", 1, "[2000] T 25 C(5300)", 7700 + morse("T 25 C", 100).totalMs, "T 25 C(5300)", 5000 + morse("T 25 C", 100).totalMs, 2000},
      {"  pwm\n  bat\n  wait 5\n", 1, "[2000] B 3.7 V(5300)", 7700 + morse("B 3.7 V", 100).totalMs, "B 3.7 V(5300)", 5000 + morse("B 3.7 V", 100).totalMs, 2000},
      {"  cw1\n  wait 5\n  play beep.wav\n  id\n  wait 5\n", 1, "[7000] ON0FOX(5300)", 12700 + id, "[5000] ON0FOX(5300)", 10700 + id, 2000},
      {"  tone 800 2000\n  play beep.wav\n  id\n  wait 5\n", 1, "[4000] ON0FOX(5300)", 9700 + id, "ON0FOX(5300)", 5000 + id, 2000},
      {"  play beep.wav\n  play gone.wav\n  id\n  wait 5\n", 1, "[2000] ON0FOX(5300)", 7700 + id, "ON0FOX(5300)", 5000 + id, 2000},
      {"  play beep.wav\n  nosignal\n  id\n  signal\n  wait 5\n", 1, "[2000] ON0FOX(5300)", 7700 + id, "ON0FOX(5300)", 5000 + id, 2000},
      {"  id\n  wait 5\n  play beep.wav\n", 3, "ON0FOX(5300)[2000] ON0FOX(5300)[2000] ON0FOX(5300)[2000]", 7000 + id, "ON0FOX(5300)ON0FOX(5300)ON0FOX(5300)", 5000 + id, 2000},
      {"  repeat 2\n  id\n  play beep.wav\n  end\n  wait 5\n", 1, "ON0FOX[2000] ON0FOX[2000](5000)", 9700 + 2 * id, "ON0FOXON0FOX(5300)", 5000 + 2 * id, 4700},
      // silence after it, or in it, or nothing that was heard
      {"  play beep.wav\n  wait 1\n  id\n  wait 5\n", 1, "[2000] ON0FOX(5300)", 8000 + id, " ON0FOX(5300)", 6000 + id, 2000},
      {"  play beep.wav\n  wait 3\n  id\n  wait 5\n", 1, "[2000](3000)ON0FOX(5300)", 10000 + id, "(3000)ON0FOX(5300)", 8000 + id, 2000},
      {"  play quiet.wav\n  id\n  wait 5\n", 1, "[2000] ON0FOX(5300)", 8000 + id, "ON0FOX(5300)", 5000 + id, 2300}, // (the plan counts a pause: it cannot know)
      {"  nosignal\n  play beep.wav\n  id\n  signal\n  wait 5\n", 1, "(2000)ON0FOX(5300)", 7000 + id, "ON0FOX(5300)", 5000 + id, 2000},
      {"  play gone.wav\n  id\n  wait 5\n", 1, "ON0FOX(5300)", 5000 + id, "ON0FOX(5300)", 5000 + id},
  };
  const std::vector<String> onFox = {"beep.wav", "beep.mod", "beep.rtttl", "quiet.wav", "sample.wav"};
  const auto driveBefore = shimDriveFiles;
  shimDriveFiles = {"config.txt", "beep.wav"}; // (what "random" finds)
  for (auto &s : sounds)
    for (const char *volume : {"100", "0"}) { // (a "tone" has a level of its own)
      const std::string got = play(s.lines, s.passes, "0", volume);
      const unsigned long ms = is80 ? s.ms80 : s.ms2;
      if (volume[0] == '1' && got != (is80 ? s.on80 : s.on2))
        std::cerr << "  " << (is80 ? "80 m" : "2 m") << ", on the air: " << got << "\n";
      CHECK(is80 || volume[0] == '1' ? got == (is80 ? s.on80 : s.on2) : got.find("ON0FOX") == std::string::npos);
      CHECK(took == ms && toneHz == 0);
      PayloadPlan plan;
      ConfigIssues is;
      payloadAnalyze(config, theBand, plan, is, &onFox);
      CHECK(!configHasErrors(is) && (unsigned long)plan.totalMs == took - (is80 ? 0 : s.more));
    }
  shimDriveFiles = driveBefore;
  // the fox's own callsign, 45 s into the pass: "homing" sounds to its end first
  if (!is80)
    CHECK(play("  homing 70\n  wait 10\n", 1, "1", "50") == "[70020] ON0FOX(10300)" && took == 80720 + id);

  // The fox's own callsign, every minute (the first one 45 s into the pass). What
  // it interrupts is on again after it, and the pass takes no longer for it.
  CHECK(play("  cw1\n  wait 60\n  cw0\n  wait 10\n", 1, "1", "50") == "[45000] ON0FOX[5900](10000)" && took == 70000);
  CHECK(is80 || (lastToneHz == 750 && lastToneDuty == 171)); // the volume of "cw1", not of a "tone"
  CHECK(play("  wait 60\n  wait 10\n", 1, "1", "50") == "(45000)ON0FOX(16900)" && took == 70000);
  CHECK(play("  cw1\n  wait 50\n  cw0\n  wait 20\n", 1, "1", "50") == "[45000] ON0FOX(20300)" && took == 74100); // it outlasts the "wait"
  if (!is80) {
    CHECK(play("  tone 800 60000\n  wait 10\n", 1, "1", "50") == "[45000] ON0FOX[5900](10000)" && took == 70000);
    CHECK(lastToneHz == 800 && lastToneDuty == 512);
    // the tone of "cw1" with the carrier off: silent before the callsign, and it
    // is there when the carrier comes back
    CHECK(play("  cw1\n  nosignal\n  wait 60\n  signal\n  wait 5\n", 1, "1", "50") == "(45000)ON0FOX(6900)[5000]" && took == 65000);
  }
  // between two steps, with the key down
  play("  wait 1\n", 1, "1", "100");
  while (!schedulerIDDue())
    delay(100);
  schedulerNoteIDSent();
  rfRunBegin(slotOpenNow);
  if (!is80)
    radioSignal();
  listenFromHere();
  runPayload("cw1\n");
  delay(60000);
  CHECK(schedulerIDDue());
  runPayload("freq 1\nwait 5\ncw0\nwait 5\n");
  CHECK(heard() == "[60000] ON0FOX[5000](5000)");
  radioNoSignal();
  rfRunEnd();
  shimDelayHook = hook;
  batV = 3.9f;
}

int main() {
  const bool fieldCapable = !SMARTFOX_RF_INHIBIT && !SMARTFOX_RF_MANUAL;
  for (BandMode band : {BAND_2M, BAND_80M}) {
    theBand = band;
    bool is80 = band == BAND_80M;
    // ---- Setup: a saved payload is chosen as the field payload
    Web web(band);
    shimMillis = 500000;
    web.dev.files["nokia.rtttl"] = "n:d=4,o=5,b=120:c,e,g";
    shimDriveFiles = {"config.txt", "nokia.rtttl"};
    std::string c0 = web.dev.files["config.txt"];
    // transmitting enabled, a callsign, 12 wpm: an ordinary save
    {
      std::string t = c0;
      auto put = [&](const std::string &key, const std::string &line) {
        size_t at = t.find("\n" + key + ":");
        size_t end = t.find('\n', at + 1);
        t.replace(at + 1, end - at - 1, line);
      };
      put("txEnable", "txEnable: true");
      put("cwWPM", "cwWPM: 12");
      put("idCallsign", "idCallsign: \"ON0FOX\"");
      put("cwMessage2", "cwMessage2: \"MOI MOI\"");
      put("idIntervalMin", "idIntervalMin: 0");
      char rev[12];
      snprintf(rev, sizeof(rev), "%08lx", (unsigned long)fnv(c0));
      CHECK(web.post(std::string("/api/config?rev=") + rev, t) == 200);
    }
    std::string old = web.dev.files["config.txt"];
    Config before;
    configDefaults(before, band, false);
    configParse(old.c_str(), before);
    // the fox's own script syntax: a retune, a telephone tone, more than a minute
    const std::string chosen = is80 ? "cwmsg2\nwait 70\nfreq 3.560\nid\n" : "signal\ncwmsg2\nwait 70\nplay nokia.rtttl\nring\nfreq 145.500\nid\n";
    CHECK(web.post("/api/presets", "title: Hunt B\n" + chosen) == 200);
    std::string reply;
    CHECK(web.post("/api/config/payload", "src=saved:p01&base=" + sumOf(before.payload.c_str()), &reply) == 200);
    CHECK(reply.find("\"saved\":true") != std::string::npos && web.dev.rfStarts == 0);
    std::string saved = web.dev.files["config.txt"];
    CHECK(saved != old && saved.find("payloadFrom: \"" + sumOf(chosen) + " Hunt B\"") != std::string::npos);
    // the saved payload goes; the fox's copy is its own
    web.dev.presets.clear();

    // ---- start-up with the computer attached: nothing, ever
    CHECK(bootFrom(saved, true));
    CHECK(std::string(config.payload.c_str()) == chosen && config.txEnable);
    lastState = RF_HOLD_BOOT;
    bool ran = false;
    for (int i = 0; i < 60000 && !ran; i++)
      ran = loopOnce();
    CHECK(!ran && shimMillis > 100000 && rfMs == 0 && si5351.enables == 0 && cwKeyed() == 0 && played.empty());
    CHECK(rfGateTick() == (SMARTFOX_RF_INHIBIT ? RF_HOLD_INHIBIT : SMARTFOX_RF_MANUAL ? RF_HOLD_MANUAL : RF_HOLD_USB));

    // ---- start-up in the field: no computer
    CHECK(bootFrom(saved, false));
    lastState = RF_HOLD_BOOT;
    ran = false;
    unsigned long t0 = 0;
    for (int i = 0; i < 60000 && !ran; i++) {
      t0 = shimMillis;
      ran = loopOnce();
    }
    CHECK(ran == fieldCapable);
    testStandalone(saved, c0, is80);
    CHECK(bootFrom(saved, false));
    lastState = RF_HOLD_BOOT;
    ran = false;
    for (int i = 0; i < 60000 && !ran; i++) {
      t0 = shimMillis;
      ran = loopOnce();
    }
    if (!fieldCapable) {
      // the bench firmwares never run the field payload, whatever is chosen
      CHECK(rfMs == 0 && si5351.enables == 0 && cwKeyed() == 0 && played.empty() && shimMillis > 100000);
      CHECK(rfGateTick() == (SMARTFOX_RF_INHIBIT ? RF_HOLD_INHIBIT : RF_HOLD_MANUAL));
      continue;
    }
    // not before the start-up hold was over
    CHECK(t0 - 1000 >= RF_BOOT_HOLD_MS);
    // exactly the chosen payload was sent: its CW, its pause of more than a
    // minute in one piece, its file, its tone, its retune, its callsign
    Morse msg = morse("MOI MOI", 100), id = morse("ON0FOX", 100);
    unsigned long took = shimMillis - t0;
    unsigned long want = msg.totalMs + 70000 + id.totalMs + (is80 ? 0 : 2000 + 500);
    CHECK(took == want && took > 60000);
    CHECK(cwKeyed() == msg.elements + id.elements);
    CHECK(is80 ? played.empty() && rings == 0 : played.size() == 1 && played[0] == "/nokia.rtttl" && rings == 1);
    CHECK(is80 ? rfMs > 0 && rfMs < took : rfMs == took);
    // "freq" tuned the channel with this fox's correction (2 m: -520 Hz)
    CHECK(si5351.lastFreq == (is80 ? 356000000ULL : 14549948000ULL));
    // what the fox was running before would have been another transmission
    {
      Morse oldMsg = morse(before.cwMessage1.length() ? before.cwMessage1 : before.cwMessage, 100);
      CHECK(std::string(before.payload.c_str()) != chosen && cwKeyed() != oldMsg.elements + id.elements);
    }
    // the next turn of the loop runs it again: the field has no test limit
    t0 = shimMillis;
    CHECK(loopOnce() && shimMillis - t0 == want);

    // In the text editor there can be more than one space after "tone".
    if (!is80) {
      for (const char *line : {"tone 800 500", "tone  800 500", "tone   800 500"}) {
        config.payload = line;
        tone800Ms = 0;
        t0 = shimMillis;
        CHECK(loopOnce() && shimMillis - t0 == 500 && tone800Ms == 500 && toneHz == 0);
      }
    }
    testCarrierOfAText();
    testTextAfterKeyDown();

    // ---- a computer is plugged in while it runs: over at once
    CHECK(bootFrom(saved, false));
    lastState = RF_HOLD_BOOT;
    for (int i = 0; i < 20000 && rfGateTick() != RF_ARMED_FIELD; i++)
      loopOnce(), (void)0;
    {
      static unsigned long plugAt;
      plugAt = shimMillis + 30000;
      shimDelayHook = [] {
        hook();
        if (shimMillis >= plugAt)
          shimUsbConnected = shimUsbMounted = true;
      };
      t0 = shimMillis;
      CHECK(loopOnce());
      CHECK(!si5351.radiating() && shimMillis - t0 >= 30000 && shimMillis - t0 < 30000 + 2000);
      shimDelayHook = hook;
      unsigned long rfBefore = rfMs;
      for (int i = 0; i < 20000; i++)
        CHECK(!loopOnce());
      CHECK(rfMs == rfBefore && !si5351.radiating());
    }

    // ---- the configured schedule decides: slot 2 of 5, nothing in slot 1
    {
      std::string t = saved;
      size_t at = t.find("\nardfSlot:");
      t.replace(at + 1, t.find('\n', at + 1) - at - 1, "ardfSlot: 2");
      CHECK(bootFrom(t, false));
      lastState = RF_HOLD_BOOT;
      ran = false;
      while (!ran && shimMillis < 400000) {
        t0 = shimMillis;
        ran = loopOnce();
      }
      // (slots count from power-on: the second minute)
      CHECK(ran && t0 >= 60000 && t0 < 60000 + 400 && rfMs > 0);
      // and the slot's end ends the pass, in the middle of what it does
      CHECK(shimMillis <= 120000 + 25 && !si5351.radiating() && outsideMs <= RF_GATE_SLICE_MS);
    }
    // ---- transmitting disabled in the file: the chosen payload stays silent
    {
      std::string t = saved;
      size_t at = t.find("\ntxEnable: true");
      t.replace(at + 1, 14, "txEnable: false");
      bootFrom(t, false);
      lastState = RF_HOLD_BOOT;
      ran = false;
      for (int i = 0; i < 60000 && !ran; i++)
        ran = loopOnce();
      CHECK(!ran && rfMs == 0 && si5351.enables == 0);
    }
  }
  std::cout << "Field payload from Setup to the air, "
            << (SMARTFOX_RF_INHIBIT ? "hard-inhibit bench" : SMARTFOX_RF_MANUAL ? "manual-RF bench" : SMARTFOX_NET ? "regular" : "classic")
            << " firmware: " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

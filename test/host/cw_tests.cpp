// The keyed-CW senders as they run on the fox (src/radiocw.cpp, src/cw.cpp,
// src/morse.cpp) on the real RF gate and policy (src/rfgate.cpp,
// src/rfpolicy.cpp), once per firmware variant, and the player of a payload
// compiled for an RF test (src/rfprogram.cpp). These are the only paths an
// RF test runs, in the regular and in the manual-RF bench firmware alike.
// The Si5351 and the USB
// stack are fakes that record (shim/); time is simulated: every wait of the
// production code moves the clock and is watched from here.
#include "config.h"
#include "cw.h"
#include "leds.h"
#include "morse.h"
#include "payloadcheck.h"
#include "pwm.h"
#include "radiocw.h"
#include "rfgate.h"
#include "txfreq.h"
#include "scheduler.h"
#include "si5351.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>


unsigned long shimMillis = 0;
ShimSerial Serial;
bool shimUsbConnected = false, shimUsbMounted = false, shimUsbSuspended = false;
Si5351 si5351;
Config config;
#if SMARTFOX_RF_TESTS
extern int shimWdtStarts, shimWdtFeeds, shimWdtStops;
#endif

// ---- what the senders need besides the gate; none of it can key RF
static LEDState led = LED_IDLE;
void ledSetState(LEDState s) { led = s; }
LEDState ledGetState() { return led; }
void ledTick() {}
static int idsNoted = 0;
void schedulerNoteIDSent() { idsNoted++; }
static int toneHz = 0, toneDuty = 0; // pin 15, as src/pwm.cpp drives it
void audioIdle() { toneHz = toneDuty = 0; }
void audioTone(int hz, int duty) {
  toneHz = hz > 0 && duty > 0 ? hz : 0;
  toneDuty = toneHz ? duty : 0;
}
void audioTone(int hz) { audioTone(hz, 512); }
AudioTone audioToneNow() { return {toneHz, toneDuty}; }
// The fox's file players (pwm.cpp, mod.cpp, rtttl.cpp) are not built here:
// they need the drive and the audio sink. What an RF test asks of them is
// modelled: a file "plays" for filePlayMs in 5 ms blocks, and each block
// looks at the gate and serves the page, as audioSinkWait() does.
static std::vector<std::string> played;
static unsigned long filePlayMs = 3000, fileRfMs = 0;
// How the file "ends" when its time is through, and after how long it gives
// up instead (0: never): what the real players report (pwm.h, audioLastEnd).
static AudioEnd fileEndsAs = PLAYED_EOF, lastPlayEnd = PLAYED_NONE;
static unsigned long fileFailsAfterMs = 0;
// It sounds to its end, but for this long: told to radiocw.cpp, as src/pwm.cpp does.
static uint32_t fileQuietMs = 0;
AudioEnd audioLastEnd() { return lastPlayEnd; }
void radioPlayFile(const String &path) {
  played.push_back(path.c_str());
  unsigned long start = shimMillis;
  lastPlayEnd = PLAYED_EOF;
  while (shimMillis - start < filePlayMs) {
    if (foxAbort()) {
      lastPlayEnd = PLAYED_ABORTED;
      return;
    }
    if (fileFailsAfterMs && shimMillis - start >= fileFailsAfterMs) {
      lastPlayEnd = fileEndsAs;
      return;
    }
    foxAudioTick();
    if (si5351.radiating())
      fileRfMs += 5;
    delay(5);
  }
  audioIdle();
  radioFileOver(fileQuietMs);
}

static int failures = 0, checks = 0;
#define CHECK(c)                                                                                  \
  do {                                                                                            \
    checks++;                                                                                     \
    if (!(c)) {                                                                                   \
      failures++;                                                                                 \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  " << #c << "\n";                 \
    }                                                                                             \
  } while (0)

// ---- the watcher: called after every wait of the production code
static unsigned long lastHook = 0, rfMs = 0, toneMs = 0, lastRfSeen = 0, longestWait = 0, longestOnAir = 0;
static bool everRf = false;
static bool sawOnAir = false; // radiating with the chip's settings intact
static std::function<void()> atHook; // a test's own events
static void hook() {
  unsigned long d = shimMillis - lastHook;
  lastHook = shimMillis;
  if (d > longestWait)
    longestWait = d;
  if (si5351.radiating()) {
    rfMs += d;
    if (d > longestOnAir)
      longestOnAir = d; // the longest wait in one piece with the carrier on
    lastRfSeen = shimMillis;
    everRf = true;
    if (si5351.onAir())
      sawOnAir = true;
  }
  if (toneHz > 0)
    toneMs += d;
  if (atHook)
    atHook();
}

// The web page, as far as the gate sees it: served from inside the waits.
static int services = 0;
static bool pageReports = true;
static long stopAskedAt = -1, stopServedAt = -1;
static void service() {
  services++;
  if (pageReports)
    rfTestKeepAlive();
  if (stopAskedAt >= 0 && stopServedAt < 0 && (long)shimMillis >= stopAskedAt) {
    stopServedAt = (long)shimMillis;
    rfTestStop(RFT_STOPPED); // what POST /api/test/stop does (foxTestStop)
  }
}

static long bootOffsetHz = 0; // the 2 m correction config.txt gives this start
static void boot(bool is80, bool withHost) {
  // A start clears the memory: what the senders know of a key that went up last
  // (radiocw.cpp) is gone after a text. Here the clock would come round to it.
  shimDelayHook = nullptr;
  foxServiceHook(nullptr);
  radioText("E");
  shimMillis = 1000;
  si5351 = Si5351();
  shimUsbConnected = shimUsbMounted = withHost;
  shimUsbSuspended = false;
  rfGateBegin();
  rfGateSetConfig(true, true); // a legacy configuration with txEnable: true
  rfHwSetTxOffsetHz(bootOffsetHz); // as src/main.cpp: before the chip is tuned
  rfHwPrepare(is80 ? 357900000ULL : 14545000000ULL);
  foxServiceHook(service);
  cwSetKeying(is80 ? CW_KEY_OUTPUT : CW_KEY_TONE);
  config = Config();
  config.cwWPM = 12; // 100 ms per dit
  config.cwFreq = "700";
  config.cwVolume = 100;
  config.idCallsign = "ON0FOX";
  config.cwMessage1 = "MOE";
  config.cwMessage2 = "MOI MOI";
  config.cwMessage3 = "0S5H";
  config.payload = "signal\nplay demo.wav\ntone 1000 5000\nfreq 145.5\nrandom *.mod\nring\n";
  led = LED_IDLE;
  shimPinOut[11] = LOW;
  idsNoted = 0;
  toneHz = 0;
  services = 0;
  pageReports = true;
  stopAskedAt = stopServedAt = -1;
  atHook = nullptr;
  shimDelayHook = hook;
  // through the start-up hold, the way the main loop idles
  for (int i = 0; i < 160; i++) {
    shimMillis += 100;
    rfGateTick();
  }
  lastHook = shimMillis;
  rfMs = toneMs = lastRfSeen = longestWait = longestOnAir = 0;
  everRf = false;
}

// Morse timing of a text, as the senders make it (dit = 100 ms).
struct Morse {
  unsigned long keyMs = 0, totalMs = 0, longestCharMs = 0;
};
static Morse morse(const String &t, unsigned long dit = 100) {
  Morse m;
  for (int i = 0; i < (int)t.length(); i++) {
    unsigned long c = 0;
    if (t[i] == ' ')
      c = 6 * dit;
    else if (const char *s = morseFor(t[i])) {
      for (; *s; s++) {
        unsigned long k = *s == '.' ? dit : 3 * dit;
        m.keyMs += k;
        c += k + dit;
      }
      c += 2 * dit;
    }
    m.totalMs += c;
    if (c > m.longestCharMs)
      m.longestCharMs = c;
  }
  return m;
}

[[maybe_unused]] static const String &textOf(RfTestKind k) {
  return k == RFK_ID ? config.idCallsign : k == RFK_CWMSG1 ? config.cwMessage1 : k == RFK_CWMSG2 ? config.cwMessage2 : config.cwMessage3;
}

// The senders by themselves, with no RF test: the Morse timing and the serial
// trace as before, RF by the field rules only: inside a run (rfgate.h), as
// main.cpp has it while the slot is open, and never outside one. With the
// carrier on or asked for the waits are in slices, so that whatever ends the
// permission takes effect within an element (2.0.0-rc.20); the web page is
// served in an RF test only. The same in every firmware (the bench firmwares
// have no field).
static void testSendersWithoutTest() {
  for (int is80 = 0; is80 < 2; is80++)
    for (int inRun = 0; inRun < 2; inRun++) {
      boot(is80, false); // no computer: the field
      Morse m = morse(config.cwMessage1);
      unsigned long t0 = shimMillis, writes = shimSerialWrites;
      if (inRun)
        rfRunBegin();
      radioCwMsg(1);
      radioNoSignal();
      if (inRun)
        rfRunEnd();
      CHECK(shimMillis - t0 == m.totalMs && shimSerialWrites > writes && services == 0);
#if SMARTFOX_RF_MANUAL || SMARTFOX_RF_INHIBIT
      CHECK(!everRf && rfMs == 0);
#else
      CHECK(inRun ? rfMs == (is80 ? m.keyMs : m.totalMs) && longestOnAir <= RF_GATE_SLICE_MS : !everRf && rfMs == 0);
#endif
      CHECK(!rfTestQuiet() && !si5351.radiating());
    }
}

// A message without one character that has a Morse code ("+", "!"). On 80 m the
// end of an element is what switches the carrier off, and here there is none:
// the sender does it, before anything comes after the message (2.0.0-rc.20). On
// 2 m the carrier stays on, as after every message.
static void testMessageWithoutMorse() {
  const bool field = !SMARTFOX_RF_MANUAL && !SMARTFOX_RF_INHIBIT;
  for (int is80 = 0; is80 < 2; is80++)
    for (const char *text : {"+", "!", "+!"}) {
      boot(is80, false); // no computer: the field
      config.cwMessage1 = text;
      config.cwMessage2 = "E";
      cwKeyedReset();
      unsigned long t0 = shimMillis;
      rfRunBegin();
      radioCwMsg(1);
      CHECK(shimMillis == t0 && cwKeyed() == 0);
      CHECK(rfCarrierWanted() == !is80 && si5351.radiating() == (field && !is80) && led == (is80 ? LED_IDLE : LED_TX));
      foxDelay(20000);
      CHECK(rfMs == (field && !is80 ? 20000 : 0));
      // the shortest element there is, after it: keyed as ever
      rfMs = 0;
      radioCwMsg(2);
      CHECK(rfMs == (!field ? 0 : is80 ? 100 : 400) && cwKeyed() == 1 && rfCarrierWanted() == !is80 && led == LED_TX);
      radioNoSignal();
      rfRunEnd();
      CHECK(!si5351.radiating());
    }
}

// "cw1" is key down until the next step that sends Morse. On 80 m the carrier is
// the key: that step ends it, also when it has nothing to send because the
// message is empty or there is no callsign (2.0.0-rc.20; before, the carrier
// stayed on for the whole pause that followed). On 2 m such a step changes
// nothing: the carrier stays on through a pause, or off.
static void testNothingToSend() {
  const bool field = !SMARTFOX_RF_MANUAL && !SMARTFOX_RF_INHIBIT;
  for (int is80 = 0; is80 < 2; is80++)
    for (int id = 0; id < 2; id++)
      for (int down = 0; down < 2; down++) {
        boot(is80, false); // no computer: the field
        config.cwMessage2 = config.idCallsign = "";
        rfRunBegin();
        if (down)
          radioCw1();
        CHECK(rfCarrierWanted() == (down != 0) && shimPinOut[11] == (down ? HIGH : LOW));
        const LEDState was = led;
        const int tone = toneHz;
        const unsigned long t0 = shimMillis;
        if (id)
          radioCwId();
        else
          radioCwMsg(2);
        const bool on = down && !is80;
        CHECK(shimMillis == t0 && idsNoted == 0 && toneHz == tone);
        CHECK(rfCarrierWanted() == on && si5351.radiating() == (field && on));
        CHECK(led == (is80 ? LED_IDLE : was) && shimPinOut[11] == (on ? HIGH : LOW)); // GP11 shows the key
        foxDelay(20000);
        CHECK(rfMs == (field && on ? 20000 : 0));
        radioNoSignal();
        rfRunEnd();
        CHECK(!si5351.radiating());
      }
}

// 80 m: the first Morse element switches the carrier on. The spaces, and the
// characters without a Morse code, that a text begins with are silent, as they
// are further on in it (2.0.0-rc.20; before, "! E" began with 600 ms of
// carrier). 2 m: the carrier is on from the start to the end, as ever.
struct Lead {
  const char *text;
  unsigned long silentMs, keyMs, totalMs; // before the first element, of the elements, of the text (a dit is 100 ms)
  unsigned elements;
};
static const Lead LEADS[] = {
    {"E", 0, 100, 400, 1},      {"E E", 0, 200, 1400, 2},          {"!E", 0, 100, 400, 1},     {"! E", 600, 100, 1000, 1},
    {" E", 600, 100, 1000, 1},  {"+ + + + E", 2400, 100, 2800, 1}, {"! T !", 600, 300, 1800, 1}, {"+ +", 600, 0, 600, 0},
    {"   ", 1800, 0, 1800, 0},
};
static unsigned long firstRfAt = 0;
static void testSilentUntilTheFirstElement() {
  const bool field = !SMARTFOX_RF_MANUAL && !SMARTFOX_RF_INHIBIT;
  for (int is80 = 0; is80 < 2; is80++)
    for (int id = 0; id < 2; id++)
      for (int down = 0; down < 2; down++)
        for (const Lead &l : LEADS) {
          boot(is80, false); // no computer: the field
          (id ? config.idCallsign : config.cwMessage1) = l.text;
          cwKeyedReset();
          rfRunBegin();
          if (down) // 80 m: the key held down until now, and that ends with the text
            rfCarrier(true); // as well. 2 m: a carrier without a tone, no key-down.
          // a word space between that and a text that has something to send
          const unsigned long pause = down && is80 && l.elements ? 700 : 0;
          firstRfAt = 0;
          atHook = [] {
            if (!firstRfAt && si5351.radiating())
              firstRfAt = shimMillis;
          };
          const unsigned long t0 = shimMillis;
          if (id)
            radioCwId();
          else
            radioCwMsg(1);
          CHECK(shimMillis - t0 == pause + l.totalMs && cwKeyed() == l.elements);
          CHECK(rfMs == (!field ? 0 : is80 ? l.keyMs : l.totalMs));
          if (field && is80 && l.elements)
            CHECK(firstRfAt > t0 + pause + l.silentMs && firstRfAt <= t0 + pause + l.silentMs + RF_GATE_SLICE_MS);
          // over with the text on 80 m; on 2 m a message leaves the carrier on,
          // the callsign as it found it
          CHECK(rfCarrierWanted() == (!is80 && (!id || down)));
          rfMs = 0;
          foxDelay(20000);
          CHECK(rfMs == (field && rfCarrierWanted() ? 20000 : 0));
          radioNoSignal();
          rfRunEnd();
          CHECK(!si5351.radiating());
        }
}

// A text that comes while "cw1" holds the key down, or less than a dit after it went
// up, begins after a word space (2.0.0-rc.20, src/cwkey.h): 700 ms here. Its first
// element was lost in the key-down before. So it is after the sound of a "tone" or a
// "homing". What went up a dit ago or longer, and a tone that nobody heard, changes
// nothing. (field_tests.cpp reads the Morse of it.)
static void testPauseAfterKeyDown() {
  const bool field = !SMARTFOX_RF_MANUAL && !SMARTFOX_RF_INHIBIT;
  for (int is80 = 0; is80 < 2; is80++) {
    const Morse id = morse("ON0FOX");
    auto start = [&] {
      boot(is80, false);
      rfRunBegin();
    };
    auto end = [] {
      radioNoSignal();
      rfRunEnd();
      CHECK(!si5351.radiating());
    };
    // held
    start();
    radioCw1();
    foxDelay(5000);
    unsigned long t0 = shimMillis;
    radioCwId();
    CHECK(shimMillis - t0 == 700 + id.totalMs && toneHz == 0);
    CHECK(rfMs == (!field ? 0 : is80 ? 5000 + id.keyMs : 5700 + id.totalMs) && toneMs == (is80 ? 0 : 5000 + id.keyMs));
    // the next one follows a text
    t0 = shimMillis;
    radioCwId();
    CHECK(shimMillis - t0 == id.totalMs);
    end();
    // let up, and how long ago
    for (int how = 0; how < 3; how++)
      for (unsigned long ago : {0UL, 1UL, 99UL, 100UL, 101UL, 300UL, 1000UL}) {
        start();
        config.cwMessage1 = "";
        radioCw1();
        foxDelay(5000);
        const bool up = how != 1 || is80; // on 2 m a message with nothing in it leaves the tone on
        if (how == 0)
          radioCw0();
        else if (how == 1)
          radioCwMsg(1);
        else
          radioNoSignal();
        foxDelay(ago);
        t0 = shimMillis;
        radioCwId();
        CHECK(shimMillis - t0 == (!up ? 700 : ago < 100 ? 700 - ago : 0) + id.totalMs);
        CHECK(toneMs == (is80 ? 0 : 5000 + (how ? ago : 0) + id.keyMs)); // ("nosignal" leaves it on the pin)
        end();
      }
    // no key was held: at once
    start();
    t0 = shimMillis;
    radioCw0();
    radioCwId();
    CHECK(shimMillis - t0 == id.totalMs);
    end();
    if (!is80) {
      // the sound of a step that is over, and how long ago; the same without a
      // carrier; a tone left on the pin without one; no tone at all
      for (bool heard : {true, false})
        for (unsigned long ago : {0UL, 1UL, 99UL, 100UL, 1000UL}) {
          start();
          if (heard)
            radioSignal();
          radioTone(700); // (as "homing" does)
          foxDelay(180);
          radioTone(1100);
          foxDelay(180);
          radioTone(0);
          CHECK(toneHz == 0);
          foxDelay(ago);
          t0 = shimMillis;
          radioCwId();
          CHECK(shimMillis - t0 == (heard && ago < 100 ? 700 - ago : 0) + id.totalMs && rfCarrierWanted() == heard);
          // the next one follows a text
          t0 = shimMillis;
          radioCwId();
          CHECK(shimMillis - t0 == id.totalMs);
          end();
        }
      // an audio file that is over: with a carrier or not, the silence it ended with,
      // and how long ago that was
      for (bool heard : {true, false})
        for (uint32_t quiet : {0u, 1u, 100u, 699u, 700u, 5000u})
          for (unsigned long ago : {0UL, 1UL, 99UL, 100UL, 1000UL}) {
            start();
            if (heard)
              radioSignal();
            radioFileOver(quiet);
            foxDelay(ago);
            t0 = shimMillis;
            radioCwId();
            CHECK(shimMillis - t0 == (heard && quiet < 700 && ago < 100 ? 700 - ago : 0) + id.totalMs && rfCarrierWanted() == heard);
            t0 = shimMillis;
            radioCwId();
            CHECK(shimMillis - t0 == id.totalMs);
            end();
          }
      start();
      audioTone(800);
      foxDelay(500);
      t0 = shimMillis;
      radioCwId();
      CHECK(shimMillis - t0 == id.totalMs && !rfCarrierWanted());
      end();
      start();
      config.cwVolume = 0;
      radioCw1();
      t0 = shimMillis;
      radioCwId();
      CHECK(shimMillis - t0 == id.totalMs);
      end();
    }
  }
}

#if !SMARTFOX_RF_INHIBIT
// A test without RF on 80 m, where the carrier is the keying, whose code is
// still inside a message when its time is up and the fox is free to transmit
// again: the next element must not go out on the air. Every sender is
// tried, and every way the hold can end; the dry run's end is moved through a
// whole character, 20 ms at a time.
static void testExpiredDryRunKeysNothing() {
  static unsigned long pullAt;
  for (int is80 = 1; is80 >= 0; is80--)
    for (int how = 0; how < 3; how++)
      for (int sender = 0; sender < 4; sender++)
        for (unsigned long into = 0; into < 2000; into += (sender ? 500 : 20)) {
          boot(is80, true);
          config.cwMessage2 = "MOI MOI MOI MOI MOI MOI MOI MOI"; // about 40 s at 100 ms per dit
          config.payload = "cwmsg2";
          CHECK(rfGateTick() == (SMARTFOX_RF_MANUAL ? RF_HOLD_MANUAL : RF_HOLD_USB));
          if (how == 1)
            CHECK(rfPolicy().armBench(shimMillis, 600000) == (SMARTFOX_RF_MANUAL ? 0 : 600000)); // "arm" typed before the test
          delay(into);
          CHECK(rfDryRunStart(12));
          pullAt = how == 0 ? shimMillis : how == 1 ? 0xFFFFFFFFUL : shimMillis + 11000; // the cable: at once / never / near the end
          unsigned long t0 = shimMillis;
          atHook = [] {
            if (shimMillis >= pullAt)
              shimUsbConnected = shimUsbMounted = false;
          };
          // the code of the test, which looks at foxAbort() only where the
          // senders do; called again and again, as a payload would
          while (shimMillis - t0 < 40000) {
            if (sender == 0)
              radioCwMsg(2);
            else if (sender == 1)
              radioCw1();
            else if (sender == 2)
              radioCwId();
            else {
              cwSetVolume(100);
              radioSignal();
              cw(true, 700);
              foxDelay(300);
              radioNoSignal();
            }
            delay(200);
          }
          CHECK(!everRf && rfMs == 0 && si5351.enables == 0);
          CHECK(foxAbort() && rfPolicy().dryRunLeftMs(shimMillis) == 0);
          rfDryRunStop();
          rfTestRunEnded();
          delay(1000);
          rfGateTick();
          CHECK(!si5351.radiating() && si5351.enables == 0);
        }
}
#endif

// ------------------------------------------------ what the chip is asked for
// The real tuner (rfgate.cpp, txfreq.h) against the chip shim: every
// frequency the firmware sets goes through rfHwPrepare()/rfHwTune().
static void testTuning() {
  auto fresh = [](long off) {
    si5351 = Si5351();
    rfGateBegin();
    return rfHwSetTxOffsetHz(off);
  };
  // config.txt text to the chip, the way src/main.cpp does it at start-up
  for (int legacy = 0; legacy < 2; legacy++) {
    Config c;
    configDefaults(c, BAND_2M, !legacy);
    if (legacy) // a file from before 2.0.0-rc.14: no txOffsetHz key
      configParse("fmFreq: \"145.450\"\nfmOffset: \"30000\"\n", c);
    long off = 99;
    CHECK(configTxOffset(c, off) && off == -520);
    CHECK(fresh(off));
    rfHwPrepare(mhzTextToCentiHz(c.fmFreq));
    // nominal 145 450 000 Hz -> asked of the chip: 145 449 480 Hz, in 1/100 Hz
    CHECK(si5351.freqs.size() == 1 && si5351.lastFreq == 14544948000ULL);
    CHECK(rfHwTunedCentiHz() == 14545000000ULL && rfHwSetpointCentiHz() == 14544948000ULL && rfHwTxOffsetHz() == -520 && rfHwTuneOk());
    CHECK(!si5351.radiating() && !si5351.out);
  }
  // 145.450 is not exact in binary: to the nearest 1/100 Hz, not cut off
  // The text of config.txt is read digit by digit: exact. (toFloat() is a
  // 32-bit float on the fox: "145.450" came out some 3 Hz low before.)
  CHECK(mhzTextToCentiHz("145.450") == 14545000000ULL && mhzTextToCentiHz("3.580") == 358000000ULL && mhzTextToCentiHz("145.4875") == 14548750000ULL);
  CHECK(mhzTextToCentiHz("145") == 14500000000ULL && mhzTextToCentiHz("145.") == 14500000000ULL && mhzTextToCentiHz(" 144.000 ") == 14400000000ULL);
  CHECK(mhzTextToCentiHz("145.45000001") == 14545000001ULL && mhzTextToCentiHz("145.450000004") == 14545000000ULL && mhzTextToCentiHz("145.450000005") == 14545000001ULL);
  CHECK(mhzTextToCentiHz("") == 0 && mhzTextToCentiHz("-145.45") == 0 && mhzTextToCentiHz("99999999999") == 0 && mhzTextToCentiHz(".") == 0);
  // text the old reader took as far as it went ("145.450 MHz"): as before, to the nearest 1/100 Hz of that float
  CHECK(mhzTextToCentiHz("145.5MHz") == 14550000000ULL && mhzTextToCentiHz("abc") == 0);
  CHECK(mhzToCentiHz(0) == 0 && mhzToCentiHz(-1) == 0 && mhzToCentiHz(1e12) == 0);
  // explicit 0: no correction; plus and minus; the ends of the range
  struct {
    long off;
    uint64_t set;
  } t[] = {{0, 14545000000ULL}, {520, 14545052000ULL}, {-520, 14544948000ULL}, {1, 14545000100ULL}, {-1, 14544999900ULL},
           {5000, 14545500000ULL}, {-5000, 14544500000ULL}};
  for (auto &x : t) {
    CHECK(fresh(x.off));
    rfHwPrepare(14545000000ULL);
    CHECK(si5351.freqs.size() == 1 && si5351.lastFreq == x.set && rfHwSetpointCentiHz() == x.set && rfHwTunedCentiHz() == 14545000000ULL && rfHwTuneOk());
  }
  // outside the range: refused, and no correction at all is used
  for (long bad : {5001L, -5001L, 52000L, -52000L, 2147483647L, -2147483647L - 1}) {
    CHECK(!fresh(bad) && rfHwTxOffsetHz() == 0);
    rfHwPrepare(14545000000ULL);
    CHECK(si5351.lastFreq == 14545000000ULL);
  }
  // every later tuning: applied once each time, never on top of itself
  CHECK(fresh(-520));
  rfHwPrepare(14545000000ULL);
  int ons = si5351.enables;
  CHECK(rfHwTune(14555000000ULL) && si5351.lastFreq == 14554948000ULL && rfHwTunedCentiHz() == 14555000000ULL);
  CHECK(rfHwTune(14555000000ULL) && si5351.lastFreq == 14554948000ULL);
  CHECK(rfHwTune(14545000000ULL) && si5351.lastFreq == 14544948000ULL && rfHwSetpointCentiHz() == 14544948000ULL);
  CHECK(si5351.freqs.size() == 4 && si5351.enables == ons && !si5351.radiating());
  // the band edge: a setpoint outside 144..148 MHz is refused: the chip is
  // not touched, nothing is clipped, nothing wraps
  CHECK(!rfHwTune(14400000000ULL) && !rfHwTune(14400051900ULL) && si5351.freqs.size() == 4 && rfHwTunedCentiHz() == 14545000000ULL && rfHwTuneOk());
  CHECK(rfHwTune(14400052000ULL) && si5351.lastFreq == 14400000000ULL);
  CHECK(rfHwTune(14800000000ULL) && si5351.lastFreq == 14799948000ULL);
  CHECK(!rfHwTune(14800000001ULL) && !rfHwTune(0) && !rfHwTune(4000000000ULL) && !rfHwTune(0xFFFFFFFFFFFFFFFFULL) && si5351.freqs.size() == 6);
  CHECK(fresh(5000));
  rfHwPrepare(14545000000ULL);
  CHECK(!rfHwTune(14800000000ULL) && !rfHwTune(14799500100ULL) && rfHwTune(14799500000ULL) && si5351.lastFreq == 14800000000ULL);
  // at start-up with such a configuration: the channel itself is tuned (the
  // chip needs a frequency), and the tuner says it is not usable
  CHECK(fresh(-520));
  rfHwPrepare(14400000000ULL);
  CHECK(si5351.lastFreq == 14400000000ULL && !rfHwTuneOk() && !si5351.radiating());
  uint64_t out = 7;
  CHECK(txSetpoint(14400000000ULL, -5000, out) == TXS_BAND && out == 7 && txSetpoint(14545000000ULL, 5001, out) == TXS_OFFSET && out == 7);
  // 80 m: no correction, whatever the number
  for (long off : {-520L, 0L, 5000L}) {
    CHECK(fresh(off));
    rfHwPrepare(358000000ULL);
    CHECK(si5351.lastFreq == 358000000ULL && rfHwSetpointCentiHz() == 358000000ULL && rfHwTuneOk());
    CHECK(rfHwTune(356000000ULL) && si5351.lastFreq == 356000000ULL);
  }
  CHECK(txSetpoint(358000000ULL, 99999, out) == TXS_OK && out == 358000000ULL);
  bootOffsetHz = 0;
}

#if SMARTFOX_RF_TESTS
static const RfTestKind KINDS[] = {RFK_ID, RFK_CWMSG1, RFK_CWMSG2, RFK_CWMSG3};
static const RfState IDLE = SMARTFOX_RF_MANUAL ? RF_HOLD_MANUAL : RF_HOLD_USB;
// Manual-RF bench firmware: the output stage is powered down outside a test.
// (Up to 2.0.0-rc.10 the manual-RF firmware powered the output stage down
// between tests. Now, as in every other firmware: powered, output disabled.)
static bool stageDown() { return si5351.pwr && !si5351.out; }

// One whole RF test, the way foxTestRun() (src/device.cpp) runs it.
static RfTestRefusal rfTest(RfTestKind kind, uint32_t sec) {
  RfTestRefusal r = rfTestStart(kind, sec);
  if (r != RFR_OK)
    return r;
  rfTestPlay();
  audioIdle();
  rfTestStop(RFT_DONE);
  rfTestRunEnded();
  return RFR_OK;
}

static void testPlaysWhatWasGranted() {
  for (int is80 = 0; is80 < 2; is80++)
    for (RfTestKind kind : KINDS) {
      boot(is80, true);
      Morse m = morse(textOf(kind));
      unsigned long t0 = shimMillis, writes = shimSerialWrites;
      CHECK(rfTest(kind, 60) == RFR_OK);
      unsigned long took = shimMillis - t0;
      CHECK(took == m.totalMs);
      // 80 m: the carrier is the key. 2 m: carrier for the message, tone keyed.
      if (is80)
        CHECK(rfMs == m.keyMs && toneMs == 0);
      else
        CHECK(rfMs == m.totalMs && toneMs == m.keyMs);
      CHECK(everRf && !si5351.radiating() && !si5351.out && stageDown() && rfOffConfirmed() && !rfExitGuarded() == !SMARTFOX_RF_MANUAL);
      CHECK(rfPolicy().rfTestEnd() == RFT_DONE && rfGateTick() == IDLE);
      CHECK(shimWdtStarts == shimWdtStops && longestWait <= RF_GATE_SLICE_MS); // no wait longer than a slice
      CHECK(shimSerialWrites == writes);                                      // nothing on the serial port
      CHECK(services >= (int)(took / RF_TEST_SERVICE_MS) - 1);                // the page was served
      CHECK(si5351.log.empty() || std::count(si5351.log.begin(), si5351.log.end(), 9) == 1); // tuned once, at start-up: never retuned
      // afterwards: asking for the carrier does nothing
      for (int i = 0; i < 100; i++) {
        shimMillis += 50;
        rfCarrier(true);
        CHECK(!si5351.radiating());
      }
    }
}

// Tests one after the other on one start of the fox, as an operator presses
// them: every one is granted, keys its whole text and leaves the output off.
// Texts with spaces, shorter and longer than the keep-alive time; the page
// reports in once a second.
static void testBackToBack() {
  for (int is80 = 0; is80 < 2; is80++) {
    boot(is80, true);
    config.cwWPM = 24;
    config.idCallsign = "ON0FOX";
    config.cwMessage1 = "VVV DE ON0FOX TEST BEACON";
    config.cwMessage2 = "VVV VVV TEST";
    config.cwMessage3 = "MOE MOI MOS MOH MO5";
    const RfTestKind order[] = {RFK_ID, RFK_CWMSG1, RFK_CWMSG2, RFK_CWMSG3, RFK_ID, RFK_CWMSG3, RFK_CWMSG1, RFK_CWMSG2, RFK_ID};
    for (RfTestKind kind : order) {
      Morse m = morse(textOf(kind), 50);
      rfMs = toneMs = 0;
      everRf = false;
      lastHook = shimMillis;
      unsigned long t0 = shimMillis;
      cwKeyedReset(); // as foxTestRun() does
      CHECK(rfTest(kind, 20) == RFR_OK);
      CHECK(shimMillis - t0 == m.totalMs && rfPolicy().rfTestEnd() == RFT_DONE);
      if (is80)
        CHECK(rfMs == m.keyMs && toneMs == 0);
      else
        CHECK(rfMs == m.totalMs && toneMs == m.keyMs);
      CHECK(!si5351.radiating() && rfOffConfirmed() && rfGateTick() == IDLE);
      // ... and the report for the status says what happened
      RfTestReport rp = rfTestReport();
      unsigned long elements = 0;
      for (int i = 0; i < (int)textOf(kind).length(); i++)
        if (const char *e = morseFor(textOf(kind)[i]))
          elements += strlen(e);
      CHECK(rp.carrierMs == rfMs && rp.chip == (is80 ? RFC_KEYED : RFC_ON) && (is80 ? rp.stat == -1 : rp.stat >= 0) && cwKeyed() == elements && rp.carrierOns == (is80 ? elements : 1));
      // the operator reads the page for a moment, or presses at once
      if (kind != RFK_CWMSG1)
        for (int i = 0; i < 30; i++) {
          shimMillis += 100;
          rfGateTick();
        }
    }
  }
}

// "The page says transmitting, nothing is heard": the three cases the
// firmware can tell apart itself, as the report for the status has them.
static void testReportTellsApart() {
  for (int is80 = 0; is80 < 2; is80++) {
    // the chip takes the command and does not switch its output on
    boot(is80, true);
    si5351.ignoreOn = true;
    cwKeyedReset();
    CHECK(rfTest(RFK_CWMSG1, 20) == RFR_OK);
    RfTestReport rp = rfTestReport();
    CHECK(!everRf && rfMs == 0 && rp.chip == (is80 ? RFC_KEYED : RFC_OFF) && rp.carrierOns >= 1 && rp.carrierMs > 0 && cwKeyed() == 6);
    // the chip does not answer
    boot(is80, true);
    CHECK(rfTestStart(RFK_CWMSG2, 20) == RFR_OK);
    si5351.busDead = true;
    rfTestPlay();
    rp = rfTestReport();
    CHECK(rp.chip == (is80 ? RFC_KEYED : RFC_UNREAD) && rp.stat == -1);
    si5351.busDead = false;
    rfTestStop(RFT_DONE);
    rfTestRunEnded();
    // an empty message: granted, finished, and the carrier never asked for
    boot(is80, true);
    config.cwMessage3 = "";
    cwKeyedReset();
    CHECK(rfTest(RFK_CWMSG3, 20) == RFR_OK);
    rp = rfTestReport();
    CHECK(rp.chip == RFC_NONE && rp.carrierOns == 0 && rp.carrierMs == 0 && cwKeyed() == 0 && rfPolicy().rfTestEnd() == RFT_DONE);
    // a report belongs to one test: the next one starts from nothing
    config.cwMessage3 = "E";
    cwKeyedReset();
    CHECK(rfTest(RFK_CWMSG3, 20) == RFR_OK);
    rp = rfTestReport();
    CHECK(rp.chip == (is80 ? RFC_KEYED : RFC_ON) && rp.carrierOns == 1 && cwKeyed() == 1);
    // stopped by the page halfway: the time the carrier really had
    boot(is80, true);
    config.cwMessage1 = "00000";
    CHECK(rfTestStart(RFK_CWMSG1, 20) == RFR_OK);
    stopAskedAt = (long)shimMillis + 2000;
    rfTestPlay();
    rfTestRunEnded();
    rp = rfTestReport();
    CHECK(rp.carrierMs == rfMs && rp.chip == (is80 ? RFC_KEYED : RFC_ON) && rfPolicy().rfTestEnd() == RFT_STOPPED);
  }
}

// The read-back at switch-on costs time on the real bus. It must not sit
// inside a keyed element (80 m: the carrier is the keying), and on a bus
// that does not answer it must hold the gate up for one read at most.
static void testReadBackBound() {
  // 80 m, a chip that answers slowly: the first element is as long as every other
  boot(true, true);
  config.cwMessage1 = "E"; // one dit: 100 ms at 12 WPM
  si5351.readDelayMs = 20;
  cwKeyedReset();
  CHECK(rfTest(RFK_CWMSG1, 20) == RFR_OK);
  CHECK(si5351.enables == 1);
  RfTestReport rp = rfTestReport();
  // the carrier was on for the dit, 100 ms, and not for a read as well
  CHECK(rp.chip == RFC_KEYED && rp.stat == -1 && rp.carrierOns == 1 && rp.carrierMs == 100 && cwKeyed() == 1);
  // ... and with a chip that does not answer at all
  boot(true, true);
  config.cwMessage1 = "E";
  CHECK(rfTestStart(RFK_CWMSG1, 20) == RFR_OK);
  si5351.deadReadDelayMs = 50;
  int reads = si5351.regReads;
  unsigned long t0 = shimMillis;
  rfCarrier(true);
  CHECK(si5351.regReads == reads && shimMillis == t0);
  rfCarrier(false);
  rfTestStop(RFT_DONE);
  rfTestRunEnded();
  // 2 m (continuous carrier, tone keyed): read back, a slow chip costs three reads
  boot(false, true);
  si5351.readDelayMs = 2;
  CHECK(rfTestStart(RFK_CWMSG1, 20) == RFR_OK);
  t0 = shimMillis;
  rfCarrier(true);
  CHECK(shimMillis - t0 == 6 && rfTestReport().chip == RFC_ON);
  rfTestStop(RFT_DONE);
  rfTestRunEnded();
  // 2 m, no answer: one read's time limit, not three, and Stop is seen right after
  boot(false, true);
  CHECK(rfTestStart(RFK_CWMSG1, 20) == RFR_OK);
  si5351.deadReadDelayMs = 50;
  si5351.busDead = true;
  reads = si5351.regReads;
  t0 = shimMillis;
  rfCarrier(true);
  CHECK(si5351.regReads == reads + 1 && shimMillis - t0 == 50 && rfTestReport().chip == RFC_UNREAD && rfTestReport().stat == -1);
  si5351.busDead = false;
  si5351.deadReadDelayMs = 0;
  rfTestStop(RFT_STOPPED);
  rfGateTick();
  CHECK(!si5351.radiating());
  rfTestRunEnded();
}

// One register read that gets no answer when a test ends must not cost the
// chip its settings: the next test has to be on the fox's frequency, or be
// refused. (Found on a fox: the callsign, sent first, was on the air; the
// messages after it were keyed and "on" by every register, with no carrier.)
static void testOffAgainKeepsSettings() {
  for (int is80 = 0; is80 < 2; is80++) {
    boot(is80, true);
    config.cwMessage1 = "E";
    CHECK(rfTestStart(RFK_ID, 20) == RFR_OK);
    rfTestPlay();
    si5351.failReads = 1; // the read-back of "off" gets no answer once
    rfTestStop(RFT_DONE);
    rfGateTick();
    rfTestRunEnded();
    CHECK(!si5351.radiating() && si5351.failReads == 0);
    CHECK(si5351.onFrequency());
    // the next test: on the air, or refused - never keyed into nothing
    RfTestRefusal r = rfTestStart(RFK_CWMSG1, 20);
    if (r == RFR_OK) {
      sawOnAir = false;
      rfTestPlay();
      CHECK(sawOnAir);
      rfTestStop(RFT_DONE);
      rfTestRunEnded();
    } else {
      CHECK(r == RFR_HW);
    }
  }
}

static void testNothingElsePlays() {
  for (int is80 = 0; is80 < 2; is80++) {
    // no grant: the dispatcher sends nothing
    boot(is80, true);
    unsigned long t0 = shimMillis;
    rfTestPlay();
    CHECK(shimMillis == t0 && !everRf && toneMs == 0);
    // a kind that is not an RF test: refused by the gate, and the
    // dispatcher has nothing to play
    for (const char *name : {"text", "led", "tone", "play", "random", "freq", "ring", "cwmsg", ""}) {
      boot(is80, true);
      t0 = shimMillis;
      CHECK(rfTest(rfTestKindOf(name), 30) == RFR_KIND);
      rfTestPlay();
      CHECK(shimMillis == t0 && !everRf && stageDown() && toneMs == 0);
    }
    // a payload test with nothing compiled for it: granted, and nothing sent
    boot(is80, true);
    t0 = shimMillis;
    CHECK(rfTest(RFK_PAYLOAD, 30) == RFR_OK && shimMillis == t0 && !everRf && toneMs == 0 && rfPolicy().rfTestEnd() == RFT_DONE);
    // the senders called without an RF test (CLI "cw", a dry run, a bug):
    // they run, without RF
    boot(is80, true);
    radioCwMsg(1);
    radioCwId();
    radioCw1();
    radioSignal();
    for (int i = 0; i < 50; i++) {
      shimMillis += 100;
      rfCarrier(true);
    }
    CHECK(!everRf && !si5351.radiating() && stageDown());
    // an empty message or callsign: the test starts and ends, no RF
    boot(is80, true);
    config.cwMessage2 = "";
    config.idCallsign = "";
    CHECK(rfTest(RFK_CWMSG2, 30) == RFR_OK && rfTest(RFK_ID, 30) == RFR_OK && !everRf);
    // without a computer, or still starting up: refused
    boot(is80, false);
    CHECK(rfTest(RFK_ID, 30) == RFR_NO_HOST && !everRf);
  }
}

// An event at 'at' ms into the test; the carrier must be off within one
// gate slice of 'deadline' and stay off, and the sender must come back.
struct Outcome {
  unsigned long rfAfterMs; // how long after 'from' RF was last seen (0: not at all)
  unsigned long tailMs;    // how long after 'from' the sender returned
  RfTestEnd end;
};
static Outcome withEvent(bool is80, RfTestKind kind, uint32_t sec, const std::function<bool(unsigned long)> &event, unsigned long from) {
  boot(is80, true);
  unsigned long t0 = shimMillis;
  bool fired = false;
  atHook = [&] {
    if (!fired && event(shimMillis - t0))
      fired = true;
  };
  CHECK(rfTest(kind, sec) == RFR_OK);
  Outcome o;
  o.rfAfterMs = lastRfSeen > t0 + from ? lastRfSeen - (t0 + from) : 0;
  o.tailMs = shimMillis - t0 > from ? shimMillis - t0 - from : 0;
  o.end = rfPolicy().rfTestEnd();
  CHECK(!si5351.radiating() && !si5351.out && stageDown() && shimWdtStarts == shimWdtStops && rfOffConfirmed());
  return o;
}

static void testStops() {
  unsigned long worstGate = 0, worstStop = 0, worstTail = 0;
  for (int is80 = 0; is80 < 2; is80++)
    for (RfTestKind kind : KINDS) {
      boot(is80, true);
      Morse m = morse(textOf(kind));
      for (unsigned long at = 1; at < m.totalMs; at += 13) {
        // ---- the computer goes away (unplugged, asleep)
        unsigned long firedAt = 0;
        Outcome o = withEvent(is80, kind, 60, [&](unsigned long t) {
          if (t < at)
            return false;
          shimUsbConnected = shimUsbMounted = false;
          firedAt = t;
          return true;
        }, at);
        // the event is seen at the first look after it: RF never observed
        // later than the wait slice in which it happened
        CHECK(o.end == RFT_HOST_LOST && firedAt >= at && firedAt - at < RF_GATE_SLICE_MS);
        CHECK(o.rfAfterMs <= firedAt - at);
        CHECK(o.tailMs <= m.longestCharMs + RF_GATE_SLICE_MS);
        worstGate = std::max(worstGate, o.rfAfterMs);
        worstTail = std::max(worstTail, o.tailMs);
        // ---- suspended bus
        o = withEvent(is80, kind, 60, [&](unsigned long t) {
          if (t < at)
            return false;
          shimUsbSuspended = true;
          return true;
        }, at);
        CHECK(o.end == RFT_HOST_LOST && o.rfAfterMs < RF_GATE_SLICE_MS);
        // ---- the firmware is told to enter update mode (USB callback)
        o = withEvent(is80, kind, 60, [&](unsigned long t) {
          if (t < at)
            return false;
          rfExitRequest(FOX_EXIT_BOOTSEL);
          return true;
        }, at);
        CHECK(o.end == RFT_EXIT && o.rfAfterMs < RF_GATE_SLICE_MS && rfExitWanted() == FOX_EXIT_BOOTSEL);
        CHECK(rfTestStart(kind, 10) == RFR_BUSY && rfExitPrepare() && !si5351.out && !si5351.pwr);
        // ---- battery cutoff
        o = withEvent(is80, kind, 60, [&](unsigned long t) {
          if (t < at)
            return false;
          rfGateBatteryCutoff();
          return true;
        }, at);
        CHECK(o.end == RFT_BATTERY && o.rfAfterMs < RF_GATE_SLICE_MS);
        // ---- Stop on the page: served the next time the page is served
        boot(is80, true);
        unsigned long t0 = shimMillis;
        stopAskedAt = (long)(t0 + at);
        CHECK(rfTest(kind, 60) == RFR_OK);
        if (stopServedAt < 0) {
          // asked in the last moments: the message was over before the
          // page's next turn
          CHECK(rfPolicy().rfTestEnd() == RFT_DONE && m.totalMs - at <= RF_TEST_SERVICE_MS + RF_GATE_SLICE_MS);
          continue;
        }
        CHECK(rfPolicy().rfTestEnd() == RFT_STOPPED);
        unsigned long wait = (unsigned long)stopServedAt - (t0 + at);
        CHECK(wait <= RF_TEST_SERVICE_MS + RF_GATE_SLICE_MS);          // asked -> served
        CHECK(lastRfSeen <= (unsigned long)stopServedAt);               // served -> off: in the same call
        CHECK(shimMillis - (unsigned long)stopServedAt <= m.longestCharMs + RF_GATE_SLICE_MS);
        CHECK(!si5351.radiating() && stageDown() && shimWdtStarts == shimWdtStops);
        worstStop = std::max(worstStop, wait);
      }
      // ---- its time is up (1..3 s into a longer message)
      config.cwMessage3 = "0S5H 0S5H 0S5H 0S5H";
      for (uint32_t sec = 1; sec <= 3; sec++) {
        Outcome o = withEvent(is80, kind, sec, [](unsigned long) { return false; }, sec * 1000UL);
        if (morse(textOf(kind)).totalMs > sec * 1000UL) {
          CHECK(o.end == RFT_TIMEOUT && o.rfAfterMs < RF_GATE_SLICE_MS);
          CHECK(o.tailMs <= morse(textOf(kind)).longestCharMs + RF_GATE_SLICE_MS);
        } else
          CHECK(o.end == RFT_DONE);
      }
      // ---- the page stops reporting in
      boot(is80, true);
      config.cwMessage1 = config.cwMessage2 = config.cwMessage3 = config.idCallsign = "MOE MOE MOE MOE MOE MOE MOE MOE";
      pageReports = false;
      unsigned long t0 = shimMillis;
      CHECK(rfTest(kind, 60) == RFR_OK);
      CHECK(rfPolicy().rfTestEnd() == RFT_SILENT && lastRfSeen - t0 < RF_TEST_KEEPALIVE_MS + RF_GATE_SLICE_MS && lastRfSeen - t0 > RF_TEST_KEEPALIVE_MS - 500);
      // ---- the page freezes later on
      boot(is80, true);
      config.cwMessage1 = config.cwMessage2 = config.cwMessage3 = config.idCallsign = "MOE MOE MOE MOE MOE MOE MOE MOE MOE MOE";
      t0 = shimMillis;
      atHook = [&] {
        if (shimMillis - t0 >= 3000)
          pageReports = false;
      };
      CHECK(rfTest(kind, 60) == RFR_OK);
      CHECK(rfPolicy().rfTestEnd() == RFT_SILENT && lastRfSeen - t0 < 3000 + RF_TEST_KEEPALIVE_MS + RF_GATE_SLICE_MS);
      // ---- across the wrap of the 32-bit millisecond clock: see gate_tests
    }
  std::cout << "  worst case in simulation: event to carrier off " << worstGate << " ms, Stop asked to served " << worstStop
            << " ms, sender returned after " << worstTail << " ms (without RF)\n";
}

static void testChipFaultMidTest() {
  // The chip stops obeying while keyed: the test ends, the fault is kept.
  for (int is80 = 0; is80 < 2; is80++) {
    boot(is80, true);
    unsigned long t0 = shimMillis;
    atHook = [&] {
      if (shimMillis - t0 >= 700)
        si5351.stuckOn = true;
      if (shimMillis - t0 >= 900)
        shimUsbConnected = shimUsbMounted = false;
    };
    CHECK(rfTest(RFK_CWMSG2, 60) == RFR_OK);
    atHook = nullptr;
    CHECK(!rfOffConfirmed() && rfTestStart(RFK_ID, 10) == RFR_HW && !rfExitPrepare());
  }
}

// --------------------------------------------- a payload in an RF test
// Compiled by the real compiler, staged and played the way
// foxTestRequest()/foxTestRun() (src/device.cpp) do it.
static const char *const PAYLOAD =
    "signal\ncwmsg1\nwait 1\ntone 1000 500\nrepeat 2\ncwmsg2\nend\nhoming 1\nid\nnosignal\nwait 2\n"
    "temp\nbat\ncw1\nwait 1\ncw0\nwait 1\n";

static bool stage(const char *text, bool is80, String *why = nullptr) {
  RfProgram prog;
  String w;
  bool ok = rfProgramCompile(text, config, is80 ? BAND_80M : BAND_2M, 24.6f, 3.92f, prog, w);
  if (why)
    *why = w;
  if (ok)
    rfTestStage(prog);
  return ok;
}

static RfTestRefusal payloadTest(uint32_t sec) {
  RfTestRefusal r = rfTest(RFK_PAYLOAD, sec);
  rfTestUnstage();
  return r;
}

static void testPayloadPlays() {
  for (int is80 = 0; is80 < 2; is80++) {
    boot(is80, true);
    CHECK(stage(PAYLOAD, is80));
    Morse m1 = morse(config.cwMessage1), m2 = morse(config.cwMessage2), id = morse(config.idCallsign), t = morse("T 25 C"), b = morse("B 3.9 V");
    unsigned long homing = 6 * 180; // 180 ms steps until a second is over
    unsigned long total, rf, tone;
    if (is80) {
      // signal, nosignal, tone and homing are left out, as the fox skips them
      total = m1.totalMs + 1000 + 2 * m2.totalMs + id.totalMs + 2000 + t.totalMs + b.totalMs + 1000 + 1000;
      rf = m1.keyMs + 2 * m2.keyMs + id.keyMs + t.keyMs + b.keyMs + 1000; // keyed carrier; cw1 is key down
      tone = 0;
    } else {
      // (700, twice: a text right after a sound, testPauseAfterKeyDown)
      total = m1.totalMs + 1000 + 500 + 700 + 2 * m2.totalMs + homing + 700 + id.totalMs + 2000 + t.totalMs + b.totalMs + 1000 + 1000;
      rf = total - 2000; // carrier on from the start, off for the pause after "nosignal"
      tone = m1.keyMs + 500 + 2 * m2.keyMs + homing + id.keyMs + t.keyMs + b.keyMs + 1000;
    }
    unsigned long t0 = shimMillis, writes = shimSerialWrites;
    CHECK(payloadTest(60) == RFR_OK);
    unsigned long took = shimMillis - t0;
    CHECK(took == total);
    CHECK(rfMs == rf);
    CHECK(toneMs == tone);
    CHECK(everRf && !si5351.radiating() && !si5351.out && stageDown() && rfOffConfirmed() && toneHz == 0);
    CHECK(rfPolicy().rfTestEnd() == RFT_DONE && rfGateTick() == IDLE && shimWdtStarts == shimWdtStops);
    CHECK(longestWait <= 20);           // no wait of the player is longer than its own 20 ms step
    CHECK(shimSerialWrites == writes);  // nothing on the serial port
    CHECK(services >= (int)(took / RF_TEST_SERVICE_MS) - 1);
    CHECK(std::count(si5351.log.begin(), si5351.log.end(), 9) == 1); // tuned once, at start-up: never retuned
    // the program is gone with the test: the next payload test has nothing to send
    t0 = shimMillis;
    everRf = false;
    CHECK(rfTest(RFK_PAYLOAD, 30) == RFR_OK && shimMillis == t0 && !everRf);
  }
}

// The same message in an RF test: by itself, and in a payload with a pause
// after it.
static void testMessageWithoutMorseInTest() {
  for (int is80 = 0; is80 < 2; is80++) {
    struct {
      const char *msg1, *payload;
      unsigned long ms80, on80, ms2, tone2; // the pass and what is on in it: 80 m the carrier, 2 m the tone
      unsigned keyed;
    } passes[] = {
        {"+", "cwmsg1\nwait 20\n", 20000, 0, 20000, 0, 0},
        {"!", "cwmsg1\nwait 20\n", 20000, 0, 20000, 0, 0},
        {"E", "cwmsg1\ncwmsg1\nwait 20\n", 20800, 200, 20800, 200, 2},
        {"+", "cwmsg1\ntone 800 500\nwait 20\n", 20000, 0, 20500, 500, 0},
    };
    for (auto &p : passes) {
      boot(is80, true);
      config.cwMessage1 = p.msg1;
      CHECK(stage(p.payload, is80));
      cwKeyedReset();
      unsigned long t0 = shimMillis;
      CHECK(payloadTest(60) == RFR_OK && rfPolicy().rfTestEnd() == RFT_DONE);
      CHECK(shimMillis - t0 == (is80 ? p.ms80 : p.ms2) && rfMs == (is80 ? p.on80 : p.ms2) && toneMs == (is80 ? 0 : p.tone2) && cwKeyed() == p.keyed);
      CHECK(rfTestReport().carrierMs == rfMs && !si5351.radiating() && rfOffConfirmed());
    }
    boot(is80, true);
    config.cwMessage1 = "+";
    unsigned long t0 = shimMillis;
    CHECK(rfTest(RFK_CWMSG1, 20) == RFR_OK && rfPolicy().rfTestEnd() == RFT_DONE && shimMillis == t0 && rfMs == 0 && !si5351.radiating());
  }
}

// The two above in an RF test, and what the status says of it: on 80 m the
// carrier was switched on once for each element, and never without one.
static void testCarrierOfATextInTest() {
  for (int is80 = 0; is80 < 2; is80++) {
    struct {
      const char *msg2, *call, *payload;
      unsigned long ms, on80; // the pass, and the carrier in it on 80 m
    } passes[] = {
        {"", "ON0FOX", "cw1\ncwmsg2\nwait 20\n", 20000, 0},
        {"", "", "cw1\nid\nwait 20\n", 20000, 0},
        {"E", "ON0FOX", "cw1\ncwmsg2\nwait 20\n", 700 + 20400, 100}, // (700: testPauseAfterKeyDown)
        {"", "ON0FOX", "cw1\nwait 20\ncwmsg2\nwait 5\n", 25000, 20000}, // until that step, and no longer
        {"! E", "ON0FOX", "cwmsg2\nwait 20\n", 21000, 100},
        {"! E", "ON0FOX", "cw1\ncwmsg2\nwait 20\n", 700 + 21000, 100},
    };
    for (auto &p : passes) {
      boot(is80, true);
      config.cwMessage2 = p.msg2;
      config.idCallsign = p.call;
      CHECK(stage(p.payload, is80));
      unsigned long t0 = shimMillis;
      CHECK(payloadTest(60) == RFR_OK && rfPolicy().rfTestEnd() == RFT_DONE);
      CHECK(shimMillis - t0 == p.ms && rfMs == (is80 ? p.on80 : p.ms));
      CHECK(rfTestReport().carrierMs == rfMs && !si5351.radiating() && rfOffConfirmed());
    }
    for (RfTestKind kind : {RFK_CWMSG1, RFK_ID})
      for (const Lead &l : LEADS) {
        boot(is80, true);
        (kind == RFK_ID ? config.idCallsign : config.cwMessage1) = l.text;
        cwKeyedReset();
        unsigned long t0 = shimMillis;
        CHECK(rfTest(kind, 20) == RFR_OK && rfPolicy().rfTestEnd() == RFT_DONE && shimMillis - t0 == l.totalMs);
        RfTestReport rp = rfTestReport();
        CHECK(rfMs == (is80 ? l.keyMs : l.totalMs) && rp.carrierMs == rfMs && cwKeyed() == l.elements);
        CHECK(rp.carrierOns == (is80 ? l.elements : 1) && rp.chip == (!is80 ? RFC_ON : l.elements ? RFC_KEYED : RFC_NONE));
        CHECK(!si5351.radiating() && rfOffConfirmed());
      }
  }
}

// "temp" and "bat" in an RF test leave the carrier as it was before them (2 m), as
// the field does and as the plan on the page has it (2.0.0-rc.20). After "nosignal"
// it stayed on, to the end of the test if nothing else switched it off.
static void testCarrierAfterAReading() {
  const Morse temp = morse("T 25 C"), bat = morse("B 3.9 V"), id = morse("ON0FOX"), moi = morse("MOI MOI");
  const struct {
    const char *text;
    unsigned long ms, on2, on80; // the pass, and the carrier in it
  } passes[] = {
      {"nosignal\ntemp\nwait 5\n", temp.totalMs + 5000, temp.totalMs, temp.keyMs},
      {"nosignal\nbat\nwait 5\n", bat.totalMs + 5000, bat.totalMs, bat.keyMs},
      {"nosignal\ntemp\nwait 5\nbat\nwait 5\n", temp.totalMs + bat.totalMs + 10000, temp.totalMs + bat.totalMs, temp.keyMs + bat.keyMs},
      {"nosignal\nrepeat 3\nwait 2\ntemp\nend\nwait 5\n", 3 * temp.totalMs + 11000, 3 * temp.totalMs, 3 * temp.keyMs},
      // the callsign did so already; a message leaves the carrier on, there and here
      {"nosignal\nid\nwait 5\n", id.totalMs + 5000, id.totalMs, id.keyMs},
      {"nosignal\ncwmsg2\nwait 5\n", moi.totalMs + 5000, moi.totalMs + 5000, moi.keyMs},
      // a carrier that was on stays on
      {"temp\nwait 5\nbat\nwait 5\n", temp.totalMs + bat.totalMs + 10000, temp.totalMs + bat.totalMs + 10000, temp.keyMs + bat.keyMs},
      {"nosignal\nwait 2\nsignal\ntemp\nwait 5\n", temp.totalMs + 7000, temp.totalMs + 5000, temp.keyMs},
      {"nosignal\ntemp\nsignal\nwait 5\n", temp.totalMs + 5000, temp.totalMs + 5000, temp.keyMs},
  };
  for (int is80 = 0; is80 < 2; is80++) {
    for (auto &p : passes) {
      boot(is80, true);
      const unsigned long t0 = shimMillis;
      CHECK(stage(p.text, is80) && payloadTest(60) == RFR_OK && rfPolicy().rfTestEnd() == RFT_DONE);
      CHECK(shimMillis - t0 == p.ms && rfMs == (is80 ? p.on80 : p.on2));
      CHECK(rfTestReport().carrierMs == rfMs && !si5351.radiating() && rfOffConfirmed());
      // the plan: the steps it shows without RF are the time without a carrier
      if (is80 || strstr(p.text, "repeat"))
        continue;
      Config c = config;
      c.payload = p.text;
      PayloadPlan plan;
      ConfigIssues is;
      payloadAnalyze(c, BAND_2M, plan, is);
      unsigned long off = 0;
      for (auto &s : plan.steps)
        off += s.rf ? 0 : (unsigned long)s.ms;
      CHECK(!configHasErrors(is) && off == p.ms - p.on2);
    }
  }
}

// ---------------------------------------------- audio files in an RF test
static std::vector<RfFile> drive() {
  std::vector<RfFile> f;
  auto add = [&](const char *n, uint32_t size) {
    RfFile x;
    x.name = n;
    x.size = size;
    f.push_back(x);
  };
  add("config.txt", 900);
  add("demo.wav", 60000);
  add("Sample.WAV", 44100);
  add("nokia.rtttl", 80);
  add("long.rtttl", 5000);
  add("aurora.mod", 112590);
  add("musiklinjen.mod", 184930);
  add("huge.mod", 200001);
  add("tiny.mod", 500);
  add("empty.wav", 0);
  add("notes.txt", 30);
  return f;
}

static void testFilesCompile() {
  std::vector<RfFile> d = drive();
  RfProgram prog;
  String why;
  // what is on the drive, by name (any case, with or without the slash)
  CHECK(rfProgramCompile("signal\nplay demo.wav\nplay /NOKIA.rtttl\nplay aurora.mod\npwm\nid\n", config, BAND_2M, 20, 4, prog, why, &d));
  CHECK(prog.files.size() == 4 && prog.files[0] == "/demo.wav" && prog.files[1] == "/nokia.rtttl" && prog.files[2] == "/aurora.mod" &&
        prog.files[3] == "/Sample.WAV");
  CHECK(prog.steps.size() == 6 && prog.steps[1].op == RPO_PLAY && prog.steps[1].a == 0 && prog.steps[4].op == RPO_PLAY && prog.steps[4].a == 3);
  // the largest legacy MOD is within the limit
  CHECK(rfProgramCompile("play musiklinjen.mod\n", config, BAND_2M, 20, 4, prog, why, &d) && prog.files[0] == "/musiklinjen.mod");
  // "random" is decided at compile time, among the files that may be played
  for (uint32_t pick = 0; pick < 6; pick++) {
    CHECK(rfProgramCompile("random *.mod\n", config, BAND_2M, 20, 4, prog, why, &d, pick));
    CHECK(prog.files.size() == 1 && prog.files[0] == (pick % 2 ? "/musiklinjen.mod" : "/aurora.mod"));
    CHECK(rfProgramCompile("random *.wav\nrandom *.rtttl\n", config, BAND_2M, 20, 4, prog, why, &d, pick));
    CHECK(prog.files.size() == 2 && prog.files[0] == (pick % 2 ? "/Sample.WAV" : "/demo.wav") && prog.files[1] == "/nokia.rtttl");
  }
  // refused, with the step and the reason; nothing compiled
  struct {
    const char *text;
    const char *says;
  } bad[] = {
      {"signal\nplay gone.wav\n", "step 2 (\"play gone.wav\"): that file is not on the fox's drive"},
      {"play empty.wav\n", "the file is empty"},
      {"play huge.mod\n", "more than 200000 bytes"},
      {"play tiny.mod\n", "too small to be a MOD"},
      {"play long.rtttl\n", "more than 4096 bytes"},
      {"random *.rtx\n", "no file on the fox's drive matches"},
      {"play demo.wav\nfreq 145.500\n", "does not change the frequency"},
      {"play demo.wav\nring\n", "telephone tones"},
  };
  for (auto &b : bad) {
    prog = RfProgram();
    CHECK(!rfProgramCompile(b.text, config, BAND_2M, 20, 4, prog, why, &d));
    if (why.indexOf(b.says) < 0)
      std::cout << "says: " << why.c_str() << "\n";
    CHECK(why.indexOf(b.says) >= 0);
  }
  // more files than one test plays
  String many;
  for (int i = 0; i < 17; i++)
    many += "play demo.wav\n";
  CHECK(!rfProgramCompile(many, config, BAND_2M, 20, 4, prog, why, &d) && why.indexOf("more than 16") >= 0);
  // without the drive's contents: refused, as before
  CHECK(!rfProgramCompile("play demo.wav\n", config, BAND_2M, 20, 4, prog, why) && why.indexOf("audio files are not sent") >= 0);
  // 80 m: audio is left out, as the fox itself does
  CHECK(rfProgramCompile("play demo.wav\nrandom *.mod\nid\n", config, BAND_80M, 20, 4, prog, why, &d) && prog.files.empty() && prog.steps.size() == 1);
}

static bool stageFiles(const char *text) {
  std::vector<RfFile> d = drive();
  RfProgram prog;
  String w;
  if (!rfProgramCompile(text, config, BAND_2M, 24.6f, 3.92f, prog, w, &d))
    return false;
  // (the length each file was found to have before the test: as it will play)
  for (size_t i = 0; i < prog.files.size(); i++)
    prog.fileMs.push_back(filePlayMs);
  rfTestStage(prog);
  return true;
}

static void testFilesPlay() {
  // each file in order, on the carrier; the steps around them as before
  boot(false, true);
  played.clear();
  fileRfMs = 0;
  filePlayMs = 3000;
  cwKeyedReset();
  CHECK(stageFiles("signal\nplay nokia.rtttl\nwait 1\nplay demo.wav\nplay aurora.mod\nid\n"));
  CHECK(payloadTest(60) == RFR_OK);
  CHECK(played.size() == 3 && played[0] == "/nokia.rtttl" && played[1] == "/demo.wav" && played[2] == "/aurora.mod");
  CHECK(fileRfMs == 9000 && cwKeyed() == 21 && rfPolicy().rfTestEnd() == RFT_DONE && !si5351.radiating() && rfOffConfirmed());
  RfTestReport rp = rfTestReport();
  CHECK(rp.carrierOns == 1 && rp.carrierMs >= 10000 + 3000);
  // the page is served while a file plays: the test outlives the keep-alive time
  CHECK(services > 100);
  // STOP in the middle of a file: carrier off at once, the file ends, nothing after it
  boot(false, true);
  played.clear();
  filePlayMs = 20000;
  cwKeyedReset();
  CHECK(stageFiles("signal\nplay aurora.mod\nplay demo.wav\nid\n"));
  CHECK(rfTestStart(RFK_PAYLOAD, 60) == RFR_OK);
  unsigned long t0 = shimMillis;
  stopAskedAt = (long)shimMillis + 4000;
  rfTestPlay();
  rfTestRunEnded();
  rfTestUnstage();
  CHECK(played.size() == 1 && cwKeyed() == 0 && rfPolicy().rfTestEnd() == RFT_STOPPED && !si5351.radiating());
  CHECK(stopServedAt >= 0 && si5351.lastOffMs - (unsigned long)stopServedAt <= 5 && shimMillis - t0 < 4000 + 250);
  // the time limit in the middle of a file
  boot(false, true);
  played.clear();
  filePlayMs = 20000;
  CHECK(stageFiles("signal\nplay musiklinjen.mod\nid\n"));
  t0 = shimMillis;
  CHECK(payloadTest(10) == RFR_OK);
  CHECK(played.size() == 1 && rfPolicy().rfTestEnd() == RFT_TIMEOUT && !si5351.radiating() && si5351.lastOffMs - t0 <= 10000 + 10);
  // the page goes silent in the middle of a file
  boot(false, true);
  played.clear();
  filePlayMs = 20000;
  CHECK(stageFiles("signal\nplay demo.wav\n"));
  CHECK(rfTestStart(RFK_PAYLOAD, 60) == RFR_OK);
  t0 = shimMillis;
  atHook = [&] { if (shimMillis - t0 > 2000) pageReports = false; };
  rfTestPlay();
  atHook = nullptr;
  rfTestRunEnded();
  rfTestUnstage();
  CHECK(rfPolicy().rfTestEnd() == RFT_SILENT && !si5351.radiating() && si5351.lastOffMs - t0 <= 2000 + RF_TEST_KEEPALIVE_MS + 250);
  // the computer goes away in the middle of a file
  boot(false, true);
  CHECK(stageFiles("signal\nplay demo.wav\n"));
  CHECK(rfTestStart(RFK_PAYLOAD, 60) == RFR_OK);
  t0 = shimMillis;
  filePlayMs = 20000;
  atHook = [&] { if (shimMillis - t0 > 1500) shimUsbConnected = shimUsbMounted = false; };
  rfTestPlay();
  atHook = nullptr;
  rfTestRunEnded();
  rfTestUnstage();
  CHECK(rfPolicy().rfTestEnd() == RFT_HOST_LOST && !si5351.radiating() && si5351.lastOffMs - t0 <= 1500 + 50);
  // files inside loops, and nothing played once the test is over
  boot(false, true);
  played.clear();
  filePlayMs = 500;
  CHECK(stageFiles("signal\nrepeat 3\nplay nokia.rtttl\nend\n"));
  CHECK(payloadTest(60) == RFR_OK && played.size() == 3);
  size_t n = played.size();
  rfTestPlay();
  CHECK(played.size() == n && !si5351.radiating());
  filePlayMs = 3000;
}

// ------------------------------- retired in 2.0.0-rc.16: the frequency test
// The number that was RFK_FREQTEST starts nothing, on either band.
static void testFreqTestGone() {
  for (int is80 = 0; is80 < 2; is80++) {
    boot(is80, true);
    for (int k = 6; k < 12; k++) { // 6 was the frequency test, 7 the "full pass" kind
      unsigned long t0 = shimMillis;
      CHECK(rfTestStart((RfTestKind)k, 31) == RFR_KIND && !rfPolicy().rfTest());
      rfTestPlay();
      CHECK(shimMillis == t0 && !everRf && si5351.enables == 0);
    }
    CHECK(rfTestKindOf("freqtest") == RFK_NONE && rfTestKindOf("payloadfull") == RFK_NONE);
  }
}

// ------------------------------------------ to its own end (2.0.0-rc.16)
// No RF test has a time from the page. The bound of the whole test and of
// every step is worked out from what will be sent (rfTestBound,
// rfStepBoundMs), the way foxTestRequest() (src/device.cpp) does it; the
// test ends when what it sends is through.
static bool stageBound(const char *text, bool is80, RfBound &b, uint64_t declaredFileMs = 0, String *why = nullptr) {
  std::vector<RfFile> d = drive();
  RfProgram prog;
  String w;
  b = RfBound();
  bool ok = rfProgramCompile(text, config, is80 ? BAND_80M : BAND_2M, 24.6f, 3.92f, prog, w, &d);
  if (ok) {
    for (size_t i = 0; i < prog.files.size(); i++)
      prog.fileMs.push_back(declaredFileMs);
    ok = rfTestBound(RFK_PAYLOAD, config, &prog, b, w);
  }
  if (why)
    *why = w;
  if (ok)
    rfTestStage(prog);
  return ok;
}
static RfTestRefusal boundTest(const RfBound &b) {
  RfTestRefusal r = rfTest(RFK_PAYLOAD, b.seconds);
  rfTestUnstage();
  return r;
}
static size_t stepsRun(const char *text) { // an upper bound: lines times loops
  size_t lines = 0;
  for (const char *p = text; *p; p++)
    lines += *p == '\n';
  return lines * 40;
}

static const char *const LONG_PASS = "signal\ncwmsg1\nwait 40\nid\nwait 35\ncwmsg1\n";            // past the old 60 s
static const char *const LONGER_PASS = "signal\ncwmsg1\nwait 400\nid\nwait 300\ncwmsg1\n";        // past the old 600 s
static const char *const HOUR_PASS = "repeat 60\ncw1\nwait 30\ncw0\nwait 30\nend\nid\n";          // an hour

// The pause between a key-down and a text (testPauseAfterKeyDown) in an RF test: it
// is sent, and it is in the time the fox works out before it starts.
static void testPauseIsInTheBound() {
  const unsigned long id = morse("ON0FOX").totalMs, moi = morse("MOI MOI").totalMs, temp = morse("T 25 C").totalMs, bat = morse("B 3.9 V").totalMs;
  const struct {
    const char *text;
    unsigned long ms2, ms80; // the whole pass
    int steps;               // that run
  } passes[] = {
      {"cw1\nwait 5\nid\nwait 2\n", 7700 + id, 7700 + id, 4},
      {"cw1\nwait 5\ncwmsg2\nwait 2\n", 7700 + moi, 7700 + moi, 4},
      {"cw1\nwait 5\ntemp\ncw1\nbat\n", 6400 + temp + bat, 6400 + temp + bat, 5},
      {"cw1\nwait 5\ncw0\nid\n", 5700 + id, 5700 + id, 4},
      {"cw1\nwait 5\ncw0\nwait 1\nid\n", 6000 + id, 6000 + id, 5},
      {"cw1\nwait 5\nnosignal\nid\n", 5700 + id, 5700 + id, 4},
      {"cw1\nwait 5\nnosignal\nwait 1\nid\n", 6000 + id, 6700 + id, 5}, // (80 m has no "nosignal")
      {"cw1\nwait 5\ntone 800 500\nid\n", 6200 + id, 5700 + id, 4},     // (nor "tone")
      // the sound of "tone" and "homing": a text right after it, or after silence
      {"tone 800 500\nid\nwait 2\n", 3200 + id, 2000 + id, 3},
      {"homing 2\nid\nwait 2\n", 4860 + id, 2000 + id, 3}, // (in steps of 180 ms)
      {"homing 2\ntemp\ntone 800 500\nbat\n", 4060 + temp + bat, temp + bat, 4},
      {"repeat 3\nid\ntone 800 500\nend\nid\n", 1500 + 4 * id + 3 * 700, 4 * id, 12},
      {"tone 800 500\nwait 1\nid\n", 1500 + id, 1000 + id, 3},
      {"nosignal\ntone 800 500\nid\nwait 2\n", 2500 + id, 2000 + id, 4},
      {"nosignal\ntemp\ntone 800 500\nid\n", 500 + temp + id, temp + id, 4}, // the carrier is off again after "temp"
      {"tone 800 0\nhoming 0\nid\n", id, id, 3},
      {"cw1\nwait 5\ncwmsg1\nid\n", 5700 + id, 5700 + id, 4},
      {"cw0\nid\nid\ncw1\nwait 1\n", 1000 + 2 * id, 1000 + 2 * id, 5},
      // "+ +" is a space of 600 ms: the key goes up as it begins (80 m), or not at all
      {"cw1\nwait 5\ncwmsg3\nid\n", 6300 + id, 5600 + id, 4},
      // the first round begins with the key up, the others with it down
      {"repeat 5\nid\ncw1\nwait 3\nend\nid\n", 15000 + 6 * id + 5 * 700, 15000 + 6 * id + 5 * 700, 22},
      {"repeat 3\nrepeat 2\ncw1\nwait 1\ncw0\nend\nid\nend\n", 6000 + 3 * id + 3 * 700, 6000 + 3 * id + 3 * 700, 34},
  };
  for (int is80 = 0; is80 < 2; is80++) {
    for (auto &p : passes) {
      boot(is80, true);
      config.cwMessage1 = "+";
      config.cwMessage3 = "+ +";
      RfBound b;
      CHECK(stageBound(p.text, is80, b));
      const unsigned long t0 = shimMillis;
      CHECK(boundTest(b) == RFR_OK && rfPolicy().rfTestEnd() == RFT_DONE);
      const unsigned long took = shimMillis - t0;
      CHECK(took == (is80 ? p.ms80 : p.ms2));
      // ("homing" is counted with one more step of 180 ms)
      CHECK(b.passMs >= took && b.passMs - took <= p.steps * RF_STEP_ALLOW_MS + (!is80 && strstr(p.text, "homing") ? 180 : 0));
    }
    // A config.txt written on the drive can ask for one word a minute (a dit is
    // 1.2 s). The pause is then longer than the bound of a step that does not
    // count it, and the test would end in the middle of the message.
    boot(is80, true);
    config.cwWPM = 1;
    config.cwMessage3 = "E";
    RfBound b;
    CHECK(stageBound("cw1\nwait 5\ncwmsg3\nwait 2\n", is80, b));
    const unsigned long t0 = shimMillis;
    CHECK(boundTest(b) == RFR_OK && rfPolicy().rfTestEnd() == RFT_DONE && shimMillis - t0 == 7000 + (7 + 4) * 1200);
    // A callsign that is only a space, with the carrier off (2 m) and the tone of
    // "cw1" on the pin: that is heard to its end, and the pause comes after it.
    boot(is80, true);
    config.idCallsign = "! !";
    CHECK(stageBound("cw1\nwait 5\nnosignal\nwait 1\nid\ncwmsg2\n", is80, b));
    const unsigned long t1 = shimMillis;
    CHECK(boundTest(b) == RFR_OK && rfPolicy().rfTestEnd() == RFT_DONE);
    const unsigned long took = shimMillis - t1;
    CHECK(took == 6600 + (is80 ? 0 : 700) + moi && b.passMs >= took && b.passMs - took <= 6 * RF_STEP_ALLOW_MS);
  }
  // The field payload was in "cw1" when the computer came: its tone is still on the
  // pin (2 m). The test starts without it, as its bound and the plan have it.
  boot(false, true);
  audioTone(700, 512);
  RfBound b;
  CHECK(stageBound("wait 5\nid\n", false, b));
  toneMs = 0;
  const unsigned long t0 = shimMillis;
  CHECK(boundTest(b) == RFR_OK && shimMillis - t0 == 5000 + id && toneMs == morse("ON0FOX").keyMs);
}

// The same after an audio file (2 m; an RF test on 80 m has none). A file that ends in
// a word space of silence has no pause after it; the time worked out before the test
// has one for every file, as the plan on the page has.
static void testPauseAfterAFileIsInTheBound() {
  const unsigned long id = morse("ON0FOX").totalMs, moi = morse("MOI MOI").totalMs, temp = morse("T 25 C").totalMs, bat = morse("B 3.9 V").totalMs;
  const struct {
    const char *text;
    unsigned long ms; // the whole pass, without a pause
    int pauses;       // of 700 ms
    int steps;        // that run
  } passes[] = {
      {"play demo.wav\nid\nwait 2\n", 5000 + id, 1, 3},
      {"play aurora.mod\ncwmsg2\nwait 2\n", 5000 + moi, 1, 3},
      {"play nokia.rtttl\ntemp\npwm\nbat\n", 6000 + temp + bat, 2, 4},
      {"random *.mod\nid\n", 3000 + id, 1, 2},
      {"cw1\nwait 5\nplay demo.wav\nid\n", 8000 + id, 1, 4},
      {"play demo.wav\nnosignal\nid\nwait 2\n", 5000 + id, 1, 4},
      {"play demo.wav\ncwmsg1\nid\n", 3000 + id, 1, 3}, // ("+" takes no time)
      {"repeat 3\nid\nplay demo.wav\nend\nid\n", 9000 + 4 * id, 3, 12},
      // silence, or a text, or a file that nobody heard
      {"play demo.wav\nwait 1\nid\n", 4000 + id, 0, 3},
      {"play demo.wav\nwait 2\n", 5000, 0, 2},
      {"play demo.wav\nid\nid\n", 3000 + 2 * id, 1, 3},
      {"nosignal\nplay demo.wav\nid\nwait 2\n", 5000 + id, 0, 4},
      {"nosignal\ntemp\nplay demo.wav\nid\n", 3000 + temp + id, 0, 4},
  };
  filePlayMs = 3000;
  for (uint32_t quiet : {0u, 1000u})
    for (auto &p : passes) {
      boot(false, true);
      config.cwMessage1 = "+";
      fileQuietMs = quiet;
      RfBound b;
      CHECK(stageBound(p.text, false, b, filePlayMs));
      const unsigned long t0 = shimMillis;
      CHECK(boundTest(b) == RFR_OK && rfPolicy().rfTestEnd() == RFT_DONE);
      const unsigned long took = shimMillis - t0, counted = p.ms + p.pauses * 700;
      if (took != (quiet ? p.ms : counted))
        std::cerr << "  " << p.text << took << " ms, not " << (quiet ? p.ms : counted) << "\n";
      CHECK(took == (quiet ? p.ms : counted));
      CHECK(b.passMs >= counted && b.passMs - counted <= (unsigned long)p.steps * RF_STEP_ALLOW_MS);
    }
  fileQuietMs = 0;
  // One word a minute: the pause of 8.4 s is longer than what a step of "E" may take
  // that does not count it.
  boot(false, true);
  config.cwWPM = 1;
  config.cwMessage3 = "E";
  RfBound b;
  CHECK(stageBound("play demo.wav\ncwmsg3\nwait 2\n", false, b, filePlayMs));
  const unsigned long t0 = shimMillis;
  CHECK(boundTest(b) == RFR_OK && rfPolicy().rfTestEnd() == RFT_DONE && shimMillis - t0 == 5000 + (7 + 4) * 1200 && b.passMs >= shimMillis - t0);
}

static void testToItsEnd() {
  CHECK(rfStepBoundMs(0, false) == 3000 && rfStepBoundMs(10000, false) == 18000 && rfStepBoundMs(0, true) == 5000 && rfStepBoundMs(10000, true) == 25000);
  CHECK(rfStepBoundMs(0xFFFFFFFFFFULL, false) == RF_BOUND_MAX_MS && rfStepBoundMs(0x7FFFFFFFFFFFFFFFULL / 2, true) == RF_BOUND_MAX_MS);
  for (int is80 = 0; is80 < 2; is80++) {
    for (const char *text : {PAYLOAD, LONG_PASS, LONGER_PASS, HOUR_PASS, "repeat 3\nrepeat 4\ncwmsg1\nwait 2\nend\nhoming 3\ncw1\nwait 1\ncw0\nend\nid\n", "id\n", "wait 0\n"}) {
      boot(is80, true);
      RfBound b;
      CHECK(stageBound(text, is80, b));
      unsigned long t0 = shimMillis, writes = shimSerialWrites;
      CHECK(boundTest(b) == RFR_OK);
      unsigned long took = shimMillis - t0;
      // ended because the payload was through, not because of any bound
      CHECK(rfPolicy().rfTestEnd() == RFT_DONE);
      // the natural time holds, and is not far off: the steps' allowance, homing's last step
      CHECK(took <= b.passMs && b.passMs - took <= stepsRun(text) * RF_STEP_ALLOW_MS + 3 * 180);
      // and the bound is well beyond it
      CHECK((uint64_t)b.seconds * 1000 >= (uint64_t)b.passMs + b.passMs / 2 && b.seconds >= 3);
      CHECK(!si5351.radiating() && !si5351.out && stageDown() && rfOffConfirmed() && toneHz == 0 && rfGateTick() == IDLE && shimWdtStarts == shimWdtStops);
      CHECK(shimSerialWrites == writes && longestWait <= 20);
      CHECK(std::count(si5351.log.begin(), si5351.log.end(), 9) == 1); // never retuned
      if (text == LONG_PASS)
        CHECK(took > 75000 + 2 * morse(config.cwMessage1).totalMs && took > 60000);
      if (text == LONGER_PASS) {
        // well beyond the ten minutes that used to be the most, in one piece
        CHECK(took > 700000 && (is80 ? rfMs == 2 * morse(config.cwMessage1).keyMs + morse(config.idCallsign).keyMs : rfMs == took));
      }
      if (text == HOUR_PASS)
        CHECK(took > 3600000 && took < 3600000 + 20000 && rfMs >= 1800000);
      // one pass and no more: nothing is left to play
      t0 = shimMillis;
      everRf = false;
      CHECK(rfTest(RFK_PAYLOAD, 60) == RFR_OK && shimMillis == t0 && !everRf);
    }
    // what the clock cannot time, or what has no time: refused, nothing staged
    {
      boot(is80, true);
      RfBound b;
      String why;
      for (const char *text : {"repeat 1000\nrepeat 1000\nrepeat 1000\nrepeat 1000\nrepeat 1000\nrepeat 1000\nrepeat 1000\nrepeat 1000\ncw0\nend\nend\nend\nend\nend\nend\nend\nend\n",
                               "repeat 1000\nrepeat 1000\nrepeat 1000\nwait 3600\nend\nend\nend\n", "repeat 1000\nrepeat 1000\nwait 30\nend\nend\n"}) {
        CHECK(!stageBound(text, is80, b, 0, &why) && why.indexOf("longer than the fox can time") > 0 && b.seconds == 0 && b.passMs == 0);
      }
      // the longest single pause the compiler takes is fine, and so are ten hours of them
      CHECK(stageBound("wait 3600\n", is80, b) && b.passMs == 3600000 + RF_STEP_ALLOW_MS && b.seconds == 5403);
      rfTestUnstage();
      CHECK(stageBound("repeat 10\nwait 3600\nend\n", is80, b) && b.passMs > 36000000 && (uint64_t)b.seconds * 1000 <= RF_BOUND_MAX_MS);
      rfTestUnstage();
      // the keyer counts characters in 8 bits: a longer text is not sent
      config.cwMessage1 = "";
      for (int i = 0; i < 255; i++)
        config.cwMessage1 += "E";
      CHECK(stageBound("cwmsg1\n", is80, b));
      rfTestUnstage();
      RfBound one;
      CHECK(rfTestBound(RFK_CWMSG1, config, nullptr, one, why) && one.passMs == 255 * 400);
      config.cwMessage1 += "E";
      CHECK(!stageBound("cwmsg1\n", is80, b, 0, &why) && why.indexOf("255") > 0);
      CHECK(!rfTestBound(RFK_CWMSG1, config, nullptr, one, why) && why.indexOf("255") > 0 && one.seconds == 0);
      CHECK(stageBound("cwmsg2\n", is80, b));
      rfTestUnstage();
      // a payload test without a compiled payload, and a kind that is none
      CHECK(!rfTestBound(RFK_PAYLOAD, config, nullptr, one, why) && !rfTestBound(RFK_NONE, config, nullptr, one, why) && !rfTestBound((RfTestKind)6, config, nullptr, one, why));
      // nothing staged by a refusal: a test granted anyway plays nothing
      CHECK(!stageBound("repeat 1000\nrepeat 1000\nwait 30\nend\nend\n", is80, b));
      unsigned long t0 = shimMillis;
      everRf = false;
      CHECK(rfTest(RFK_PAYLOAD, 600) == RFR_OK && shimMillis == t0 && !everRf);
    }
    // the callsign and the CW messages: to their end, under their own bound
    for (RfTestKind k : KINDS) {
      boot(is80, true);
      RfBound b;
      String why;
      CHECK(rfTestBound(k, config, nullptr, b, why));
      Morse m = morse(textOf(k));
      CHECK(b.passMs == m.totalMs && b.seconds == (m.totalMs + m.totalMs / 2 + 3000 + 999) / 1000);
      unsigned long t0 = shimMillis;
      CHECK(rfTest(k, b.seconds) == RFR_OK && rfPolicy().rfTestEnd() == RFT_DONE && shimMillis - t0 == m.totalMs);
      CHECK(!si5351.radiating() && rfOffConfirmed());
    }
    // nothing to send: a bound all the same (the test starts, sends nothing, ends)
    {
      boot(is80, true);
      config.cwMessage3 = "";
      RfBound b;
      String why;
      CHECK(rfTestBound(RFK_CWMSG3, config, nullptr, b, why) && b.passMs == 0 && b.seconds == 3);
    }
    // everything that ends a test, past the ten minutes, with the carrier on and off
    for (const char *text : {"cw1\nwait 900\n", "cw0\nnosignal\nwait 900\n"}) {
      for (int what = 0; what < 5; what++) {
        boot(is80, true);
        RfBound b;
        CHECK(stageBound(text, is80, b));
        unsigned long t0 = shimMillis, at = 650000, firedAt = 0;
        bool fired = false;
        if (what == 3)
          stopAskedAt = (long)(t0 + at);
        else
          atHook = [&] {
            unsigned long t = shimMillis - t0;
            if (fired || t < at)
              return;
            fired = true;
            firedAt = shimMillis;
            if (what == 0)
              shimUsbConnected = shimUsbMounted = false;
            else if (what == 1)
              rfExitRequest(FOX_EXIT_RESTART);
            else if (what == 2)
              rfGateBatteryCutoff();
            else
              pageReports = false;
          };
        CHECK(boundTest(b) == RFR_OK);
        atHook = nullptr;
        RfTestEnd want = what == 0 ? RFT_HOST_LOST : what == 1 ? RFT_EXIT : what == 2 ? RFT_BATTERY : what == 3 ? RFT_STOPPED : RFT_SILENT;
        CHECK(rfPolicy().rfTestEnd() == want && !si5351.radiating() && !si5351.out && stageDown() && shimWdtStarts == shimWdtStops);
        unsigned long from = what == 3 ? (unsigned long)stopServedAt : firedAt;
        unsigned long grace = what == 4 ? RF_TEST_KEEPALIVE_MS + RF_TEST_SERVICE_MS + 40 : 40;
        CHECK(from >= t0 + at && shimMillis - from <= grace && (lastRfSeen <= from + (what == 4 ? grace : 0)));
        CHECK(shimMillis - t0 < 660000); // far from the payload's end and from every bound
      }
    }
  }
  // ---- 2 m: audio files
  {
    // more than a minute, played to its end
    boot(false, true);
    RfBound b;
    played.clear();
    filePlayMs = 70000;
    CHECK(stageBound("signal\nplay demo.wav\nid\n", false, b, 70000));
    unsigned long t0 = shimMillis;
    CHECK(boundTest(b) == RFR_OK);
    unsigned long took = shimMillis - t0;
    CHECK(rfPolicy().rfTestEnd() == RFT_DONE && played.size() == 1 && took >= 70000 + morse(config.idCallsign).totalMs && took <= b.passMs && rfMs == took);
    // A healthy file that takes a third longer than its header said (a
    // decoder that falls behind its sample rate): played to its end, and
    // the callsign after it is sent. (2.0.0-rc.15 cut this pass at 82 s.)
    for (unsigned long real : {80000UL, 110000UL}) {
      boot(false, true);
      played.clear();
      filePlayMs = real;
      cwKeyedReset();
      CHECK(stageBound("signal\nplay demo.wav\nid\n", false, b, 60000));
      t0 = shimMillis;
      CHECK(boundTest(b) == RFR_OK);
      CHECK(rfPolicy().rfTestEnd() == RFT_DONE && cwKeyed() == 21 && shimMillis - t0 >= real + morse(config.idCallsign).totalMs);
    }
    // A file that does not end: the step's own bound (twice its length and
    // 5 s) ends the test, as a fault, long before the pass's; the callsign
    // after it is not sent.
    boot(false, true);
    played.clear();
    filePlayMs = 4000000;
    cwKeyedReset();
    CHECK(stageBound("signal\nwait 10\nplay demo.wav\nid\nwait 3000\n", false, b, 70000));
    t0 = shimMillis;
    CHECK(boundTest(b) == RFR_OK);
    CHECK(rfPolicy().rfTestEnd() == RFT_STALLED && cwKeyed() == 0 && !si5351.radiating() && rfOffConfirmed() && rfGateTick() == IDLE);
    CHECK(shimMillis - t0 >= 10000 + 145000 && lastRfSeen - t0 <= 10000 + 145000 + 30 && shimMillis - t0 <= 10000 + 145000 + 60);
    CHECK((unsigned long)b.seconds * 1000 > 4000000);
    // A file the player gives up on (the sink takes nothing, the drive
    // gives less than the file): a fault, said as one, and nothing after it
    for (AudioEnd how : {PLAYED_STALLED, PLAYED_BAD}) {
      boot(false, true);
      played.clear();
      filePlayMs = 70000;
      fileFailsAfterMs = 2000;
      fileEndsAs = how;
      cwKeyedReset();
      CHECK(stageBound("signal\nplay demo.wav\nid\nplay nokia.rtttl\n", false, b, 70000));
      t0 = shimMillis;
      CHECK(boundTest(b) == RFR_OK);
      CHECK(rfPolicy().rfTestEnd() == RFT_AUDIO && played.size() == 1 && cwKeyed() == 0 && !si5351.radiating() && rfOffConfirmed());
      CHECK(shimMillis - t0 >= 2000 && shimMillis - t0 <= 2000 + 30 && lastRfSeen - t0 <= 2000 + 10);
      CHECK(std::string(rfTestEndText(RFT_AUDIO)).find("did not play to its end") != std::string::npos);
      fileFailsAfterMs = 0;
      fileEndsAs = PLAYED_EOF;
    }
    // STOP in the middle of a file is STOP, not a fault of the file
    boot(false, true);
    played.clear();
    filePlayMs = 70000;
    CHECK(stageBound("signal\nplay demo.wav\nid\n", false, b, 70000));
    stopAskedAt = (long)shimMillis + 30000;
    CHECK(boundTest(b) == RFR_OK && rfPolicy().rfTestEnd() == RFT_STOPPED && audioLastEnd() == PLAYED_ABORTED);
    // a file without a length: not sent
    String why;
    CHECK(!stageBound("signal\nplay demo.wav\n", false, b, 0, &why) && why.indexOf("length") > 0);
    // long files are fine; one the clock cannot time is refused
    CHECK(stageBound("signal\nplay demo.wav\n", false, b, 700000) && b.seconds == 3 + 1405);
    rfTestUnstage();
    CHECK(stageBound("signal\nrepeat 5\nplay demo.wav\nend\n", false, b, 130000) && b.passMs > 650000);
    rfTestUnstage();
    CHECK(!stageBound("signal\nplay demo.wav\n", false, b, 0xFFFFFFFFFFFFFFFFULL, &why) && why.indexOf("longer than the fox can time") > 0);
    CHECK(!stageBound("signal\nplay demo.wav\n", false, b, 0x7FFFFFFFFFFFFFFFULL, &why));
    filePlayMs = 3000;
  }
}

// "repeat 1" is a loop with an "end" of its own (2.0.0-rc.20): what follows
// that "end" still belongs to the loop around it. The pass takes the time it
// was worked out to take, and sends exactly what the lines say.
static void testLoopsOfOne() {
  for (int is80 = 0; is80 < 2; is80++) {
    boot(is80, true);
    const Morse m1 = morse(config.cwMessage1), m2 = morse(config.cwMessage2), id = morse(config.idCallsign);
    struct {
      const char *text;
      unsigned one, two, ids, pauses; // how often each is sent; seconds of "wait"
    } passes[] = {
        {"repeat 2\nrepeat 1\ncwmsg1\nend\nwait 5\ncwmsg2\nend\nid\n", 2, 2, 1, 10},
        {"repeat 1\ncwmsg1\nend\nid\n", 1, 0, 1, 0},
        {"repeat 3\nrepeat 1\nrepeat 1\ncwmsg1\nend\nwait 1\nend\nid\nend\ncwmsg2\n", 3, 1, 3, 3},
        {"repeat 1\nrepeat 2\ncwmsg1\nend\nrepeat 1\nwait 2\nend\ncwmsg2\nend\nid\n", 2, 1, 1, 2},
        {"repeat 1\nrepeat 1\nrepeat 1\nrepeat 1\nrepeat 1\nrepeat 1\nrepeat 1\nrepeat 2\ncwmsg1\nend\nid\nend\nend\nend\nend\nend\nend\nend\ncwmsg2\n", 2, 1, 1, 0},
    };
    for (auto &p : passes) {
      boot(is80, true);
      RfBound b;
      CHECK(stageBound(p.text, is80, b));
      unsigned long t0 = shimMillis;
      CHECK(boundTest(b) == RFR_OK && rfPolicy().rfTestEnd() == RFT_DONE);
      unsigned long took = shimMillis - t0, all = p.one * m1.totalMs + p.two * m2.totalMs + p.ids * id.totalMs + p.pauses * 1000;
      unsigned long keyed = p.one * m1.keyMs + p.two * m2.keyMs + p.ids * id.keyMs;
      CHECK(took == all && rfMs == (is80 ? keyed : all) && toneMs == (is80 ? 0 : keyed));
      CHECK(took <= b.passMs && b.passMs - took <= 60 * RF_STEP_ALLOW_MS);
    }
  }
}

static void testPayloadRefused() {
  // What cannot be sent is refused before anything is staged; the reason
  // names the line. Nothing of such a payload is ever played.
  struct {
    const char *text;
    const char *says;
  } bad[] = {
      {"signal\ncwmsg1\nplay demo.wav\n", "step 3 (\"play demo.wav\"): audio files"},
      {"signal\nrandom *.mod\n", "step 2 (\"random *.mod\"): audio files"},
      {"pwm\n", "step 1 (\"pwm\"): audio files"},
      {"cwmsg1\nfreq 145.500\nid\n", "step 2 (\"freq 145.500\"): an RF test does not change the frequency"},
      {"ring\n", "telephone tones"},
      {"busy\n", "telephone tones"},
      {"congestion\n", "telephone tones"},
      {"cwmsg1\nnonsense\n", "the payload has an error"},
      {"wait 99999\n", "the payload has an error"},
      {"", "the payload has an error"},
      {"freq 3.579\n", "the payload has an error"}, // outside the 2 m band
  };
  for (auto &c : bad) {
    boot(false, true);
    String why;
    CHECK(!stage(c.text, false, &why));
    CHECK(why.indexOf(c.says) >= 0);
    unsigned long t0 = shimMillis;
    CHECK(payloadTest(30) == RFR_OK && shimMillis == t0 && !everRf && toneMs == 0); // nothing staged: nothing sent
  }
  // 80 m: audio and carrier commands are skipped by the fox, so also here;
  // a frequency change is still refused
  boot(true, true);
  String why;
  CHECK(stage("signal\nplay demo.wav\ncwmsg1\nrandom *.wav\ntone 800 500\nring\nnosignal\nid\n", true, &why));
  Morse m1 = morse(config.cwMessage1), id = morse(config.idCallsign);
  unsigned long t0 = shimMillis;
  CHECK(payloadTest(60) == RFR_OK && shimMillis - t0 == m1.totalMs + id.totalMs && rfMs == m1.keyMs + id.keyMs && toneMs == 0);
  CHECK(!stage("cwmsg1\nfreq 3.579\n", true, &why) && why.indexOf("step 2") == 0);
  {
    // loops inside each other: as many as the player keeps, and no more
    std::string in8, in9 = "repeat 2\n";
    for (int i = 0; i < 8; i++)
      in8 += "repeat 2\n";
    in9 += in8;
    in8 += "wait 1\n";
    in9 += "wait 1\n";
    for (int i = 0; i < 8; i++) {
      in8 += "end\n";
      in9 += "end\n";
    }
    in9 += "end\n";
    bool ok8 = stage(in8.c_str(), true, &why);
    bool ok9 = stage(in9.c_str(), true, &why);
    // (refused by the payload check already; the compiler has the same limit)
    CHECK(ok8 && !ok9 && why.indexOf("loops inside each other") > 0);
  }
  CHECK(!stage("play demo.wav\n", true, &why) && why.indexOf("no step") >= 0); // nothing left to send
  // no valid sensor reading: "temp" / "bat" cannot be sent
  RfProgram prog;
  CHECK(!rfProgramCompile("temp\n", config, BAND_2M, NAN, 3.9f, prog, why) && why.indexOf("no valid reading") >= 0);
  CHECK(!rfProgramCompile("bat\n", config, BAND_2M, 20.0f, NAN, prog, why) && why.indexOf("no valid reading") >= 0);
  CHECK(rfProgramCompile("temp\nbat\n", config, BAND_2M, 20.0f, 4.1f, prog, why) && prog.text[0] == "T 20 C" && prog.text[1] == "B 4.1 V");
}

static void testPayloadStops() {
  unsigned long worstGate = 0, worstStop = 0, worstTail = 0;
  for (int is80 = 0; is80 < 2; is80++) {
    boot(is80, true);
    CHECK(stage(PAYLOAD, is80));
    unsigned long t0 = shimMillis;
    CHECK(payloadTest(60) == RFR_OK);
    unsigned long total = shimMillis - t0;
    // the longest the player can take to come back once the test is over:
    // the rest of a Morse character, or one step of "homing"
    unsigned long tailMax = std::max({morse(config.cwMessage2).longestCharMs, morse(config.idCallsign).longestCharMs, morse("B 3.9 V").longestCharMs, 180UL}) + RF_GATE_SLICE_MS;
    for (unsigned long at = 1; at < total; at += 37) {
      for (int what = 0; what < 4; what++) {
        boot(is80, true);
        CHECK(stage(PAYLOAD, is80));
        t0 = shimMillis;
        unsigned long firedAt = 0;
        bool fired = false;
        if (what == 3)
          stopAskedAt = (long)(t0 + at);
        else
          atHook = [&] {
            unsigned long t = shimMillis - t0;
            if (fired || t < at)
              return;
            fired = true;
            firedAt = t;
            if (what == 0)
              shimUsbConnected = shimUsbMounted = false;
            else if (what == 1)
              rfExitRequest(FOX_EXIT_BOOTSEL);
            else
              rfGateBatteryCutoff();
          };
        CHECK(payloadTest(60) == RFR_OK);
        atHook = nullptr;
        CHECK(!si5351.radiating() && !si5351.out && stageDown() && shimWdtStarts == shimWdtStops && toneHz == 0);
        if (what == 3) {
          if (stopServedAt < 0) {
            CHECK(rfPolicy().rfTestEnd() == RFT_DONE && total - at <= RF_TEST_SERVICE_MS + 20);
            continue;
          }
          unsigned long wait = (unsigned long)stopServedAt - (t0 + at);
          CHECK(rfPolicy().rfTestEnd() == RFT_STOPPED && wait <= RF_TEST_SERVICE_MS + 20);
          CHECK(lastRfSeen <= (unsigned long)stopServedAt && shimMillis - (unsigned long)stopServedAt <= tailMax);
          worstStop = std::max(worstStop, wait);
          continue;
        }
        if (!fired) { // the last wait ended exactly at the end
          CHECK(rfPolicy().rfTestEnd() == RFT_DONE);
          continue;
        }
        CHECK(rfPolicy().rfTestEnd() == (what == 0 ? RFT_HOST_LOST : what == 1 ? RFT_EXIT : RFT_BATTERY));
        unsigned long rfAfter = lastRfSeen > t0 + firedAt ? lastRfSeen - (t0 + firedAt) : 0;
        unsigned long tail = shimMillis - (t0 + firedAt);
        CHECK(rfAfter == 0); // seen at the first look after it: RF never observed later
        CHECK(firedAt - at <= 20 && tail <= tailMax);
        worstGate = std::max(worstGate, firedAt - at);
        worstTail = std::max(worstTail, tail);
        if (what == 1) {
          CHECK(rfExitWanted() == FOX_EXIT_BOOTSEL && rfExitPrepare() && !si5351.out && !si5351.pwr);
        }
      }
    }
    // a payload longer than the test: cut off when the time is up
    boot(is80, true);
    CHECK(stage("repeat 1000\ncwmsg1\nwait 1\nend\n", is80));
    t0 = shimMillis;
    CHECK(payloadTest(60) == RFR_OK);
    CHECK(rfPolicy().rfTestEnd() == RFT_TIMEOUT && lastRfSeen - t0 <= 60000 && shimMillis - t0 <= 60000 + morse(config.cwMessage1).longestCharMs + RF_GATE_SLICE_MS);
    CHECK(!si5351.radiating() && rfGateTick() == IDLE);
    // the page stops reporting in during a long pause with the carrier on
    boot(is80, true);
    CHECK(stage("cw1\nwait 30\n", is80));
    pageReports = false;
    t0 = shimMillis;
    CHECK(payloadTest(60) == RFR_OK);
    CHECK(rfPolicy().rfTestEnd() == RFT_SILENT && everRf && lastRfSeen - t0 <= RF_TEST_KEEPALIVE_MS && shimMillis - t0 <= RF_TEST_KEEPALIVE_MS + 20 + RF_GATE_SLICE_MS);
  }
  std::cout << "  payload, worst case in simulation: wait slice in which an event fell " << worstGate << " ms, Stop asked to served " << worstStop
            << " ms, player returned after " << worstTail << " ms (without RF)\n";
}

int main() {
  testSendersWithoutTest();
  testMessageWithoutMorse();
  testNothingToSend();
  testSilentUntilTheFirstElement();
  testPauseAfterKeyDown();
  testExpiredDryRunKeysNothing();
  testPlaysWhatWasGranted();
  testBackToBack();
  testReportTellsApart();
  testReadBackBound();
  testOffAgainKeepsSettings();
  testNothingElsePlays();
  testStops();
  testChipFaultMidTest();
  testPayloadPlays();
  testMessageWithoutMorseInTest();
  testCarrierOfATextInTest();
  testCarrierAfterAReading();
  testPayloadRefused();
  testFilesCompile();
  testFilesPlay();
  testPayloadStops();
  testTuning();
  testFreqTestGone();
  testToItsEnd();
  testPauseIsInTheBound();
  testPauseAfterAFileIsInTheBound();
  testLoopsOfOne();
  std::cout << "CW senders and payload player on the RF gate, " << (SMARTFOX_RF_MANUAL ? "manual-RF bench" : "regular") << " firmware: " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

#else
// Classic and hard-inhibit firmware: no RF test, and the senders as before.
int main() {
  testSendersWithoutTest();
  testMessageWithoutMorse();
  testNothingToSend();
  testSilentUntilTheFirstElement();
  testPauseAfterKeyDown();
#if !SMARTFOX_RF_INHIBIT
  testExpiredDryRunKeysNothing();
#endif
  testTuning();
  for (int is80 = 0; is80 < 2; is80++) {
    for (int k = 0; k < 8; k++) {
      boot(is80, true);
      // even with a payload compiled and staged: nothing is granted, nothing plays
      RfProgram prog;
      String why;
      CHECK(rfProgramCompile("cw1\nwait 5\n", config, is80 ? BAND_80M : BAND_2M, 20.0f, 4.0f, prog, why));
      rfTestStage(prog);
      unsigned long t0 = shimMillis;
      CHECK(rfTestStart((RfTestKind)k, 30) != RFR_OK);
      rfTestPlay();
      CHECK(shimMillis == t0 && !everRf && !rfPolicy().rfTest());
      rfTestUnstage();
    }
    boot(is80, false);
    CHECK(rfExitPrepare() && !rfTestQuiet() && !rfExitGuarded());
  }
  std::cout << "CW senders on the RF gate, " << (SMARTFOX_RF_INHIBIT ? "hard-inhibit bench" : "classic") << " firmware: " << checks << " checks, "
            << failures << " failed\n";
  return failures ? 1 : 0;
}
#endif

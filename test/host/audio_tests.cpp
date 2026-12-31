// The fox's own audio players (src/pwm.cpp, src/mod.cpp with lib/micromod,
// src/rtttl.cpp, src/audiofile.cpp) as an RF test and the field run them,
// on the real RF gate and policy and under the player of a compiled payload
// (src/radiocw.cpp). The drive is memory (shim_audio/FatFS.h); the audio
// sink is a model of arduino-pico's PWMAudio that keeps every sample that
// left the pin (shim_audio/PWMAudio.h); time is simulated. Nothing here is
// a measurement of a real fox: what is shown is which samples the players
// hand to the sink, when, and what they do when the sink or the file fails.
#include "audiodur.h"
#include "config.h"
#include "cw.h"
#include "demo_audio.h"
#include "leds.h"
#include "loopmod.h"
#include "mod.h"
#include "morse.h"
#include "pwm.h"
#include "radiocw.h"
#include "rfgate.h"
#include "rfprogram.h"
#include "rtttl.h"
#include "scheduler.h"
#include "si5351.h"
#include "soundfiles.h"
#include "storage.h"
#include <FatFS.h>
#include <cmath>
#include <functional>
#include <iostream>
#include <unistd.h>
extern "C" {
#include "micromod.h"
}

unsigned long shimMillis = 0;
ShimSerial Serial;
bool shimUsbConnected = false, shimUsbMounted = false, shimUsbSuspended = false;
Si5351 si5351;
Config config;

static LEDState led = LED_IDLE;
void ledSetState(LEDState s) { led = s; }
LEDState ledGetState() { return led; }
void ledTick() {}
void schedulerNoteIDSent() {}
static bool driveMine = true;
bool storageMine() { return driveMine; }

static int failures = 0, checks = 0;
#define CHECK(c)                                                                                  \
  do {                                                                                            \
    checks++;                                                                                     \
    if (!(c)) {                                                                                   \
      failures++;                                                                                 \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  " << #c << "\n";                 \
    }                                                                                             \
  } while (0)

// ---- the page, as the gate sees it: served from inside the players
static int services = 0;
static unsigned long lastService = 0, longestGap = 0;
static bool pageReports = true;
static long stopAt = -1;
static void service() {
  services++;
  if (shimMillis - lastService > longestGap)
    longestGap = shimMillis - lastService;
  lastService = shimMillis;
  if (pageReports)
    rfTestKeepAlive();
  if (stopAt >= 0 && (long)shimMillis >= stopAt) {
    stopAt = -1;
    rfTestStop(RFT_STOPPED);
  }
}
static unsigned long rfMs = 0, lastHook = 0;
static void hook() {
  unsigned long d = shimMillis - lastHook;
  lastHook = shimMillis;
  if (si5351.radiating())
    rfMs += d;
}
// The players wait for the sink in a loop around yield(): time passes there.
static void tick() { delay(1); }

static void boot(bool withHost) {
  shimMillis = 1000;
  si5351 = Si5351();
  shimUsbConnected = shimUsbMounted = withHost;
  shimUsbSuspended = false;
  rfGateBegin();
  rfGateSetConfig(true, true);
  rfHwSetTxOffsetHz(0);
  rfHwPrepare(14545000000ULL);
  foxServiceHook(service);
  cwSetKeying(CW_KEY_TONE);
  config = Config();
  config.cwWPM = 12;
  config.cwFreq = "700";
  config.cwVolume = 100;
  config.idCallsign = "ON0FOX";
  config.cwMessage1 = "MOE";
  shimDelayHook = hook;
  shimYieldHook = tick;
  for (int i = 0; i < 160; i++) {
    shimMillis += 100;
    rfGateTick();
  }
  lastHook = shimMillis;
  rfMs = 0;
  services = 0;
  longestGap = 0;
  lastService = shimMillis;
  pageReports = true;
  stopAt = -1;
  pwm.reset();
  shimReadFailAt = -1;
  driveMine = true;
}

static std::string wavFile(uint32_t rate, const std::vector<int16_t> &pcm, uint32_t claimBytes = 0xFFFFFFFF) {
  std::string d((const char *)pcm.data(), pcm.size() * 2);
  auto u32 = [](uint32_t v) { return std::string((const char *)&v, 4); };
  auto u16 = [](uint16_t v) { return std::string((const char *)&v, 2); };
  uint32_t n = claimBytes == 0xFFFFFFFF ? (uint32_t)d.size() : claimBytes;
  return "RIFF" + u32(36 + n) + "WAVEfmt " + u32(16) + u16(1) + u16(1) + u32(rate) + u32(rate * 2) + u16(2) + u16(16) + "data" + u32(n) + d;
}
static std::vector<int16_t> pcmOf(const std::string &wav) {
  std::vector<int16_t> v((wav.size() - 44) / 2);
  memcpy(v.data(), wav.data() + 44, v.size() * 2);
  return v;
}
static std::string demo(const char *name) {
  for (size_t i = 0; i < DEMO_FILE_COUNT; i++)
    if (!strcmp(DEMO_FILES[i].name, name))
      return std::string((const char *)DEMO_FILES[i].data, DEMO_FILES[i].size);
  return "";
}
// What the fox's MOD player hands to the sink for this file: the library's
// own output, mixed to mono as src/mod.cpp does. 'times': each side of it
// that many times as large, in the 16 bits it has.
static std::vector<int16_t> modReference(const std::string &file, int gain, int times = 1) {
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
      int m = (int)(int16_t)(st[i * 2] * times) + (int)(int16_t)(st[i * 2 + 1] * times);
      outv.push_back((int16_t)(m > 32767 ? 32767 : m < -32768 ? -32768 : m));
    }
    at += n;
  }
  return outv;
}
static bool startsWith(const std::vector<int16_t> &all, const std::vector<int16_t> &want) {
  return all.size() >= want.size() && std::equal(want.begin(), want.end(), all.begin());
}
static double rms(const std::vector<int16_t> &v, size_t a, size_t b) {
  double s = 0;
  for (size_t i = a; i < b && i < v.size(); i++)
    s += (double)v[i] * v[i];
  return b > a ? std::sqrt(s / (double)(b - a)) : 0;
}

// ---- WAV files as other programs write them, and as nobody should
struct Chunk {
  std::string id, body;
  long long says = -1; // the size it gives; -1: its own
};
static std::string riff(const std::vector<Chunk> &chunks, bool pad = true) {
  auto u32 = [](uint32_t v) { return std::string((const char *)&v, 4); };
  std::string d = "WAVE";
  for (auto &c : chunks) {
    d += c.id + u32(c.says < 0 ? (uint32_t)c.body.size() : (uint32_t)c.says) + c.body;
    if (pad && (c.body.size() & 1))
      d += '\0';
  }
  return "RIFF" + u32((uint32_t)d.size()) + d;
}
static void testWavChunks() {
  auto u32 = [](uint32_t v) { return std::string((const char *)&v, 4); };
  auto u16 = [](uint16_t v) { return std::string((const char *)&v, 2); };
  const std::string fmt = u16(1) + u16(1) + u32(8000) + u32(16000) + u16(2) + u16(16);
  std::vector<int16_t> pcm(800);
  for (size_t i = 0; i < pcm.size(); i++)
    pcm[i] = (int16_t)(1000 + i);
  const std::string sound((const char *)pcm.data(), pcm.size() * 2);
  auto good = [&](const std::vector<Chunk> &c) {
    shimFiles["/chunks.wav"] = riff(c);
    boot(false);
    uint64_t ms = 0;
    String why;
    bool timed = audioFilePlayMs("/chunks.wav", ms, why);
    radioPlayFile("/chunks.wav");
    return timed && ms >= 100 && ms <= 100 + 300 && audioLastEnd() == PLAYED_EOF && startsWith(pwm.out, pcm) && pwm.lostAtEnd == 0;
  };
  // refused, nothing played, and found out with a few short reads
  auto bad = [&](const std::string &file) {
    shimFiles["/chunks.wav"] = file;
    boot(false);
    uint64_t ms = 1;
    String why;
    unsigned long before = shimBytesRead, t0 = shimMillis;
    alarm(20); // a player that never comes back ends the test here
    bool timed = audioFilePlayMs("/chunks.wav", ms, why);
    audioSetEnd(PLAYED_EOF);
    radioPlayFile("/chunks.wav");
    alarm(0);
    return !timed && ms == 0 && audioLastEnd() == PLAYED_BAD && pwm.begins == pwm.ends && pwm.out.empty() && shimBytesRead - before <= 3 * 64 * 24 && shimMillis - t0 < 300;
  };
  CHECK(good({{"fmt ", fmt}, {"data", sound}}));
  // chunks of an odd size, before and after "fmt ": the pad byte is skipped
  for (size_t n = 0; n < 9; n++) {
    CHECK(good({{"LIST", std::string(n, 'i')}, {"fmt ", fmt}, {"fact", std::string(n, 'f')}, {"data", sound}}));
    CHECK(good({{"fmt ", fmt + std::string(n, 'x')}, {"data", sound}})); // (WAVE_FORMAT_EXTENSIBLE and the like)
  }
  {
    std::vector<Chunk> many(40, Chunk{"junk", "abc"});
    many.push_back({"fmt ", fmt});
    many.push_back({"data", sound});
    CHECK(good(many));
    many.insert(many.begin(), 60, Chunk{"junk", ""});
    CHECK(bad(riff(many))); // no WAV file has a hundred chunks before its sound
    CHECK(bad(riff(std::vector<Chunk>(5000, Chunk{"junk", ""}))));
  }
  // sizes that lead back to the same chunk in 32 bits, or past the file's end
  for (uint32_t says : {0xFFFFFFFFu, 0xFFFFFFFEu, 0xFFFFFFF9u, 0xFFFFFFF8u, 0xFFFFFFF7u, 0xFFFFFFF0u, 0xFFFFFFE0u, 0x80000000u, 0x7FFFFFFFu, 1000000u}) {
    CHECK(bad(riff({{"junk", "abcd", says}, {"fmt ", fmt}, {"data", sound}})));
    CHECK(bad(riff({{"fmt ", fmt, says}, {"data", sound}})));
    CHECK(bad(riff({{"fmt ", fmt}, {"junk", "abcd", says}, {"data", sound}})));
  }
  for (uint32_t says = 0; says < 16; says++) // a format shorter than a format is
    CHECK(bad(riff({{"fmt ", fmt.substr(0, says)}, {"data", sound}})));
  CHECK(bad(riff({{"data", sound}, {"fmt ", fmt}})) && bad(riff({{"fmt ", fmt}})) && bad(riff({})) && bad("RIFF") && bad(std::string("RIFF\0\0\0\0WAVE", 12)));
  shimFiles.erase("/chunks.wav");
}

// The field: a file ends with the slot, not with its last note, in every
// format, wherever the slot closes in it.
static bool slotIsOpen = true;
static unsigned long closesAt = 0;
static void testSlotEndsFiles() {
  if (SMARTFOX_RF_INHIBIT || SMARTFOX_RF_MANUAL)
    return; // no field
  for (const char *f : {"/long.wav", "/demo.mod", "/demo.rtttl"})
    for (unsigned long after : {0UL, 30UL, 333UL, 900UL}) {
      boot(false);
      CHECK(rfGateTick() == RF_ARMED_FIELD);
      slotIsOpen = true;
      rfRunBegin([]() { return slotIsOpen; });
      radioSignal();
      CHECK(si5351.radiating());
      closesAt = shimMillis + after;
      shimDelayHook = [] {
        hook();
        if (shimMillis >= closesAt)
          slotIsOpen = false;
      };
      if (after == 0)
        slotIsOpen = false;
      radioPlayFile(f);
      CHECK(audioLastEnd() == PLAYED_ABORTED && foxAbort() && !si5351.radiating() && pwm.begins == pwm.ends);
      CHECK(shimMillis <= closesAt + 20 && rfMs <= after + 2 * RF_GATE_SLICE_MS);
      slotIsOpen = true;
      radioSignal(); // the next line of the payload asks again: that run is over
      CHECK(!si5351.radiating());
      rfRunEnd();
      shimDelayHook = hook;
    }
}

// A MOD whose song never ends (2.0.0-rc.20): two channels with pattern loops
// that start each other again (loopmod.h). The fox counts a song before it
// plays it. That count had no limit and never looked at the gate: the player
// did not come back, and the carrier, which is on before the file starts,
// stayed on past the slot and the battery's cutoff.
// On the fox the count takes time. Here the clock moves at every look at the
// gate, by the hook the battery watch has on the fox (main.cpp).
enum RunOver { BY_SLOT, BY_BATTERY, BY_COMPUTER, BY_NOTHING };
static RunOver overBy = BY_NOTHING;
static long gateLooks = 0, overAtLook = 0;
static void lookCosts() {
  shimMillis += 1;
  if (++gateLooks != overAtLook)
    return;
  if (overBy == BY_SLOT)
    slotIsOpen = false;
  if (overBy == BY_BATTERY)
    rfGateBatteryCutoff();
  if (overBy == BY_COMPUTER)
    shimUsbConnected = shimUsbMounted = true;
}
static void testSongWithoutEnd() {
  const bool field = !SMARTFOX_RF_INHIBIT && !SMARTFOX_RF_MANUAL;
  shimFiles["/loop.mod"] = loopMod(1, 2);                    // never ends
  shimFiles["/long.mod"] = loopMod(LOOPMOD_ORDERS_LONG, 0);  // ends after 906 s
  shimFiles["/fits.mod"] = loopMod(LOOPMOD_ORDERS_OK, 0);    // ends after 899 s
  shimFiles["/ends.mod"] = loopMod(1, 1);                    // has a loop, and ends after 9 s
  CHECK(shimFiles["/loop.mod"].size() == 2108 && shimFiles["/loop.mod"].size() == shimFiles["/ends.mod"].size());
  alarm(60); // a count that never comes back ends the test here

  // the payload of the fox, with the carrier on: "signal", then "play"
  for (const char *f : {"/loop.mod", "/long.mod"}) {
    boot(false);
    CHECK(rfGateTick() == (SMARTFOX_RF_INHIBIT ? RF_HOLD_INHIBIT : SMARTFOX_RF_MANUAL ? RF_HOLD_MANUAL : RF_ARMED_FIELD));
    slotIsOpen = true;
    rfRunBegin([]() { return slotIsOpen; });
    radioSignal();
    CHECK(rfCarrierWanted() && si5351.radiating() == field);
    audioSetEnd(PLAYED_EOF);
    radioPlayFile(f);
    // refused: nothing played, and the carrier is not asked for any more
    CHECK(audioLastEnd() == PLAYED_BAD && pwm.begins == 0 && pwm.out.empty());
    CHECK(!rfCarrierWanted() && !rfCarrierOn() && !si5351.radiating() && ledGetState() != LED_TX);
    // the run is not over: what comes next in the payload is sent
    CHECK(!foxAbort());
    radioSignal();
    CHECK(si5351.radiating() == field);
    radioPlayFile("/demo.wav");
    CHECK(audioLastEnd() == PLAYED_EOF && startsWith(pwm.out, pcmOf(shimFiles["/demo.wav"])) && si5351.radiating() == field);
    radioNoSignal();
    rfRunEnd();
  }

  // The payload holds the carrier for what it sends next (2.0.0-rc.20). A file that
  // plays switches it on again before its first sample, whatever its kind; one that
  // does not play leaves it off, and still due.
  for (const char *f : {"/demo.wav", "/demo.mod", "/demo.rtttl"}) {
    boot(false);
    rfRunBegin();
    radioSignal();
    radioPlayFile("/loop.mod");
    CHECK(!radioCarrierDue() && !si5351.radiating());
    radioHold();
    CHECK(radioCarrierDue() && !rfCarrierWanted() && !si5351.radiating() && ledGetState() != LED_TX);
    radioPlayFile("/gone.wav");
    CHECK(audioLastEnd() == PLAYED_BAD && radioCarrierDue() && !rfCarrierWanted() && !si5351.radiating());
    audioSetEnd(PLAYED_NONE);
    rfMs = 0;
    const unsigned long from = shimMillis;
    radioPlayFile(f);
    CHECK(audioLastEnd() == PLAYED_EOF && rfCarrierWanted() && si5351.radiating() == field && (ledGetState() == LED_TX) == true);
    CHECK(rfMs + 2 >= (field ? shimMillis - from : 0) && (field || rfMs == 0));
    radioNoSignal();
    // held, and then switched off: nothing is due
    radioSignal();
    radioHold();
    radioNoSignal();
    CHECK(!radioCarrierDue());
    radioPlayFile(f);
    CHECK(audioLastEnd() == PLAYED_EOF && !rfCarrierWanted() && !si5351.radiating());
    radioResume();
    CHECK(!rfCarrierWanted());
    rfRunEnd();
  }

  // the run is over while the song is counted: the count stops at the next
  // look, the output is off, and the request with it
  if (field)
    for (RunOver why : {BY_SLOT, BY_BATTERY, BY_COMPUTER}) {
      boot(false);
      slotIsOpen = true;
      rfRunBegin([]() { return slotIsOpen; });
      radioSignal();
      CHECK(si5351.radiating());
      overBy = why;
      overAtLook = 300; // (loading this file takes two)
      gateLooks = 0;
      rfTickHook(lookCosts);
      radioPlayFile("/loop.mod");
      rfTickHook(nullptr);
      if (getenv("AUDIO_NUMBERS"))
        std::cerr << "run over at look 300 of the count: back after look " << gateLooks << "\n";
      CHECK(audioLastEnd() == PLAYED_ABORTED && pwm.begins == 0 && pwm.out.empty());
      CHECK(gateLooks >= overAtLook && gateLooks <= overAtLook + 3);
      CHECK(foxAbort() && !rfCarrierWanted() && !rfCarrierOn() && !si5351.radiating());
      rfRunEnd();
      CHECK(!si5351.radiating());
    }

  // before an RF test: it is refused, with the reason, and so is a song that
  // ends but takes longer than the fox plays
  for (const char *f : {"/loop.mod", "/long.mod"}) {
    boot(true);
    uint64_t ms = 1;
    String why;
    CHECK(!audioFilePlayMs(f, ms, why) && ms == 0 && std::string(why.c_str()).find("15 minutes") != std::string::npos);
  }
  // one that is just within the limit, and one with a loop that ends, are
  // timed as before
  {
    boot(true);
    uint64_t ms = 0;
    String why;
    CHECK(audioFilePlayMs("/fits.mod", ms, why) && ms == (LOOPMOD_ORDERS_OK * (uint64_t)LOOPMOD_ORDER_SAMPLES * 1000 + 22049) / 22050 + 250);
    CHECK(audioFilePlayMs("/ends.mod", ms, why) && ms == 9490);
    boot(false);
    unsigned long t0 = shimMillis;
    radioPlayFile("/ends.mod");
    CHECK(audioLastEnd() == PLAYED_EOF && pwm.begins == 1 && pwm.ends == 1 && pwm.lostAtEnd == 0 && shimMillis - t0 >= 9240 && shimMillis - t0 <= 9240 + 400);
  }

  // in an RF test: a file put there after it was timed ends the test as a
  // fault, and STOP is heard while the song is counted
  if (SMARTFOX_RF_TESTS)
    for (bool stop : {false, true}) {
      boot(true);
      CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
      radioSignal();
      CHECK(si5351.radiating());
      overBy = BY_NOTHING;
      gateLooks = 0;
      rfTickHook(lookCosts);
      unsigned long t0 = shimMillis;
      stopAt = stop ? (long)t0 + 200 : -1;
      radioPlayFile("/loop.mod");
      unsigned long took = shimMillis - t0;
      rfTickHook(nullptr);
      CHECK(audioLastEnd() == (stop ? PLAYED_ABORTED : PLAYED_BAD) && pwm.begins == 0);
      CHECK(!rfCarrierWanted() && !si5351.radiating());
      if (stop)
        CHECK(rfPolicy().rfTestEnd() == RFT_STOPPED && took >= 200 && took <= 200 + RF_TEST_SERVICE_MS + 5);
      else
        CHECK(services > 10 && longestGap <= RF_TEST_SERVICE_MS + 5); // the page was served all through the count
      rfTestStop(RFT_DONE);
      rfTestRunEnded();
    }
  alarm(0);
  for (const char *f : {"/loop.mod", "/long.mod", "/fits.mod", "/ends.mod"})
    shimFiles.erase(f);
}

// Morse right after a file (2.0.0-rc.20). The sound of a file is a key-down to its
// last sample, as that of "tone" is: a text that began in the same moment lost its
// first element in it, and ON0FOX was heard as MN0FOX. It waits 7 dits (at 12 wpm
// 700 ms), whatever plays the file. One that follows silence begins at once: that of a
// "wait", or a word space of it in the file itself, or nothing that was heard.
static void testMorseAfterAFile() {
  const unsigned long id = morseUnits("ON0FOX") * 100UL;
  // For how long the pin was silent when the file was over: since its last sound.
  static unsigned long soundAt = 0;
  static size_t looked = 0;
  auto listen = [] {
    hook();
    if (audioBusy)
      pwm.drained(); // (brings pwm.out up to now)
    for (; looked < pwm.out.size(); looked++)
      if (pwm.out[looked] > 32 || pwm.out[looked] < -32)
        soundAt = shimMillis;
  };
  auto start = [&] {
    boot(false);
    pwm.reset();
    looked = 0;
    soundAt = 0;
    shimDelayHook = listen;
    rfRunBegin();
    radioSignal();
  };
  auto end = [] {
    radioNoSignal();
    rfRunEnd();
    shimDelayHook = hook;
  };
  // How long the callsign takes now, with the pause before its first element.
  auto callsign = [] {
    const unsigned long t0 = shimMillis;
    radioCwId();
    return shimMillis - t0;
  };
  const int LATE = 40; // from the last sample of a file to the end of its player, ms: the sink's last buffer
  std::string below = soundWav(1000); // a sound on one side of zero only
  for (size_t i = 44; i + 1 < below.size(); i += 2)
    if (!(below[i + 1] & 0x80))
      below[i] = below[i + 1] = 0;
  const struct {
    const char *name;
    std::string file;
    unsigned long quiet; // the silence at its end, ms
    bool pause;
  } files[] = {
      {"/sound.wav", soundWav(1000), 0, true},
      {"/sound.mod", soundMod(8), 0, true},
      {"/sound.rtttl", soundTune(), SOUND_TUNE_GAP_MS, true},
      {"/sound.rtx", soundTune(), SOUND_TUNE_GAP_MS, true},
      {"/demo.wav", shimFiles["/demo.wav"], 50, true},
      {"/below.wav", below, 1, true},
      // a silence shorter than a word space is no silence between two words
      {"/short.wav", soundWav(1000, 100), 100, true},
      {"/almost.wav", soundWav(1000, 699), 699, true},
      {"/short.mod", soundMod(8, 5), 3 * SOUND_MOD_ROW_MS, true},
      // a word space of it is, and the callsign after it is as it was
      {"/quiet.wav", soundWav(1000, 700), 700, false},
      {"/quiet.mod", soundMod(16, 8), 8 * SOUND_MOD_ROW_MS, false},
      {"/quiet.rtttl", soundTune(true), SOUND_TUNE_GAP_MS + 1000, false},
      {"/demo.mod", shimFiles["/demo.mod"], 1200, false},
      // also when it was recorded, and is not all zeros
      {"/hiss.wav", soundWav(1000, 1000, 32), 1000, false},
      {"/soft.wav", soundWav(1000, 1000, 33), 0, true},
  };
  for (auto &f : files) {
    shimFiles[f.name] = f.file;
    start();
    radioPlayFile(f.name);
    CHECK(audioLastEnd() == PLAYED_EOF && pwm.lostAtEnd == 0 && !audioBusy);
    const unsigned long silent = shimMillis - soundAt;
    CHECK(soundAt > 0 && silent + 2 >= f.quiet && silent <= f.quiet + LATE);
    const unsigned long took = callsign();
    if (took != (f.pause ? 700 : 0) + id || getenv("AUDIO_NUMBERS"))
      std::cerr << f.name << ": " << silent << " ms of silence at its end, and " << (long)(took - id) << " ms before the callsign\n";
    CHECK(took == (f.pause ? 700 : 0) + id);
    CHECK(callsign() == id); // the next one follows a text
    // a step of silence in between
    radioPlayFile(f.name);
    foxDelay(1000);
    CHECK(callsign() == id);
    // less of it than a dit does not count as one, but its time does
    radioPlayFile(f.name);
    foxDelay(60);
    CHECK(callsign() == (f.pause ? 640 : 0) + id);
    // the carrier goes off with the file, and comes with the callsign
    radioPlayFile(f.name);
    radioNoSignal();
    CHECK(callsign() == (f.pause ? 700 : 0) + id && !rfCarrierWanted());
    // it was off: nobody heard the file
    radioPlayFile(f.name);
    CHECK(callsign() == id);
    // the key was down before it, or another sound was
    radioCw1();
    foxDelay(500);
    radioPlayFile(f.name);
    CHECK(callsign() == (f.pause ? 700 : 0) + id);
    radioSignal();
    radioTone(800);
    foxDelay(500);
    radioTone(0);
    radioPlayFile(f.name);
    CHECK(callsign() == (f.pause ? 700 : 0) + id);
    end();
  }
  // A file that is not there, that the fox cannot play, or in which there is nothing
  // to hear: as if it were not in the payload.
  shimFiles["/silence.wav"] = soundWav(0, 1000, 20); // (as long as the one that is played before it)
  shimFiles["/pause.rtttl"] = "pause:d=4,o=5,b=240:p";
  shimFiles["/nothing.wav"] = soundWav(0);
  shimFiles["/loop.mod"] = loopMod(1, 2); // (never ends)
  for (const char *f : {"/gone.wav", "/gone.mod", "/gone.rtttl", "/junk.wav", "/junk.mod", "/junk.rtttl", "/silence.wav", "/pause.rtttl", "/nothing.wav", "/loop.mod"}) {
    start();
    radioPlayFile("/sound.wav"); // (what the sink knows of the file before it does not count)
    foxDelay(5000);
    radioPlayFile(f);
    CHECK(callsign() == id);
    end();
  }
  for (const char *f : {"/gone.wav", "/gone.mod", "/junk.rtttl"}) {
    start();
    radioPlayFile("/sound.wav");
    radioPlayFile(f); // takes no time: the callsign comes right after the sound
    CHECK(callsign() == 700 + id);
    end();
  }
  // One that is cut off, in the field, is cut in its sound: by the sink, by the drive.
  // (The one before it ended in silence.)
  for (const char *f : {"/long.wav", "/demo.mod"}) {
    start();
    radioPlayFile("/quiet.wav");
    pwm.freezeAfter = (long)pwm.out.size() + 3000;
    radioPlayFile(f);
    CHECK(audioLastEnd() == PLAYED_STALLED && callsign() == 700 + id);
    end();
  }
  start();
  radioPlayFile("/quiet.wav");
  shimReadFailAt = 4000;
  radioPlayFile("/long.wav");
  CHECK(audioLastEnd() == PLAYED_BAD && pwm.begins == 2 && callsign() == 700 + id);
  shimReadFailAt = -1;
  end();
  // At another speed the word space is another: 350 ms at 24 wpm.
  for (unsigned long quiet : {0UL, 50UL, 349UL, 350UL}) {
    shimFiles["/short.wav"] = soundWav(500, quiet);
    start();
    config.cwWPM = 24;
    radioPlayFile("/short.wav");
    CHECK(callsign() == (quiet < 350 ? 350 : 0) + id / 2);
    end();
  }
  for (auto &f : files)
    if (strncmp(f.name, "/demo", 5) != 0)
      shimFiles.erase(f.name);
  for (const char *f : {"/silence.wav", "/pause.rtttl", "/nothing.wav", "/loop.mod"})
    shimFiles.erase(f);
}

// One audio file played the way a step of an RF test plays it.
static void inRfTest(const char *path) {
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  radioSignal();
  radioPlayFile(path);
  rfTestStop(RFT_DONE);
  rfTestRunEnded();
}

int main() {
  const bool tests = SMARTFOX_RF_TESTS;
  shimFiles["/demo.wav"] = demo("demo.wav");
  shimFiles["/demo.mod"] = demo("demo.mod");
  shimFiles["/demo.rtttl"] = demo("demo.rtttl");
  const std::vector<int16_t> wav = pcmOf(shimFiles["/demo.wav"]);
  const std::vector<int16_t> mod = modReference(shimFiles["/demo.mod"], 32);
  CHECK(wav.size() == 4000 && mod.size() > 22050);
  // the demo WAV is two pips: the second one is in the last half of the file
  CHECK(rms(wav, 2000, 3600) > 1000);

  // ---- every sample of a file leaves the sink, the last ones included
  for (int mode = 0; mode < 2; mode++) {
    bool rf = mode == 1;
    if (rf && !tests)
      continue;
    // WAV
    boot(rf);
    unsigned long t0 = shimMillis;
    if (rf)
      inRfTest("/demo.wav");
    else
      radioPlayFile("/demo.wav");
    CHECK(pwm.begins == 1 && pwm.ends == 1 && pwm.lastRate == 8000 && pwm.refused == 0);
    if (getenv("AUDIO_NUMBERS"))
      std::cerr << (rf ? "RF test" : "field") << ": demo.wav " << wav.size() << " samples, left the pin " << pwm.out.size() << ", dropped at the end " << pwm.lostAtEnd << ", buffer " << pwm.lastWords << " x 8, took " << shimMillis - t0 << " ms\n";
    CHECK(startsWith(pwm.out, wav));
    CHECK(pwm.lostAtEnd == 0);
    CHECK(rms(pwm.out, 2000, 3600) > 1000); // the second pip was sent
    // and it took the file's own time: not less, and no more than the sink's buffers on top
    CHECK(shimMillis - t0 >= 500 && shimMillis - t0 <= 500 + 400);
    if (rf)
      CHECK(rfPolicy().rfTestEnd() == RFT_DONE && rfMs >= 500 && !si5351.radiating());
    // MOD
    boot(rf);
    t0 = shimMillis;
    if (rf)
      inRfTest("/demo.mod");
    else
      radioPlayFile("/demo.mod");
    CHECK(pwm.begins == 1 && pwm.ends == 1 && pwm.lastRate == 22050 && pwm.refused == 0);
    if (getenv("AUDIO_NUMBERS"))
      std::cerr << (rf ? "RF test" : "field") << ": demo.mod " << mod.size() << " samples, left the pin " << pwm.out.size() << ", dropped at the end " << pwm.lostAtEnd << ", took " << shimMillis - t0 << " ms\n";
    CHECK(startsWith(pwm.out, mod));
    CHECK(pwm.lostAtEnd == 0);
    unsigned long natural = (unsigned long)(mod.size() * 1000ULL / 22050);
    CHECK(shimMillis - t0 >= natural && shimMillis - t0 <= natural + 400);
  }

  // ---- "modVolume" keeps its meaning up to 256 (2.0.0-rc.20): twice the
  // setting is twice as loud. From 128 up a loud note came out soft, or not.
  for (int volume : {64, 128, 192, 256}) {
    boot(false);
    config.modVolume = volume;
    radioPlayFile("/demo.mod");
    CHECK(audioLastEnd() == PLAYED_EOF && startsWith(pwm.out, modReference(shimFiles["/demo.mod"], 32, volume / 32)));
    CHECK(rms(pwm.out, 0, mod.size()) > 1.5 * rms(mod, 0, mod.size()));
  }

  // ---- how a file ended is known, and only its own end is "to its end"
  {
    // a tone of 20 s: long enough to stop, to stall and to lose the page in
    std::vector<int16_t> tone(160000);
    for (size_t i = 0; i < tone.size(); i++)
      tone[i] = (int16_t)(8000 * std::sin(i * 2 * 3.14159265358979 * 800 / 8000));
    shimFiles["/long.wav"] = wavFile(8000, tone);
    shimFiles["/cut.wav"] = wavFile(8000, std::vector<int16_t>(tone.begin(), tone.begin() + 1500), 8000); // says 4000 samples, has 1500
    shimFiles["/junk.wav"] = std::string(3000, 'x');
    shimFiles["/empty.wav"] = "";
    shimFiles["/junk.mod"] = std::string(3000, 'x');
    shimFiles["/cut.mod"] = shimFiles["/demo.mod"].substr(0, 1200);
    shimFiles["/junk.rtttl"] = "this is no tune";
    shimFiles["/empty.rtttl"] = "  \n";
    // played to their end
    for (const char *f : {"/demo.wav", "/demo.mod", "/demo.rtttl", "/long.wav"}) {
      boot(false);
      audioSetEnd(PLAYED_NONE);
      radioPlayFile(f);
      CHECK(audioLastEnd() == PLAYED_EOF && pwm.lostAtEnd == 0 && pwm.refused == 0);
    }
    // not there, not what its name says, nothing in it: nothing is played, and it is said
    for (const char *f : {"/gone.wav", "/gone.mod", "/gone.rtttl", "/junk.wav", "/empty.wav", "/junk.mod", "/cut.mod", "/junk.rtttl", "/empty.rtttl"}) {
      boot(false);
      audioSetEnd(PLAYED_EOF);
      unsigned long t0 = shimMillis;
      radioPlayFile(f);
      CHECK(audioLastEnd() == PLAYED_BAD);
      CHECK(pwm.out.empty() && pwm.begins == pwm.ends && shimMillis - t0 < 300);
      uint64_t ms = 1;
      String why;
      CHECK(!audioFilePlayMs(f, ms, why) && ms == 0 && why.length() > 0); // and an RF test would not have started
    }
    // a WAV whose header says more than the file holds: what is there is played
    // (all of it), and it is timed as what is there
    {
      boot(false);
      radioPlayFile("/cut.wav");
      if (getenv("AUDIO_NUMBERS"))
        std::cerr << "cut.wav: left the pin " << pwm.out.size() << ", ended as " << (int)audioLastEnd() << "\n";
      CHECK(audioLastEnd() == PLAYED_EOF && pwm.out.size() >= 1500 && pwm.out.size() < 1500 + 64);
      CHECK(pwm.lostAtEnd == 0);
      uint64_t ms = 0;
      String why;
      bool timed = audioFilePlayMs("/cut.wav", ms, why);
      CHECK(!timed || ms <= 1500 * 1000 / 8000 + 300); // never timed as longer than it is
    }
    // the drive stops giving in the middle of a file
    for (const char *f : {"/long.wav", "/demo.mod"}) {
      boot(false);
      shimReadFailAt = 1000;
      unsigned long t0 = shimMillis;
      radioPlayFile(f);
      CHECK(audioLastEnd() == PLAYED_BAD && shimMillis - t0 < 1500 && pwm.begins == pwm.ends);
      shimReadFailAt = -1;
    }
    // the sink stops taking samples (a fault of the fox): the player gives
    // up in bounded time instead of waiting for ever, and says so
    for (const char *f : {"/long.wav", "/demo.mod"}) {
      boot(false);
      pwm.freezeAfter = 3000;
      unsigned long t0 = shimMillis;
      radioPlayFile(f);
      if (getenv("AUDIO_NUMBERS"))
        std::cerr << f << " with the sink stopped: gave up after " << shimMillis - t0 << " ms\n";
      CHECK(audioLastEnd() == PLAYED_STALLED && shimMillis - t0 < 5000 && pwm.begins == pwm.ends && pwm.out.size() == 3000);
    }
    // the tune: the samples of its notes, each one, in order, to the last
    // (2.0.0-rc.18: a sine through the sink; until rc.17 the pin's PWM
    // switched to each note's frequency, a square wave)
    for (const char *name : {"demo.rtttl", "odd.rtttl"}) {
      boot(false);
      // (two tunes in one file, the second with its own tempo and octave)
      shimFiles["/odd.rtttl"] = "odd:d=4,o=5,b=200:c,8d#.,p,2a6,16b7.,g4,\n32p,e.5,64c2,1a4\nsecond:d=8,b=90:c,e,g\n";
      std::string text = shimFiles[std::string("/") + name];
      std::vector<int16_t> want;
      {
        int pos = 0, tunes = 0;
        String one, all_ = text.c_str();
        while (rtttlNextTune(all_, pos, one)) {
          RtttlTune tune;
          CHECK(rtttlOpen(one, tune));
          tunes++;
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
        }
        CHECK(tunes == (!strcmp(name, "demo.rtttl") ? 1 : 2));
        // the second tune of the file: three eighths at 90 a minute, default octave 6
        if (tunes == 2) {
          RtttlVoice v;
          rtttlVoiceStart(v, 1568, 10016);
          std::vector<int16_t> g6;
          for (int k = 0; k < 10016; k++)
            g6.push_back(rtttlVoiceNext(v));
          CHECK(want.size() > 3 * 10656 && std::equal(g6.begin(), g6.end(), want.end() - 10656));
        }
      }
      unsigned long t0 = shimMillis;
      radioPlayFile((std::string("/") + name).c_str());
      unsigned long took = shimMillis - t0;
      uint64_t ms = 0;
      String why;
      CHECK(audioFilePlayMs((std::string("/") + name).c_str(), ms, why));
      if (getenv("AUDIO_NUMBERS"))
        std::cerr << name << ": " << want.size() << " samples, took " << took << " ms, timed before as " << (unsigned long)ms << " ms\n";
      if (getenv("RTTTL_DUMP")) {
        FILE *o = fopen((std::string(getenv("RTTTL_DUMP")) + "/" + name + ".s16").c_str(), "wb");
        fwrite(pwm.out.data(), 2, pwm.out.size(), o);
        fclose(o);
      }
      CHECK(audioLastEnd() == PLAYED_EOF && pwm.begins == 1 && pwm.ends == 1 && pwm.lastRate == (long)RTTTL_RATE && pwm.lostAtEnd == 0);
      CHECK(startsWith(pwm.out, want) && want.size() > 16000);
      bool restSilent = true;
      int peak = 0;
      for (size_t k = want.size(); k < pwm.out.size(); k++)
        restSilent = restSilent && pwm.out[k] == 0;
      // never over 0.9 of full scale, and no step between two samples larger
      // than the steepest part of the highest note allows (no click)
      int step = 0;
      for (size_t k = 0; k < want.size(); k++) {
        int a = want[k] < 0 ? -want[k] : want[k];
        peak = a > peak ? a : peak;
        int d = (int)want[k] - (k ? (int)want[k - 1] : 0);
        step = (d < 0 ? -d : d) > step ? (d < 0 ? -d : d) : step;
      }
      CHECK(restSilent && peak <= RTTTL_PEAK && peak > RTTTL_PEAK - 200);
      CHECK(step < (!strcmp(name, "demo.rtttl") ? 8000 : 24000));
      CHECK(took + 5 >= (unsigned long)(want.size() / 32) && took <= ms && ms - took <= 300 && shimPwmFreq == 100000);
    }
  }

  testWavChunks();
  testSlotEndsFiles();
  testSongWithoutEnd();
  testMorseAfterAFile();

  // ---- inside an RF test: one pass of a payload with all three formats,
  // through the firmware's own compiler, timing, bound, gate and players
  if (tests) {
    std::vector<RfFile> onDrive;
    for (const char *n : {"demo.wav", "demo.mod", "demo.rtttl", "long.wav"}) {
      RfFile f;
      f.name = n;
      f.size = (uint32_t)shimFiles[std::string("/") + n].size();
      onDrive.push_back(f);
    }
    auto stage = [&](const char *text, RfBound &b) {
      RfProgram prog;
      String why;
      b = RfBound();
      if (!rfProgramCompile(text, config, BAND_2M, 24.6f, 3.9f, prog, why, &onDrive))
        return false;
      for (size_t i = 0; i < prog.files.size(); i++) {
        uint64_t ms = 0;
        if (!audioFilePlayMs(prog.files[i], ms, why) || ms == 0)
          return false;
        prog.fileMs.push_back(ms);
      }
      if (!rfTestBound(RFK_PAYLOAD, config, &prog, b, why))
        return false;
      rfTestStage(prog);
      return true;
    };
    auto run = [&](const RfBound &b) {
      CHECK(rfTestStart(RFK_PAYLOAD, b.seconds) == RFR_OK);
      rfTestPlay();
      audioIdle();
      rfTestStop(RFT_DONE); // (as foxTestRun does: only counts when nothing ended it before)
      rfTestRunEnded();
      rfTestUnstage();
    };
    static const char *const MIXED = "signal\ncwmsg1\nplay long.wav\nwait 25\nplay demo.mod\nplay demo.rtttl\nwait 20\nplay demo.wav\nid\n";
    static const char *const MIXED_LONG = "signal\ncwmsg1\nplay long.wav\nwait 400\nplay demo.mod\nplay demo.rtttl\nwait 250\nplay demo.wav\nid\n";
    for (const char *text : {MIXED, MIXED_LONG}) {
      boot(true);
      RfBound b;
      CHECK(stage(text, b));
      cwKeyedReset();
      unsigned long t0 = shimMillis;
      run(b);
      unsigned long took = shimMillis - t0;
      if (getenv("AUDIO_NUMBERS"))
        std::cerr << "mixed payload: took " << took << " ms, timed before as " << b.passMs << " ms, bound " << b.seconds << " s, longest gap between page services " << longestGap << " ms, carrier " << rfMs << " ms\n";
      // to its own end: past the old 60 s (and the old 600 s), every file whole, the callsign last
      CHECK(rfPolicy().rfTestEnd() == RFT_DONE && took > (text == MIXED ? 60000UL : 600000UL) && took <= b.passMs && b.passMs - took < 3000);
      CHECK((uint64_t)b.seconds * 1000 >= (uint64_t)b.passMs + b.passMs / 2);
      CHECK(pwm.begins == 4 && pwm.ends == 4 && pwm.lostAtEnd == 0 && pwm.refused == 0);
      CHECK(pwm.out.size() >= 160000 + mod.size() + wav.size());
      // the last file's last samples (the second pip of demo.wav) left the pin
      CHECK(rms(pwm.out, pwm.out.size() - wav.size() + 2000 - 512, pwm.out.size() - 400) > 500);
      CHECK(cwKeyed() == 6 + 21 && rfMs + 5 >= took && !si5351.radiating() && rfOffConfirmed());
      // the page was served all through it: its reports and STOP never waited long
      CHECK(longestGap <= RF_TEST_SERVICE_MS + 60);
    }
    // Morse right after a file: the pause is sent, and it is in the time the fox works
    // out before it starts, for every round of a loop. After a "wait" there is none, in
    // neither; and a file that ends in silence of its own is counted as one that does not.
    {
      const unsigned long id = morseUnits("ON0FOX") * 100UL, moe = morseUnits("MOE") * 100UL;
      const struct {
        const char *name;
        std::string file;
        bool pause;
      } files[] = {
          {"sound.wav", soundWav(1000), true},
          {"sound.mod", soundMod(8), true},
          {"sound.rtttl", soundTune(), true},
          {"quiet.wav", soundWav(1000, 700), false},
          {"quiet.mod", soundMod(16, 8), false},
          {"quiet.rtttl", soundTune(true), false},
      };
      for (auto &f : files) {
        shimFiles[std::string("/") + f.name] = f.file;
        RfFile on;
        on.name = f.name;
        on.size = (uint32_t)f.file.size();
        onDrive.push_back(on);
      }
      struct Pass {
        unsigned long took, told;
      };
      auto pass = [&](const std::string &text, int elements) {
        boot(true);
        RfBound b;
        CHECK(stage(text.c_str(), b));
        cwKeyedReset();
        const unsigned long t0 = shimMillis;
        run(b);
        const unsigned long took = shimMillis - t0;
        CHECK(rfPolicy().rfTestEnd() == RFT_DONE && (int)cwKeyed() == elements && !si5351.radiating() && rfOffConfirmed());
        CHECK(took <= b.passMs && b.passMs - took < 3000 && (uint64_t)b.seconds * 1000 >= (uint64_t)b.passMs + b.passMs / 2);
        return Pass{took, b.passMs};
      };
      for (auto &f : files) {
        const std::string play = std::string("play ") + f.name + "\n";
        const Pass alone = pass(play, 0), text = pass(play + "id\n", 21), wait = pass(play + "wait 1\nid\n", 21);
        const Pass loop = pass("repeat 3\n" + play + "cwmsg1\nend\n", 18), off = pass("nosignal\n" + play + "id\n", 21);
        const unsigned long pause = f.pause ? 700 : 0;
        if (getenv("AUDIO_NUMBERS"))
          std::cerr << f.name << " in an RF test: " << alone.took << " ms, and the callsign after it " << text.took - alone.took - id << " ms later (counted: " << text.told - alone.told - id - RF_STEP_ALLOW_MS << ")\n";
        CHECK(text.took == alone.took + pause + id && text.told == alone.told + 700 + id + RF_STEP_ALLOW_MS);
        CHECK(wait.took == alone.took + 1000 + id && wait.told == alone.told + 1000 + id + 2 * RF_STEP_ALLOW_MS);
        // (a carrier that comes back takes no time here)
        CHECK(off.took == alone.took + id && off.told == alone.told + id + 2 * RF_STEP_ALLOW_MS);
        CHECK(loop.took == 3 * (alone.took + pause + moe) && loop.told == 3 * (alone.told + 700 + moe) + 7 * RF_STEP_ALLOW_MS);
      }
      for (auto &f : files)
        shimFiles.erase(std::string("/") + f.name);
      onDrive.resize(onDrive.size() - sizeof(files) / sizeof(files[0]));
    }
    // STOP in the middle of each kind of file: off at once, said as STOP
    for (const char *text : {"signal\nplay long.wav\nid\n", "signal\nplay demo.mod\nid\n", "signal\nplay demo.rtttl\nid\n"}) {
      boot(true);
      RfBound b;
      CHECK(stage(text, b));
      cwKeyedReset();
      unsigned long t0 = shimMillis;
      stopAt = (long)t0 + 700;
      run(b);
      CHECK(rfPolicy().rfTestEnd() == RFT_STOPPED && audioLastEnd() == PLAYED_ABORTED && cwKeyed() == 0);
      CHECK(shimMillis - t0 >= 700 && shimMillis - t0 <= 700 + RF_TEST_SERVICE_MS + 60 && !si5351.radiating() && rfOffConfirmed() && pwm.begins == pwm.ends);
    }
    // the page is gone in the middle of a file: the lease ends it, said as that
    {
      boot(true);
      RfBound b;
      CHECK(stage("signal\nplay long.wav\nid\n", b));
      cwKeyedReset();
      unsigned long t0 = shimMillis;
      pageReports = false;
      run(b);
      CHECK(rfPolicy().rfTestEnd() == RFT_SILENT && cwKeyed() == 0 && !si5351.radiating());
      CHECK(shimMillis - t0 >= RF_TEST_KEEPALIVE_MS && shimMillis - t0 <= RF_TEST_KEEPALIVE_MS + RF_TEST_SERVICE_MS + 60);
    }
    // the computer is unplugged in the middle of a file
    {
      boot(true);
      RfBound b;
      CHECK(stage("signal\nplay long.wav\nid\n", b));
      static unsigned long goneAt;
      goneAt = shimMillis + 3000;
      shimDelayHook = [] {
        hook();
        if (shimMillis >= goneAt)
          shimUsbConnected = shimUsbMounted = false;
      };
      unsigned long t0 = shimMillis;
      run(b);
      CHECK(rfPolicy().rfTestEnd() == RFT_HOST_LOST && shimMillis - t0 >= 3000 && shimMillis - t0 <= 3000 + 100 && !si5351.radiating());
      shimDelayHook = hook;
    }
    // a file that fails while it plays: the test ends as a fault, at once;
    // nothing after it is sent and it is not "finished"
    for (int how = 0; how < 2; how++) {
      boot(true);
      RfBound b;
      CHECK(stage("signal\nplay long.wav\nwait 5\nid\n", b));
      cwKeyedReset();
      if (how == 0)
        pwm.freezeAfter = 8000; // the sink stops after 1 s
      else
        shimReadFailAt = 16044; // the drive stops giving after 1 s of audio
      unsigned long t0 = shimMillis;
      run(b);
      if (getenv("AUDIO_NUMBERS"))
        std::cerr << "file fails in an RF test (" << (how ? "drive" : "sink") << "): over after " << shimMillis - t0 << " ms as \"" << rfTestEndText(rfPolicy().rfTestEnd()) << "\"\n";
      CHECK(rfPolicy().rfTestEnd() == RFT_AUDIO && cwKeyed() == 0 && !si5351.radiating() && rfOffConfirmed());
      CHECK(audioLastEnd() == (how == 0 ? PLAYED_STALLED : PLAYED_BAD) && shimMillis - t0 < 6000);
      shimReadFailAt = -1;
    }
    // a file that was changed after it was timed and now plays far longer
    // than twice its length and 5 s: the step's bound ends the test
    {
      boot(true);
      RfBound b;
      std::string keep = shimFiles["/demo.wav"];
      CHECK(stage("signal\nplay demo.wav\nid\nwait 600\n", b));
      shimFiles["/demo.wav"] = shimFiles["/long.wav"];
      cwKeyedReset();
      unsigned long t0 = shimMillis;
      run(b);
      shimFiles["/demo.wav"] = keep;
      uint64_t ms = 0;
      String why;
      CHECK(audioFilePlayMs("/demo.wav", ms, why));
      unsigned long bound = rfStepBoundMs(ms, true);
      if (getenv("AUDIO_NUMBERS"))
        std::cerr << "file longer than timed: over after " << shimMillis - t0 << " ms (step bound " << bound << " ms) as \"" << rfTestEndText(rfPolicy().rfTestEnd()) << "\"\n";
      CHECK(rfPolicy().rfTestEnd() == RFT_STALLED && cwKeyed() == 0 && !si5351.radiating());
      CHECK(shimMillis - t0 >= bound && shimMillis - t0 <= bound + 400 && bound < 8000);
    }
  }
  std::cout << "Audio players on the RF gate, "
            << (SMARTFOX_RF_INHIBIT ? "hard-inhibit bench" : SMARTFOX_RF_MANUAL ? "manual-RF bench" : SMARTFOX_NET ? "regular" : "classic")
            << " firmware: " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

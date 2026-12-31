// A MOD played from the drive (2.0.0-rc.19) on the fox's real RF gate and
// policy, its real sink code (src/pwm.cpp) and the player of a compiled
// payload (src/radiocw.cpp), once per firmware variant, with the real
// musiklinjen.mod of the repository. As in audio_tests.cpp: the drive is
// memory, the sink is a model of arduino-pico's PWMAudio that keeps every
// sample that left the pin and plays silence when it has nothing, and time
// is simulated. Here the time a sector takes to read and the time a block
// takes to mix are numbers the test puts in: nothing in this file is a
// measurement of a fox. What is shown is what the player does for a given
// read time: how much sound waits in the sink, when a gap appears, and how
// the transmission ends then.
//
//   mod_sink_tests <data dir>
#include "audiodur.h"
#include "config.h"
#include "cw.h"
#include "demo_audio.h"
#include "leds.h"
#include "mod.h"
#include "modcache.h"
#include "modfile_shim.h"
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
#include <algorithm>
#include <cstdio>
#include <fstream>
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

static LEDState led = LED_IDLE;
void ledSetState(LEDState s) { led = s; }
LEDState ledGetState() { return led; }
void ledTick() {}
void schedulerNoteIDSent() {}
bool storageMine() { return true; }

static int failures = 0, checks = 0;
#define CHECK(c)                                                                  \
  do {                                                                            \
    checks++;                                                                     \
    if (!(c)) {                                                                   \
      failures++;                                                                 \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  " << #c << "\n"; \
    }                                                                             \
  } while (0)

#if SMARTFOX_RF_TESTS
extern int shimWdtStarts, shimWdtFeeds, shimWdtStops; // (src/rfgate.cpp, host build)
#else
static int shimWdtFeeds = 0; // (no RF tests in this firmware: no watchdog)
#endif
static const bool GATE = SMARTFOX_MOD_STREAM_RF;
static const bool TESTS = SMARTFOX_RF_TESTS;
static const bool CLASSIC = !SMARTFOX_NET;
static const char *const VARIANT = SMARTFOX_RF_INHIBIT ? "hard-inhibit bench" : SMARTFOX_RF_MANUAL ? "manual-RF bench" : SMARTFOX_NET ? "regular" : "classic";

// ---- the page, as the gate sees it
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
// ---- time: the carrier's, and the longest the watchdog was not fed
static unsigned long rfMs = 0, lastHook = 0, lastFeedAt = 0, longestUnfed = 0;
static int lastFeeds = 0;
static long goneAt = -1; // the computer is unplugged at this time
static long radiateAt = -1; // when the transmitter output first came on
static void hook() {
  unsigned long d = shimMillis - lastHook;
  lastHook = shimMillis;
  if (si5351.radiating()) {
    rfMs += d;
    if (radiateAt < 0)
      radiateAt = (long)shimMillis;
  }
  if (shimWdtFeeds != lastFeeds) {
    lastFeeds = shimWdtFeeds;
    lastFeedAt = shimMillis;
  } else if (shimMillis - lastFeedAt > longestUnfed)
    longestUnfed = shimMillis - lastFeedAt;
  if (goneAt >= 0 && (long)shimMillis >= goneAt)
    shimUsbConnected = shimUsbMounted = false;
}
static void tick() { delay(1); }
// ---- what the drive and the mixing cost, in microseconds of the test's clock
static unsigned long usAcc = 0, readUs = 0, blockUs = 0, readsTimed = 0;
static void spend(unsigned long us) {
  usAcc += us;
  if (usAcc >= 1000) {
    delay(usAcc / 1000);
    usAcc %= 1000;
  }
}
static long failReadAfterMs = -1; // the drive gives an error from this time on
static unsigned long t0;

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
  config.modVolume = 32;
  shimDelayHook = hook;
  shimYieldHook = tick;
  for (int i = 0; i < 160; i++) {
    shimMillis += 100;
    rfGateTick();
  }
  lastHook = lastFeedAt = lastService = shimMillis;
  lastFeeds = shimWdtFeeds;
  rfMs = longestGap = longestUnfed = 0;
  services = 0;
  pageReports = true;
  stopAt = goneAt = radiateAt = failReadAfterMs = -1;
  usAcc = readUs = blockUs = readsTimed = 0;
  pwm.reset();
  shimReadFailAt = -1;
  shimModFileFailRead = 0;
  modTestForce = 0;
  // what a fox at rest reports free: the web firmwares 196,952, classic 242,416
  rp2040.freeHeap = CLASSIC ? 242416 : 196952;
  shimModFileOnRead = [](uint32_t off, uint32_t n) {
    if (!audioBusy || off % 512 != 0 || n > 512)
      return; // (loading)
    readsTimed++;
    spend(readUs);
    if (failReadAfterMs >= 0 && (long)(shimMillis - t0) >= failReadAfterMs)
      shimModFileFailRead = shimModFileReads + 1;
  };
  modTestBlockHook = [] { spend(blockUs); };
  t0 = shimMillis;
}

static std::string slurp(const std::string &p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream s;
  s << f.rdbuf();
  return s.str();
}
static std::string demo(const char *name) {
  for (size_t i = 0; i < DEMO_FILE_COUNT; i++)
    if (!strcmp(DEMO_FILES[i].name, name))
      return std::string((const char *)DEMO_FILES[i].data, DEMO_FILES[i].size);
  return "";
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
static bool startsWith(const std::vector<int16_t> &all, const std::vector<int16_t> &want) {
  return all.size() >= want.size() && std::equal(want.begin(), want.end(), all.begin());
}
static bool prefixOf(const std::vector<int16_t> &part, const std::vector<int16_t> &whole) {
  return part.size() <= whole.size() && std::equal(part.begin(), part.end(), whole.begin());
}

static const std::vector<RfFile> &onDrive() {
  static std::vector<RfFile> v;
  v.clear();
  for (auto &f : shimFiles) {
    RfFile r;
    r.name = f.first.substr(1).c_str();
    r.size = (uint32_t)f.second.size();
    v.push_back(r);
  }
  return v;
}
// As foxTestRequest() does before an RF test (src/device.cpp): compiled,
// every file checked and timed with the carrier off, the bound worked out.
static bool stage(const char *text, RfBound &b, String &why) {
  RfProgram prog;
  b = RfBound();
  const std::vector<RfFile> &files = onDrive();
  if (!rfProgramCompile(text, config, BAND_2M, 24.6f, 3.9f, prog, why, &files))
    return false;
  for (size_t i = 0; i < prog.files.size(); i++) {
    if (!audioFileCheck(prog.files[i], why))
      return false;
    uint64_t ms = 0;
    if (!audioFilePlayMs(prog.files[i], ms, why) || ms == 0)
      return false;
    prog.fileMs.push_back(ms);
  }
  if (!rfTestBound(RFK_PAYLOAD, config, &prog, b, why))
    return false;
  rfTestStage(prog);
  return true;
}
static void run(const RfBound &b) {
  CHECK(rfTestStart(RFK_PAYLOAD, b.seconds) == RFR_OK);
  rfTestPlay();
  audioIdle();
  rfTestStop(RFT_DONE);
  rfTestRunEnded();
  rfTestUnstage();
}

int main(int argc, char **argv) {
  if (argc < 2)
    return 2;
  shimFiles["/musiklinjen.mod"] = slurp(std::string(argv[1]) + "/musiklinjen.mod");
  shimFiles["/demo.wav"] = demo("demo.wav");
  shimFiles["/demo.mod"] = demo("demo.mod");
  shimFiles["/demo.rtttl"] = demo("demo.rtttl");
  CHECK(shimFiles["/musiklinjen.mod"].size() == 184930);
  const std::vector<int16_t> mus = modReference(shimFiles["/musiklinjen.mod"], 32);
  CHECK(mus.size() == 7361172);
  const unsigned long natural = (unsigned long)(mus.size() * 1000ULL / 22050);

  // ---- 1. without RF, a computer attached ("play musiklinjen.mod" on the serial port): every firmware
  {
    boot(true);
    radioSignal();
    radioPlayFile("/musiklinjen.mod");
    radioNoSignal();
    const ModPlayStats s = modLastStats();
    CHECK(audioLastEnd() == PLAYED_EOF && startsWith(pwm.out, mus) && pwm.lostAtEnd == 0 && pwm.refused == 0);
    CHECK(rfMs == 0 && radiateAt < 0 && !si5351.radiating());
    CHECK(s.fromDrive == !CLASSIC);
    CHECK(s.underruns == 0);
    CHECK(s.samples == mus.size());
    CHECK(shimMillis - t0 >= natural && shimMillis - t0 <= natural + 400);
    if (!CLASSIC) {
      CHECK(pwm.lastWords == 256 && s.sinkLow >= 1536 && s.worstBlock <= 8 && s.reads == readsTimed);
      std::cout << "     without RF: musiklinjen.mod from the drive, all " << mus.size() << " samples left the pin in order and without a gap, in " << shimMillis - t0 << " ms (the song: " << natural
                << "); sectors read " << s.reads << "; fewest samples waiting in the sink " << s.sinkLow << " of 2048\n";
    } else
      std::cout << "     without RF: musiklinjen.mod from memory (classic: " << rp2040.freeHeap << " bytes free), all samples left the pin\n";
    // the payload holds the carrier after a file that was refused (2.0.0-rc.20): asked
    // for again when this one plays (from the drive; audio_tests.cpp: from memory)
    boot(true);
    radioSignal();
    radioHold();
    CHECK(!rfCarrierWanted());
    modTestForce = 1;
    modTestBlockHook = [] { CHECK(rfCarrierWanted()); };
    radioPlayFile("/demo.mod");
    CHECK(audioLastEnd() == PLAYED_EOF && modLastStats().fromDrive && rfCarrierWanted() && !si5351.radiating() && rfMs == 0);
    radioNoSignal();
    // Morse right after a MOD from the drive begins with a pause too, unless the song
    // ends in a word space of silence; and right after one that was cut off, by the
    // drive or by the sink (2.0.0-rc.20; audio_tests.cpp: from memory)
    const unsigned long id = morseUnits("ON0FOX") * 100UL; // (12 wpm: 7 dits are 700 ms)
    shimFiles["/sound.mod"] = soundMod(8);
    shimFiles["/quiet.mod"] = soundMod(16, 8);
    shimFiles["/long.mod"] = soundMod(62);
    shimFiles["/silent.mod"] = soundMod(63, 0, 0); // nothing to hear, and 0.12 s longer than that one
    const struct {
      const char *file;
      long readFails, sinkStops; // after so many ms, or samples
      AudioEnd end;
      unsigned long pause;
    } songs[] = {
        {"/sound.mod", -1, -1, PLAYED_EOF, 700},
        {"/quiet.mod", -1, -1, PLAYED_EOF, 0},
        {"/long.mod", -1, -1, PLAYED_EOF, 700},
        {"/silent.mod", -1, -1, PLAYED_EOF, 0},
        {"/quiet.mod", -1, -1, PLAYED_EOF, 0},
        {"/musiklinjen.mod", 2000, -1, PLAYED_BAD, 700},
        {"/musiklinjen.mod", -1, 30000, PLAYED_STALLED, 700},
    };
    for (auto &m : songs) {
      boot(true);
      modTestForce = 1;
      failReadAfterMs = m.readFails;
      pwm.freezeAfter = m.sinkStops;
      radioSignal();
      radioPlayFile(m.file);
      CHECK(audioLastEnd() == m.end && modLastStats().fromDrive && pwm.out.size() > 16000);
      const unsigned long over = shimMillis;
      radioCwId();
      CHECK(shimMillis - over == m.pause + id);
      radioNoSignal();
    }
    for (const char *f : {"/sound.mod", "/quiet.mod", "/long.mod", "/silent.mod"})
      shimFiles.erase(f);
  }

  // ---- 2. the field (no computer): the regular firmware transmits; from memory, as 2.0.0-rc.18
  if (!SMARTFOX_RF_INHIBIT && !SMARTFOX_RF_MANUAL) {
    boot(false);
    CHECK(rfMayRadiate());
    rfRunBegin(); // (as main.cpp does while the slot is open)
    radioSignal();
    radioPlayFile("/musiklinjen.mod");
    radioNoSignal();
    rfRunEnd();
    const ModPlayStats s = modLastStats();
    CHECK(audioLastEnd() == PLAYED_EOF && startsWith(pwm.out, mus) && pwm.lostAtEnd == 0 && !s.fromDrive && s.reads == 0 && readsTimed == 0);
    CHECK(pwm.lastWords == 64 && rfMs >= natural); // the field's sink, and the carrier was on for all of it
    std::cout << "     the field, transmitting: musiklinjen.mod from memory, as before; all samples left the pin\n";
  }

  // ---- 3. an RF test from the page
  if (TESTS) {
    boot(true);
    RfBound b;
    String why;
    bool staged = stage("signal\nplay musiklinjen.mod\nid\n", b, why);
    if (!GATE) {
      CHECK(!staged && std::string(why.c_str()) ==
                           "not enough memory free to load this MOD: it needs 184930 bytes and 24000 beside it, 196952 are free; this firmware plays a MOD from the drive only in a test without RF");
      CHECK(rfMs == 0 && pwm.begins == 0);
      std::cout << "     RF test: refused before anything is sent: " << why.c_str() << "\n";
    } else {
      CHECK(staged);
      cwKeyedReset();
      run(b);
      const ModPlayStats s = modLastStats();
      unsigned long took = shimMillis - t0;
      CHECK(rfPolicy().rfTestEnd() == RFT_DONE && startsWith(pwm.out, mus) && pwm.lostAtEnd == 0 && s.fromDrive && s.underruns == 0 && s.end == PLAYED_EOF);
      CHECK(rfMs >= natural && took <= b.passMs + 2000 && (uint64_t)b.seconds * 1000 > took && cwKeyed() > 0 && !si5351.radiating() && rfOffConfirmed());
      const unsigned long id = 700 + morseUnits("ON0FOX") * 100UL; // the callsign, and the pause before it
      CHECK(took >= natural + id && b.passMs >= natural + id && took - natural - id <= 400);
      CHECK(longestGap <= RF_TEST_SERVICE_MS + 60 && longestUnfed < RF_TEST_WATCHDOG_MS / 4);
      std::cout << "     RF test: musiklinjen.mod from the drive, all samples left the pin, the callsign after it; took " << took << " ms (told before: " << b.passMs << ", bound " << b.seconds
                << " s); the page served every " << longestGap << " ms at the longest, the watchdog fed every " << longestUnfed << " ms at the longest; fewest samples waiting " << s.sinkLow << "\n";

      // mixed with the other kinds, in one transmission
      boot(true);
      CHECK(stage("signal\ncwmsg1\nplay demo.wav\nplay musiklinjen.mod\nplay demo.rtttl\nplay demo.mod\nid\n", b, why));
      run(b);
      const ModPlayStats s2 = modLastStats(); // (the last MOD: demo.mod, from memory)
      CHECK(rfPolicy().rfTestEnd() == RFT_DONE && pwm.begins == 4 && pwm.ends == 4 && pwm.lostAtEnd == 0 && !s2.fromDrive);
      auto at = std::search(pwm.out.begin(), pwm.out.end(), mus.begin(), mus.end());
      CHECK(at != pwm.out.end());
      std::cout << "     RF test, CW > WAV > musiklinjen.mod (drive) > RTTTL > demo.mod (memory) > callsign: to its end, the MOD's " << mus.size() << " samples in it, in order\n";

      // Stop on the page, in the middle of the MOD
      boot(true);
      CHECK(stage("signal\nplay musiklinjen.mod\nid\n", b, why));
      stopAt = (long)shimMillis + 20000;
      cwKeyedReset();
      run(b);
      CHECK(rfPolicy().rfTestEnd() == RFT_STOPPED && audioLastEnd() == PLAYED_ABORTED && cwKeyed() == 0 && !si5351.radiating() && rfOffConfirmed() && pwm.begins == pwm.ends);
      CHECK(shimMillis - t0 >= 20000 && shimMillis - t0 <= 20000 + RF_TEST_SERVICE_MS + 60 && prefixOf(pwm.out, mus));
      std::cout << "     Stop after 20 s of it: over " << shimMillis - t0 - 20000 << " ms later, carrier off, nothing after it\n";
      // Stop while it is still loading (the first second)
      boot(true);
      CHECK(stage("signal\nplay musiklinjen.mod\nid\n", b, why));
      stopAt = (long)shimMillis;
      run(b);
      CHECK(rfPolicy().rfTestEnd() == RFT_STOPPED && !si5351.radiating() && pwm.begins == pwm.ends && pwm.out.size() < 22050);

      // the page is gone
      boot(true);
      CHECK(stage("signal\nplay musiklinjen.mod\nid\n", b, why));
      pageReports = false;
      cwKeyedReset();
      run(b);
      CHECK(rfPolicy().rfTestEnd() == RFT_SILENT && cwKeyed() == 0 && !si5351.radiating() && prefixOf(pwm.out, mus));
      CHECK(shimMillis - t0 >= RF_TEST_KEEPALIVE_MS && shimMillis - t0 <= RF_TEST_KEEPALIVE_MS + RF_TEST_SERVICE_MS + 60);
      std::cout << "     the page stops reporting: over after " << shimMillis - t0 << " ms (the lease), carrier off\n";

      // the computer is unplugged
      boot(true);
      CHECK(stage("signal\nplay musiklinjen.mod\nid\n", b, why));
      goneAt = (long)shimMillis + 30000;
      run(b);
      CHECK(rfPolicy().rfTestEnd() == RFT_HOST_LOST && shimMillis - t0 >= 30000 && shimMillis - t0 <= 30000 + 100 && !si5351.radiating() && prefixOf(pwm.out, mus));
      std::cout << "     the computer unplugged after 30 s: over " << shimMillis - t0 - 30000 << " ms later, carrier off\n";

      // the drive gives an error in the middle
      boot(true);
      CHECK(stage("signal\nplay musiklinjen.mod\nid\n", b, why));
      failReadAfterMs = 40000;
      cwKeyedReset();
      run(b);
      CHECK(rfPolicy().rfTestEnd() == RFT_AUDIO && audioLastEnd() == PLAYED_BAD && cwKeyed() == 0 && !si5351.radiating() && rfOffConfirmed() && prefixOf(pwm.out, mus));
      CHECK(modLastStats().fault == ModCache::READ && shimMillis - t0 >= 40000 && shimMillis - t0 < 40000 + 20000);
      std::cout << "     the drive gives an error after 40 s: the transmission ends as a fault " << shimMillis - t0 - 40000 << " ms later (at the next sector it needs), nothing after it is sent\n";

      // the drive is slow: a gap would go out; the transmission ends at the first one
      boot(true);
      CHECK(stage("signal\nplay musiklinjen.mod\nid\n", b, why));
      modTestForce = 1;
      readUs = 40000;
      cwKeyedReset();
      run(b);
      const ModPlayStats s3 = modLastStats();
      CHECK(rfPolicy().rfTestEnd() == RFT_AUDIO && audioLastEnd() == PLAYED_STALLED && s3.underruns == 1 && cwKeyed() == 0 && !si5351.radiating() && prefixOf(pwm.out, mus));
      std::cout << "     a drive that takes 40 ms a sector: the sink runs empty after " << shimMillis - t0 << " ms; the transmission ends there as a fault (" << pwm.silentWords
                << " samples of silence went to the pin in all, start and end included)\n";
    }
  }

  // ---- 4. started without RF, and then the transmitter may come on (the computer is unplugged)
  if (!SMARTFOX_RF_INHIBIT && !SMARTFOX_RF_MANUAL && !CLASSIC) {
    boot(true);
    goneAt = (long)shimMillis + 30000;
    radioSignal();
    radioPlayFile("/musiklinjen.mod");
    radioNoSignal();
    const ModPlayStats s = modLastStats();
    CHECK(s.fromDrive && audioLastEnd() == PLAYED_ABORTED && prefixOf(pwm.out, mus) && pwm.out.size() < mus.size() && pwm.begins == pwm.ends);
    // the sink was ended no later than the carrier came on, if it came on at all
    CHECK(radiateAt < 0 || (long)shimMillis <= radiateAt + 10);
    std::cout << "     started without RF, the computer unplugged after 30 s (the field's transmitter comes on): the MOD from the drive ends " << (long)shimMillis - goneAt << " ms after the unplugging"
              << (radiateAt < 0 ? ", before any carrier" : ", " + std::to_string((long)shimMillis - radiateAt) + " ms after the carrier") << "\n";
  }

  // ---- 5. what the player does for a given read time (numbers put in, not measured)
  if (!SMARTFOX_RF_INHIBIT && !SMARTFOX_RF_MANUAL && !CLASSIC) {
    std::cout << "     every sample on the drive; a block of 128 samples is 5,805 us of sound; the sink holds 2048 samples (92.9 ms)\n";
    std::cout << "     mixing us/block  read us/sector   fewest samples waiting   gaps   longest block us\n";
    struct { unsigned long block, read; } rows[] = {{1500, 100}, {1500, 260}, {1500, 1000}, {3000, 260}, {3000, 1000}, {3000, 2000}, {4500, 260}, {4500, 1000}, {5000, 2000}, {3000, 6000}};
    for (auto &r : rows) {
      boot(true);
      modTestForce = 1;
      blockUs = r.block;
      readUs = r.read;
      radioPlayFile("/musiklinjen.mod");
      const ModPlayStats s = modLastStats();
      CHECK(audioLastEnd() == PLAYED_EOF && s.fromDrive);
      if (s.underruns == 0)
        CHECK(startsWith(pwm.out, mus) && shimMillis - t0 <= natural + 400);
      printf("     %15lu  %14lu  %23lu  %5lu  %17lu\n", r.block, r.read, (unsigned long)s.sinkLow, (unsigned long)s.underruns, (unsigned long)(r.block + (unsigned long)s.worstBlock * r.read));
      fflush(stdout);
      // 7 sectors at most in a block and 20 in 16 (this MOD, every sample on the drive): no gap while
      // the 16 blocks' work fits their 92.9 ms and one block's work fits what waits in the sink
      bool fits = 16 * r.block + 20 * r.read < 16 * 5805 && r.block + 7 * r.read < 60000;
      if (fits)
        CHECK(s.underruns == 0);
    }
  }

  std::cout << "MOD from the drive on the RF gate and the sink, " << VARIANT << " firmware" << (GATE ? " (plays from the drive with RF)" : "") << ": " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

// MOD files larger than the fox's memory (2.0.0-rc.19): the firmware's own
// loader and player (src/mod.cpp), the player library (lib/micromod) and
// the cache of drive sectors (src/modcache.h), with the real MOD files of
// the repository, on the model of the fox's heap (heapmodel.h).
//
//   mod_stream_tests <data dir>
// Built with -DRC18_BASELINE and test/host/ref/mod_rc18.cpp it is the
// "before": what 2.0.0-rc.18 does with the same bytes (RED lines).
#include "audiodur.h"
#include "config.h"
#include "mod.h"
#include "pwm.h"
#include "rfgate.h"
#include <FatFS.h>
#include <cstdio>
#include <algorithm>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <sstream>
#include "heapmodel.h"
#include "modfile_shim.h"
#ifndef RC18_BASELINE
#include "modcache.h"
#include "modfile.h"
#endif
extern "C" {
#include "micromod.h"
// lib/micromod as it was until 2.0.0-rc.17, under other names (run.sh):
// the decoder nothing of this work has touched.
long old_micromod_initialise(signed char *data, long sampling_rate);
long old_micromod_calculate_song_duration(void);
void old_micromod_set_gain(long value);
void old_micromod_get_audio(short *output_buffer, long count);
}
bool modCheck(const char *path, String &why);

unsigned long shimMillis = 0;
ShimSerial Serial;
Config config;
PWMAudio pwm(15);
volatile bool audioBusy = false;

static Arena arena;
void *arenaAlloc(size_t n) { return arena.alloc(n); }
void arenaFree(void *p) { arena.release(p); }

// ------------------------------------------ what the player hands its sound to
static std::vector<int16_t> out;
static long abortAfter = -1;   // foxAbort() from this many samples on
static long abortAtTick = -1;  // ... or from this many looks at the gate on
static long ticks = 0;
static bool drainAbort = false, inDrain = false;
static AudioEnd lastEnd = PLAYED_NONE;
static bool mayRadiate = false; // the transmitter may come on (field, RF test)
static std::string logged;
struct LogPrint : Print {
  size_t write(uint8_t c) override {
    logged += (char)c;
    return 1;
  }
  size_t write(const uint8_t *b, size_t n) override {
    logged.append((const char *)b, n);
    return n;
  }
};
static LogPrint logPrint;
bool foxAbort() { return (abortAfter >= 0 && (long)out.size() >= abortAfter) || (abortAtTick >= 0 && ticks >= abortAtTick) || (drainAbort && inDrain); }
void foxAudioTick() { ticks++; }
Print &audioLog() { return logPrint; }
bool rfMayRadiate() { return mayRadiate; }
static int carrierOffs = 0; // the player switched the carrier off (a song without an end, stopped while it is counted)
void radioNoSignal() { carrierOffs++; }
static int sinkDeep = 0, sinkPlain = 0;
static long sinkGapFrom = -1; // the sink reports a gap once this many samples were written
void audioSinkSetup() { sinkPlain++; }
void audioSinkSetupDeep() { sinkDeep++; }
uint32_t audioSinkDepth() { return 2048; }
uint32_t audioSinkQueued() { return 1536; }
bool audioSinkGap() { return sinkGapFrom >= 0 && (long)out.size() >= sinkGapFrom; }
bool audioSinkWrite(int16_t v) {
  if (foxAbort())
    return false;
  out.push_back(v);
  return true;
}
bool audioSinkDrain(uint32_t) {
  inDrain = true;
  if (foxAbort())
    abortAtTick = 0; // (stopped while it plays out: it stays stopped)
  inDrain = false;
  return !foxAbort();
}
void audioSetEnd(AudioEnd e) { lastEnd = e; }
void audioIdle() {}

static int failures = 0, checks = 0, red = 0;
#ifdef RC18_BASELINE
static const bool baseline = true;
#else
static const bool baseline = false;
#endif
#define CHECK(c)                                                                  \
  do {                                                                            \
    checks++;                                                                     \
    if (!(c)) {                                                                   \
      failures++;                                                                 \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  " << #c << "\n"; \
    }                                                                             \
  } while (0)
// What 2.0.0-rc.19 has to do and rc.18 does not.
#define NEW(c, what)                                    \
  do {                                                  \
    if (baseline) {                                     \
      if (!(c)) {                                       \
        red++;                                          \
        std::cout << "RED  " << what << "\n";           \
      } else                                            \
        std::cout << "ok   (already) " << what << "\n"; \
    } else {                                            \
      CHECK(c);                                         \
      std::cout << "ok   " << what << "\n";             \
    }                                                   \
  } while (0)

static std::string slurp(const std::string &p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream s;
  s << f.rdbuf();
  return s.str();
}
// The song as the unchanged decoder plays it from one block of memory,
// mixed to mono as src/mod.cpp does.
static std::vector<int16_t> reference(const std::string &file, int gain) {
  std::vector<signed char> buf(file.begin(), file.end());
  std::vector<int16_t> v;
  if (old_micromod_initialise(buf.data(), 22050) < 0)
    return v;
  old_micromod_set_gain(gain);
  long total = old_micromod_calculate_song_duration();
  short st[256];
  for (long at = 0; at < total;) {
    long n = total - at > 128 ? 128 : total - at;
    memset(st, 0, sizeof(st));
    old_micromod_get_audio(st, n);
    for (long i = 0; i < n; i++) {
      int m = (int)st[i * 2] + (int)st[i * 2 + 1];
      v.push_back((int16_t)(m > 32767 ? 32767 : m < -32768 ? -32768 : m));
    }
    at += n;
  }
  return v;
}

// The heap of the production firmware as linked for 2.0.0-rc.18
// (0x20040000 - __end__), and what a fox at rest holds of it: 196,952
// bytes are free, the figure the fox reported. Classic: 248,416.
static const size_t HEAP_WEB = 213104, HEAP_CLASSIC = 248416;
static const size_t LIVE_WEB = HEAP_WEB - 196952, LIVE_CLASSIC = 6000;
static std::vector<void *> held;
static void fresh(size_t total = HEAP_WEB, size_t liveBytes = LIVE_WEB) {
  arena.reset(total);
  held.clear();
  held.push_back(arena.alloc(liveBytes - 8));
  out.clear();
  logged.clear();
  abortAfter = abortAtTick = -1;
  ticks = 0;
  drainAbort = false;
  shimReadFailAt = -1;
  shimModFileFailRead = 0;
  shimModFileShortAt = -1;
  shimModFileManyPieces = false;
  shimModFileOnRead = nullptr;
  shimModFileSectorLog = nullptr;
  sinkGapFrom = -1;
  sinkDeep = sinkPlain = carrierOffs = 0;
#ifndef RC18_BASELINE
  modTestForce = modTestPages = 0;
  modTestNoLimits = false;
#endif
  lastEnd = PLAYED_NONE;
  mayRadiate = false;
}
struct Try {
  bool timed = false, played = false;
  uint64_t ms = 0;
  std::string why;
};
// What an RF test from the page does with a file: checked and timed in the
// request (carrier off), then played with the transmitter on.
static Try rfTest(const char *path, const std::vector<int16_t> *want) {
  Try t;
  String why;
  size_t live0 = arena.live;
  mayRadiate = false;
  t.timed = modCheck(path, why) && modPlayMs(path, t.ms, why);
  t.why = why.c_str();
  if (arena.live != live0) {
    failures++;
    std::cerr << "FAIL memory kept after the check of " << path << "\n";
  }
  if (!t.timed)
    return t;
  out.clear();
  mayRadiate = true;
  playMOD(path);
  mayRadiate = false;
  t.played = lastEnd == PLAYED_EOF && (!want || out == *want);
  if (arena.live != live0) {
    failures++;
    std::cerr << "FAIL memory kept after playing " << path << "\n";
  }
  return t;
}

#ifndef RC18_BASELINE
#include "mod_stream_more.inc"
#endif

int main(int argc, char **argv) {
  if (argc < 2)
    return 2;
  std::string dir = argv[1];
  config.modVolume = 32;
  const char *names[] = {"delay", "toytitle", "aurora", "elysium", "stardstm", "musiklinjen"};
  std::map<std::string, std::vector<int16_t>> ref;
  for (const char *n : names) {
    std::string d = slurp(dir + "/" + n + ".mod");
    CHECK(d.size() > 20000);
    shimFiles[std::string("/") + n + ".mod"] = d;
    ref[n] = reference(d, 32);
    CHECK(ref[n].size() > 22050 * 20);
  }
  const std::string &mus = shimFiles["/musiklinjen.mod"];
  CHECK(mus.size() == 184930);
  const std::vector<int16_t> &musRef = ref["musiklinjen"];
  std::cout << "     musiklinjen.mod: " << mus.size() << " bytes; the unchanged decoder makes " << musRef.size() << " samples of it ("
            << modDurationMs((long)musRef.size(), 22050) << " ms)\n";
  CHECK(musRef.size() > 7300000 && musRef.size() < 7400000);

  // ---- 1. the witness: an RF test of musiklinjen.mod on the web firmware's heap, 196,952 bytes free
  {
    fresh();
    CHECK(rp2040.freeHeap == 196952);
    Try t = rfTest("/musiklinjen.mod", &musRef);
    std::cout << "     RF test, " << rp2040.freeHeap << " bytes free: " << (t.timed ? (t.played ? "plays" : "accepted, NOT played") : "refused: " + t.why) << "\n";
    if (baseline) {
      // the refusal of 2.0.0-rc.18, to the byte: 184,930 + 24,000 = 208,930 > 196,952 (11,978 short)
      CHECK(!t.timed && t.why == "not enough memory free to load this MOD: it needs 184930 bytes and 24000 beside it, 196952 are free");
      CHECK(out.empty());
      CHECK(184930 + 24000 - 196952 == 11978);
    }
#if defined(RC18_BASELINE) || SMARTFOX_MOD_STREAM_RF
    // (the firmware that plays from the drive with the transmitter on: pico_bench_rf)
    NEW(t.timed && t.played && out == musRef,
        "musiklinjen.mod (184,930 bytes) is accepted for a transmission with 196,952 bytes free, and every one of its 7.36 M samples is the unchanged decoder's");
    NEW(t.timed && t.ms == modDurationMs((long)musRef.size(), 22050), "its time is told before it is sent, and is the decoder's own");
    NEW(t.played && arena.peakUsed + 24000 <= HEAP_WEB, "with it playing, 24,000 bytes of the heap are never touched (the page's share)");
    std::cout << "     most memory in use: " << arena.peakUsed << " of " << HEAP_WEB << " bytes\n";
#ifndef RC18_BASELINE
    more::witness(musRef);
#endif
#else
    // (the other firmwares: for a transmission it is refused as before, and says where it does play)
    CHECK(!t.timed && out.empty() &&
          t.why == "not enough memory free to load this MOD: it needs 184930 bytes and 24000 beside it, 196952 are free; this firmware plays a MOD from the drive only in a test without RF");
    // ... and in a test without RF, on the same heap, the same bytes
    fresh();
    mayRadiate = false;
    playMOD("/musiklinjen.mod");
    CHECK(lastEnd == PLAYED_EOF && out == musRef && arena.live == 1);
    std::cout << "ok   musiklinjen.mod in a test without RF, 196,952 bytes free: played from the drive, every one of its " << out.size() << " samples is the unchanged decoder's\n";
    CHECK(arena.peakUsed + 24000 <= HEAP_WEB);
    std::cout << "     most memory in use: " << arena.peakUsed << " of " << HEAP_WEB << " bytes\n";
    more::witness(musRef);
#endif
  }

  // ---- 2. the same file in the field (played without the page's check), web firmware
  {
    fresh();
    mayRadiate = true;
    playMOD("/musiklinjen.mod");
    bool ok = lastEnd == PLAYED_EOF && out == musRef;
    bool drive = false;
#ifndef RC18_BASELINE
    drive = modLastStats().fromDrive;
    // From memory, without the page's share, as 2.0.0-rc.18 did; the firmware that plays from the
    // drive with the transmitter on does that here too, and the page's share stays free.
    CHECK(drive == (SMARTFOX_MOD_STREAM_RF != 0));
    if (drive)
      CHECK(arena.peakUsed + 24000 <= HEAP_WEB);
#endif
    std::cout << "     field, " << 196952 << " bytes free: " << (ok ? (drive ? "plays from the drive, the reference's samples" : "plays from memory, the reference's samples") : "does not play")
              << "; most memory in use " << arena.peakUsed << " (" << HEAP_WEB - arena.peakUsed << " left while it plays)\n";
    CHECK(ok && arena.live == 1);
  }

  // ---- 3. the same file on the classic firmware's heap (no network): from memory, as ever
  {
    fresh(HEAP_CLASSIC, LIVE_CLASSIC);
    Try t = rfTest("/musiklinjen.mod", &musRef);
    CHECK(t.timed && t.played);
    std::cout << "     classic heap, " << HEAP_CLASSIC - LIVE_CLASSIC << " free: " << (t.played ? "plays, the reference's samples" : "refused: " + t.why) << "; most memory in use " << arena.peakUsed << "\n";
  }

#ifndef RC18_BASELINE
  more::all(dir, names, 6, ref);
#endif

  if (baseline)
    std::cout << "MOD larger than memory, player of 2.0.0-rc.18: " << checks << " checks, " << failures << " failed, " << red << " RED\n";
  else
    std::cout << "MOD files played from the drive (loader, player library, sector cache, heap model): " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

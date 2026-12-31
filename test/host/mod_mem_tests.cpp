// A MOD in the fox's memory (2.0.0-rc.18): the firmware's own loader and
// player (src/mod.cpp) and the player library (lib/micromod), with the real
// MOD files of the repository (data/*.mod), on a model of the fox's heap.
//
// The heap model: one region of the size of the production firmware's heap
// (213,616 bytes: __StackLimit - __end__ of the linked pico firmware; the
// classic firmware has 248,924), handed out first-fit with 8 bytes of
// bookkeeping a block and neighbouring free blocks joined. The fox's
// allocator (newlib's) chooses blocks differently; what the model shares
// with it is what matters here: a block is one piece, live blocks do not
// move, and "free" is the sum of the pieces (rp2040.getFreeHeap()).
// The sound goes to a list of samples; the audio sink itself is in
// audio_tests.cpp and net_tests.cpp.
//
//   mod_mem_tests <data dir>            (BASELINE in the environment: the
//   loader of 2.0.0-rc.17 is linked; what it cannot do is listed as RED)
#include "audiodur.h"
#include "config.h"
#include "mod.h"
#include "pwm.h"
#include "rfgate.h"
#include <FatFS.h>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <list>
#include <sstream>
extern "C" {
#include "micromod.h"
// lib/micromod as it was until 2.0.0-rc.17, under other names (run.sh)
long old_micromod_initialise(signed char *data, long sampling_rate);
long old_micromod_calculate_song_duration(void);
void old_micromod_set_gain(long value);
void old_micromod_get_audio(short *output_buffer, long count);
long old_micromod_calculate_mod_file_len(signed char *module_header);
}

unsigned long shimMillis = 0;
ShimSerial Serial;
Config config;
PWMAudio pwm(15);
volatile bool audioBusy = false;

// ------------------------------------------------------------ the heap model
struct Arena {
  struct Block { size_t off, size; bool used; };
  std::list<Block> blocks;
  std::vector<uint8_t> mem;
  size_t peakUsed = 0, live = 0, allocs = 0, failed = 0;
  void reset(size_t total) {
    mem.assign(total, 0xA5);
    blocks.clear();
    blocks.push_back({0, total, false});
    peakUsed = live = allocs = failed = 0;
    note();
  }
  size_t used() const { size_t n = 0; for (auto &b : blocks) if (b.used) n += b.size; return n; }
  size_t freeBytes() const { return mem.size() - used(); }
  size_t largest() const { size_t n = 0; for (auto &b : blocks) if (!b.used && b.size > n) n = b.size; return n > 8 ? n - 8 : 0; }
  void note() {
    rp2040.freeHeap = (uint32_t)freeBytes();
    if (used() > peakUsed)
      peakUsed = used();
  }
  void *alloc(size_t n) {
    size_t need = ((n + 7) & ~(size_t)7) + 8;
    for (auto it = blocks.begin(); it != blocks.end(); ++it) {
      if (it->used || it->size < need)
        continue;
      if (it->size > need)
        blocks.insert(std::next(it), {it->off + need, it->size - need, false});
      it->size = need;
      it->used = true;
      live++;
      allocs++;
      note();
      return mem.data() + it->off + 8;
    }
    failed++;
    return nullptr;
  }
  void release(void *p) {
    if (!p)
      return;
    size_t off = (size_t)((uint8_t *)p - mem.data()) - 8;
    for (auto it = blocks.begin(); it != blocks.end(); ++it) {
      if (it->off != off || !it->used)
        continue;
      it->used = false;
      memset(mem.data() + it->off, 0xDD, it->size); // what was there is gone
      live--;
      auto nx = std::next(it);
      if (nx != blocks.end() && !nx->used) {
        it->size += nx->size;
        blocks.erase(nx);
      }
      if (it != blocks.begin()) {
        auto pv = std::prev(it);
        if (!pv->used) {
          pv->size += it->size;
          blocks.erase(it);
        }
      }
      note();
      return;
    }
    std::cerr << "FAIL release of a block that is not live\n";
    abort();
  }
  // a live block of 'n' bytes whose bookkeeping starts at 'off' (free space there)
  void *pin(size_t off, size_t n) {
    size_t need = ((n + 7) & ~(size_t)7) + 8;
    off &= ~(size_t)7;
    for (auto it = blocks.begin(); it != blocks.end(); ++it) {
      if (it->used || off < it->off || off + need > it->off + it->size)
        continue;
      size_t end = it->off + it->size;
      if (off > it->off) {
        it->size = off - it->off;
        it = blocks.insert(std::next(it), {off, need, true});
      } else {
        it->size = need;
        it->used = true;
      }
      if (off + need < end)
        blocks.insert(std::next(it), {off + need, end - off - need, false});
      live++;
      allocs++;
      note();
      return mem.data() + off + 8;
    }
    std::cerr << "FAIL pin: no free space at " << off << "\n";
    abort();
  }
};
static Arena arena;
extern "C++" void *arenaAlloc(size_t n) { return arena.alloc(n); }
extern "C++" void arenaFree(void *p) { arena.release(p); }

// --------------------------------------------- what the player hands its sound to
static std::vector<int16_t> out;
static long abortAfter = -1;
static AudioEnd lastEnd = PLAYED_NONE;
static int sinkBegins = 0;
bool foxAbort() { return abortAfter >= 0 && (long)out.size() >= abortAfter; }
void foxAudioTick() {}
Print &audioLog() { return Serial; }
void audioSinkSetup() { sinkBegins++; }
// (2.0.0-rc.19: what a MOD played from the drive asks of the sink and the
// gate; here the transmitter may come on, as in the field and an RF test,
// and this firmware then plays from memory only)
void audioSinkSetupDeep() { sinkBegins++; }
uint32_t audioSinkDepth() { return 2048; }
uint32_t audioSinkQueued() { return 2048; }
bool audioSinkGap() { return false; }
bool rfMayRadiate() { return true; }
void radioNoSignal() {}
bool audioSinkWrite(int16_t v) {
  if (foxAbort())
    return false;
  out.push_back(v);
  return true;
}
bool audioSinkDrain(uint32_t) { return !foxAbort(); }
void audioSetEnd(AudioEnd e) { lastEnd = e; }
void audioIdle() {}

static int failures = 0, checks = 0, red = 0;
static const bool baseline = getenv("BASELINE") != nullptr;
#define CHECK(c)                                                                  \
  do {                                                                            \
    checks++;                                                                     \
    if (!(c)) {                                                                   \
      failures++;                                                                 \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  " << #c << "\n"; \
    }                                                                             \
  } while (0)
// What 2.0.0-rc.18 has to do and rc.17 need not.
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
// The song as the library of rc.17 plays it from one block of memory, mixed
// to mono as src/mod.cpp does.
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

static const size_t HEAP_PICO = 213616, HEAP_CLASSIC = 248924;
static const size_t LIVE_IDLE = 16696; // 213,648 - 196,952 reported free by a production fox at rest
static std::vector<void *> held;
// A fox at rest: what it holds, at the bottom of its heap.
static void fresh(size_t total = HEAP_PICO, size_t liveBytes = LIVE_IDLE) {
  arena.reset(total);
  held.clear();
  held.push_back(arena.alloc(liveBytes - 8));
  out.clear();
  abortAfter = -1;
  shimReadFailAt = -1;
  lastEnd = PLAYED_NONE;
}
struct Try {
  bool timed = false, played = false;
  uint64_t ms = 0;
  std::string why;
};
// What a test from the page does with a file: checked and timed in the
// request, then played.
static Try attempt(const char *path, const std::vector<int16_t> *want) {
  Try t;
  String why;
  size_t live0 = arena.live;
  t.timed = modCheck(path, why) && modPlayMs(path, t.ms, why);
  t.why = why.c_str();
  if (arena.live != live0) {
    failures++;
    std::cerr << "FAIL memory kept after the check of " << path << "\n";
  }
  if (!t.timed)
    return t;
  out.clear();
  playMOD(path);
  t.played = lastEnd == PLAYED_EOF && (!want || out == *want);
  if (arena.live != live0) {
    failures++;
    std::cerr << "FAIL memory kept after playing " << path << "\n";
  }
  return t;
}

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
  const std::string &ely = shimFiles["/elysium.mod"];
  CHECK(ely.size() == 130010);
  long elyLen = old_micromod_calculate_mod_file_len((signed char *)ely.data());
  CHECK(elyLen == 130006);

  // ---- 1. a fox at rest with all it holds at the bottom of its heap: 196,9xx bytes free in one piece
  {
    fresh();
    CHECK(rp2040.freeHeap == HEAP_PICO - LIVE_IDLE && arena.largest() == HEAP_PICO - LIVE_IDLE - 8);
    Try t = attempt("/elysium.mod", &ref["elysium"]);
    CHECK(t.timed && t.played && t.ms == modDurationMs((long)ref["elysium"].size(), 22050));
    std::cout << "     elysium.mod, heap in one piece: plays, " << ref["elysium"].size() << " samples (" << t.ms << " ms); most memory in use " << arena.peakUsed << " bytes\n";
  }

  // ---- 2. the same fox with one small block that is in use in the middle of its heap
  {
    fresh();
    arena.pin(100000, 64);
    size_t freeNow = rp2040.freeHeap, largest = arena.largest();
    CHECK(freeNow > 196800 && largest < 130006 && largest > 100000);
    Try t = attempt("/elysium.mod", &ref["elysium"]);
    std::cout << "     " << freeNow << " bytes free, the largest piece " << largest << ": " << (t.timed ? "accepted" : "refused: " + t.why) << "\n";
    NEW(t.timed && t.played, "elysium.mod plays with 196,8xx bytes free of which no piece holds the whole file");
    if (baseline)
      CHECK(!t.timed && t.why == "not enough memory free to load this MOD"); // the refusal the fox gave
    CHECK(out.empty() || t.played); // refused: not one sample
  }

  // ---- 3. where one small live block makes the file not fit in one piece
  {
    long firstBad = -1, lastBad = -1, bad = 0, n = 0;
    for (size_t off = 20000; off + 80 < HEAP_PICO; off += 2000) {
      fresh();
      arena.pin(off, 64);
      String why;
      uint64_t ms = 0;
      bool ok = modCheck("/elysium.mod", why) && modPlayMs("/elysium.mod", ms, why);
      n++;
      if (!ok) {
        bad++;
        if (firstBad < 0)
          firstBad = (long)off;
        lastBad = (long)off;
      }
    }
    std::cout << "     one 64-byte block in use at 20,000 .. 212,000 from the start of the heap (" << n << " places): refused at " << bad << " of them"
              << (bad ? " (" + std::to_string(firstBad) + " .. " + std::to_string(lastBad) + ")" : std::string()) << "\n";
    NEW(bad == 0, "elysium.mod is accepted wherever one small block is in use");
    if (baseline)
      CHECK(firstBad == 84000 && lastBad == 146000); // H - 130,006 .. LIVE + 130,006
  }

  // ---- 4. started again and again, while the fox keeps small things it made meanwhile
  {
    fresh();
    int played = 0;
    std::string firstWhy;
    for (int i = 0; i < 12; i++) {
      Try t = attempt("/elysium.mod", i == 0 || i == 11 ? &ref["elysium"] : nullptr);
      if (t.played)
        played++;
      else if (firstWhy.empty())
        firstWhy = "start " + std::to_string(i + 1) + ": " + t.why;
      // something the fox keeps from now on (a text that grew, a connection),
      // made where the file's memory was
      held.push_back(arena.pin(LIVE_IDLE + 20000 + (size_t)i * 9000, 48));
    }
    std::cout << "     12 starts: " << played << " played" << (firstWhy.empty() ? "" : "; " + firstWhy) << "; " << rp2040.freeHeap << " bytes free at the end, largest piece " << arena.largest() << "\n";
    NEW(played == 12, "elysium.mod plays 12 times over, with a small block kept in the heap after each");
  }

  // ---- 5. every MOD of the repository, on the production heap and on the classic one
  for (size_t heap : {HEAP_PICO, HEAP_CLASSIC}) {
    for (const char *n : names) {
      size_t live = heap == HEAP_PICO ? LIVE_IDLE : 6000;
      fresh(heap, live);
      std::string path = std::string("/") + n + ".mod";
      size_t len = shimFiles[path].size();
      Try t = attempt(path.c_str(), &ref[n]);
      bool fits = len + 24000 <= heap - live;
      std::cout << "     " << n << ".mod (" << len << " bytes) with " << heap - live << " free: " << (t.played ? "plays, the reference's " + std::to_string(out.size()) + " samples" : "refused: " + t.why)
                << "; most memory in use " << arena.peakUsed << "\n";
      CHECK(t.timed == fits && t.played == fits);
      if (!fits && !baseline)
        CHECK(t.why == "not enough memory free to load this MOD: it needs " + std::to_string(len) + " bytes and 24000 beside it, " + std::to_string(heap - live) + " are free" +
                           "; this firmware plays a MOD from the drive only in a test without RF"); // (the last part: 2.0.0-rc.19)
      if (fits)
        // (2.0.0-rc.19: the model now holds the file object too, while the file loads: 4,668 bytes with its bookkeeping)
        CHECK(arena.peakUsed <= live + len + 8 * 200 + 4668 && arena.peakUsed >= live + len - 8);
    }
  }

  // ---- 6. a heap in many pieces: it fits or it is refused with the numbers; never half
  if (!baseline) {
    for (size_t every : {30000u, 20000u}) {
      for (const char *n : {"elysium", "stardstm"}) {
        fresh();
        for (size_t off = 30000; off + 100 < HEAP_PICO; off += every)
          held.push_back(arena.pin(off, 64));
        size_t largest = arena.largest(), freeNow = rp2040.freeHeap;
        std::string path = std::string("/") + n + ".mod";
        size_t biggest = 0; // its largest sample
        for (int k = 1; k < 32; k++) {
          const unsigned char *h = (const unsigned char *)shimFiles[path].data() + k * 30 + 12;
          size_t len = (size_t)((h[0] << 8) | h[1]) * 2;
          biggest = len > biggest ? len : biggest;
        }
        Try t = attempt(path.c_str(), &ref[n]);
        std::cout << "     " << n << ".mod, a block in use every " << every << " bytes (largest piece " << largest << "): " << (t.played ? "plays" : "refused: " + t.why) << "\n";
        CHECK(t.played == (largest >= biggest));
        if (!t.played)
        {
          std::string head = "not enough memory free to load this MOD: " + std::to_string(freeNow) + " bytes are free, but not in the pieces it needs (no free piece of ";
          size_t piece = t.why.compare(0, head.size(), head) == 0 ? (size_t)atol(t.why.c_str() + head.size()) : 0;
          CHECK(!t.timed && out.empty() && piece > largest && piece <= biggest);
        }
      }
    }
  }

  // ---- 7. files that are not what they say: refused before anything, nothing kept
  {
    shimFiles["/cut.mod"] = ely.substr(0, 100000);
    shimFiles["/tiny.mod"] = ely.substr(0, 900);
    shimFiles["/junk.mod"] = std::string(5000, 'x');
    std::string odd = ely;
    odd[1082] = 'Z'; // not a signature the player knows
    shimFiles["/odd.mod"] = odd;
    struct { const char *path, *why; } bads[] = {{"/cut.mod", "this MOD file is cut short"}, {"/tiny.mod", "too small to be a MOD file"},
                                                 {"/junk.mod", "not a MOD file the fox can play"}, {"/odd.mod", "not a MOD file the fox can play"}, {"/gone.mod", "the file cannot be opened"}};
    for (auto &b : bads) {
      fresh();
      Try t = attempt(b.path, nullptr);
      if (t.timed || t.why != b.why || arena.live != 1)
        std::cerr << "  " << b.path << ": " << t.timed << " '" << t.why << "' live " << arena.live << "\n";
      CHECK(!t.timed && t.why == b.why && out.empty() && arena.live == 1);
      out.clear();
      lastEnd = PLAYED_NONE;
      playMOD(b.path); // (the field plays without asking first)
      if (lastEnd != PLAYED_BAD || arena.live != 1)
        std::cerr << "  " << b.path << " played: end " << (int)lastEnd << " live " << arena.live << " samples " << out.size() << "\n";
      CHECK(lastEnd == PLAYED_BAD && out.empty() && arena.live == 1);
    }
    // the drive stops giving bytes: in the check, and in the middle of loading
    for (long at : {500L, 5000L, 60000L, 110000L}) {
      fresh();
      shimReadFailAt = at;
      String why;
      uint64_t ms = 0;
      bool ok = modCheck("/elysium.mod", why) && modPlayMs("/elysium.mod", ms, why);
      playMOD("/elysium.mod");
      if (lastEnd != PLAYED_BAD || arena.live != 1)
        std::cerr << "  read fails at " << at << ": end " << (int)lastEnd << " live " << arena.live << " samples " << out.size() << "\n";
      CHECK(lastEnd == PLAYED_BAD && out.empty() && arena.live == 1);
      if (!baseline)
        CHECK(ok == (at > 1084 + 23 * 1024)); // the check reads the header and the patterns only
      (void)ok;
    }
  }

  // ---- 8. what the check in the request costs
  {
    fresh();
    shimBytesRead = 0;
    String why;
    uint64_t ms = 0;
    CHECK(modCheck("/elysium.mod", why) && modPlayMs("/elysium.mod", ms, why));
    std::cout << "     check and timing of elysium.mod in the request: " << shimBytesRead << " bytes read from the drive, " << arena.allocs - 1 << " blocks taken and given back\n";
    NEW(shimBytesRead <= 3 * 1084 + 23 * 1024, "the request reads the header and the 23 patterns, not the 105,370 bytes of samples");
    CHECK(ms == modDurationMs((long)ref["elysium"].size(), 22050));
  }

  // ---- 9. stopped in the middle: cut there, everything given back
  {
    fresh();
    abortAfter = 100000;
    playMOD("/elysium.mod");
    std::vector<int16_t> head(ref["elysium"].begin(), ref["elysium"].begin() + 100000);
    CHECK(lastEnd == PLAYED_ABORTED && out == head && arena.live == 1);
    // ... and stopped while it loads
    fresh();
    abortAfter = 0;
    playMOD("/elysium.mod");
    CHECK(lastEnd == PLAYED_ABORTED && out.empty() && arena.live == 1);
  }

  if (baseline)
    std::cout << "MOD memory, loader of 2.0.0-rc.17: " << checks << " checks, " << failures << " failed, " << red << " RED\n";
  else
    std::cout << "MOD files in the fox's memory (loader, player library, heap model): " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

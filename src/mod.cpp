#include "mod.h"
#include "audiodur.h"
#include "config.h"
#include "modcache.h"
#include "modfile.h"
#include "radiocw.h"
#include "rfgate.h"
#include "pwm.h"
#include <new>

extern "C" {
#include "micromod.h"
}


#define MOD_SAMPLE_RATE 22050
#define MOD_BLOCK 128

// Where the player's memory comes from (a host test puts its own here).
#ifndef MOD_ALLOC
#define MOD_ALLOC malloc
#define MOD_FREE free
#endif

// What the web page and the audio sink need next to a MOD that is in memory.
static const uint32_t MOD_RESERVE = 24000;

// ---- A MOD played from the drive (2.0.0-rc.19) ----
// The most memory such a MOD takes, all told: the file object, header,
// patterns, the samples that are kept in memory, the sector cache and the
// bookkeeping of the blocks. A constant, so that which samples stay on the
// drive follows from the file alone: the check before a transmission and
// the player decide the same, whatever the heap looks like.
static const uint32_t MOD_STREAM_RAM = 150000;
// Sectors in the cache (512 bytes each). From the traces of
// test/host/mod_stream_tests.cpp: see docs/mod-from-the-drive.md.
static const int MOD_CACHE_PAGES = 16;
// Most sectors read while one block of MOD_BLOCK samples is made, and
// while ModCache::WINDOW blocks one after the other are made. A song that
// needs more is refused before it is sent (told from its patterns), and a
// player that meets more stops.
static const uint16_t MOD_BLOCK_READS = 8;
static const uint16_t MOD_WINDOW_READS = 40;

#ifdef MOD_TEST_HOOKS
// Host tests: from the drive even where the file fits in memory, 1 with
// every sample on the drive, 2 with the plan; and another number of cache
// pages.
int modTestForce = 0;
int modTestPages = 0;
bool modTestNoLimits = false; // the player reads on, however many sectors a block asks for
void (*modTestBlockHook)() = nullptr; // after every block is made
#define MOD_FORCE modTestForce
#define MOD_PAGES (modTestPages ? modTestPages : MOD_CACHE_PAGES)
#define MOD_LIMITS (!modTestNoLimits)
#else
#define MOD_FORCE 0
#define MOD_PAGES MOD_CACHE_PAGES
#define MOD_LIMITS true
#endif

// A MOD in memory (2.0.0-rc.18): the header, each pattern and each
// instrument's sample in a block of its own. Until rc.17 the file was one
// block of its whole length, and a fox with 197 KB free could not find
// 130 KB in one piece. The player library is handed the blocks
// (micromod_initialise_parts); what it plays is the same, sample for sample.
namespace {
enum ModErr : uint8_t { ME_OK, ME_OPEN, ME_SMALL, ME_NOTMOD, ME_CUT, ME_MEMORY, ME_READ, ME_ABORT, ME_PIECES, ME_PATTERNS, ME_NOGAIN, ME_ENDLESS };
static_assert(MOD_MAX_SECONDS == 15 * 60, "ME_ENDLESS below says 15 minutes");
const char *modErrText(ModErr e) {
  switch (e) {
  case ME_OPEN: return "the file cannot be opened";
  case ME_SMALL: return "too small to be a MOD file";
  case ME_NOTMOD: return "not a MOD file the fox can play";
  case ME_CUT: return "this MOD file is cut short";
  case ME_MEMORY: return "not enough memory free to load this MOD";
  case ME_READ: return "the file could not be read whole";
  case ME_ABORT: return "stopped while it was loaded";
  case ME_PIECES: return "the file lies in too many pieces on the drive to be played from it (copy it to the drive again)";
  case ME_PATTERNS: return "its patterns alone are more than a MOD played from the drive may take";
  case ME_NOGAIN: return "not enough memory free to load this MOD";
  case ME_ENDLESS: return "its song does not end within 15 minutes, the longest the fox plays";
  default: return "";
  }
}

enum ModLoad : uint8_t {
  LOAD_PATTERNS, // no sample is read (the length of the song)
  LOAD_ALL,      // every sample in memory
  LOAD_PLAN,     // the samples of the plan in memory, the others on the drive
  LOAD_TRACE,    // as LOAD_PLAN, and no sample is read
};

struct ModImage {
  ModFile file;
  signed char *header = nullptr;
  unsigned char *pattern[128] = {};
  signed char *sample[32] = {};
  uint8_t *cache = nullptr;    // the sectors of the cache
  ModCache *cc = nullptr;      // its bookkeeping (in the heap while a MOD needs it, not in the firmware's own memory)
  long patterns = 0, patternBytes = 0;
  long sampleLen[32] = {};
  uint32_t sampleOff[32] = {}; // where the sample starts in the file
  bool onDrive[32] = {};       // the plan: not in memory
  int driveCount = 0;
  uint32_t ramSamples = 0, driveSamples = 0, planBytes = 0;
  uint32_t taken = 0, takenOpen = 0; // bytes asked of the heap; of those, the file object and the header
  long modLen = 0;
};
signed char noSample[2] = {0, 0};

void *modAlloc(ModImage &m, size_t n) {
  void *p = MOD_ALLOC(n);
  if (p)
    m.taken += (uint32_t)n;
  return p;
}
void *modFileAlloc(size_t n) { return MOD_ALLOC(n); }
void modFileFree(void *p) { MOD_FREE(p); }

// Patterns, samples and the cache given back; the file stays open and the
// header stays.
void modFreeParts(ModImage &m) {
  for (int i = 0; i < 32; i++) {
    if (m.sample[i] && m.sample[i] != noSample)
      MOD_FREE(m.sample[i]);
    m.sample[i] = nullptr;
  }
  for (int i = 0; i < 128; i++) {
    if (m.pattern[i])
      MOD_FREE(m.pattern[i]);
    m.pattern[i] = nullptr;
  }
  if (m.cache)
    MOD_FREE(m.cache);
  m.cache = nullptr;
  if (m.cc)
    MOD_FREE(m.cc);
  m.cc = nullptr;
}

void modFree(ModImage &m) {
  modFreeParts(m);
  if (m.header)
    MOD_FREE(m.header);
  m.header = nullptr;
  m.file.close();
}

// The header of the file and what it says of the rest. The file stays open.
ModErr modOpen(const char *path, ModImage &m) {
  if (!m.file.open(path, modFileAlloc, modFileFree))
    return ME_OPEN;
  m.taken += (uint32_t)ModFile::heapBytes();
  size_t fsize = m.file.size();
  m.header = (signed char *)modAlloc(m, 1084);
  if (!m.header)
    return ME_MEMORY;
  if (fsize < 1084 || m.file.read(0, (uint8_t *)m.header, 1084) != 1084)
    return ME_SMALL;
  m.modLen = micromod_calculate_mod_file_len(m.header);
  if (m.modLen <= 0)
    return ME_NOTMOD;
  if ((size_t)m.modLen > fsize) {
    // The player library reads patterns and samples where the header says
    // they are. Before 2.0.0-rc.16 a file shorter than that was loaded as
    // it was, and played from memory beyond its end.
    return ME_CUT;
  }
  long sampleBytes = 0;
  for (int i = 1; i < 32; i++) {
    const uint8_t *h = (const uint8_t *)m.header + i * 30 + 12;
    m.sampleLen[i] = (long)((h[0] << 8) | h[1]) * 2;
    sampleBytes += m.sampleLen[i];
  }
  // (the library's own sum: 1084 + patterns + samples)
  long patBytes = m.modLen - 1084 - sampleBytes;
  int highest = 0;
  for (int i = 0; i < 128; i++) {
    int n = ((const uint8_t *)m.header)[952 + i] & 0x7F;
    if (n > highest)
      highest = n;
  }
  m.patterns = highest + 1;
  m.patternBytes = patBytes / m.patterns;
  if (patBytes <= 0 || m.patternBytes * m.patterns != patBytes || m.patternBytes % 256 != 0)
    return ME_NOTMOD;
  uint32_t at = 1084 + (uint32_t)patBytes;
  for (int i = 1; i < 32; i++) {
    m.sampleOff[i] = at;
    at += (uint32_t)m.sampleLen[i];
  }
  m.takenOpen = m.taken;
  return ME_OK;
}

// Which samples of a MOD played from the drive are kept in memory: the
// smallest first, for as long as all of it stays within MOD_STREAM_RAM.
// From the header alone.
ModErr modPlan(ModImage &m) {
  const uint32_t book = 16; // a block's bookkeeping and rounding, at most
  uint32_t fixed = (uint32_t)ModFile::heapBytes() + book + 1084 + book + (uint32_t)m.patterns * ((uint32_t)m.patternBytes + book) + (uint32_t)MOD_PAGES * ModCache::PAGE + book + (uint32_t)sizeof(ModCache) + book;
  for (int i = 1; i < 32; i++)
    m.onDrive[i] = m.sampleLen[i] > 0;
  m.ramSamples = m.driveSamples = 0;
  if (fixed > MOD_STREAM_RAM)
    return ME_PATTERNS;
  uint32_t left = MOD_FORCE == 1 ? 0 : MOD_STREAM_RAM - fixed;
  for (;;) {
    int pick = 0;
    for (int i = 1; i < 32; i++)
      if (m.onDrive[i] && (!pick || m.sampleLen[i] < m.sampleLen[pick]))
        pick = i;
    if (!pick || (uint32_t)m.sampleLen[pick] + book > left)
      break;
    m.onDrive[pick] = false;
    left -= (uint32_t)m.sampleLen[pick] + book;
    m.ramSamples += (uint32_t)m.sampleLen[pick];
  }
  m.driveCount = 0;
  for (int i = 1; i < 32; i++)
    if (m.onDrive[i]) {
      m.driveCount++;
      m.driveSamples += (uint32_t)m.sampleLen[i];
    }
  m.planBytes = MOD_FORCE == 1 ? fixed : MOD_STREAM_RAM - left; // (with the bookkeeping of every block)
  if (m.driveCount == 0)
    return ME_NOGAIN; // all of it would be in memory: that is the other way
  if (!m.file.fast())
    return ME_PIECES;
  return ME_OK;
}

// 'n' bytes of the file from 'off' into a block of their own, in pieces,
// so that the gate is looked at while a large file loads. nullptr: 'err'.
void *modRead(ModImage &m, uint32_t off, long n, ModErr &err) {
  uint8_t *b = (uint8_t *)modAlloc(m, (size_t)n);
  if (!b) {
    err = ME_MEMORY;
    return nullptr;
  }
  long at = 0;
  while (at < n) {
    long want = n - at > 4096 ? 4096 : n - at;
    int got = m.file.read(off + (uint32_t)at, b + at, (uint32_t)want);
    if (got <= 0)
      break;
    at += got;
    foxAudioTick();
    if (foxAbort()) {
      // (2.0.0-rc.19) Stop, the page gone, the test's time over: not
      // loaded on to the end first.
      MOD_FREE(b);
      err = ME_ABORT;
      return nullptr;
    }
  }
  if (at < n) {
    // Before 2.0.0-rc.16 a file that could not be read whole was played
    // with whatever the memory held behind what was read.
    MOD_FREE(b);
    err = ME_READ;
    return nullptr;
  }
  return b;
}

// The patterns, and the samples 'how' asks for. Not ME_OK: what was loaded
// here is given back (the file stays open, the header stays).
ModErr modLoad(ModImage &m, ModLoad how) {
  ModErr err = ME_OK;
  m.taken = m.takenOpen;
  for (long i = 0; err == ME_OK && i < m.patterns; i++)
    m.pattern[i] = (unsigned char *)modRead(m, 1084 + (uint32_t)(i * m.patternBytes), m.patternBytes, err);
  if (err == ME_OK && (how == LOAD_PLAN || how == LOAD_TRACE)) {
    void *mem = modAlloc(m, sizeof(ModCache));
    m.cc = mem ? new (mem) ModCache : nullptr;
    if (how == LOAD_PLAN)
      m.cache = (uint8_t *)modAlloc(m, (size_t)MOD_PAGES * ModCache::PAGE);
    if (!m.cc || (how == LOAD_PLAN && !m.cache))
      err = ME_MEMORY;
  }
  for (int i = 1; err == ME_OK && i < 32; i++) {
    bool drive = (how == LOAD_PLAN || how == LOAD_TRACE) && m.onDrive[i];
    if (drive) {
      m.sample[i] = nullptr; // the library asks for its pieces (modSource)
      continue;
    }
    if (m.sampleLen[i] == 0 || how == LOAD_PATTERNS || how == LOAD_TRACE) {
      m.sample[i] = noSample; // never read: no length, or no audio asked for
      continue;
    }
    m.sample[i] = (signed char *)modRead(m, m.sampleOff[i], m.sampleLen[i], err);
  }
  if (err != ME_OK) {
    modFreeParts(m);
    return err;
  }
  m.sample[0] = noSample;
  return ME_OK;
}

// The length of the song that was handed to the library, in samples: gone
// through from its patterns before the first sample is made. (2.0.0-rc.20)
// It ends in any case: at the limit, and as soon as the run or the test is
// over. The gate is looked at all through it; the carrier may be on.
long modCountStop() {
  foxAudioTick();
  return foxAbort() ? 1 : 0;
}
ModErr modCount(long &samples) {
  long n = micromod_calculate_song_duration((long)MOD_MAX_SECONDS * MOD_SAMPLE_RATE, modCountStop);
  samples = n > 0 ? n : 0;
  return n > 0 ? ME_OK : n == -1 ? ME_ENDLESS : n == -2 ? ME_ABORT : ME_NOTMOD;
}

// Is there room for all of it now, in the blocks it is loaded in? Every
// block is taken and given back; the file is not read. 'plan': as a MOD
// played from the drive (the samples of the plan, and the cache).
bool modRoom(const ModImage &m, bool plan, long &missing) {
  void *got[128 + 32 + 2];
  int n = 0;
  bool ok = true;
  missing = m.patternBytes;
  for (long i = 0; ok && i < m.patterns; i++)
    ok = (got[n] = MOD_ALLOC((size_t)m.patternBytes)) != nullptr && ++n;
  if (ok && plan) {
    missing = (long)sizeof(ModCache);
    ok = (got[n] = MOD_ALLOC((size_t)missing)) != nullptr && ++n;
  }
  if (ok && plan) {
    missing = (long)MOD_PAGES * (long)ModCache::PAGE;
    ok = (got[n] = MOD_ALLOC((size_t)missing)) != nullptr && ++n;
  }
  for (int i = 1; ok && i < 32; i++) {
    if (m.sampleLen[i] == 0 || (plan && m.onDrive[i]))
      continue;
    missing = m.sampleLen[i]; // the block that is not there, if one is not
    ok = (got[n] = MOD_ALLOC((size_t)m.sampleLen[i])) != nullptr && ++n;
  }
  while (n > 0)
    MOD_FREE(got[--n]);
  return ok;
}

// The header read and checked, and whether the fox has room for the file:
// in all (with what the web page needs next to it), and in the blocks it
// is loaded in. The numbers are in the refusal. This is the check before
// a transmission (an RF test from the page). 'm' is left open, with
// 'fromDrive' saying how it will be played.
bool modFits(const char *path, ModImage &m, bool &fromDrive, String &why) {
  uint32_t freeNow = (uint32_t)rp2040.getFreeHeap();
  fromDrive = false;
  ModErr e = modOpen(path, m);
  if (e != ME_OK) {
    why = modErrText(e);
    return false;
  }
  long missing = 0;
  if (!MOD_FORCE) {
    if ((uint32_t)m.modLen + MOD_RESERVE > freeNow) {
      why = String("not enough memory free to load this MOD: it needs ") + String((unsigned long)m.modLen) + " bytes and " + String((unsigned long)MOD_RESERVE) +
            " beside it, " + String((unsigned long)freeNow) + " are free";
    } else if (!modRoom(m, false, missing)) {
      why = String("not enough memory free to load this MOD: ") + String((unsigned long)freeNow) + " bytes are free, but not in the pieces it needs (no free piece of " +
            String((unsigned long)missing) + " bytes)";
    } else {
      return true;
    }
  }
  // Not in memory, then: from the drive, where this firmware does that
  // with the transmitter on.
  if (!SMARTFOX_MOD_STREAM_RF) {
    why += "; this firmware plays a MOD from the drive only in a test without RF";
    return false;
  }
  e = modPlan(m);
  if (e == ME_NOGAIN) {
    if (why.length())
      return false; // (the numbers above)
    return modRoom(m, false, missing); // (host tests: asked for from the drive, and all of it is in memory)
  }
  if (e != ME_OK) {
    why = modErrText(e);
    return false;
  }
  if (m.planBytes + MOD_RESERVE > freeNow) {
    why = String("not enough memory free to play this MOD from the drive: it needs ") + String((unsigned long)m.planBytes) + " bytes and " + String((unsigned long)MOD_RESERVE) +
          " beside it, " + String((unsigned long)freeNow) + " are free";
    return false;
  }
  if (!modRoom(m, true, missing)) {
    why = String("not enough memory free to play this MOD from the drive: ") + String((unsigned long)freeNow) + " bytes are free, but not in the pieces it needs (no free piece of " +
          String((unsigned long)missing) + " bytes)";
    return false;
  }
  fromDrive = true;
  return true;
}

// ---- the samples that are on the drive, as the player library asks for them
struct ModStream {
  ModImage *m = nullptr; // (with its cache: m->cc)
  uint32_t readUsMax = 0;
};
ModStream stream;
ModPlayStats stats;

int modSectorRead(void *, uint32_t offset, uint8_t *buf, uint32_t n) {
  uint32_t t0 = micros();
  int got = stream.m ? stream.m->file.read(offset, buf, n) : -1;
  uint32_t dt = (uint32_t)(micros() - t0);
  if (dt > stream.readUsMax)
    stream.readUsMax = dt;
  return got;
}

const signed char *modSource(long inst, unsigned long index, unsigned long *first, unsigned long *end, long trace) {
  ModImage *m = stream.m;
  if (!m || !m->cc || inst < 1 || inst > 31 || !m->onDrive[inst] || index >= (unsigned long)m->sampleLen[inst])
    return nullptr;
  uint32_t so = m->sampleOff[inst], start = 0, len = 0;
  const uint8_t *p = m->cc->get(so + (uint32_t)index, start, len);
  if (!p)
    return nullptr;
  // The page holds file bytes start .. start+len; of the sample those are
  // its bytes lo .. hi.
  uint32_t lo = start > so ? start - so : 0;
  uint32_t hi = start + len - so;
  if (hi > (uint32_t)m->sampleLen[inst])
    hi = (uint32_t)m->sampleLen[inst];
  *first = lo;
  *end = hi;
  if (trace)
    return (const signed char *)p;
  // base[i] is the sample's byte i for lo <= i < hi: the page's byte i + so - start
  return (const signed char *)((uintptr_t)p + so - start);
}

void modStreamBegin(ModImage &m, bool trace) {
  stream.m = &m;
  stream.readUsMax = 0;
  m.cc->begin(trace ? nullptr : m.cache, MOD_PAGES, m.file.size(), modSectorRead, nullptr, trace || !MOD_LIMITS ? 0 : MOD_BLOCK_READS,
                     trace || !MOD_LIMITS ? 0 : MOD_WINDOW_READS);
  micromod_set_sample_source(modSource);
}
void modStreamEnd() {
  micromod_set_sample_source(nullptr);
  stream.m = nullptr;
}

String modReadsText(uint16_t block, uint16_t window) {
  return String("it reads ") + String((unsigned long)block) + " sectors in one block of sound and " + String((unsigned long)window) + " in " + String((unsigned long)ModCache::WINDOW) +
         "; " + String((unsigned long)MOD_BLOCK_READS) + " and " + String((unsigned long)MOD_WINDOW_READS) + " are the most the fox takes";
}
} // namespace

bool modCheck(const char *path, String &why) {
  ModImage m;
  bool fromDrive = false;
  bool ok = modFits(path, m, fromDrive, why);
  modFree(m);
  return ok;
}

const ModPlayStats &modLastStats() { return stats; }

void modPrintStats(Print &to) {
  const ModPlayStats &s = stats;
  if (s.checked) {
    to.print(F("MOD: the last check of a MOD from the drive before a transmission took ms "));
    to.println(s.checkMs);
  }
  if (!s.any) {
    to.println(F("MOD: none played since the fox started"));
    return;
  }
  to.print(F("MOD: "));
  to.print(s.fileBytes);
  to.print(s.fromDrive ? F(" bytes, played from the drive; memory taken ") : F(" bytes, all in memory; memory taken "));
  to.println(s.heapBytes);
  to.print(F("  ended: "));
  to.print(s.end == PLAYED_EOF ? F("played to its end") : s.end == PLAYED_ABORTED ? F("stopped") : s.end == PLAYED_STALLED ? F("the sink did not keep up") : F("fault"));
  to.print(F("; samples "));
  to.print(s.samples);
  to.print(F(" of "));
  to.print(s.samplesTotal);
  to.print(F("; ms "));
  to.println(s.playMs);
  if (!s.fromDrive)
    return;
  to.print(F("  samples in memory "));
  to.print(s.ramSamples);
  to.print(F(" bytes, on the drive "));
  to.print(s.driveSamples);
  to.print(F(" bytes ("));
  to.print(s.driveInstruments);
  to.println(F(" instruments)"));
  to.print(F("  sectors read "));
  to.print(s.reads);
  to.print(F(", found in the cache "));
  to.print(s.hits);
  to.print(F("; most in one block "));
  to.print(s.worstBlock);
  to.print(F(", in 16 blocks "));
  to.print(s.worstWindow);
  to.print(F("; cache fault "));
  to.println(s.fault);
  to.print(F("  longest sector read "));
  to.print(s.readUsMax);
  to.print(F(" us; longest block "));
  to.print(s.blockUsMax);
  to.print(F(" us (a block is "));
  to.print((unsigned long)MOD_BLOCK * 1000000UL / MOD_SAMPLE_RATE);
  to.println(F(" us of sound)"));
  to.print(F("  sink: fewest samples waiting "));
  to.print(s.sinkLow);
  to.print(F(", gaps "));
  to.println(s.underruns);
}

void playMOD(const char *path) {
  audioSetEnd(PLAYED_BAD);
  {
    // (the time of the check before, if there was one, is kept)
    bool checked = stats.checked;
    uint32_t checkMs = stats.checkMs;
    stats = ModPlayStats();
    stats.checked = checked;
    stats.checkMs = checkMs;
  }
  stats.any = true;
  stats.end = PLAYED_BAD;
  ModImage m;
  uint32_t freeNow = (uint32_t)rp2040.getFreeHeap();
  ModErr e = modOpen(path, m);
  // From the drive: where nothing can be transmitted, and with the
  // transmitter on in the firmware built for that (mod.h).
  const bool driveOk = SMARTFOX_MOD_STREAM_RF || !rfMayRadiate();
  bool fromDrive = false;
  if (e == ME_OK) {
    stats.fileBytes = (uint32_t)m.modLen;
    // In memory when it fits there with the page's share beside it; and,
    // as before 2.0.0-rc.19, tried in memory whatever is free where the
    // drive is not an alternative.
    bool inMemory = !MOD_FORCE && (!driveOk || (uint32_t)m.modLen + MOD_RESERVE <= freeNow);
    if (inMemory)
      e = modLoad(m, LOAD_ALL);
    if (driveOk && (!inMemory || e == ME_MEMORY)) {
      ModErr pe = modPlan(m);
      if (pe == ME_OK) {
        e = modLoad(m, LOAD_PLAN);
        fromDrive = e == ME_OK;
      } else if (!inMemory) {
        // (all of it in memory is the plan: as it always was)
        e = pe == ME_NOGAIN ? modLoad(m, LOAD_ALL) : pe;
      }
    }
  }
  // Not played: the reason is said, the memory is given back.
  auto refuse = [&](ModErr why) {
    audioLog().print("MOD: ");
    audioLog().print(modErrText(why));
    if (why == ME_MEMORY && !driveOk)
      audioLog().print(F(" (this firmware plays a MOD from the drive only in a test without RF)"));
    audioLog().println("");
    if (why == ME_ABORT) {
      audioSetEnd(PLAYED_ABORTED);
      stats.end = PLAYED_ABORTED;
    }
    modFree(m);
  };
  if (e != ME_OK) {
    refuse(e);
    return;
  }
  long modLen = m.modLen;
  if (!fromDrive) {
    // All of it is in memory: the file is not needed any more (as before
    // 2.0.0-rc.19, when it was closed after loading).
    m.file.close();
  }

  if (micromod_initialise_parts(m.header, m.pattern, m.sample, MOD_SAMPLE_RATE) < 0) {
    audioLog().println("MOD init failed");
    modFree(m);
    return;
  }
  micromod_set_gain(config.modVolume > 0 ? config.modVolume : 32);

  char songName[24];
  micromod_get_string(0, songName);
  audioLog().print("MOD: ");
  audioLog().print(songName);
  audioLog().print(" (");
  audioLog().print(modLen);
  audioLog().println(fromDrive ? " bytes, played from the drive)" : " bytes)");

  long totalSamples = 0;
  e = modCount(totalSamples);
  if (e != ME_OK) {
    // No end to the song, or the run is over. The carrier may be on since
    // before this file: it goes off here, and the request for it with it.
    // The payload has it back for what it sends next (payload.cpp).
    radioNoSignal();
    refuse(e);
    return;
  }
  stats.fromDrive = fromDrive;
  stats.heapBytes = m.taken;
  stats.samplesTotal = (uint32_t)totalSamples;
  if (fromDrive) {
    stats.ramSamples = m.ramSamples;
    stats.driveSamples = m.driveSamples;
    stats.driveInstruments = (uint16_t)m.driveCount;
    modStreamBegin(m, false);
  }

  audioBusy = true;
  // From the drive: the sink's larger buffer (that of an RF test), so that
  // a block that waits for the drive has more sound in front of it.
  if (fromDrive)
    audioSinkSetupDeep();
  else
    audioSinkSetup();
  pwm.setPin(15);
  pwm.begin(MOD_SAMPLE_RATE);

  short stereoBuf[MOD_BLOCK * 2];
  long played = 0;
  AudioEnd end = PLAYED_EOF;
  bool driveGate = false;
  bool sinkFull = false; // the sink has played the song's first buffer: from then on it must not run empty
  uint32_t sinkLow = 0xFFFFFFFFu;
  uint32_t tStart = millis();
  while (played < totalSamples && end == PLAYED_EOF) {
    if (foxAbort()) {
      end = PLAYED_ABORTED;
      break;
    }
    foxAudioTick();
    if (fromDrive && !SMARTFOX_MOD_STREAM_RF && rfMayRadiate()) {
      // It was started where nothing could be transmitted, and now the
      // transmitter may come on (the computer was unplugged, "arm"): this
      // firmware does not play from the drive then. It ends here; what
      // the sink still holds is dropped with it.
      end = PLAYED_ABORTED;
      driveGate = true;
      break;
    }
    long toRender = MOD_BLOCK;
    if (played + toRender > totalSamples)
      toRender = totalSamples - played;
    uint32_t t0 = 0;
    if (fromDrive) {
      if (sinkFull) {
        uint32_t q = audioSinkQueued();
        if (q < sinkLow)
          sinkLow = q;
      }
      t0 = micros();
    }
    memset(stereoBuf, 0, (size_t)toRender * 2 * sizeof(short));
    micromod_get_audio(stereoBuf, toRender);
#ifdef MOD_TEST_HOOKS
    if (modTestBlockHook)
      modTestBlockHook();
#endif
    if (fromDrive) {
      uint32_t dt = (uint32_t)(micros() - t0);
      if (dt > stats.blockUsMax)
        stats.blockUsMax = dt;
      m.cc->blockDone();
      if (micromod_sample_fault() || m.cc->fault != ModCache::OK) {
        // A sector was not read, or more of them were asked for than a
        // block may take: this block is not the song, and none of it goes
        // to the sink. The file ends here, as a fault.
        end = PLAYED_BAD;
        break;
      }
    }
    for (long i = 0; i < toRender; i++) {
      int mono = (int)stereoBuf[i * 2] + (int)stereoBuf[i * 2 + 1];
      if (mono > 32767)
        mono = 32767;
      else if (mono < -32768)
        mono = -32768;
      if (!audioSinkWrite((int16_t)mono)) {
        end = foxAbort() ? PLAYED_ABORTED : PLAYED_STALLED;
        break;
      }
    }
    if (end != PLAYED_EOF)
      break;
    played += toRender;
    if (fromDrive) {
      if (!sinkFull) {
        // More was written than the sink holds: one of its buffers has
        // been played and given back, so both buffers it plays from now
        // hold the song. The silence it played before that is not a gap.
        if ((uint32_t)played > audioSinkDepth() + 256) {
          sinkFull = true;
          audioSinkGap();
        }
      } else if (audioSinkGap()) {
        // The sink had nothing to play: a gap went to the pin. Counted;
        // and where that pin modulates a transmitter the file ends here.
        stats.underruns++;
        stats.underrun = true;
        if (rfMayRadiate())
          end = PLAYED_STALLED;
      }
    }
  }

  // To the last sample: the sink plays out before it is ended.
  if (end == PLAYED_EOF && !audioSinkDrain(MOD_SAMPLE_RATE))
    end = foxAbort() ? PLAYED_ABORTED : PLAYED_STALLED;
  audioSetEnd(end);
  pwm.end();
  audioIdle();
  audioBusy = false;
  stats.end = end;
  stats.samples = (uint32_t)played;
  stats.playMs = (uint32_t)(millis() - tStart);
  if (fromDrive) {
    stats.reads = m.cc->misses;
    stats.hits = m.cc->hits;
    stats.worstBlock = m.cc->worstBlock;
    stats.worstWindow = m.cc->worstWindow;
    stats.fault = (uint8_t)m.cc->fault;
    stats.readUsMax = stream.readUsMax;
    stats.sinkLow = sinkLow == 0xFFFFFFFFu ? 0 : sinkLow;
    modStreamEnd();
    if (driveGate)
      audioLog().println(F("MOD: stopped: the transmitter may come on, and this firmware plays a MOD from the drive only without RF"));
    if (end == PLAYED_BAD) {
      audioLog().print(F("MOD: stopped: "));
      if (stats.fault == ModCache::BLOCK_LIMIT || stats.fault == ModCache::WINDOW_LIMIT)
        audioLog().println(F("more sectors to read at once than the fox takes"));
      else
        audioLog().println(F("a sector of the file could not be read"));
    }
    modPrintStats(audioLog());
  }
  modFree(m);
}

// Header and patterns only: the length of a song is in its patterns, and
// the library reads no sample when it is asked for no audio. (Until rc.17
// the whole file was loaded for this, inside the request.)
// A MOD that will be played from the drive (2.0.0-rc.19): which sectors it
// will read, and when, is in its patterns too. The song is gone through
// once without a sample being read or mixed, with the cache's bookkeeping
// alone, and one that would read more at once than the fox takes is
// refused here.
bool modPlayMs(const char *path, uint64_t &ms, String &why) {
  ms = 0;
  ModImage m;
  bool fromDrive = false;
  uint32_t tCheck = millis();
  if (!modFits(path, m, fromDrive, why)) {
    modFree(m);
    return false;
  }
  ModErr e = modLoad(m, fromDrive ? LOAD_TRACE : LOAD_PATTERNS);
  if (e != ME_OK) {
    why = modErrText(e);
    modFree(m);
    return false;
  }
  bool ok = micromod_initialise_parts(m.header, m.pattern, m.sample, MOD_SAMPLE_RATE) >= 0;
  long total = 0;
  if (ok) {
    micromod_set_gain(config.modVolume > 0 ? config.modVolume : 32); // (as playMOD: what is silent is not read)
    e = modCount(total);
    if (e != ME_OK) {
      why = modErrText(e);
      modFree(m);
      return false;
    }
    ms = modDurationMs(total, MOD_SAMPLE_RATE);
  }
  bool tooMany = false;
  if (ok && ms != 0 && fromDrive) {
    modStreamBegin(m, true);
    long blocks = 0;
    for (long at = 0; at < total && !micromod_sample_fault();) {
      long n = total - at > MOD_BLOCK ? MOD_BLOCK : total - at;
      micromod_trace_audio(n);
      m.cc->blockDone();
      at += n;
      if ((++blocks & 255) == 0)
        foxAudioTick();
    }
    ok = !micromod_sample_fault();
    tooMany = ok && (m.cc->worstBlock > MOD_BLOCK_READS || m.cc->worstWindow > MOD_WINDOW_READS);
    if (tooMany)
      why = String("this MOD cannot be played from the drive: ") + modReadsText(m.cc->worstBlock, m.cc->worstWindow);
    modStreamEnd();
    stats.checkMs = (uint32_t)(millis() - tCheck);
    stats.checked = true;
  }
  modFree(m);
  if (tooMany) {
    ms = 0;
    return false;
  }
  if (!ok || ms == 0) {
    why = "not a MOD file the fox can play";
    return false;
  }
  return true;
}

bool modHasEnd(const char *path, String &why) {
  ModImage m;
  ModErr e = modOpen(path, m);
  // (what the web page needs beside it stays free, as in modFits())
  if (e == ME_OK && (uint32_t)(m.patterns * m.patternBytes) + MOD_RESERVE > (uint32_t)rp2040.getFreeHeap())
    e = ME_MEMORY;
  if (e == ME_OK)
    e = modLoad(m, LOAD_PATTERNS);
  if (e == ME_OK && micromod_initialise_parts(m.header, m.pattern, m.sample, MOD_SAMPLE_RATE) < 0)
    e = ME_NOTMOD;
  long samples = 0;
  if (e == ME_OK)
    e = modCount(samples);
  modFree(m);
  // Not opened: no memory for the reader, or no such file, which the caller
  // finds out by itself.
  if (e == ME_OK || e == ME_MEMORY || e == ME_OPEN)
    return true;
  why = modErrText(e);
  return false;
}

#ifdef MOD_TEST_HOOKS
// Host tests: the song gone through as modPlayMs() does for a MOD from the
// drive, with 'pages' in the cache; the sectors it asks for.
bool modTestTrace(const char *path, int pages, ModTrace &t) {
  int keepPages = modTestPages;
  modTestPages = pages;
  ModImage m;
  bool ok = modOpen(path, m) == ME_OK && modPlan(m) == ME_OK && modLoad(m, LOAD_TRACE) == ME_OK && micromod_initialise_parts(m.header, m.pattern, m.sample, MOD_SAMPLE_RATE) >= 0;
  if (ok) {
    micromod_set_gain(config.modVolume > 0 ? config.modVolume : 32);
    long total = 0;
    modCount(total);
    modStreamBegin(m, true);
    for (long at = 0; at < total;) {
      long n = total - at > MOD_BLOCK ? MOD_BLOCK : total - at;
      micromod_trace_audio(n);
      m.cc->blockDone();
      at += n;
    }
    ok = !micromod_sample_fault();
    t.reads = m.cc->misses;
    t.hits = m.cc->hits;
    t.blocks = m.cc->blocks;
    t.worstBlock = m.cc->worstBlock;
    t.worstWindow = m.cc->worstWindow;
    t.planBytes = m.planBytes;
    t.driveSamples = m.driveSamples;
    t.ramSamples = m.ramSamples;
    t.driveCount = m.driveCount;
    modStreamEnd();
  }
  modFree(m);
  modTestPages = keepPages;
  return ok;
}
#endif

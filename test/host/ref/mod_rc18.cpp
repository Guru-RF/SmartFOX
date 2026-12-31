// The MOD player of 2.0.0-rc.18 as it was (src/mod.cpp of that release),
// kept for the "before" run of mod_stream_tests.cpp (RC18_BASELINE).
// Not built into any firmware. (Its two counts of a song's length name a
// limit since 2.0.0-rc.20, because the library asks for one: the largest
// number there is, so none, as it was.)
#include "mod.h"
#include "audiodur.h"
#include "config.h"
#include "rfgate.h"
#include "pwm.h"
#include <FatFS.h>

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

// A MOD in memory (2.0.0-rc.18): the header, each pattern and each
// instrument's sample in a block of its own. Until rc.17 the file was one
// block of its whole length, and a fox with 197 KB free could not find
// 130 KB in one piece. The player library is handed the blocks
// (micromod_initialise_parts); what it plays is the same, sample for sample.
namespace {
struct ModImage {
  signed char *header = nullptr;
  unsigned char *pattern[128] = {};
  signed char *sample[32] = {};
  long patterns = 0, patternBytes = 0;
  long sampleLen[32] = {};
  long modLen = 0;
};
signed char noSample[2] = {0, 0};

void modFree(ModImage &m) {
  for (int i = 0; i < 32; i++)
    if (m.sample[i] && m.sample[i] != noSample)
      MOD_FREE(m.sample[i]);
  for (int i = 0; i < 128; i++)
    if (m.pattern[i])
      MOD_FREE(m.pattern[i]);
  if (m.header)
    MOD_FREE(m.header);
  m = ModImage();
}

// The header of the file and what it says of the rest. The file stays open
// behind the header. False: 'why'.
bool modOpen(const char *path, File &f, ModImage &m, const char *&why) {
  f = FatFS.open(path, "r");
  if (!f) {
    why = "the file cannot be opened";
    return false;
  }
  size_t fsize = f.size();
  m.header = (signed char *)MOD_ALLOC(1084);
  if (!m.header) {
    f.close();
    why = "not enough memory free to load this MOD";
    return false;
  }
  if (fsize < 1084 || f.read((uint8_t *)m.header, 1084) != 1084) {
    f.close();
    why = "too small to be a MOD file";
    return false;
  }
  m.modLen = micromod_calculate_mod_file_len(m.header);
  if (m.modLen <= 0) {
    f.close();
    why = "not a MOD file the fox can play";
    return false;
  }
  if ((size_t)m.modLen > fsize) {
    // The player library reads patterns and samples where the header says
    // they are. Before 2.0.0-rc.16 a file shorter than that was loaded as
    // it was, and played from memory beyond its end.
    f.close();
    why = "this MOD file is cut short";
    return false;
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
  if (patBytes <= 0 || m.patternBytes * m.patterns != patBytes || m.patternBytes % 256 != 0) {
    f.close();
    why = "not a MOD file the fox can play";
    return false;
  }
  return true;
}

// 'n' bytes of the file into a block of their own, in pieces, so that the
// gate is looked at while a large file loads. nullptr: 'why'.
void *modRead(File &f, long n, const char *&why) {
  uint8_t *b = (uint8_t *)MOD_ALLOC((size_t)n);
  if (!b) {
    why = "not enough memory free to load this MOD";
    return nullptr;
  }
  long at = 0;
  while (at < n) {
    long want = n - at > 4096 ? 4096 : n - at;
    int got = f.read(b + at, want);
    if (got <= 0)
      break;
    at += got;
    foxAudioTick();
  }
  if (at < n) {
    // Before 2.0.0-rc.16 a file that could not be read whole was played
    // with whatever the memory held behind what was read.
    MOD_FREE(b);
    why = "the file could not be read whole";
    return nullptr;
  }
  return b;
}

// The patterns, and with 'samples' the samples too. False: 'why', and
// whatever was loaded is freed.
bool modLoad(const char *path, ModImage &m, bool samples, const char *&why) {
  File f;
  if (!modOpen(path, f, m, why)) {
    modFree(m);
    return false;
  }
  bool ok = true;
  for (long i = 0; ok && i < m.patterns; i++) {
    m.pattern[i] = (unsigned char *)modRead(f, m.patternBytes, why);
    ok = m.pattern[i] != nullptr;
  }
  for (int i = 1; ok && i < 32; i++) {
    if (m.sampleLen[i] == 0 || !samples) {
      m.sample[i] = noSample; // never read: no length, or no audio asked for
      continue;
    }
    m.sample[i] = (signed char *)modRead(f, m.sampleLen[i], why);
    ok = m.sample[i] != nullptr;
  }
  f.close();
  if (!ok) {
    modFree(m);
    return false;
  }
  m.sample[0] = noSample;
  return true;
}

// Is there room for all of it now, in the blocks it is loaded in? Every
// block is taken and given back; the file is not read.
bool modRoom(const ModImage &m, long &missing) {
  void *got[128 + 32];
  int n = 0;
  bool ok = true;
  missing = m.patternBytes;
  for (long i = 0; ok && i < m.patterns; i++)
    ok = (got[n] = MOD_ALLOC((size_t)m.patternBytes)) != nullptr && ++n;
  for (int i = 1; ok && i < 32; i++) {
    if (m.sampleLen[i] == 0)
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
// is loaded in. The numbers are in the refusal.
bool modFits(const char *path, String &why) {
  uint32_t freeNow = (uint32_t)rp2040.getFreeHeap();
  ModImage m;
  File f;
  const char *w = "";
  if (!modOpen(path, f, m, w)) {
    modFree(m);
    why = w;
    return false;
  }
  f.close();
  bool ok = true;
  if ((uint32_t)m.modLen + MOD_RESERVE > freeNow) {
    why = String("not enough memory free to load this MOD: it needs ") + String((unsigned long)m.modLen) + " bytes and " + String((unsigned long)MOD_RESERVE) +
          " beside it, " + String((unsigned long)freeNow) + " are free";
    ok = false;
  } else {
    long missing = 0;
    if (!modRoom(m, missing)) {
      why = String("not enough memory free to load this MOD: ") + String((unsigned long)freeNow) + " bytes are free, but not in the pieces it needs (no free piece of " +
            String((unsigned long)missing) + " bytes)";
      ok = false;
    }
  }
  modFree(m);
  return ok;
}
} // namespace

bool modCheck(const char *path, String &why) { return modFits(path, why); }

void playMOD(const char *path) {
  audioSetEnd(PLAYED_BAD);
  const char *why = "";
  ModImage m;
  if (!modLoad(path, m, true, why)) {
    audioLog().print("MOD: ");
    audioLog().println(why);
    return;
  }
  long modLen = m.modLen;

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
  audioLog().println(" bytes)");

  long totalSamples = micromod_calculate_song_duration(0x7FFFFFFF, nullptr);

  audioBusy = true;
  audioSinkSetup();
  pwm.setPin(15);
  pwm.begin(MOD_SAMPLE_RATE);

  short stereoBuf[MOD_BLOCK * 2];
  long played = 0;
  AudioEnd end = PLAYED_EOF;
  while (played < totalSamples && end == PLAYED_EOF) {
    if (foxAbort()) {
      end = PLAYED_ABORTED;
      break;
    }
    foxAudioTick();
    long toRender = MOD_BLOCK;
    if (played + toRender > totalSamples)
      toRender = totalSamples - played;
    memset(stereoBuf, 0, (size_t)toRender * 2 * sizeof(short));
    micromod_get_audio(stereoBuf, toRender);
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
    played += toRender;
  }

  // To the last sample: the sink plays out before it is ended.
  if (end == PLAYED_EOF && !audioSinkDrain(MOD_SAMPLE_RATE))
    end = foxAbort() ? PLAYED_ABORTED : PLAYED_STALLED;
  audioSetEnd(end);
  pwm.end();
  audioIdle();
  audioBusy = false;
  modFree(m);
}

// Header and patterns only: the length of a song is in its patterns, and
// the library reads no sample when it is asked for no audio. (Until rc.17
// the whole file was loaded for this, inside the request.)
bool modPlayMs(const char *path, uint64_t &ms, String &why) {
  ms = 0;
  if (!modCheck(path, why))
    return false;
  ModImage m;
  const char *w = "";
  if (!modLoad(path, m, false, w)) {
    why = w;
    return false;
  }
  bool ok = micromod_initialise_parts(m.header, m.pattern, m.sample, MOD_SAMPLE_RATE) >= 0;
  if (ok)
    ms = modDurationMs(micromod_calculate_song_duration(0x7FFFFFFF, nullptr), MOD_SAMPLE_RATE);
  modFree(m);
  if (!ok || ms == 0) {
    why = "not a MOD file the fox can play";
    return false;
  }
  return true;
}

// Host tests only: a small file of each kind the fox plays that is a sound to its
// very last sample, or ends in a silence of its own (2.0.0-rc.20). For the Morse that
// comes right after one.
#pragma once
#include <cstdint>
#include <cstring>
#include <string>

// A WAV, 8000 samples a second, one channel, 16 bits: a square wave of 500 Hz for ms,
// and then quietMs of samples that are +noise and -noise in turn.
static inline std::string soundWav(uint32_t ms, uint32_t quietMs = 0, int noise = 0, int loud = 8000) {
  const uint32_t n = 8 * ms, all = 8 * (ms + quietMs);
  std::string d("RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x01\0", 24);
  auto le = [&](uint32_t v, int bytes) {
    for (; bytes--; v >>= 8)
      d += (char)(v & 255);
  };
  le(8000, 4), le(16000, 4), le(2, 2), le(16, 2);
  d += "data";
  le(2 * all, 4);
  for (uint32_t i = 0; i < all; i++)
    le((uint32_t)(i < n ? (i / 8 % 2 ? loud : -loud) : (i % 2 ? noise : -noise)), 2);
  return d;
}

// A MOD of 'rows' rows (1..63), 120 ms each: a looped square wave from the first one
// on, as loud as it goes (volume 64). quietFrom: the row its volume goes to 0 at (0:
// none).
static const uint32_t SOUND_MOD_ROW_MS = 120;
static inline std::string soundMod(int rows, int quietFrom = 0, int volume = 64) {
  std::string d(1084 + 1024 + 64, '\0');
  memcpy(&d[0], "sound", 5);
  d[43] = 32; // sample 1: 32 words,
  d[45] = (char)volume;
  d[49] = 32; // all of it a loop
  d[950] = 1;
  memcpy(&d[1080], "M.K.", 4);
  auto cell = [&](int row, int channel, int period, int sample, int effect, int param) {
    char *c = &d[1084 + row * 16 + channel * 4];
    c[0] = (char)((sample & 0xF0) | (period >> 8));
    c[1] = (char)(period & 255);
    c[2] = (char)((sample << 4) | effect);
    c[3] = (char)param;
  };
  cell(0, 0, 428, 1, 0, 0);
  if (quietFrom > 0)
    cell(quietFrom, 0, 0, 0, 0xC, 0);
  cell(rows - 1, 1, 0, 0, 0xD, 0); // the song is over after this row
  for (int i = 0; i < 64; i++)
    d[1084 + 1024 + i] = (char)(i / 8 % 2 ? 100 : -100);
  return d;
}

// A tune of four notes of 250 ms, the last 15 of each silent as in every tune
// (src/audiodur.h). rest: a pause of a second after them.
static const uint32_t SOUND_TUNE_GAP_MS = 15;
static inline std::string soundTune(bool rest = false) { return rest ? "beep:d=4,o=5,b=240:a,e,a,a,1p" : "beep:d=4,o=5,b=240:a,e,a,a"; }

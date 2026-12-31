// Plays the generated demo MOD and WAV through the firmware's own MOD player
// (lib/micromod) and WAV rules, on the host: they must be files the fox can
// really play, not just files with the right first bytes.
#include "demo_audio.h"
#include "micromod.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
  static signed char mod[sizeof(DEMO_MOD)];
  memcpy(mod, DEMO_MOD, sizeof(DEMO_MOD));
  long len = micromod_calculate_mod_file_len(mod);
  if (len != (long)sizeof(DEMO_MOD)) {
    printf("FAIL demo.mod: length %ld, file %zu\n", len, sizeof(DEMO_MOD));
    return 1;
  }
  if (micromod_initialise(mod, 22050) < 0) {
    printf("FAIL demo.mod: not accepted by the player\n");
    return 1;
  }
  micromod_set_gain(64);
  long total = micromod_calculate_song_duration(900L * 22050, 0);
  if (total < 22050 || total > 22050 * 8) {
    printf("FAIL demo.mod: duration %ld samples\n", total);
    return 1;
  }
  long peak = 0, played = 0;
  short buf[256];
  while (played < total) {
    long n = total - played < 128 ? total - played : 128;
    memset(buf, 0, sizeof(buf));
    micromod_get_audio(buf, n);
    for (long i = 0; i < n * 2; i++) {
      long v = buf[i] < 0 ? -buf[i] : buf[i];
      if (v > peak)
        peak = v;
    }
    played += n;
  }
  if (peak < 500 || peak >= 32767) {
    printf("FAIL demo.mod: peak %ld (silent or clipping)\n", peak);
    return 1;
  }
  // WAV: canonical 44-byte header, PCM, mono, 16 bit, as src/pwm.cpp needs.
  const uint8_t *w = DEMO_WAV;
  unsigned long data = w[40] | (w[41] << 8) | (w[42] << 16) | ((unsigned long)w[43] << 24);
  int okWav = memcmp(w, "RIFF", 4) == 0 && memcmp(w + 8, "WAVEfmt ", 8) == 0 && w[20] == 1 && w[22] == 1 && w[34] == 16 &&
              memcmp(w + 36, "data", 4) == 0 && data == sizeof(DEMO_WAV) - 44;
  long wpeak = 0;
  for (size_t i = 44; i + 1 < sizeof(DEMO_WAV); i += 2) {
    long v = (short)(w[i] | (w[i + 1] << 8));
    if (v < 0)
      v = -v;
    if (v > wpeak)
      wpeak = v;
  }
  if (!okWav || wpeak < 2000 || wpeak > 20000) {
    printf("FAIL demo.wav: header %d peak %ld\n", okWav, wpeak);
    return 1;
  }
  printf("demo audio plays: demo.mod %ld bytes, %.1f s, peak %ld; demo.wav %lu samples, peak %ld\n", len, total / 22050.0, peak,
         data / 2, wpeak);
  return 0;
}

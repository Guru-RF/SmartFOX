// How long each MOD given on the command line plays, counted by the
// firmware's own player library (lib/micromod), as modPlayMs() in
// src/mod.cpp does before a full pass. Shows that the count ends for the
// MODs the project ships and gives a plausible time.
// And the ends that count has since 2.0.0-rc.20 (loopmod.h): a song that
// never ends, one longer than asked for, and one whose count is stopped.
#include "loopmod.h"
#include "micromod.h"
#include <stdio.h>
#include <stdlib.h>

static long asked, stopAt;
static long stop(void) { return ++asked == stopAt; }

static int bad = 0;
static void expect(const char *what, long got, long want) {
  if (got != want) {
    printf("FAIL %s: %ld, not %ld\n", what, got, want);
    bad = 1;
  }
}

static signed char *song(int orders, int loops) {
  static unsigned char d[LOOPMOD_BYTES];
  loopmod_make(d, orders, loops);
  if (micromod_initialise((signed char *)d, 22050) < 0) {
    printf("FAIL: the test's own MOD is not taken\n");
    exit(1);
  }
  return (signed char *)d;
}

static void limits(void) {
  const long within = (long)LOOPMOD_ORDERS_OK * LOOPMOD_ORDER_SAMPLES;
  // never ends
  song(1, 2);
  expect("a song without an end", micromod_calculate_song_duration(LOOPMOD_LIMIT, 0), -1);
  expect("a song without an end, almost no limit", micromod_calculate_song_duration(2000000000L, 0), -1);
  // 32 ticks of the song between two questions
  asked = stopAt = 0;
  expect("a song without an end, asked all through it", micromod_calculate_song_duration(LOOPMOD_LIMIT, stop), -1);
  expect("times asked", asked, LOOPMOD_LIMIT / 441 / 32);
  asked = 0;
  stopAt = 5;
  expect("stopped", micromod_calculate_song_duration(LOOPMOD_LIMIT, stop), -2);
  expect("times asked until stopped", asked, 5);
  // one that ends: the limit is the last length that is let through
  song(LOOPMOD_ORDERS_OK, 0);
  expect("899 s", micromod_calculate_song_duration(LOOPMOD_LIMIT, 0), within);
  expect("899 s, as long as the limit", micromod_calculate_song_duration(within, 0), within);
  expect("899 s, one sample too long", micromod_calculate_song_duration(within - 1, 0), -1);
  expect("no time at all", micromod_calculate_song_duration(0, 0), -1);
  song(LOOPMOD_ORDERS_LONG, 0);
  expect("906 s", micromod_calculate_song_duration(LOOPMOD_LIMIT, 0), -1);
  // however the count ended, the next one starts at the beginning again
  asked = 0;
  stopAt = 3;
  song(1, 1);
  long whole = micromod_calculate_song_duration(LOOPMOD_LIMIT, 0);
  expect("a loop that ends", whole, 9240L * 22050 / 1000);
  expect("stopped", micromod_calculate_song_duration(LOOPMOD_LIMIT, stop), -2);
  expect("after a stop", micromod_calculate_song_duration(LOOPMOD_LIMIT, 0), whole);
  expect("over the limit", micromod_calculate_song_duration(whole - 1, 0), -1);
  expect("after a song over the limit", micromod_calculate_song_duration(LOOPMOD_LIMIT, 0), whole);
}

int main(int argc, char **argv) {
  for (int i = 1; i < argc; i++) {
    FILE *f = fopen(argv[i], "rb");
    if (!f) {
      printf("FAIL %s: cannot be opened\n", argv[i]);
      return 1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    signed char *buf = malloc((size_t)size + 1);
    if (fread(buf, 1, (size_t)size, f) != (size_t)size)
      size = 0;
    fclose(f);
    long len = size >= 1084 ? micromod_calculate_mod_file_len(buf) : -1;
    long samples = 0;
    if (len > 0 && micromod_initialise(buf, 22050) >= 0)
      samples = micromod_calculate_song_duration(LOOPMOD_LIMIT, 0);
    long ms = (long)(((long long)samples * 1000 + 22049) / 22050);
    // between a second and the fox's limit
    if (samples <= 22050) {
      printf("FAIL %s: %ld samples\n", argv[i], samples);
      bad = 1;
    } else
      printf("  %s: %ld s\n", argv[i], ms / 1000);
    free(buf);
  }
  limits();
  if (!bad)
    printf("  a song that never ends, one over 15 minutes, a count that is stopped: each comes back, and says so\n");
  return bad;
}

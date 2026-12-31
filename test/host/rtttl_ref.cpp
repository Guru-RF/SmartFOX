// Host tests only: the notes of an RTTTL tune as the fox's own reader
// (src/audiodur.h, which src/rtttl.cpp plays from) works them out, one
// "milliseconds hertz" per line: a reference for the browser preview.
// With -s: the samples the player writes to the audio sink (2.0.0-rc.18).
#include "audiodur.h"
#include <cstdio>
#include <string>
unsigned long shimMillis = 0;
int main(int argc, char **argv) {
  // "-s": the samples instead, as the fox's player makes them (one a line)
  bool samples = argc == 3 && std::string(argv[1]) == "-s";
  if (samples)
    argv++;
  else if (argc != 2)
    return 2;
  FILE *f = fopen(argv[1], "rb");
  if (!f)
    return 2;
  std::string s;
  int c;
  while ((c = fgetc(f)) != EOF)
    s += (char)c;
  fclose(f);
  String text = s.c_str();
  text.trim();
  int pos = 0, tunes = 0;
  String one;
  while (rtttlNextTune(text, pos, one)) {
  RtttlTune tune;
  if (!rtttlOpen(one, tune))
    return 3;
  tunes++;
  const char *p = tune.notes.c_str();
  long ms;
  int hz;
  while (rtttlNext(p, tune, ms, hz)) {
    if (!samples) {
      printf("%ld %d\n", ms, hz);
      continue;
    }
    long tone = 0, all = 0;
    rtttlNoteSamples(ms, hz, tone, all);
    RtttlVoice v;
    rtttlVoiceStart(v, hz, tone);
    for (long i = 0; i < all; i++)
      printf("%d\n", (int)rtttlVoiceNext(v));
  }
  }
  if (!tunes)
    return 3;
  return 0;
}

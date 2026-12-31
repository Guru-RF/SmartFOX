/* Host tests only: the fox's MOD player (lib/micromod) as src/mod.cpp uses
   it, as a reference for the browser preview (web/preview.js).
     mod_ref dump DIR          writes the three demo files into DIR, and the
                               MODs of loopmod.h: loop-ends.mod, loop-fits.mod,
                               loop-never.mod, loop-long.mod
     mod_ref render FILE GAIN  the whole song as the fox's 16-bit mono
                               samples (little endian) on stdout; exit code 4
                               when it does not end within 15 minutes
   Built twice by run.sh: as it is, and (REF32) against the library
   compiled with -Dlong=int, which gives it the 32-bit "long" it has on
   the fox. */
#include "demo_audio.h"
#include "loopmod.h"
#ifdef REF32
int micromod_calculate_mod_file_len(signed char *module_header);
int micromod_initialise(signed char *data, int sampling_rate);
void micromod_set_gain(int value);
int micromod_calculate_song_duration(int most, int (*stop)(void));
void micromod_get_audio(short *output_buffer, int count);
#else
#include "micromod.h"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int put(const char *dir, const char *name, const unsigned char *data, size_t size) {
  char path[1024];
  snprintf(path, sizeof(path), "%s/%s", dir, name);
  FILE *f = fopen(path, "wb");
  if (!f || fwrite(data, 1, size, f) != size)
    return 0;
  return fclose(f) == 0;
}
static int putLoop(const char *dir, const char *name, int orders, int loops) {
  static unsigned char d[LOOPMOD_BYTES];
  loopmod_make(d, orders, loops);
  return put(dir, name, d, sizeof(d));
}

int main(int argc, char **argv) {
  if (argc == 3 && !strcmp(argv[1], "dump")) {
    for (size_t i = 0; i < DEMO_FILE_COUNT; i++)
      if (!put(argv[2], DEMO_FILES[i].name, DEMO_FILES[i].data, DEMO_FILES[i].size))
        return 2;
    return putLoop(argv[2], "loop-ends.mod", 1, 1) && putLoop(argv[2], "loop-fits.mod", LOOPMOD_ORDERS_OK, 0) &&
                   putLoop(argv[2], "loop-never.mod", 1, 2) && putLoop(argv[2], "loop-long.mod", LOOPMOD_ORDERS_LONG, 0)
               ? 0
               : 2;
  }
  if (argc != 4 || strcmp(argv[1], "render"))
    return 2;
  FILE *f = fopen(argv[2], "rb");
  if (!f)
    return 2;
  fseek(f, 0, SEEK_END);
  int size = (int)ftell(f);
  fseek(f, 0, SEEK_SET);
  signed char *buf = malloc((size_t)size + 1);
  if (!buf || fread(buf, 1, (size_t)size, f) != (size_t)size)
    return 2;
  fclose(f);
  if (size < 1084 || (int)micromod_calculate_mod_file_len(buf) > size || micromod_initialise(buf, 22050) < 0)
    return 3;
  micromod_set_gain(atoi(argv[3]));
  int total = (int)micromod_calculate_song_duration(LOOPMOD_LIMIT, 0); // (as src/mod.cpp)
  if (total <= 0)
    return 4; // no end within the limit: the fox plays none of it
  short st[256];
  for (int at = 0; at < total;) {
    int n = total - at > 128 ? 128 : total - at;
    memset(st, 0, sizeof(st));
    micromod_get_audio(st, n);
    for (int i = 0; i < n; i++) {
      int m = (int)st[i * 2] + (int)st[i * 2 + 1];
      short s = (short)(m > 32767 ? 32767 : m < -32768 ? -32768 : m);
      fwrite(&s, 2, 1, stdout);
    }
    at += n;
  }
  return 0;
}

#include "modfile.h"
#include <ff.h>
#include <new>
#include <string.h>

using namespace fatfs;

struct ModFileState {
  FIL fil;
  bool fast;
  DWORD map[2 + 2 * ModFile::PIECES];
};

size_t ModFile::heapBytes() { return sizeof(ModFileState); }

bool ModFile::open(const char *path, void *(*alloc)(size_t), void (*release)(void *)) {
  close();
  void *mem = alloc(sizeof(ModFileState));
  if (!mem)
    return false;
  ModFileState *s = new (mem) ModFileState;
  s->fast = false;
  if (f_open(&s->fil, path, FA_READ) != FR_OK) {
    release(mem);
    return false;
  }
  // The map of the file's pieces. Too many pieces for it: the file is read
  // by following the allocation table, as any file is.
  s->map[0] = (DWORD)(sizeof(s->map) / sizeof(s->map[0]));
  s->fil.cltbl = s->map;
  if (f_lseek(&s->fil, CREATE_LINKMAP) == FR_OK) {
    s->fast = true;
  } else {
    // (FatFs has marked the file as failed: opened anew, without a map)
    f_close(&s->fil);
    if (f_open(&s->fil, path, FA_READ) != FR_OK) {
      release(mem);
      return false;
    }
  }
  _s = s;
  _release = release;
  return true;
}

uint32_t ModFile::size() const { return _s ? (uint32_t)f_size(&_s->fil) : 0; }
bool ModFile::fast() const { return _s && _s->fast; }

int ModFile::read(uint32_t offset, uint8_t *buf, uint32_t n) {
  if (!_s)
    return -1;
  if ((uint32_t)f_tell(&_s->fil) != offset && f_lseek(&_s->fil, offset) != FR_OK)
    return -1;
  if ((uint32_t)f_tell(&_s->fil) != offset)
    return 0; // beyond the end of the file
  UINT got = 0;
  if (f_read(&_s->fil, buf, n, &got) != FR_OK)
    return -1;
  return (int)got;
}

void ModFile::close() {
  if (!_s)
    return;
  f_close(&_s->fil); // read-only: writes nothing
  _release(_s);
  _s = nullptr;
}

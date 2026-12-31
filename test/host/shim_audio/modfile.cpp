// Host tests only: src/modfile.h over the tests' drive (shim_audio/FatFS.h:
// files are byte strings). The real one (src/modfile.cpp, FatFs itself) is
// tested on FatFs and the flash layer in fat_tests.cpp. Like the real one
// it takes one block of memory for as long as the file is open, of the
// size that block has on the fox (FIL with its 4096-byte sector buffer,
// and the map of 64 pieces).
#include "modfile.h"
#include "modfile_shim.h"
#include <FatFS.h>

struct ModFileState {
  const std::string *d;
  bool fast;
};
static const size_t FOX_BLOCK = 4140 + 4 + 4 * (2 + 2 * ModFile::PIECES);

size_t ModFile::heapBytes() { return FOX_BLOCK; }

bool ModFile::open(const char *path, void *(*alloc)(size_t), void (*release)(void *)) {
  close();
  auto it = shimFiles.find(path);
  if (it == shimFiles.end())
    return false;
  void *mem = alloc(FOX_BLOCK);
  if (!mem)
    return false;
  _s = new (mem) ModFileState{&it->second, !shimModFileManyPieces};
  _release = release;
  shimModFileOpens++;
  return true;
}
uint32_t ModFile::size() const { return _s ? (uint32_t)_s->d->size() : 0; }
bool ModFile::fast() const { return _s && _s->fast; }
int ModFile::read(uint32_t offset, uint8_t *buf, uint32_t n) {
  if (!_s)
    return -1;
  shimModFileReads++;
  if (shimReadFailAt >= 0 && (long)offset >= shimReadFailAt)
    return -1; // a read at or beyond this offset fails (as shim_audio/FatFS.h)
  if (shimModFileFailRead > 0 && shimModFileReads >= shimModFileFailRead)
    return -1; // ... or from the n-th read on
  size_t size = _s->d->size();
  if (offset >= size)
    return 0;
  if (n > size - offset)
    n = (uint32_t)(size - offset);
  if (shimModFileShortAt >= 0 && (long)offset + (long)n > shimModFileShortAt)
    n = offset < (uint32_t)shimModFileShortAt ? (uint32_t)shimModFileShortAt - offset : 0; // fewer bytes than asked for, no error
  memcpy(buf, _s->d->data() + offset, n);
  shimBytesRead += n;
  if (offset % 512 == 0 && n <= 512 && shimModFileSectorLog)
    shimModFileSectorLog->push_back(offset / 512);
  if (shimModFileOnRead)
    shimModFileOnRead(offset, n);
  return (int)n;
}
void ModFile::close() {
  if (!_s)
    return;
  _release(_s);
  _s = nullptr;
  shimModFileCloses++;
}

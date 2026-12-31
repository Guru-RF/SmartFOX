#pragma once
#include <stddef.h>
#include <stdint.h>

// One MOD file of the drive, opened to be read and nothing else
// (2.0.0-rc.19). It is read with FatFs itself and not through the core's
// File: with the map of the file's pieces on the drive that FatFs makes
// (f_lseek CREATE_LINKMAP), going to any place of the file reads no sector
// of the allocation table, and a read of one whole sector is one copy of
// that sector out of the flash. Nothing here writes; the file is never
// opened for writing, so its sectors do not move while it is open.
//
// The file object (with the 4 KB sector buffer FatFs gives every file) and
// the map are one block of memory, taken with 'alloc' in open() and given
// back with 'release' in close().
struct ModFileState;
class ModFile {
public:
  // Pieces (runs of neighbouring clusters) the map holds. A file in more
  // pieces is still read from start to end (to load it), but not played
  // from the drive: fast() is false.
  static const int PIECES = 64;
  // The size of the block open() takes.
  static size_t heapBytes();

  bool open(const char *path, void *(*alloc)(size_t), void (*release)(void *));
  bool isOpen() const { return _s != nullptr; }
  uint32_t size() const;
  bool fast() const;
  // 'n' bytes from 'offset'. The bytes read: n, or fewer at the end of the
  // file; -1 when the drive gave an error.
  int read(uint32_t offset, uint8_t *buf, uint32_t n);
  void close();

private:
  ModFileState *_s = nullptr;
  void (*_release)(void *) = nullptr;
};

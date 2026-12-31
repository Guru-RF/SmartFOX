#pragma once
#include <stdint.h>
#include <string.h>

// Sectors of a MOD file that is played from the drive (2.0.0-rc.19): a
// fixed number of 512-byte pages, each a sector of the file as it lies on
// the drive (file offset n * 512), the one not asked for the longest gives
// way. The player library asks for the piece of a sample it is about to
// mix (lib/micromod, micromod_sample_source); what it is handed stays
// valid until it asks again, so one page is enough to be right and more
// pages only save reads.
//
// Every page that is not there is one read of 512 bytes (fewer at the end
// of the file) at a multiple of 512: one sector, never more, never a byte
// at a time, and nothing is allocated. The reads are counted per block of
// sound (blockDone()): the most in one block, and the most in any
// WINDOW blocks one after the other. Beyond the limits given to begin()
// get() fails instead of reading on: the time a block can spend reading
// is bounded by a number, not by the file.
//
// Without memory (begin(nullptr, ...)) it is the same bookkeeping and no
// byte is read: which sectors a song will ask for, and when, can be told
// from its patterns alone, before it is played.
class ModCache {
public:
  static const uint32_t PAGE = 512;
  static const int MAX_PAGES = 32;
  static const int WINDOW = 16; // blocks of sound the longer limit is over
  typedef int (*ReadFn)(void *ctx, uint32_t offset, uint8_t *buf, uint32_t n);
  enum Fault : uint8_t { OK, READ, BLOCK_LIMIT, WINDOW_LIMIT };

  // mem: pages * PAGE bytes, or nullptr for the bookkeeping alone.
  // blockLimit / windowLimit: 0 for none.
  void begin(uint8_t *mem, int pages, uint32_t fileSize, ReadFn read, void *ctx, uint16_t blockLimit, uint16_t windowLimit) {
    _mem = mem;
    _pages = pages < 1 ? 1 : pages > MAX_PAGES ? MAX_PAGES : pages;
    _size = fileSize;
    _read = read;
    _ctx = ctx;
    _blockLimit = blockLimit;
    _windowLimit = windowLimit;
    for (int i = 0; i < MAX_PAGES; i++) {
      _tag[i] = NONE;
      _used[i] = 0;
    }
    for (int i = 0; i < WINDOW; i++)
      _ring[i] = 0;
    _clock = 0;
    _ringAt = 0;
    _inBlock = _inWindow = 0;
    hits = misses = blocks = 0;
    worstBlock = worstWindow = 0;
    fault = OK;
  }

  // The page that holds byte 'offset' of the file: its bytes (in a trace:
  // not nullptr, and not to be read), the offset of its first byte and how
  // many it has. nullptr: fault says why; nothing was changed.
  const uint8_t *get(uint32_t offset, uint32_t &start, uint32_t &len) {
    if (fault != OK || offset >= _size)
      return fail(READ);
    uint32_t page = offset / PAGE;
    start = page * PAGE;
    len = _size - start < PAGE ? _size - start : PAGE;
    int oldest = 0;
    for (int i = 0; i < _pages; i++) {
      if (_tag[i] == page) {
        _used[i] = ++_clock;
        hits++;
        return at(i);
      }
      if (_used[i] < _used[oldest])
        oldest = i;
    }
    if (_blockLimit && _inBlock >= _blockLimit)
      return fail(BLOCK_LIMIT);
    // (the WINDOW blocks that end with this one, as blockDone() will sum them)
    if (_windowLimit && (uint32_t)_inWindow - _ring[_ringAt] + _inBlock + 1 > _windowLimit)
      return fail(WINDOW_LIMIT);
    if (_mem) {
      _tag[oldest] = NONE; // what it held is being written over
      if (!_read || _read(_ctx, start, _mem + (uint32_t)oldest * PAGE, len) != (int)len)
        return fail(READ);
    }
    _tag[oldest] = page;
    _used[oldest] = ++_clock;
    misses++;
    _inBlock++;
    return at(oldest);
  }

  // A block of sound is through: its reads are noted.
  void blockDone() {
    if (_inBlock > worstBlock)
      worstBlock = _inBlock;
    _inWindow = (uint16_t)(_inWindow - _ring[_ringAt] + _inBlock);
    _ring[_ringAt] = _inBlock;
    _ringAt = (_ringAt + 1) % WINDOW;
    if (_inWindow > worstWindow)
      worstWindow = _inWindow;
    _inBlock = 0;
    blocks++;
  }

  uint32_t hits = 0, misses = 0, blocks = 0;
  uint16_t worstBlock = 0, worstWindow = 0; // sectors read in one block; in WINDOW blocks
  Fault fault = OK;

private:
  static const uint32_t NONE = 0xFFFFFFFFu;
  const uint8_t *at(int i) const {
    static const uint8_t none[1] = {0};
    return _mem ? _mem + (uint32_t)i * PAGE : none;
  }
  const uint8_t *fail(Fault f) {
    if (fault == OK)
      fault = f;
    return nullptr;
  }
  uint8_t *_mem = nullptr;
  int _pages = 1;
  uint32_t _size = 0;
  ReadFn _read = nullptr;
  void *_ctx = nullptr;
  uint16_t _blockLimit = 0, _windowLimit = 0;
  uint32_t _tag[MAX_PAGES];
  uint32_t _used[MAX_PAGES];
  uint16_t _ring[WINDOW];
  uint32_t _clock = 0;
  int _ringAt = 0;
  uint16_t _inBlock = 0, _inWindow = 0;
};

// Host tests only: the model of the fox's heap that the MOD tests share
// (taken as it is from mod_mem_tests.cpp, 2.0.0-rc.18). One region, handed
// out first-fit with 8 bytes of bookkeeping a block, neighbouring free
// blocks joined; "free" is the sum of the pieces (rp2040.getFreeHeap()).
#pragma once
#include <Arduino.h>
#include <cstring>
#include <iostream>
#include <list>
#include <vector>
// ------------------------------------------------------------ the heap model
struct Arena {
  struct Block { size_t off, size; bool used; };
  std::list<Block> blocks;
  std::vector<uint8_t> mem;
  size_t peakUsed = 0, live = 0, allocs = 0, failed = 0;
  void reset(size_t total) {
    mem.assign(total, 0xA5);
    blocks.clear();
    blocks.push_back({0, total, false});
    peakUsed = live = allocs = failed = 0;
    note();
  }
  size_t used() const { size_t n = 0; for (auto &b : blocks) if (b.used) n += b.size; return n; }
  size_t freeBytes() const { return mem.size() - used(); }
  size_t largest() const { size_t n = 0; for (auto &b : blocks) if (!b.used && b.size > n) n = b.size; return n > 8 ? n - 8 : 0; }
  void note() {
    rp2040.freeHeap = (uint32_t)freeBytes();
    if (used() > peakUsed)
      peakUsed = used();
  }
  void *alloc(size_t n) {
    size_t need = ((n + 7) & ~(size_t)7) + 8;
    for (auto it = blocks.begin(); it != blocks.end(); ++it) {
      if (it->used || it->size < need)
        continue;
      if (it->size > need)
        blocks.insert(std::next(it), {it->off + need, it->size - need, false});
      it->size = need;
      it->used = true;
      live++;
      allocs++;
      note();
      return mem.data() + it->off + 8;
    }
    failed++;
    return nullptr;
  }
  void release(void *p) {
    if (!p)
      return;
    size_t off = (size_t)((uint8_t *)p - mem.data()) - 8;
    for (auto it = blocks.begin(); it != blocks.end(); ++it) {
      if (it->off != off || !it->used)
        continue;
      it->used = false;
      memset(mem.data() + it->off, 0xDD, it->size); // what was there is gone
      live--;
      auto nx = std::next(it);
      if (nx != blocks.end() && !nx->used) {
        it->size += nx->size;
        blocks.erase(nx);
      }
      if (it != blocks.begin()) {
        auto pv = std::prev(it);
        if (!pv->used) {
          pv->size += it->size;
          blocks.erase(it);
        }
      }
      note();
      return;
    }
    std::cerr << "FAIL release of a block that is not live\n";
    abort();
  }
  // a live block of 'n' bytes whose bookkeeping starts at 'off' (free space there)
  void *pin(size_t off, size_t n) {
    size_t need = ((n + 7) & ~(size_t)7) + 8;
    off &= ~(size_t)7;
    for (auto it = blocks.begin(); it != blocks.end(); ++it) {
      if (it->used || off < it->off || off + need > it->off + it->size)
        continue;
      size_t end = it->off + it->size;
      if (off > it->off) {
        it->size = off - it->off;
        it = blocks.insert(std::next(it), {off, need, true});
      } else {
        it->size = need;
        it->used = true;
      }
      if (off + need < end)
        blocks.insert(std::next(it), {off + need, end - off - need, false});
      live++;
      allocs++;
      note();
      return mem.data() + off + 8;
    }
    std::cerr << "FAIL pin: no free space at " << off << "\n";
    abort();
  }
};

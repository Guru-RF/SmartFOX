#pragma once
// Looks at the fox's drive without writing to it. Used by storage.cpp at
// start-up, before the core's file system code is allowed near the flash,
// and compiled as-is into the host tests (test/host/tests.cpp) together
// with the core's real flash translation layer.
//
// Why this exists: the core's FatFS.begin() formats by itself when a mount
// fails, and the translation layer under it (SPIFTL) erases blocks when it
// finds no valid bookkeeping. Both are fine for a new device and fatal for
// a fox whose files are merely unreadable right now.
#include <stdint.h>
#include <string.h>
#if __has_include(<../lib/SPIFTL/SPIFTL.h>)
#include <../lib/SPIFTL/SPIFTL.h> // the project's copy: lib/FatFS/lib/SPIFTL
#else
#include <SPIFTL.h> // host tests: that directory is on the include path
#endif

// Passes reads through; counts and drops every erase and program.
class ReadOnlyFlash : public FlashInterface {
public:
  explicit ReadOnlyFlash(FlashInterface &f) : _f(f) {}
  int writesRefused = 0;
  int size() override { return _f.size(); }
  int writeBufferSize() override { return _f.writeBufferSize(); }
  const uint8_t *readEB(int eb) override { return _f.readEB(eb); }
  bool read(int eb, int offset, void *data, int n) override { return _f.read(eb, offset, data, n); }
  bool eraseBlock(int) override {
    writesRefused++;
    return true;
  }
  bool program(int, int, const void *, int) override {
    writesRefused++;
    return true;
  }

private:
  FlashInterface &_f;
};

// A FAT boot sector: signature, 512-byte sectors, and the type string of
// FAT12/16 or FAT32.
inline bool storageIsBootSector(const uint8_t *sec) {
  return sec[510] == 0x55 && sec[511] == 0xAA && sec[11] == 0x00 && sec[12] == 0x02 &&
         (memcmp(sec + 54, "FAT", 3) == 0 || memcmp(sec + 82, "FAT", 3) == 0);
}

// True when a FAT file system can be found through the translation layer.
// Never writes to 'flash'. writesRefused, if given, receives the number of
// erase/program calls the translation layer attempted and did not get.
inline bool storageProbeFat(FlashInterface &flash, int *writesRefused = nullptr) {
  ReadOnlyFlash ro(flash);
  uint8_t sec[512];
  bool found = false;
  {
    SPIFTL ftl(&ro);
    ftl.start();
    if (ftl.read(0, sec)) {
      if (storageIsBootSector(sec)) {
        found = true; // as the fox formats it
      } else if (sec[510] == 0x55 && sec[511] == 0xAA && sec[446 + 4] != 0) {
        // A drive reformatted from a computer may start with a partition table.
        uint32_t first = (uint32_t)sec[446 + 8] | ((uint32_t)sec[446 + 9] << 8) | ((uint32_t)sec[446 + 10] << 16) |
                         ((uint32_t)sec[446 + 11] << 24);
        if (first != 0 && first < (uint32_t)ftl.lbaCount() && ftl.read((int)first, sec))
          found = storageIsBootSector(sec);
      }
    }
  }
  if (writesRefused)
    *writesRefused = ro.writesRefused;
  return found;
}

inline bool storageProbeBlank(const uint8_t *start, size_t bytes) {
  for (size_t i = 0; i < bytes; i++)
    if (start[i] != 0xFF)
      return false;
  return true;
}

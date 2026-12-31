// Host tests only (test/host/main_tests.cpp): the fox's own src/storage.cpp.
// The drive is files in memory (FatFS.h here), so the two looks it takes at
// the raw flash before it mounts anything are answered by the tests; the real
// ones (src/storageprobe.h) are tested in tests.cpp on the core's flash layer.
#include "storageprobe.h"
#include <FatFS.h>
#define storageProbeFat(flash) (shimHasFat)
#define storageProbeBlank(start, bytes) (!shimHasFat && shimFlashBlank)
#include "../../../src/storage.cpp"
void storageHandBackFree() {}          // (there is no flash layer here, and no folder on it; both are
void storageEndRenames(const char *) {} // tested in fat_tests.cpp)

// The core's USB disk code: hands out a sector.
extern "C" int32_t __real_tud_msc_read10_cb(uint8_t, uint32_t, uint32_t, void *, uint32_t n) { return (int32_t)n; }
extern "C" int32_t __real_tud_msc_write10_cb(uint8_t, uint32_t, uint32_t, uint8_t *, uint32_t n) { return (int32_t)n; }

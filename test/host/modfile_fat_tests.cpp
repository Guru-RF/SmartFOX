// A MOD played from the drive (2.0.0-rc.19) on the real FatFs and the real
// flash translation layer of the core (the sources the firmware is built
// from), with the flash swapped for memory: the firmware's own reader
// (src/modfile.cpp), sector cache (src/modcache.h), loader and player
// (src/mod.cpp) and the player library, with the repository's
// musiklinjen.mod written to that drive. Every call the drive layer gets
// is counted: which sectors FatFs asks for, and what reaches the flash.
//
//   modfile_fat_tests <data dir>
#include "SPIFTL.h"
#include "ff.h"
#include "diskio.h"
#include "audiodur.h"
#include "config.h"
#include "mod.h"
#include "modcache.h"
#include "modfile.h"
#include "pwm.h"
#include "rfgate.h"
#include <fstream>
#include <iostream>
#include <sstream>
#include <vector>
using namespace fatfs;
extern "C" {
long old_micromod_initialise(signed char *data, long sampling_rate);
long old_micromod_calculate_song_duration(void);
void old_micromod_set_gain(long value);
void old_micromod_get_audio(short *output_buffer, long count);
}

static int failures = 0, checks = 0;
#define CHECK(cond)                                                                  \
  do {                                                                               \
    checks++;                                                                        \
    if (!(cond)) {                                                                   \
      failures++;                                                                    \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  " << #cond << "\n"; \
    }                                                                                \
  } while (0)

// ---- the flash: 1.5 MB, as the fox's drive
struct MemFlash : FlashInterface {
  std::vector<uint8_t> d;
  long programs = 0, erases = 0, reads = 0, readBytes = 0;
  MemFlash() : d(0x180000, 0xFF) {}
  int size() override { return (int)d.size(); }
  int writeBufferSize() override { return 256; }
  const uint8_t *readEB(int eb) override { return d.data() + (size_t)eb * 4096; }
  bool eraseBlock(int eb) override {
    erases++;
    memset(d.data() + (size_t)eb * 4096, 0xFF, 4096);
    return true;
  }
  bool program(int eb, int off, const void *data, int n) override {
    programs++;
    for (int i = 0; i < n; i++)
      d[(size_t)eb * 4096 + off + i] &= ((const uint8_t *)data)[i];
    return true;
  }
  bool read(int eb, int off, void *data, int n) override {
    reads++;
    readBytes += n;
    memcpy(data, d.data() + (size_t)eb * 4096 + off, (size_t)n);
    return true;
  }
};
static MemFlash *flash;
static SPIFTL *ftl;
static FATFS fs;
// what FatFs asks of the drive
static long diskReads = 0, diskSectors = 0, fatSectors = 0, dataSectors = 0, diskWrites = 0, mostPerCall = 0;

namespace fatfs {
DSTATUS disk_status(BYTE) { return 0; }
DSTATUS disk_initialize(BYTE) { return 0; }
DRESULT disk_read(BYTE, BYTE *buff, LBA_t sect, UINT count) {
  diskReads++;
  diskSectors += count;
  if ((long)count > mostPerCall)
    mostPerCall = count;
  for (UINT i = 0; i < count; i++) {
    if (fs.fs_type && sect + i < fs.database)
      fatSectors++; // allocation table or directory
    else
      dataSectors++;
    ftl->read((int)(sect + i), buff + i * 512);
  }
  return RES_OK;
}
DRESULT disk_write(BYTE, const BYTE *buff, LBA_t sect, UINT count) {
  diskWrites++;
  for (UINT i = 0; i < count; i++)
    ftl->write((int)(sect + i), buff + i * 512);
  return RES_OK;
}
DRESULT disk_ioctl(BYTE, BYTE cmd, void *buff) {
  switch (cmd) {
  case CTRL_SYNC:
    ftl->persist();
    return RES_OK;
  case GET_SECTOR_COUNT:
    *(LBA_t *)buff = (LBA_t)ftl->lbaCount();
    return RES_OK;
  case GET_SECTOR_SIZE:
    *(WORD *)buff = 512;
    return RES_OK;
  case GET_BLOCK_SIZE:
    *(DWORD *)buff = 512;
    return RES_OK;
  case CTRL_TRIM: {
    LBA_t *lba = (LBA_t *)buff;
    for (LBA_t i = lba[0]; i < lba[1]; i++)
      ftl->trim((int)i);
    return RES_OK;
  }
  default:
    return RES_PARERR;
  }
}
DWORD get_fattime() { return ((DWORD)(2026 - 1980) << 25) | (1 << 21) | (1 << 16); }
} // namespace fatfs

static void resetCounts() { diskReads = diskSectors = fatSectors = dataSectors = diskWrites = mostPerCall = 0; }

static void freshDrive() {
  delete ftl;
  delete flash;
  flash = new MemFlash();
  ftl = new SPIFTL(flash);
  ftl->format();
  ftl->start();
  std::vector<BYTE> work(4096);
  MKFS_PARM opt = {FM_FAT | FM_SFD, 1, 1, 512, 128}; // as the core formats the fox's drive
  fs.fs_type = 0;
  CHECK(f_mkfs("", &opt, work.data(), 4096) == FR_OK);
  CHECK(f_mount(&fs, "", 1) == FR_OK);
}

static std::string slurp(const std::string &p) {
  std::ifstream f(p, std::ios::binary);
  std::stringstream s;
  s << f.rdbuf();
  return s.str();
}
static bool put(const char *path, const std::string &d) {
  FIL f;
  UINT bw = 0;
  bool ok = f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK && f_write(&f, d.data(), (UINT)d.size(), &bw) == FR_OK && bw == d.size();
  return f_close(&f) == FR_OK && ok;
}
// Two files written in turns, 'chunk' bytes each time: both end up in
// pieces of that size on the drive.
static bool putInPieces(const char *path, const std::string &d, size_t chunk) {
  FIL a, b;
  if (f_open(&a, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK || f_open(&b, "/filler.bin", FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
    return false;
  bool ok = true;
  std::string fill(chunk, 'f');
  for (size_t at = 0; ok && at < d.size(); at += chunk) {
    UINT bw = 0;
    size_t n = d.size() - at < chunk ? d.size() - at : chunk;
    ok = f_write(&a, d.data() + at, (UINT)n, &bw) == FR_OK && bw == n && f_sync(&a) == FR_OK && f_write(&b, fill.data(), (UINT)chunk, &bw) == FR_OK && f_sync(&b) == FR_OK;
  }
  return f_close(&a) == FR_OK && f_close(&b) == FR_OK && ok;
}

// ---- what src/mod.cpp needs around it
unsigned long shimMillis = 0;
ShimSerial Serial;
Config config;
PWMAudio pwm(15);
volatile bool audioBusy = false;
static std::vector<int16_t> out;
static AudioEnd lastEnd = PLAYED_NONE;
bool foxAbort() { return false; }
void foxAudioTick() {}
Print &audioLog() { return Serial; }
bool rfMayRadiate() { return false; }
void radioNoSignal() {}
void audioSinkSetup() {}
void audioSinkSetupDeep() {}
uint32_t audioSinkDepth() { return 2048; }
uint32_t audioSinkQueued() { return 1536; }
bool audioSinkGap() { return false; }
bool audioSinkWrite(int16_t v) {
  out.push_back(v);
  return true;
}
bool audioSinkDrain(uint32_t) { return true; }
void audioSetEnd(AudioEnd e) { lastEnd = e; }
void audioIdle() {}

static std::vector<int16_t> reference(const std::string &file, int gain) {
  std::vector<signed char> buf(file.begin(), file.end());
  std::vector<int16_t> v;
  if (old_micromod_initialise(buf.data(), 22050) < 0)
    return v;
  old_micromod_set_gain(gain);
  long total = old_micromod_calculate_song_duration();
  short st[256];
  for (long at = 0; at < total;) {
    long n = total - at > 128 ? 128 : total - at;
    memset(st, 0, sizeof(st));
    old_micromod_get_audio(st, n);
    for (long i = 0; i < n; i++) {
      int m = (int)st[i * 2] + (int)st[i * 2 + 1];
      v.push_back((int16_t)(m > 32767 ? 32767 : m < -32768 ? -32768 : m));
    }
    at += n;
  }
  return v;
}

static int readFn(void *ctx, uint32_t off, uint8_t *buf, uint32_t n) { return ((ModFile *)ctx)->read(off, buf, n); }
static long unmountAtBlock = -1, blocksMade = 0;

int main(int argc, char **argv) {
  if (argc < 2)
    return 2;
  const std::string mus = slurp(std::string(argv[1]) + "/musiklinjen.mod");
  CHECK(mus.size() == 184930);
  config.modVolume = 32;
  rp2040.freeHeap = 196952;
  const std::vector<int16_t> want = reference(mus, 32);
  CHECK(want.size() == 7361172);

  freshDrive();
  CHECK(put("/musiklinjen.mod", mus));
  CHECK(putInPieces("/pieces20.mod", mus, 9728));  // 19 sectors a piece: 20 pieces
  CHECK(putInPieces("/pieces181.mod", mus, 1024)); // 2 sectors a piece: 181 pieces
  std::cout << "     the drive: FAT" << (fs.fs_type == FS_FAT12 ? 12 : fs.fs_type == FS_FAT16 ? 16 : 32) << ", " << fs.csize * 512 << " bytes a cluster, " << fs.n_fatent - 2 << " clusters; the first data sector is "
            << fs.database << "\n";
  CHECK(fs.csize == 1);

  // ---- 1. the reader: the whole file, and any sector of it
  for (const char *path : {"/musiklinjen.mod", "/pieces20.mod", "/pieces181.mod"}) {
    ModFile f;
    resetCounts();
    CHECK(f.open(path, malloc, free));
    long openFat = fatSectors, openData = dataSectors;
    bool many = std::string(path) == "/pieces181.mod";
    CHECK(f.isOpen() && f.size() == mus.size() && f.fast() == !many);
    // from start to end, in the pieces the loader reads
    std::string got(mus.size(), '\0');
    bool ok = true;
    for (uint32_t at = 0; ok && at < got.size(); at += 4096)
      ok = f.read(at, (uint8_t *)&got[at], got.size() - at < 4096 ? (uint32_t)(got.size() - at) : 4096) > 0;
    CHECK(ok && got == mus);
    CHECK(f.read((uint32_t)mus.size(), (uint8_t *)&got[0], 512) == 0); // at the end: nothing, no error
    // any sector, in an order with long ways back and forth
    resetCounts();
    uint8_t page[512];
    uint32_t seed = 7, pages = (uint32_t)(mus.size() + 511) / 512;
    bool same = true;
    const int N = 5000;
    long lastAgain = 0; // the file's last sector (98 bytes) asked for while FatFs still holds it in the file's own buffer
    for (int i = 0; i < N; i++) {
      seed = seed * 1664525u + 1013904223u;
      uint32_t p = (i % 3 == 0) ? pages - 1 - (seed >> 8) % 8 : (i % 3 == 1) ? (seed >> 8) % 8 : (seed >> 8) % pages;
      uint32_t len = p == pages - 1 ? (uint32_t)mus.size() - p * 512 : 512;
      same = same && f.read(p * 512, page, len) == (int)len && memcmp(page, mus.data() + p * 512, len) == 0;
      if (p == pages - 1)
        lastAgain++;
    }
    CHECK(same);
    std::cout << "     " << path << (many ? " (181 pieces: more than the map holds)" : std::string(path) == "/pieces20.mod" ? " (20 pieces)" : " (one piece)") << ": opened with " << openFat
              << " sector(s) of the allocation table and directory and " << openData << " of data read; then " << N << " sectors asked for in any order: " << dataSectors
              << " data sectors read, " << fatSectors << " of the allocation table, " << diskReads << " calls, at most " << mostPerCall << " sector a call\n";
    if (!many) {
      // one sector asked for is at most one sector read (the file's last, shorter sector is kept by
      // FatFs in the file's own buffer), one sector a call, and the allocation table is never touched
      CHECK(dataSectors <= N && dataSectors >= N - lastAgain && fatSectors == 0 && diskReads == dataSectors && mostPerCall == 1);
    } else {
      CHECK(fatSectors > 0); // without the map every way back is a walk through the table
    }
    CHECK(diskWrites == 0);
    f.close();
  }

  // ---- 2. the cache over that reader
  {
    ModFile f;
    CHECK(f.open("/pieces20.mod", malloc, free));
    std::vector<uint8_t> mem(16 * 512);
    ModCache c;
    c.begin(mem.data(), 16, f.size(), readFn, &f, 0, 0);
    resetCounts();
    long flashReads0 = flash->reads, flashBytes0 = flash->readBytes;
    uint32_t seed = 99;
    bool same = true;
    for (int i = 0; i < 20000; i++) {
      seed = seed * 1664525u + 1013904223u;
      uint32_t off = (i % 2 ? (seed >> 4) % (uint32_t)mus.size() : 100000 + (seed >> 4) % 6000), start = 0, len = 0;
      const uint8_t *p = c.get(off, start, len);
      same = same && p && start <= off && off < start + len && p[off - start] == (uint8_t)mus[off];
    }
    CHECK(same && c.fault == ModCache::OK);
    CHECK(dataSectors <= (long)c.misses && (long)c.misses - dataSectors < 20 && fatSectors == 0 && diskWrites == 0);
    CHECK(flash->reads - flashReads0 == dataSectors && flash->readBytes - flashBytes0 == dataSectors * 512);
    std::cout << "     the cache (16 sectors) over it, 20,000 askings: " << c.misses << " not in the cache, " << dataSectors << " sectors read from the drive = " << flash->reads - flashReads0
              << " copies of 512 bytes out of the flash (" << flash->readBytes - flashBytes0 << " bytes); " << c.hits << " answered from the cache\n";
    // beyond the file, and after the drive was taken away
    uint32_t s = 0, l = 0;
    ModCache d;
    d.begin(mem.data(), 16, f.size(), readFn, &f, 0, 0);
    CHECK(d.get(f.size(), s, l) == nullptr && d.fault == ModCache::READ);
    d.begin(mem.data(), 16, f.size(), readFn, &f, 0, 0);
    CHECK(d.get(184929, s, l) != nullptr && s == 184832 && l == 98); // the last sector of the file: its 98 bytes
    f_mount(nullptr, "", 0);
    CHECK(f_mount(&fs, "", 1) == FR_OK); // (the file object is of the drive as it was mounted before)
    d.begin(mem.data(), 16, f.size(), readFn, &f, 0, 0);
    CHECK(d.get(5000, s, l) == nullptr && d.fault == ModCache::READ);
    f.close();
  }

  // ---- 3. the player on it: musiklinjen.mod from the drive, against the unchanged decoder
  modTestBlockHook = [] {
    blocksMade++;
    if (unmountAtBlock >= 0 && blocksMade == unmountAtBlock)
      f_mount(nullptr, "", 0); // the drive is taken from the fox
  };
  struct { const char *path; int force; const char *what; } runs[] = {{"/musiklinjen.mod", 0, "as the firmware plans it"},
                                                                     {"/musiklinjen.mod", 1, "every sample on the drive"},
                                                                     {"/pieces20.mod", 1, "in 20 pieces on the drive, every sample on the drive"}};
  for (auto &r : runs) {
    modTestForce = r.force;
    out.clear();
    resetCounts();
    long programs0 = flash->programs, erases0 = flash->erases, flashReads0 = flash->reads;
    blocksMade = 0;
    playMOD(r.path);
    const ModPlayStats s = modLastStats();
    CHECK(lastEnd == PLAYED_EOF && out == want && s.fromDrive);
    CHECK(flash->programs == programs0 && flash->erases == erases0 && diskWrites == 0); // nothing is written while it plays, nothing when it is closed
    // sectors read while it played: the cache's misses, one sector each (loading reads the rest)
    std::cout << "     " << r.what << ": the unchanged decoder's " << out.size() << " samples; " << s.reads << " sectors read while it played (most in a block " << s.worstBlock << "); in all " << dataSectors
              << " data sectors and " << fatSectors << " of the allocation table and directory in " << diskReads << " calls; flash: " << flash->reads - flashReads0 << " copies, 0 programmed, 0 erased\n";
    CHECK(fatSectors <= 8); // the directory and the table when it is opened and mapped; none after
  }
  // the table is not read once the file is open: counted from the first block of sound on
  {
    modTestForce = 1;
    out.clear();
    blocksMade = 0;
    static long fatAtFirstBlock = -1;
    fatAtFirstBlock = -1;
    modTestBlockHook = [] {
      if (blocksMade++ == 0)
        fatAtFirstBlock = fatSectors;
    };
    resetCounts();
    playMOD("/pieces20.mod");
    CHECK(lastEnd == PLAYED_EOF && fatAtFirstBlock >= 0 && fatSectors == fatAtFirstBlock);
    std::cout << "     sectors of the allocation table read from the first block of sound to the last: " << fatSectors - fatAtFirstBlock << "\n";
  }
  // in more pieces than the map holds: not from the drive
  {
    modTestForce = 1;
    out.clear();
    playMOD("/pieces181.mod");
    CHECK(lastEnd == PLAYED_BAD && out.empty());
    modTestForce = 0;
    rp2040.freeHeap = 242416; // where it fits in memory it is loaded, pieces or not
    playMOD("/pieces181.mod");
    CHECK(lastEnd == PLAYED_EOF && out == want && !modLastStats().fromDrive);
    rp2040.freeHeap = 196952;
    std::cout << "     in 181 pieces: not played from the drive; loaded into memory where it fits, the same samples\n";
  }
  // the drive is taken away while it plays (handed to the computer): a fault at the next sector, nothing made up
  {
    modTestForce = 1;
    out.clear();
    blocksMade = 0;
    unmountAtBlock = 2000;
    modTestBlockHook = [] {
      blocksMade++;
      if (blocksMade == unmountAtBlock)
        f_mount(nullptr, "", 0);
    };
    playMOD("/musiklinjen.mod");
    CHECK(lastEnd == PLAYED_BAD && modLastStats().fault == ModCache::READ && out.size() % 128 == 0 && out.size() >= 2000 * 128 && out.size() < want.size() &&
          std::equal(out.begin(), out.end(), want.begin()));
    std::cout << "     the drive taken away after 2,000 blocks: ends as a fault after " << out.size() / 128 << " blocks, every sample until then the song's\n";
    CHECK(f_mount(&fs, "", 1) == FR_OK);
    modTestForce = 0;
  }

  std::cout << "     the reader's block of memory here: " << ModFile::heapBytes() << " bytes (pointers of 8 bytes); on the fox: FIL 4,140 + flag + map 520 = 4,664\n";
  std::cout << "MOD from the drive on the real FatFs and flash translation layer: " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

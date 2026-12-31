// Config recovery and demo audio files on the real FatFs and the real
// flash translation layer of the core (the same sources the firmware is
// built from), with the flash swapped for memory.
//
// On the fox the demo files are const tables in the program flash. The
// flash programming routine cannot read the program flash while it
// programs. This flash model knows which host buffers stand for such
// tables and counts every programming call that is handed one.
#include "demo_audio.h"
#include "ramcopy.h"
#include "SPIFTL.h"
#include "ff.h"
#include "diskio.h"
#include "storage.cpp" // exercise the firmware's restore and start-up recovery
#include "storagefree.cpp" // and its hand-back of free sectors at start-up
#include <algorithm>
#include <functional>
#include <iostream>
#include <map>
#include <vector>
using namespace fatfs;

static int failures = 0, checks = 0;
#define CHECK(cond)                                                                  \
  do {                                                                               \
    checks++;                                                                        \
    if (!(cond)) {                                                                   \
      failures++;                                                                    \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  " << #cond << "\n"; \
    }                                                                                \
  } while (0)

struct PowerCut {};
struct MemFlash : FlashInterface {
  int cutAfter = -1;
  void step() {
    if (cutAfter > 0 && --cutAfter == 0)
      throw PowerCut{};
  }
  std::vector<uint8_t> d;
  int programs = 0, fromProgramFlash = 0;
  static inline long erases = 0;
  std::function<void(int eb)> beforeErase, blockFull; // (the part "flash")
  MemFlash() : d(0x180000, 0xFF) {}
  static bool inProgramFlash(const void *p, int n) {
    const uint8_t *a = (const uint8_t *)p;
    for (size_t i = 0; i < DEMO_FILE_COUNT; i++)
      if (a < DEMO_FILES[i].data + DEMO_FILES[i].size && a + n > DEMO_FILES[i].data)
        return true;
    return false;
  }
  int size() override { return (int)d.size(); }
  int writeBufferSize() override { return 256; }
  static bool outside(int eb) { return eb < 0 || eb >= 384; } // the driver on the fox refuses it
  const uint8_t *readEB(int eb) override {
    static const std::vector<uint8_t> elsewhere(4096, 0xA5);
    return outside(eb) ? elsewhere.data() : d.data() + (size_t)eb * 4096;
  }
  bool eraseBlock(int eb) override {
    if (outside(eb))
      return false;
    if (++erases > 1000000) { // several times what all of these tests need
      std::cerr << "FAIL a write that does not end\n";
      exit(1);
    }
    if (beforeErase)
      beforeErase(eb);
    memset(d.data() + (size_t)eb * 4096, 0xFF, 4096);
    step();
    return true;
  }
  bool program(int eb, int off, const void *data, int n) override {
    if (outside(eb))
      return false;
    programs++;
    if (inProgramFlash(data, n))
      fromProgramFlash++;
    for (int i = 0; i < n; i++)
      d[(size_t)eb * 4096 + off + i] &= ((const uint8_t *)data)[i];
    if (blockFull && off + n == 4096)
      blockFull(eb);
    step();
    return true;
  }
  bool read(int eb, int off, void *data, int n) override {
    if (outside(eb))
      return false;
    memcpy(data, d.data() + (size_t)eb * 4096 + off, (size_t)n);
    return true;
  }
};

ShimSerial Serial;
unsigned long shimMillis = 0;
static MemFlash *flash;
static SPIFTL *ftl;
static bool overUsb = false; // the computer writes: it does not say which sectors a deleted file leaves free
static bool syncing = false;
static std::function<void()> sectorWritten; // (mapAfterEverySector)
volatile bool audioBusy = false;

// The core's glue (FatFS.cpp), with the flash translation layer in use.
namespace fatfs {
DSTATUS disk_status(BYTE) { return 0; }
DSTATUS disk_initialize(BYTE) { return 0; }
DRESULT disk_read(BYTE, BYTE *buff, LBA_t sect, UINT count) {
  for (UINT i = 0; i < count; i++)
    ftl->read((int)(sect + i), buff + i * 512);
  return RES_OK;
}
DRESULT disk_write(BYTE, const BYTE *buff, LBA_t sect, UINT count) {
  for (UINT i = 0; i < count; i++) {
    ftl->write((int)(sect + i), buff + i * 512);
    if (sectorWritten)
      sectorWritten();
  }
  return RES_OK;
}
DRESULT disk_ioctl(BYTE, BYTE cmd, void *buff) {
  switch (cmd) {
  case CTRL_SYNC:
    syncing = true;
    ftl->persist();
    syncing = false;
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
    for (LBA_t i = lba[0]; i < lba[1] && !overUsb; i++)
      ftl->trim((int)i);
    return RES_OK;
  }
  default:
    return RES_PARERR;
  }
}
DWORD get_fattime() { return ((DWORD)(2026 - 1980) << 25) | (1 << 21) | (1 << 16); }
} // namespace fatfs

static FATFS fs;

static void freshDrive() {
  delete ftl;
  delete flash;
  flash = new MemFlash();
  ftl = new SPIFTL(flash);
  ftl->format();
  ftl->start();
  std::vector<BYTE> work(4096);
  MKFS_PARM opt = {FM_FAT | FM_SFD, 1, 1, 512, 128};
  CHECK(f_mkfs("", &opt, work.data(), 4096) == FR_OK);
  CHECK(f_mount(&fs, "", 1) == FR_OK);
  flash->programs = flash->fromProgramFlash = 0;
}

static std::vector<uint8_t> content(const char *path) {
  std::vector<uint8_t> out;
  File f(path, false);
  if (!f)
    return out;
  uint8_t b[300];
  int n;
  while ((n = f.read(b, sizeof b)) > 0)
    out.insert(out.end(), b, b + n);
  f.close();
  return out;
}

// storagePutIfAbsent() of storage.cpp, the drive calls spelled for FatFs.
// throughRam false: as 2.0.0-rc.12 and earlier did it.
static bool putIfAbsent(const char *name, const uint8_t *data, size_t n, bool &written, bool throughRam) {
  written = false;
  std::string path = std::string("/") + name;
  FILINFO fi;
  if (f_stat(path.c_str(), &fi) == FR_OK)
    return true;
  f_unlink("/small.tmp");
  File f("/small.tmp", true);
  bool ok = false;
  if (f) {
    ok = throughRam ? writeThroughRam(f, data, n) : f.write(data, n) == n;
    f.close();
  }
  if (ok) {
    File c("/small.tmp", false);
    ok = c && c.size() == n && (!throughRam || holdsExactly(c, data, n));
    c.close();
  }
  if (!ok || f_rename("/small.tmp", path.c_str()) != FR_OK) {
    f_unlink("/small.tmp");
    return false;
  }
  written = true;
  return true;
}

// Stands for configTextTxOff() of config.cpp.
static String silenced(const String &text) {
  String t = text;
  t.replace("txEnable: true", "txEnable: false");
  return t;
}

// Drop all volatile state, including any unpersisted translation table.
static void restart() {
  f_mount(nullptr, "", 0);
  delete ftl;
  ftl = new SPIFTL(flash);
  CHECK(ftl->start());
  CHECK(f_mount(&fs, "", 1) == FR_OK);
}

// A start of the fox: the drive is mounted, and src/storage.cpp does with it what it does then.
static void foxStarts() {
  restart();
  bootResult = SB_MOUNTED;
  CHECK(finishBoot());
}

static void cutRestore() {
  freshDrive();
  owner = STORAGE_FOX;
  const String trigger = "firmwareupdate";
  String settings = "idCallsign: ON1GOOD\n";
  for (int i = 0; i < 80; i++)
    settings += "# settings across sectors\n";
  settings += "payload: |\n  cwmsg1\n";
  CHECK(writeAll(CONFIG_PATH, trigger));
  CHECK(writeAll(CONFIG_BAK, settings));
  ftl->persist();
  const auto initial = flash->d;
  int cuts = 0, missing = 0, damaged = 0, repaired = 0;
  String err;
  for (;;) {
    flash->d = initial;
    restart();
    // Interrupt after each program or erase, up to the first complete run.
    flash->cutAfter = cuts + 1;
    bool complete = false;
    try {
      ConfigRestore result = storageRestoreBackup(err, silenced);
      CHECK(result == ConfigRestore::Restored);
      complete = true;
    } catch (const PowerCut &) {
      cuts++;
    }
    flash->cutAfter = -1;
    restart();
    bool between = !FatFS.exists(CONFIG_PATH);
    recover();
    String txt, bak;
    if (!storageReadConfig(txt))
      missing++;
    else if (between && txt == settings)
      repaired++;
    if (!readAll(CONFIG_BAK, bak, 16384) || bak != settings)
      damaged++;
    CHECK(!FatFS.exists(CONFIG_NEW));
    // Before the swap the next start sees the trigger and retries it.
    if (!complete && txt == trigger) {
      CHECK(storageRestoreBackup(err, silenced) == ConfigRestore::Restored);
      CHECK(storageReadConfig(txt));
    }
    CHECK(txt == settings);
    CHECK(readAll(CONFIG_BAK, bak, 16384) && bak == settings);
    if (complete)
      break;
  }
  std::cout << "Config restore: " << cuts << " power cuts, " << repaired << " repaired, " << missing << " missing config.txt, " << damaged << " damaged backups\n";
  CHECK(cuts > 0 && repaired > 0 && missing == 0 && damaged == 0);
}

static bool holds(const char *path, const String &text) {
  String is;
  return readAll(path, is, 32768) && is == text;
}
static std::string sized(const char *head, size_t bytes) {
  std::string text = head;
  while (text.size() < bytes)
    text += "# settings across sectors\n";
  return text.substr(0, bytes - 1) + "\n";
}

static DWORD left() {
  DWORD n = 0;
  FATFS *p;
  CHECK(f_getfree("", &n, &p) == FR_OK);
  return n;
}
static void fill(const char *name, DWORD leave) {
  File f(name, true);
  const std::vector<uint8_t> block(512, 0x55);
  for (DWORD n = left(); n > leave; n--)
    f.write(block.data(), 512);
  f.close();
}

// The update trigger on a drive that was filled over USB, as full as it gets. The
// settings do not fit beside config.bak: every start says so, and nothing is lost by
// it. One cluster more, and they do.
static void fullDrive() {
  const String settings = sized("idCallsign: ON1GOOD\n", 1867).c_str(), trigger = "firmwareupdate", def = "txEnable: false\n";
  for (DWORD more : {0, 1}) {
    freshDrive();
    owner = STORAGE_FOX;
    CHECK(writeAll(CONFIG_PATH, settings) && writeAll(CONFIG_BAK, settings));
    fill("/song.wav", more);
    CHECK(left() == more && writeAll(CONFIG_PATH, trigger));
    int failed = 0;
    for (int start = 1; start <= 4; start++) {
      ftl->persist();
      restart();
      recover();
      String err;
      if (!holds(CONFIG_PATH, trigger))
        break;
      if (storageRestoreBackup(err, silenced) == ConfigRestore::Failed) {
        failed++;
        CHECK(err == "could not write config.new (is the drive full?)" && holds(CONFIG_PATH, trigger));
      }
      CHECK(holds(CONFIG_BAK, settings) && !FatFS.exists(CONFIG_NEW));
    }
    std::cout << "Config restore on a full drive" << (more ? ", one cluster more" : "") << ": failed on " << failed << " of 4 starts\n";
    CHECK(failed == (more ? 0 : 4) && holds(CONFIG_PATH, more ? settings : trigger));
    if (more)
      continue;
    // A reset there: no room for the default either, but config.bak is out of the way,
    // which takes none. With room again the next start writes the default.
    String err;
    CHECK(writeAll(CONFIG_PATH, ""));
    fill("/rest.wav", 0);
    CHECK(!storageWriteDefault(def, err) && holds(CONFIG_OLD, settings) && !FatFS.exists(CONFIG_BAK) && !FatFS.exists(CONFIG_NEW));
    CHECK(FatFS.remove("/rest.wav") && storageWriteDefault(def, err) && holds(CONFIG_PATH, def) && holds(CONFIG_OLD, settings));
  }
}

// The root directory takes 512 names. Without a free one config.bak cannot be renamed:
// it stays what it is, whatever is written.
static void fullDirectory() {
  const String settings = "idCallsign: ON1GOOD\n", next = "idCallsign: ON2NEXT\n", trigger = "firmwareupdate", def = "txEnable: false\n";
  String err;
  for (bool over : {false, true}) {
    freshDrive();
    owner = STORAGE_FOX;
    CHECK(writeAll(CONFIG_PATH, over ? trigger : String("")) && writeAll(CONFIG_BAK, settings));
    int names = 2;
    for (;; names++) {
      File f(("/f" + std::to_string(names)).c_str(), true);
      if (!f)
        break;
      f.close();
    }
    CHECK(names == 512);
    if (over) { // one for config.new, and a configuration saved over the trigger
      CHECK(!storageSaveConfig(next, def, err) && holds(CONFIG_PATH, trigger) && holds(CONFIG_BAK, settings));
      CHECK(FatFS.remove("/f2") && storageSaveConfig(next, def, err) && holds(CONFIG_PATH, next) && holds(CONFIG_BAK, next) && holds(CONFIG_OLD, settings));
    } else { // no default; it takes a name for config.new and one to swap it in
      CHECK(!storageWriteDefault(def, err) && holds(CONFIG_PATH, "") && holds(CONFIG_BAK, settings));
      CHECK(FatFS.remove("/f2") && FatFS.remove("/f3") && storageWriteDefault(def, err) && holds(CONFIG_PATH, def) && holds(CONFIG_OLD, settings) && !FatFS.exists(CONFIG_BAK));
    }
    CHECK(!FatFS.exists(CONFIG_NEW));
  }
}

// What a file with the read-only attribute allows, and what the fox makes of it.
static void readOnlyFiles() {
  freshDrive();
  owner = STORAGE_FOX;
  String err;
  const String settings = "idCallsign: ON1GOOD\n", trigger = "firmwareupdate", def = "txEnable: false\n";
  CHECK(writeAll("/firmwareupdate.txt", "") && f_chmod("/firmwareupdate.txt", AM_RDO, AM_RDO) == FR_OK);
  CHECK(!FatFS.remove("/firmwareupdate.txt") && FatFS.exists("/firmwareupdate.txt"));
  // a trigger that cannot make way for the settings
  CHECK(writeAll(CONFIG_PATH, trigger) && writeAll(CONFIG_BAK, settings) && f_chmod(CONFIG_PATH, AM_RDO, AM_RDO) == FR_OK);
  CHECK(storageRestoreBackup(err, silenced) == ConfigRestore::Failed && err == "could not remove config.txt");
  CHECK(holds(CONFIG_PATH, trigger) && holds(CONFIG_BAK, settings) && !FatFS.exists(CONFIG_NEW));
  // a config.bak that cannot be deleted, with the same settings in config.old already
  CHECK(writeAll(CONFIG_OLD, settings) && f_chmod(CONFIG_BAK, AM_RDO, AM_RDO) == FR_OK);
  storageSetBackupAside(def);
  CHECK(!FatFS.exists(CONFIG_BAK) && holds(CONFIG_OLD, settings) && holds("/config-1.old", settings));
  CHECK(storageRestoreBackup(err, silenced) == ConfigRestore::NoBackup);
  // A save over a trigger, or over settings, that cannot be deleted. What was there does
  // not stay in config.bak: it would stop every later backup and every later save, and
  // the update trigger would bring it back.
  for (const String &was : {trigger, settings}) {
    freshDrive();
    owner = STORAGE_FOX;
    CHECK(writeAll(CONFIG_PATH, was) && writeAll(CONFIG_BAK, settings) && f_chmod(CONFIG_PATH, AM_RDO, AM_RDO) == FR_OK);
    for (int i = 1; i <= 3; i++) {
      const String text = "idCallsign: ON" + String(i) + "NEW\n";
      err = "";
      CHECK(storageSaveConfig(text, def, err) && err.length() == 0 && holds(CONFIG_PATH, text) && holds(CONFIG_BAK, text));
    }
    CHECK(holds(CONFIG_OLD, was) && FatFS.exists("/config-1.old") == (was == trigger));
    CHECK(was != trigger || holds("/config-1.old", settings));
  }
  // A read-only config.bak, from an older firmware or put there by hand.
  freshDrive();
  owner = STORAGE_FOX;
  CHECK(writeAll(CONFIG_PATH, def) && writeAll(CONFIG_BAK, settings) && f_chmod(CONFIG_BAK, AM_RDO, AM_RDO) == FR_OK);
  storageBackupConfig(trigger + "?", def); // (a start with another config.txt)
  CHECK(holds(CONFIG_BAK, trigger + "?") && holds(CONFIG_OLD, settings));
  CHECK(f_chmod(CONFIG_BAK, AM_RDO, AM_RDO) == FR_OK && storageSaveConfig(settings, def, err) && holds(CONFIG_PATH, settings) && holds(CONFIG_BAK, settings));
}

// The power fails during 'work', after this many programs and erases. True if it was
// done before that. Then the drive is as the next start finds it.
static bool cutAfter(int steps, const std::function<void()> &work) {
  restart();
  flash->cutAfter = steps;
  bool complete = false;
  try {
    work();
    complete = true;
  } catch (const PowerCut &) {
  }
  flash->cutAfter = -1;
  overUsb = upActive = false;
  restart();
  return complete;
}

// The same after every program or erase in turn ('every': after one in so many), up to the
// first run that gets to its end. 'look' has the drive as the next start finds it.
static int cutEverywhere(const std::function<void()> &work, const std::function<void()> &look, int every = 1) {
  ftl->persist();
  const auto initial = flash->d;
  for (int cuts = 0;; cuts++) {
    flash->d = initial;
    const bool complete = cutAfter(cuts * every + 1, work);
    look();
    if (complete)
      return cuts;
  }
}

// config.txt was deleted, or a configuration is saved over an update trigger that could
// not be cleared. The settings are in config.bak only, and become config.old. Wherever
// the power fails they are in one of the two, and never in config.bak beside the
// default: the next trigger would bring them back.
static void cutReset() {
  const String settings = sized("idCallsign: ON1GOOD\n", 1867).c_str(), mine = sized("# put aside by hand\n", 900).c_str(), trigger = "firmwareupdate";
  const String def = sized("txEnable: false\n", 1905).c_str(), next = sized("idCallsign: ON2NEXT\n", 1867).c_str();
  for (bool over : {false, true})
    for (bool old : {false, true}) {
      freshDrive();
      owner = STORAGE_FOX;
      CHECK(writeAll(CONFIG_BAK, settings) && (!old || writeAll(CONFIG_OLD, mine)) && (!over || writeAll(CONFIG_PATH, trigger)));
      String err;
      int lost = 0, beside = 0, finished = 0, retried = 0;
      const auto safe = [&] { return (holds(CONFIG_BAK, settings) || holds(CONFIG_OLD, settings)) && (!old || holds(CONFIG_OLD, mine) || holds("/config-1.old", mine)); };
      const auto work = [&] { CHECK(over ? storageSaveConfig(next, def, err) : storageWriteDefault(def, err)); };
      const auto nextStart = [&] {
        lost += !safe();
        recover();
        beside += holds(CONFIG_PATH, def) && FatFS.exists(CONFIG_BAK);
        String txt; // from here as main.cpp has it
        CHECK(!FatFS.exists(CONFIG_PATH) || storageReadConfig(txt));
        if (txt == trigger && storageRestoreBackup(err, silenced) == ConfigRestore::NoBackup)
          CHECK(FatFS.remove(CONFIG_PATH)); // and the default at the start after the update
        if (!FatFS.exists(CONFIG_PATH) || txt.length() == 0)
          CHECK(storageWriteDefault(def, err));
        lost += !safe();
        finished += holds(CONFIG_PATH, over ? next : def) && holds(CONFIG_OLD, settings) && (!old || holds("/config-1.old", mine));
        retried += holds(CONFIG_PATH, settings) && holds(CONFIG_BAK, settings);
        CHECK(!FatFS.exists(CONFIG_NEW));
      };
      const int cuts = cutEverywhere(work, nextStart);
      std::cout << (over ? "A save over the update trigger" : "Config reset") << (old ? ", with a config.old" : "") << ": " << cuts << " power cuts, " << finished << " times as asked, " << retried
                << " settings restored, " << lost << " lost, " << beside << " default beside config.bak\n";
      CHECK(cuts > 20 && lost == 0 && beside == 0);
      CHECK(over ? finished > 0 && retried > 0 : finished == cuts + 1);
    }
}

// A save on a drive with little room. When the new text fits once, it also fits as the
// copy for the update trigger, because the two old ones make way. A text that is much
// larger than those does not: then there is no config.bak, and not half of one.
static void tightSave() {
  const String was = sized("idCallsign: ON1GOOD\ntxEnable: true\n", 1867).c_str(), def = "txEnable: false\n";
  for (size_t bytes : {1868, 6000}) {
    const String text = sized("idCallsign: ON1GOOD\ntxEnable: false\n", bytes).c_str();
    const DWORD need = (DWORD)(bytes + 511) / 512, old = 2 * 4;
    int refused = 0, alone = 0, both = 0;
    for (DWORD room = need - 1; room <= need + 5; room++) {
      freshDrive();
      owner = STORAGE_FOX;
      CHECK(writeAll(CONFIG_PATH, was) && writeAll(CONFIG_BAK, was));
      fill("/song.wav", room);
      String err;
      const bool saved = room >= need, copied = saved && room + old >= 2 * need;
      CHECK(left() == room && storageSaveConfig(text, def, err) == saved && holds(CONFIG_PATH, saved ? text : was));
      CHECK(!FatFS.exists(CONFIG_NEW) && (saved && !copied ? !FatFS.exists(CONFIG_BAK) : holds(CONFIG_BAK, saved ? text : was)));
      (!saved ? refused : copied ? both : alone)++;
    }
    CHECK(refused == 1 && both > 0 && (alone > 0) == (bytes == 6000));
  }
}

// A config.txt that the fox refuses, with transmitting off. config.bak keeps the last
// settings that worked, to the byte, and a mark says that the update trigger is to bring
// them back with transmitting off. The mark takes no room: it is there on a drive without
// a free cluster, in a directory without a free name, and on a read-only file.
static bool marked() {
  FILINFO is;
  return f_stat(CONFIG_BAK, &is) == FR_OK && !(is.fattrib & AM_ARC);
}
// Every cluster taken, and not one of them written.
static void take(const char *name) {
  FIL f;
  CHECK(f_open(&f, name, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK);
  CHECK(f_lseek(&f, (FSIZE_t)left() * 512) == FR_OK && f_close(&f) == FR_OK && left() == 0);
}
static void refusedBackup() {
  const String settings = sized("idCallsign: ON1GOOD\ntxEnable: true\n", 1867).c_str(), quiet = silenced(settings), trigger = "firmwareupdate", def = "txEnable: false\n";
  const String refused = sized("fmFreq: 433.500\ntxEnable: false\n", 1867).c_str(), next = "idCallsign: ON2NEXT\ntxEnable: true\n";
  String err;
  const auto fresh = [&](const String &txt) {
    freshDrive();
    owner = STORAGE_FOX;
    CHECK(writeAll(CONFIG_PATH, txt) && writeAll(CONFIG_BAK, settings) && !marked());
  };
  for (const char *drive : {"with room", "full", "without a free name", "with a read-only config.bak"}) {
    const std::string is = drive;
    fresh(refused);
    if (is == "full")
      take("/song.wav");
    int names = 0;
    if (is == "without a free name")
      while (File(("/f" + std::to_string(names)).c_str(), true))
        names++;
    if (is == "with a read-only config.bak")
      CHECK(f_chmod(CONFIG_BAK, AM_RDO, AM_RDO) == FR_OK);
    const DWORD room = left();
    storageBackupTxOff(true);
    CHECK(marked() && holds(CONFIG_BAK, settings) && holds(CONFIG_PATH, refused) && left() == room);
    const int programs = flash->programs; // the same file at every start: nothing is written
    storageBackupTxOff(true);
    CHECK(marked() && flash->programs == programs);
    ftl->persist();
    restart();
    recover();
    CHECK(marked() && holds(CONFIG_BAK, settings));
    // The trigger, and room for the settings: they come back with transmitting off.
    CHECK(writeAll(CONFIG_PATH, trigger));
    if (is == "full" || is == "without a free name") {
      CHECK(storageRestoreBackup(err, silenced) == ConfigRestore::Failed && holds(CONFIG_PATH, trigger) && marked());
      CHECK(FatFS.remove(is == "full" ? "/song.wav" : "/f1"));
    }
    CHECK(storageRestoreBackup(err, silenced) == ConfigRestore::Restored && holds(CONFIG_PATH, quiet) && holds(CONFIG_BAK, settings) && !FatFS.exists(CONFIG_NEW));
    // The next start has them as config.txt. config.bak follows, and is a new file.
    storageBackupConfig(quiet, def);
    CHECK(!marked() && holds(CONFIG_BAK, quiet));
  }
  // The mark goes when a refused file has transmitting on, and when config.bak follows
  // config.txt again, with other settings or with the same. No config.bak, no mark.
  for (int how = 0; how < 3; how++) {
    fresh(refused);
    storageBackupTxOff(true);
    CHECK(marked());
    const String now = how == 2 ? next : settings;
    if (how == 0)
      storageBackupTxOff(false);
    else
      storageBackupConfig(now, def);
    CHECK(!marked() && writeAll(CONFIG_PATH, trigger) && storageRestoreBackup(err, silenced) == ConfigRestore::Restored && holds(CONFIG_PATH, now));
  }
  CHECK(FatFS.remove(CONFIG_BAK));
  storageBackupTxOff(true);
  CHECK(!marked() && !FatFS.exists(CONFIG_BAK));
  // "txenable off", saved in a config.txt that stays refused, read-only or not. It does not
  // become config.bak, also when that has no settings, or is not there.
  for (bool readOnly : {false, true}) {
    fresh(refused + "# before\n");
    if (readOnly)
      CHECK(f_chmod(CONFIG_PATH, AM_RDO, AM_RDO) == FR_OK);
    CHECK(storageSaveRefused(refused, def, err) && holds(CONFIG_PATH, refused) && holds(CONFIG_BAK, settings) && marked());
    CHECK(!FatFS.exists(CONFIG_NEW) && !FatFS.exists(CONFIG_OLD));
  }
  for (const char *none : {"", "firmwareupdate", "-"}) {
    fresh(refused + "# before\n");
    CHECK(*none == '-' ? FatFS.remove(CONFIG_BAK) : writeAll(CONFIG_BAK, none));
    CHECK(storageSaveRefused(refused, def, err) && holds(CONFIG_PATH, refused) && (*none == '-' ? !FatFS.exists(CONFIG_BAK) : holds(CONFIG_BAK, none)));
    CHECK(storageRestoreBackup(err, silenced) == ConfigRestore::NoBackup);
  }
  // Over the update trigger the settings are in config.bak only: they become config.old, as
  // with any other save.
  fresh(trigger);
  CHECK(storageSaveRefused(refused, def, err) && holds(CONFIG_PATH, refused) && holds(CONFIG_BAK, refused) && holds(CONFIG_OLD, settings));
  // With the drive at the computer the fox changes nothing, no attribute either.
  fresh(refused);
  CHECK(f_chmod(CONFIG_PATH, AM_RDO, AM_RDO) == FR_OK);
  owner = STORAGE_COMPUTER;
  err = "";
  const int programs = flash->programs;
  CHECK(!storageSaveRefused(next, def, err) && err == "the computer holds the SMARTFOX drive" && holds(CONFIG_PATH, refused));
  storageBackupTxOff(true);
  CHECK(!marked() && flash->programs == programs);
}

// The power cut at any moment of that: of the mark, of the save by "txenable off", and of
// the update. The last settings that worked are there after every one of them, and never
// come back with transmitting on.
static void cutRefused() {
  const String settings = sized("idCallsign: ON1GOOD\ntxEnable: true\n", 1867).c_str(), quiet = silenced(settings), trigger = "firmwareupdate";
  const String before = sized("fmFreq: 433.500\ntxEnable: true\n", 1867).c_str(), refused = sized("fmFreq: 433.500\ntxEnable: false\n", 1868).c_str();
  static const char *const WORK[] = {"The mark on config.bak", "txenable off on a refused config.txt", "The update after it"};
  for (int work = 0; work < 3; work++) {
    freshDrive();
    owner = STORAGE_FOX;
    CHECK(writeAll(CONFIG_PATH, work == 0 ? refused : work == 1 ? before : trigger) && writeAll(CONFIG_BAK, settings));
    if (work == 2)
      storageBackupTxOff(true);
    String err;
    int early = 0, late = 0, damaged = 0, on = 0;
    const int cuts = cutEverywhere(
        [&] {
          if (work == 0)
            storageBackupTxOff(true);
          else
            CHECK(work == 1 ? storageSaveRefused(refused, "", err) : storageRestoreBackup(err, silenced) == ConfigRestore::Restored);
        },
        [&] {
          recover();
          damaged += !holds(CONFIG_BAK, settings);
          String txt;
          CHECK(storageReadConfig(txt) && (txt == refused || (work == 1 && txt == before) || (work == 2 && (txt == trigger || txt == quiet))));
          const bool done = work == 0 ? marked() : txt == (work == 1 ? refused : quiet);
          (done ? late : early)++;
          // What the next start makes of it (main.cpp), and then the update.
          if (work < 2) {
            storageBackupTxOff(txt == refused);
            CHECK(writeAll(CONFIG_PATH, trigger));
          }
          if (work < 2 || txt == trigger)
            CHECK(storageRestoreBackup(err, silenced) == ConfigRestore::Restored);
          on += !holds(CONFIG_PATH, work == 1 && txt == before ? settings : quiet);
        });
    std::cout << WORK[work] << ": " << cuts << " power cuts, " << early << " times not done, " << late << " times done, " << damaged << " damaged backups, " << on << " times other settings\n";
    CHECK(cuts > 0 && early > 0 && late > 0 && damaged == 0 && on == 0);
  }
}

// The power cut at any moment of a save, and the next start as main.cpp has it:
// config.txt is the old one or the new one, and the update trigger brings back that
// one, never the version before it. Saved: other settings, or the default.
static void cutSave() {
  const String was = sized("idCallsign: ON1GOOD\ntxEnable: true\n", 1867).c_str(), trigger = "firmwareupdate";
  const String def = sized("txEnable: false\n", 1905).c_str(), next = sized("idCallsign: ON1GOOD\ntxEnable: false\n", 1868).c_str();
  for (bool reset : {false, true})
    for (bool readOnly : {false, true}) {
      const String text = reset ? def : next;
      freshDrive();
      owner = STORAGE_FOX;
      CHECK(writeAll(CONFIG_PATH, was) && writeAll(CONFIG_BAK, was) && (!readOnly || f_chmod(CONFIG_PATH, AM_RDO, AM_RDO) == FR_OK));
      String err;
      int before = 0, after = 0, wrong = 0;
      const auto update = [&](const String &had) {
        if (!writeAll(CONFIG_PATH, trigger)) // the owner, over USB: a read-only file is replaced
          CHECK(f_chmod(CONFIG_PATH, 0, AM_RDO) == FR_OK && writeAll(CONFIG_PATH, trigger));
        const ConfigRestore done = storageRestoreBackup(err, silenced);
        wrong += had == def ? done != ConfigRestore::NoBackup : done != ConfigRestore::Restored || !holds(CONFIG_PATH, had);
      };
      const int cuts = cutEverywhere([&] { CHECK(storageSaveConfig(text, def, err)); }, [&] {
        recover();
        String txt;
        CHECK(storageReadConfig(txt) && (txt == was || txt == text));
        (txt == was ? before : after)++;
        storageBackupConfig(txt, def);
        CHECK(!FatFS.exists(CONFIG_NEW) && (txt != def || holds(CONFIG_OLD, was)));
        update(txt);
      });
      // no cut, and the trigger before the next start
      flash->d.clear();
      freshDrive();
      owner = STORAGE_FOX;
      CHECK(writeAll(CONFIG_PATH, was) && writeAll(CONFIG_BAK, was) && (!readOnly || f_chmod(CONFIG_PATH, AM_RDO, AM_RDO) == FR_OK));
      CHECK(storageSaveConfig(text, def, err));
      update(text);
      std::cout << (reset ? "The default saved" : "Settings saved") << (readOnly ? " over a read-only config.txt" : "") << ": " << cuts << " power cuts, " << before << " times the old config.txt, " << after
                << " times the new one, " << wrong << " times the trigger brought back another\n";
      CHECK(cuts > 20 && before > 0 && after > 0 && wrong == 0);
    }
}

// A drive of which nearly every sector has been written at some time. A computer does not hand
// back the sectors of what it deletes, so for the flash layer such a drive is full, however
// little there is on it. Making room then ends with one block partly filled and nothing left to
// move. The core's library takes that for an error, assert(ebScore > 0) in garbageCollect(),
// and the fox hangs. The copy in lib/FatFS goes on (THIRD-PARTY.md): with the core's own, these
// tests end in that assertion.
static void writtenSectors() {
  int wrong = 0, counters = 0;
  for (int unused = 0; unused <= 16; unused++) {
    freshDrive();
    const int sectors = ftl->lbaCount();
    std::vector<uint32_t> holds((size_t)sectors);
    uint8_t is[512], should[512];
    uint32_t n = 0, r = 1 + (uint32_t)unused;
    const auto make = [&](int lba) {
      for (int i = 0; i < 512; i++)
        should[i] = (uint8_t)(holds[(size_t)lba] * 31 + (uint32_t)lba * 7 + (uint32_t)i);
    };
    const auto put = [&](int lba) {
      holds[(size_t)lba] = ++n;
      make(lba);
      ftl->write(lba, should);
    };
    const auto start = [&] {
      ftl->persist();
      delete ftl;
      ftl = new SPIFTL(flash);
      CHECK(ftl->start());
      for (int lba = 0; lba < sectors - unused; lba++) {
        make(lba);
        wrong += !ftl->read(lba, is) || memcmp(is, should, 512) != 0;
      }
      counters += !ftl->check();
    };
    for (int lba = 0; lba < sectors; lba++)
      lba < sectors - unused ? put(lba) : (void)ftl->trim(lba);
    // Mostly the same few sectors, as with a FAT and a directory, some anywhere.
    for (int i = 1; i <= 1200; i++) {
      r = r * 1664525 + 1013904223;
      put((int)((r >> 8) % (uint32_t)(i % 3 ? 40 : sectors - unused)));
      if (i % 20 == 0)
        ftl->persist();
      if (i % 400 == 0)
        start();
    }
  }
  std::cout << "Nearly every sector written: 0 to 16 unused, " << wrong << " sectors wrong, " << counters << " times wrong counters\n";
  CHECK(wrong == 0 && counters == 0);
}

// The same with the fox's own drive code: random edits over USB (settings that work, refused
// ones, the update trigger), starts as main.cpp has them, "txenable off". The settings are what
// they should be after every start, and the songs in the end.
static uint8_t song(int i, size_t at) { return (uint8_t)(at * 31 + (at >> 9) * 7 + (size_t)i * 57); }
static void byComputer(const std::string &path, const std::string &text) {
  overUsb = true;
  CHECK(writeAll(path.c_str(), String(text.c_str())));
  overUsb = false;
}
static std::vector<uint8_t> songText(int i, size_t bytes) {
  std::vector<uint8_t> all(bytes);
  for (size_t k = 0; k < bytes; k++)
    all[k] = song(i, k);
  return all;
}
static void songByComputer(int i, size_t bytes) {
  const std::vector<uint8_t> all = songText(i, bytes);
  overUsb = true;
  File f(("/s" + std::to_string(i)).c_str(), true);
  CHECK(f.write(all.data(), all.size()) == all.size());
  f.close();
  overUsb = false;
}
static bool songIs(int i, size_t bytes) {
  static std::map<std::pair<int, size_t>, std::vector<uint8_t>> all;
  static std::vector<uint8_t> piece(32768);
  std::vector<uint8_t> &is = all[{i, bytes}];
  if (is.empty())
    is = songText(i, bytes);
  File f(("/s" + std::to_string(i)).c_str(), false);
  size_t at = 0;
  for (int n; f && (n = f.read(piece.data(), piece.size())) > 0; at += (size_t)n)
    if (at + (size_t)n > bytes || memcmp(piece.data(), is.data() + at, (size_t)n))
      break;
  f.close();
  return at == bytes;
}
static void writeEverySector() { // what is there, written once more
  uint8_t sector[512];
  for (int lba = 0; lba < ftl->lbaCount(); lba++)
    if (ftl->read(lba, sector))
      ftl->write(lba, sector);
  ftl->persist();
}
static void oneStart(const String &def, bool handBack) {
  if (handBack) {
    foxStarts();
  } else {
    restart();
    recover();
  }
  String t, bak, err;
  if (!storageReadConfig(t))
    return;
  readAll(CONFIG_BAK, bak, 32768);
  const bool off = marked();
  if (t == "firmwareupdate") {
    const ConfigRestore done = storageRestoreBackup(err, silenced);
    CHECK(done != ConfigRestore::Failed && (done == ConfigRestore::NoBackup || holds(CONFIG_PATH, off ? silenced(bak) : bak)));
  } else if (strstr(t.c_str(), "433.500")) {
    storageBackupTxOff(strstr(t.c_str(), "txEnable: false") != nullptr);
    CHECK(holds(CONFIG_PATH, t) && (bak.length() == 0 || holds(CONFIG_BAK, bak)));
  } else {
    storageBackupConfig(t, def);
    CHECK(holds(CONFIG_PATH, t) && (t == def ? !FatFS.exists(CONFIG_BAK) : holds(CONFIG_BAK, t)));
  }
}
static void writtenDrive() {
  freshDrive();
  owner = STORAGE_FOX;
  writeEverySector();
  const auto written = flash->d;
  const String def = "txEnable: false\n";
  uint32_t r = 20;
  const auto dice = [&](uint32_t n) {
    r = r * 1664525 + 1013904223;
    return (r >> 8) % n;
  };
  const auto edit = [&] {
    const uint32_t kind = dice(10);
    if (kind == 9)
      return std::string("firmwareupdate");
    const std::string head = std::string(kind < 4 ? "fmFreq: 145.450\n" : "fmFreq: 433.500\n") + (dice(2) ? "txEnable: false\n" : "txEnable: true\n") + "# " + std::to_string(dice(1000000)) + "\n";
    return sized(head.c_str(), 60 + dice(2600));
  };
  int edits = 0, damaged = 0;
  for (int life = 0; life < 40; life++) {
    flash->d = written;
    restart();
    std::vector<size_t> songs(dice(4));
    for (size_t i = 0; i < songs.size(); i++)
      songByComputer((int)i, songs[i] = 1 + dice(90000));
    for (int i = 0; i < 40; i++, edits++) {
      byComputer(CONFIG_PATH, edit());
      for (uint32_t starts = 1 + dice(2); starts; starts--)
        oneStart(def, life % 2); // in every other life the starts hand back nothing, and the drive stays full
      String t, err;
      if (dice(6) == 0 && storageReadConfig(t)) {
        const String quiet = silenced(t);
        CHECK(strstr(t.c_str(), "433.500") ? storageSaveRefused(quiet, def, err) : storageSaveConfig(quiet, def, err));
        CHECK(holds(CONFIG_PATH, quiet));
      }
    }
    restart();
    for (size_t i = 0; i < songs.size(); i++)
      damaged += !songIs((int)i, songs[i]);
    CHECK(ftl->check());
  }
  std::cout << "The fox on such a drive: " << edits << " edits, all of them to their end, " << damaged << " songs damaged\n";
  CHECK(damaged == 0);
  // A drive that stopped the fox while it wrote a sector: the next start gets through, and the
  // one after it, with a save in each. (What the stop has left of the files is not looked at:
  // blocks that were used again since the last sync are lost.)
  int stops = 0;
  for (int kind = 0; kind < 3; kind++) {
    flash->d = written;
    restart();
    for (int i = 0; i < 6; i++) {
      byComputer(CONFIG_PATH, sized(("fmFreq: 145.450\n# " + std::to_string(i) + "\n").c_str(), 1500));
      oneStart(def, false);
    }
    byComputer(CONFIG_PATH, kind == 0 ? sized("fmFreq: 145.450\n# 7\n", 1500) : kind == 1 ? sized("fmFreq: 433.500\ntxEnable: false\n", 1500) : std::string("firmwareupdate"));
    ftl->persist();
    const auto stopped = flash->d;
    for (int at = 1;; at++) {
      flash->d = stopped;
      flash->cutAfter = -1;
      restart();
      flash->cutAfter = at;
      bool complete = false, inSync = false;
      String t, err;
      try {
        CHECK(storageReadConfig(t));
        kind == 0 ? storageBackupConfig(t, def) : kind == 1 ? storageBackupTxOff(true) : (void)storageRestoreBackup(err, silenced);
        complete = true;
      } catch (const PowerCut &) {
        inSync = syncing;
      }
      flash->cutAfter = -1;
      syncing = false;
      if (complete)
        break;
      if (inSync)
        continue;
      stops++;
      f_mount(nullptr, "", 0);
      for (int start = 0; start < 2; start++) {
        delete ftl;
        ftl = new SPIFTL(flash);
        CHECK(ftl->start() && ftl->check());
        if (f_mount(&fs, "", 1) == FR_OK) {
          recover();
          storageSaveConfig("fmFreq: 145.450\n", def, err);
        }
        f_mount(nullptr, "", 0);
      }
    }
  }
  std::cout << "Stopped while it wrote, on such a drive: " << stops << " times, and every next start got through\n";
  CHECK(stops > 0);
}

// ---- the part "drive" of run.sh: what a drive that has been written full does to the fox, and
// the three remedies. Two are lines in the copy of the core's flash layer (THIRD-PARTY.md), the
// third is src/storagefree.cpp.

// Making room when there is nothing at all to move: every sector is in use, and the two blocks
// taken last were the ones that had been erased least by far, so that one more round is asked
// for. The block that was erased for it stays empty, and has to count as empty again. With one
// block too few in the count the write never ends (MemFlash says so).
static void nothingToMove() {
  delete ftl;
  delete flash;
  flash = new MemFlash();
  ftl = new SPIFTL(flash);
  ftl->format();
  ftl->start();
  uint8_t b[512] = {1};
  for (int lba = 0; lba < ftl->lbaCount(); lba++)
    ftl->write(lba, b);
  ftl->persist();
  for (int eb = 0; eb < ftl->ebCount(); eb++)
    ftl->peCount[eb] = 70;
  ftl->highestPECount = 70;
  int again = 0;
  for (int eb : {ftl->l2p_eb(100), ftl->l2p_eb(900)}) {
    ftl->peCount[eb] = 1;
    for (int lba = 0, n = 0; lba < ftl->lbaCount() && n < 4; lba++)
      if (ftl->l2p_eb(lba) == eb) {
        ftl->write(lba, b);
        n++;
        again++;
      }
  }
  CHECK(again == 8 && ftl->emptyEBs == 2 && ftl->openEB < 0); // half of each of the two, in one block
  const long before = MemFlash::erases;
  ftl->write(5, b);
  const long erases = MemFlash::erases - before;
  std::cout << "Every sector in use and nothing left to move: the write ends, with " << erases << " blocks erased\n";
  int empty = 0;
  for (int eb = 0; eb < ftl->ebCount(); eb++)
    empty += eb != ftl->openEB && ftl->getEBState(eb) == 0;
  CHECK(erases < 10 && ftl->emptyEBs == empty);
}

// The flash layer's map of the drive is two blocks. The second one has the sectors from about
// 870 KB on, and with 1.2 MB of songs there are files there. The power fails at every moment of
// a save. The next start finds the old settings or the new ones, and every song; so does the
// start after it, whether anything was saved between them or not. What is left of a half-written
// map must not come back with the next one: each start reads the very map the last one wrote.
static void halfMap(uint32_t r) {
  const auto dice = [&](uint32_t n) {
    r = r * 1664525 + 1013904223;
    return (r >> 8) % n;
  };
  const auto text = [&] { return String(sized(("fmFreq: 145.450\n# " + std::to_string(dice(1000000)) + "\n").c_str(), 300 + dice(2300)).c_str()); };
  freshDrive();
  owner = STORAGE_FOX;
  for (int i = 0; i < 4; i++)
    songByComputer(i, 300000);
  const String def = "txEnable: false\n";
  String err, was;
  for (int i = 0; i < 30; i++) {
    was = text();
    CHECK(storageSaveConfig(was, def, err));
    if (dice(4) == 0)
      foxStarts();
  }
  const String next = text(), last = text();
  int before = 0, after = 0, wrong[3] = {0}, otherMap = 0;
  const auto right = [&](const String &one, const String &two) {
    String t;
    bool ok = storageReadConfig(t) && (t == one || t == two);
    for (int i = 0; i < 4; i++)
      ok &= songIs(i, 300000);
    return ok;
  };
  const auto map = [] { return std::vector<uint16_t>(ftl->l2p, ftl->l2p + ftl->lbaCount()); };
  const int cuts = cutEverywhere([&] { CHECK(storageSaveConfig(next, def, err)); }, [&] {
    foxStarts();
    wrong[0] += !right(was, next);
    (holds(CONFIG_PATH, was) ? before : after)++;
    const auto written = map();
    restart();
    otherMap += map() != written;
    foxStarts(); // and nothing was saved
    wrong[1] += !right(was, next);
    CHECK(storageSaveConfig(last, def, err));
    foxStarts();
    wrong[2] += !right(last, last);
  });
  std::cout << "1.2 MB of songs, the power cut during a save: " << cuts << " cuts, " << before << " times the old settings, " << after << " times the new ones; something wrong at the next start " << wrong[0]
            << " times, at the one after it " << wrong[1] << ", after another save " << wrong[2] << "; another map than the one written " << otherMap << " times\n";
  CHECK(cuts > 100 && before > 0 && after > 0 && wrong[0] == 0 && wrong[1] == 0 && wrong[2] == 0 && otherMap == 0);
}

static int unused() { // sectors that hold nothing for the flash layer
  int n = 0;
  for (int lba = 0; lba < ftl->lbaCount(); lba++)
    n += !ftl->l2p_val(lba);
  return n;
}

// 360 KB of songs on a drive of which every sector has been written at some time. The first start
// hands the free ones back. After that a save takes what it takes on a new drive; without it one
// in ten took 100 erased blocks and more, up to thousands. A power cut during that start costs
// nothing, and the starts after it have nothing left to do.
static void handBack() {
  freshDrive();
  owner = STORAGE_FOX;
  f_setlabel("SMARTFOX"); // (every start of the fox before this one did)
  for (int i = 0; i < 4; i++)
    songByComputer(i, 90000);
  const String def = "txEnable: false\n", settings = sized("fmFreq: 145.450\n", 1800).c_str();
  CHECK(writeAll(CONFIG_PATH, settings) && writeAll(CONFIG_BAK, settings));
  writeEverySector();
  const auto right = [&](const String &text) {
    bool ok = holds(CONFIG_PATH, text) && holds(CONFIG_BAK, text);
    for (int i = 0; i < 4; i++)
      ok &= songIs(i, 90000);
    return ok;
  };
  const auto written = flash->d;
  const int before = unused();
  long e = MemFlash::erases;
  foxStarts();
  const int after = unused(), empty = (int)left();
  const long first = MemFlash::erases - e;
  e = MemFlash::erases;
  foxStarts();
  const long second = MemFlash::erases - e;
  CHECK(before == 0 && after >= empty - 3 && unused() == after && right(settings) && ftl->check());
  int damaged = 0;
  flash->d = written;
  restart();
  const int cuts = cutEverywhere([] { bootResult = SB_MOUNTED; CHECK(finishBoot()); }, [&] {
    damaged += !right(settings);
    foxStarts();
    damaged += !right(settings);
    CHECK(unused() == after);
  });
  long most = 0;
  String err;
  for (int i = 0; i < 300; i++) {
    const String text = sized(("fmFreq: 145.450\n# " + std::to_string(i) + "\n").c_str(), 300 + (size_t)(i * 997 % 2300)).c_str();
    e = MemFlash::erases;
    CHECK(storageSaveConfig(text, def, err));
    most = std::max(most, MemFlash::erases - e);
    if (i % 4 == 0) {
      foxStarts();
      damaged += !right(text);
    }
  }
  std::cout << "Every sector written once: " << before << " sectors unused, after the first start " << after << " of the " << empty << " that are free (" << first << " blocks erased, " << second << " by the next start); "
            << cuts << " power cuts during that start, " << damaged << " times something damaged; 300 saves, the longest with " << most << " blocks erased\n";
  CHECK(cuts > 100 && damaged == 0 && second <= 6 && most <= 27);
}

// The drive as FatFs reads it: every name, and of every file what comes before an error.
static void readTree(const std::string &path, int depth, std::string &out) {
  static std::vector<uint8_t> piece(16384);
  fatfs::DIR d;
  FILINFO fi;
  if (f_opendir(&d, path.c_str()) != FR_OK)
    return;
  for (int n = 0; n < 700 && out.size() < 12000000 && f_readdir(&d, &fi) == FR_OK && fi.fname[0]; n++) {
    const std::string name = path + "/" + fi.fname;
    out += name + "\n";
    if (fi.fattrib & AM_DIR) {
      if (depth < 5)
        readTree(name, depth + 1, out);
      continue;
    }
    FIL f;
    if (f_open(&f, name.c_str(), FA_READ) != FR_OK)
      continue;
    UINT got = 0;
    for (int i = 0; i < 100 && f_read(&f, piece.data(), (UINT)piece.size(), &got) == FR_OK && got; i++)
      out.append((const char *)piece.data(), got);
    out.append((const char *)piece.data(), got); // (what came before the error, too)
    f_close(&f);
  }
  f_closedir(&d);
}
static std::string tree() {
  std::string out;
  readTree("", 0, out);
  return out;
}
static void rawSector(uint32_t lba, const std::function<void(uint8_t *)> &change) {
  uint8_t b[512];
  CHECK(ftl->read((int)lba, b));
  change(b);
  CHECK(ftl->write((int)lba, b));
}
static uint32_t fatEntry(uint32_t cluster) { // two entries are three bytes
  uint8_t b[1024];
  const uint32_t three = cluster / 2 * 3;
  ftl->read((int)(fs.fatbase + three / 512), b);
  ftl->read((int)(fs.fatbase + three / 512 + 1), b + 512);
  const uint8_t *p = b + three % 512;
  return cluster % 2 ? p[1] / 16u + p[2] * 16u : p[0] + p[1] % 16u * 256u;
}
static void setFatEntry(uint32_t cluster, uint32_t to) {
  for (uint32_t half = 0; half < 3; half++) {
    const uint32_t at = cluster * 3 + half; // in half bytes
    rawSector(fs.fatbase + at / 1024, [&](uint8_t *b) {
      uint8_t &v = b[at / 2 % 512];
      const uint8_t h = (to >> (4 * half)) & 15;
      v = at % 2 ? (uint8_t)((v & 0x0F) | h << 4) : (uint8_t)((v & 0xF0) | h);
    });
  }
}
// One hand-back on the drive as it is. Nothing that FatFs could read may change, no sector outside
// the files' area, and none that the FAT calls taken.
static void handsBackOnlyWhatIsFree(bool sound) {
  ftl->persist();
  restart();
  const std::string was = tree();
  std::vector<std::vector<uint8_t>> sectors((size_t)ftl->lbaCount(), std::vector<uint8_t>(512));
  for (size_t lba = 0; lba < sectors.size(); lba++)
    ftl->read((int)lba, sectors[lba].data());
  std::vector<bool> mayGo(sectors.size());
  int expected = 0;
  bool open = false;
  for (uint32_t c = 2; c < fs.n_fatent; c++) {
    const bool empty = fatEntry(c) == 0;
    for (uint32_t i = 0; empty && i < fs.csize; i++)
      mayGo[fs.database + (c - 2) * fs.csize + i] = true;
    expected += empty ? fs.csize - !open : 0; // (the core leaves out the last sector of each run)
    open = empty;
  }
  const int before = unused();
  restart();
  storageHandBackFree();
  const int after = unused();
  ftl->persist();
  restart();
  int lost = 0;
  std::vector<uint8_t> is(512);
  for (size_t lba = 0; lba < sectors.size(); lba++) {
    ftl->read((int)lba, is.data());
    lost += !mayGo[lba] && is != sectors[lba];
  }
  CHECK(lost == 0);
  CHECK(tree() == was);
  CHECK(ftl->check());
  if (sound)
    CHECK(after - before == expected && expected > 500);
}

// The drive as a computer may have made it: other cluster sizes, two FATs, a partition table; with
// folders in folders, long names, and holes where files were deleted. Then what a computer leaves
// that was unplugged too soon, and drives on which FAT and folders are damaged at random.
static void drivesOfAComputer() {
  struct { MKFS_PARM how; const char *what; } const formats[] = {
      {{FM_FAT | FM_SFD, 1, 1, 512, 512}, "as the fox makes it"},
      {{FM_FAT | FM_SFD, 2, 1, 112, 1024}, "two FATs, clusters of 1 KB"},
      {{FM_FAT, 2, 8, 512, 4096}, "a partition table, clusters of 4 KB"},
      {{FM_FAT, 1, 1, 32, 2048}, "a partition table, few names in the root, clusters of 2 KB"},
  };
  uint32_t r = 7;
  const auto dice = [&](uint32_t n) {
    r = r * 1664525 + 1013904223;
    return (r >> 8) % n;
  };
  int drives = 0, damagedDrives = 0;
  for (const auto &format : formats) {
    freshDrive();
    owner = STORAGE_FOX;
    f_mount(nullptr, "", 0);
    std::vector<BYTE> work(4096);
    CHECK(f_mkfs("", &format.how, work.data(), 4096) == FR_OK && f_mount(&fs, "", 1) == FR_OK);
    CHECK(fs.fs_type == FS_FAT12 && fs.csize * 512u == format.how.au_size && fs.n_fats == format.how.n_fat && fs.n_rootdir == format.how.n_root && (fs.volbase > 0) == !(format.how.fmt & FM_SFD));
    overUsb = true;
    const auto put = [&](const std::string &path, size_t bytes) {
      FIL f;
      UINT n = 0;
      const std::vector<uint8_t> text = songText((int)dice(200), bytes);
      CHECK(f_open(&f, path.c_str(), FA_WRITE | FA_CREATE_ALWAYS) == FR_OK && f_write(&f, text.data(), (UINT)bytes, &n) == FR_OK && n == bytes && f_close(&f) == FR_OK);
    };
    put(CONFIG_PATH, 400);
    CHECK(f_mkdir("/A folder with a long name") == FR_OK && f_mkdir("/A folder with a long name/deeper") == FR_OK && f_mkdir("/presets") == FR_OK);
    const std::string folders[] = {"/", "/presets/", "/A folder with a long name/", "/A folder with a long name/deeper/"};
    for (int i = 0; i < 40; i++)
      put(folders[i < 4 ? 0 : 1 + dice(3)] + "Song number " + std::to_string(i) + ".wav", 1 + dice(i % 8 ? 6000 : 60000));
    for (int i = 0; i < 40; i += 3)
      for (const std::string &folder : folders)
        f_unlink((folder + "Song number " + std::to_string(i) + ".wav").c_str());
    put("/A folder with a long name/deeper/empty.txt", 0);
    overUsb = false;
    writeEverySector();
    CHECK(tree().size() > 60000);
    handsBackOnlyWhatIsFree(true);
    drives++;

    // Unplugged too soon: the FAT does not know yet of config.txt, nor of a folder.
    writeEverySector();
    const auto whole = flash->d;
    FILINFO fi;
    FIL f;
    CHECK(f_open(&f, CONFIG_PATH, FA_READ) == FR_OK);
    const uint32_t file = f.obj.sclust;
    fatfs::DIR d;
    CHECK(f_opendir(&d, "/A folder with a long name/deeper") == FR_OK);
    const uint32_t folder = d.obj.sclust;
    CHECK(file >= 2 && folder >= 2 && f_readdir(&d, &fi) == FR_OK && fi.fname[0]);
    f_closedir(&d);
    const std::string settings = tree();
    for (uint32_t c : {file, folder})
      setFatEntry(c, 0);
    ftl->persist();
    restart();
    const std::vector<uint8_t> text = content(CONFIG_PATH);
    CHECK(text.size() == 400);
    handsBackOnlyWhatIsFree(false);
    CHECK(content(CONFIG_PATH) == text && unused() > 500);

    // No FAT where it should be: nothing is handed back at all.
    flash->d = whole;
    restart();
    rawSector(fs.fatbase, [](uint8_t *b) { memset(b, 0, 512); });
    ftl->persist();
    restart();
    storageHandBackFree();
    CHECK(unused() == 0);

    // Damaged at random, in the FAT, in the root and in the folders.
    for (int i = 0; i < 60; i++, damagedDrives++) {
      flash->d = whole;
      restart();
      const uint32_t end = fs.n_fatent;
      for (uint32_t n = 1 + dice(i % 3 ? 12 : 400); n; n--) {
        const uint32_t c = 2 + dice(end - 2), to = dice(4) ? 2 + dice(end - 2) : dice(2) ? 0 : 0xFFF;
        if (i % 4 < 2)
          setFatEntry(dice(3) ? 2 + dice(300) : c, to);
        if (i % 4 > 0)
          rawSector(dice(2) ? (uint32_t)fs.dirbase + dice(2) : (uint32_t)fs.database + dice(40), [&](uint8_t *b) {
            uint8_t *e = b + 32 * dice(16);
            switch (dice(4)) {
            case 0: e[26] = (uint8_t)to, e[27] = (uint8_t)(to >> 8); break;
            case 1: e[11] = (uint8_t)dice(64); break;
            case 2: e[dice(32)] = (uint8_t)dice(256); break;
            default: e[0] = "AZ05.\xE5"[dice(6)], e[11] = (uint8_t)(dice(2) * AM_DIR), e[26] = (uint8_t)to, e[27] = (uint8_t)(to >> 8);
            }
          });
      }
      handsBackOnlyWhatIsFree(false);
    }
  }
  std::cout << "Drives as a computer makes and leaves them: " << drives << " formats, " << damagedDrives << " damaged ones, and nothing handed back that can be read\n";
}

static int driveTests() {
  nothingToMove();
  halfMap(6); // (of 66 such drives one on which all of this shows without the lines)
  handBack();
  drivesOfAComputer();
  std::cout << "Flash blocks erased in these tests: " << MemFlash::erases << "\n";
  std::cout << "A drive written full, on the real FatFs and flash translation layer: " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

// ---- the part "flash" of run.sh: which blocks the flash layer erases, and how many in one write.
// Two more changes in that copy of it (THIRD-PARTY.md).

// Until a new map is written, a start reads the last one that is whole on the flash. A block that
// this map points to must not be erased before that, not even when it has just become empty: a power
// cut would cost files that nobody was writing. This looks at the flash itself, at every erase.
struct MapWatch {
  std::vector<bool> needed = std::vector<bool>(384);
  long erased = 0, early = 0, maps = 0;
  MapWatch() {
    read();
    flash->beforeErase = [this](int eb) {
      erased++;
      early += needed[(size_t)eb];
    };
    flash->blockFull = [this](int eb) {
      const uint8_t *b = flash->readEB(eb);
      if (!memcmp(b, ftl->metadataSig, 8) && b[8] == 1) // the second half of a map: it is whole
        read();
    };
  }
  ~MapWatch() { flash->beforeErase = flash->blockFull = nullptr; }
  void read() { // as a start does
    SPIFTL now(flash);
    now.start();
    needed.assign(384, false);
    for (int lba = 0; lba < now.lbaCount(); lba++)
      if (now.l2p_val(lba))
        needed[now.l2p_eb(lba)] = true;
    maps++;
  }
};

// 1.2 MB of songs. Hundreds of saves with starts between them; and the computer replaces songs, so
// that the next start hands their sectors back.
static void emptiedBlocks() {
  uint32_t r = 27;
  const auto dice = [&](uint32_t n) {
    r = r * 1664525 + 1013904223;
    return (r >> 8) % n;
  };
  const auto text = [&] { return String(sized(("fmFreq: 145.450\n# " + std::to_string(dice(1000000)) + "\n").c_str(), 300 + dice(2300)).c_str()); };
  const auto replaceSongs = [] { // the rest of the drive is written, and deleted
    std::vector<uint8_t> all(290000, 0x33);
    overUsb = true;
    File f("/extra", true);
    CHECK(f.write(all.data(), all.size()) == all.size());
    f.close();
    CHECK(f_unlink("/extra") == FR_OK);
    overUsb = false;
    ftl->persist();
  };
  freshDrive();
  owner = STORAGE_FOX;
  for (int i = 0; i < 4; i++)
    songByComputer(i, 300000);
  const String def = "txEnable: false\n";
  String err, was;
  long erased = 0, early = 0, maps = 0;
  const auto live = [&](int saves) {
    foxStarts();
    MapWatch watch;
    for (int i = 0; i < saves; i++) {
      was = text();
      CHECK(storageSaveConfig(was, def, err));
      if (dice(4) == 0)
        foxStarts();
    }
    erased += watch.erased, early += watch.early, maps += watch.maps;
  };
  live(300);
  for (int i = 0; i < 4; i++) {
    replaceSongs();
    live(25);
  }
  std::cout << "1.2 MB of songs, 400 saves with starts between them, songs replaced 4 times: " << erased << " blocks erased, " << early << " of them while the last of " << maps << " maps still pointed there\n";
  CHECK(erased > 9000 && maps > 1000 && early == 0);

  // The same with the power off, at every step of the first save after that.
  replaceSongs();
  foxStarts();
  const String next = text();
  int wrong = 0;
  const int cuts = cutEverywhere([&] { CHECK(storageSaveConfig(next, def, err)); }, [&] {
    foxStarts();
    const auto one = [&](const char *path) { return holds(path, was) || holds(path, next); };
    bool right = one(CONFIG_PATH) && (one(CONFIG_BAK) || !FatFS.exists(CONFIG_BAK));
    for (int i = 0; i < 4; i++)
      right &= songIs(i, 300000);
    wrong += !right;
  });
  std::cout << "The first save after songs were replaced, the power cut at each of " << cuts << " steps: something damaged " << wrong << " times\n";
  CHECK(cuts > 100 && wrong == 0);
}

// A drive full of files, on which a third of the blocks have been erased much less often than the
// others, as those under songs that have been there for long. The flash layer evens that out by
// moving what is in them. That has to come a few blocks at a time, with the saves that come anyway:
// all of it inside one write stopped the fox for minutes. And it has to be done in the end.
static void wearAcrossSaves(DWORD leave) {
  freshDrive();
  owner = STORAGE_FOX;
  for (int i = 0; i < 4; i++)
    songByComputer(i, 300000);
  fill("/more", leave);
  writeEverySector();
  for (int eb = 0; eb < ftl->ebCount(); eb++)
    ftl->peCount[eb] = eb % 3 ? 100 : 25;
  ftl->highestPECount = 100;
  ftl->persist();
  foxStarts();
  const auto behind = [] {
    int n = 0;
    for (int eb = 0; eb < ftl->ebCount(); eb++)
      n += ftl->getEBState(eb) && !ftl->ebIsMeta(eb) && ftl->highestPECount - ftl->peCount[eb] >= ftl->maxPEDiff;
    return n;
  };
  const int before = behind();
  const String def = "txEnable: false\n";
  String err, text;
  long most = 0, all = 0;
  int saves = 0, wrong = 0;
  uint32_t r = 28;
  for (; saves < 1000 && (saves < 100 || behind()); saves++) {
    r = r * 1664525 + 1013904223;
    text = sized(("fmFreq: 145.450\n# " + std::to_string(saves) + "\n").c_str(), 300 + (r >> 8) % 2300).c_str();
    const long erases = MemFlash::erases;
    CHECK(storageSaveConfig(text, def, err));
    most = std::max(most, MemFlash::erases - erases);
    all += MemFlash::erases - erases;
    if (saves % 4 == 0)
      foxStarts();
    wrong += !holds(CONFIG_PATH, text) || !holds(CONFIG_BAK, text);
  }
  const int after = behind();
  foxStarts();
  for (int i = 0; i < 4; i++)
    wrong += !songIs(i, 300000);
  std::cout << "A drive full of files, " << leave / 2 << " KB free, " << before << " blocks far less worn than the rest: after " << saves << " saves " << after << "; " << all / saves << " blocks erased for each save, " << most
            << " for the longest; " << wrong << " files wrong\n";
  CHECK(before > 100 && after == 0 && most < 200 && wrong == 0);
}

// ---- the last change to the flash layer: when only such blocks are empty that the last map points
// to, it writes a new map before it erases one. With little room on the drive that happens inside a
// save, and between any two sectors that FatFs writes.

// Every file leads to data that counts as taken, and no two of them to the same. (Data that is taken
// and that no file leads to costs room, until a computer checks the drive.)
static bool sound(const std::string &folder, std::vector<bool> &seen) {
  fatfs::DIR d;
  FILINFO i;
  bool good = f_opendir(&d, folder.c_str()) == FR_OK;
  while (good && f_readdir(&d, &i) == FR_OK && i.fname[0]) {
    const std::string name = folder + "/" + i.fname;
    if (i.fattrib & AM_DIR) {
      good = sound(name, seen);
      continue;
    }
    FIL f;
    good = f_open(&f, name.c_str(), FA_READ) == FR_OK;
    uint32_t c = f.obj.sclust;
    for (FSIZE_t at = 0; good && at < i.fsize; at += fs.csize * 512u) {
      good = c >= 2 && c < fs.n_fatent && !seen[c];
      if (good) {
        seen[c] = true;
        c = fatEntry(c);
        good = c != 0;
      }
    }
    f_close(&f);
  }
  f_closedir(&d);
  return good;
}
static bool sound() {
  std::vector<bool> seen(fs.n_fatent);
  return sound("", seen);
}

// The drive of the next two tests: four songs, the settings, and ten names that are long enough for
// the folder to take several sectors.
static void songsAndNames(const String &settings, const String &def) {
  String err;
  freshDrive();
  owner = STORAGE_FOX;
  for (int i = 0; i < 4; i++)
    songByComputer(i, 300000);
  CHECK(storageSaveConfig(settings, def, err));
  for (int i = 0; i < 10; i++)
    byComputer("/" + std::to_string(i) + " A song with a rather long name.mod", "");
  foxStarts();
}

// A computer has filled the drive until this many sectors are free. Saves, with starts between them:
// no block is erased that the last map points to, and none of these saves erases more than 118 blocks.
// (That is no limit of the flash layer: with less than 64 KB free about one save in 75,000 took more,
// up to 135 blocks, and up to 152 with a config.txt of 8 KB.) Then the power fails at the steps of a
// save, and at some of them once more during the next start. That start finds the old settings or the new ones, writes the config.bak
// that the cut left unfinished, and every song is what it was.
static void littleRoom(DWORD leave) {
  uint32_t r = 29 + leave;
  const auto dice = [&](uint32_t n) {
    r = r * 1664525 + 1013904223;
    return (r >> 8) % n;
  };
  const auto text = [&] { return String(sized(("fmFreq: 145.450\n# " + std::to_string(dice(1000000)) + "\n").c_str(), 300 + dice(2300)).c_str()); };
  const String def = "txEnable: false\n";
  String err, was = text();
  songsAndNames(was, def);
  fill("/more", leave);
  foxStarts();
  long most = 0, early = 0;
  {
    MapWatch watch;
    for (int i = 0; i < 120; i++) {
      const long erases = MemFlash::erases;
      CHECK(storageSaveConfig(was = text(), def, err));
      most = std::max(most, MemFlash::erases - erases);
      if (dice(4) == 0)
        foxStarts();
    }
    early = watch.early;
  }
  const String next = text();
  int unfinished = 0, twoNames = 0, wrong = 0, again = 0, at = 0;
  const auto start = [&] { oneStart(def, true); };
  const auto right = [&] {
    bool ok = (holds(CONFIG_PATH, was) && holds(CONFIG_BAK, was)) || (holds(CONFIG_PATH, next) && holds(CONFIG_BAK, next));
    for (int i = 0; i < 4; i++)
      ok &= songIs(i, 300000);
    return ok && sound();
  };
  const int every = leave > 64 ? 1 : 3; // (more blocks to erase, more steps)
  const int cuts = cutEverywhere([&] { CHECK(storageSaveConfig(next, def, err)); }, [&] {
    const auto cut = flash->d;
    unfinished += !holds(CONFIG_BAK, was) && !holds(CONFIG_BAK, next);
    twoNames += !sound();
    for (int second = at++ % 5 ? 0 : 3; second; second--, again++) {
      flash->d = cut;
      cutAfter(1 + (int)dice(60), start);
      start();
      wrong += !right();
    }
    flash->d = cut;
    restart();
    start();
    wrong += !right();
  }, every);
  std::cout << "A drive filled until " << leave / 2 << " KB are free: 120 saves, the longest with " << most << " blocks erased, " << early << " of them too early; the power cut at " << cuts
            << " steps of a save, and " << again << " times once more: config.bak unfinished " << unfinished << " times and right after the next start, a file with two names " << twoNames << " times, something damaged " << wrong << " times\n";
  CHECK(cuts > 100 && again > 50 && unfinished > 0 && wrong == 0 && early == 0 && most <= 118);
}

// The page stores a song, or a computer copies one, until about 17 KB are free; and the computer has
// put others in that place before, with and without a start of the fox since then. The power fails
// at moments spread over that: the settings and the four songs that were there are what they were.
static void songOntoTheRest() {
  const String def = "txEnable: false\n", settings = sized("fmFreq: 145.450\n", 1800).c_str();
  const struct {
    const char *what;
    bool page;
    int before;
    bool start;
  } rows[] = {{"the page stores a song", true, 0, false}, {"a computer copies one", false, 0, false}, {"after three others in its place", false, 3, false}, {"and a start of the fox", false, 3, true}};
  for (const auto &row : rows) {
    songsAndNames(settings, def);
    const std::vector<uint8_t> all((left() - 34) * 512, 0x33);
    const auto copy = [&] {
      overUsb = true;
      File f("/extra", true);
      CHECK(f.write(all.data(), all.size()) == all.size());
      f.close();
      overUsb = false;
    };
    const auto work = [&] {
      String err;
      if (!row.page)
        return copy();
      CHECK(storageUploadBegin("extra", all.size(), err));
      for (size_t at = 0; at < all.size(); at += 1400)
        CHECK(storageUploadWrite(all.data() + at, std::min<size_t>(1400, all.size() - at)));
      CHECK(storageUploadCommit(err));
    };
    for (int i = 0; i < row.before; i++) {
      copy();
      overUsb = true;
      CHECK(FatFS.remove("/extra"));
      overUsb = false;
    }
    ftl->persist();
    if (row.start)
      foxStarts();
    int wrong = 0;
    const int cuts = cutEverywhere(work, [&] {
      oneStart(def, true);
      bool ok = holds(CONFIG_PATH, settings) && holds(CONFIG_BAK, settings) && sound();
      for (int i = 0; i < 4; i++)
        ok &= songIs(i, 300000);
      wrong += !ok;
    }, 47);
    std::cout << "Until 17 KB are free, " << row.what << ": the power cut at " << cuts << " moments, something damaged " << wrong << " times\n";
    CHECK(cuts > 15 && wrong == 0);
  }
}

// FatFs renames a file by writing the new name, and then taking the old one away. When those are in
// different sectors of the folder and the map falls between them, a file has two names after a power
// cut: "config.new" and "config.txt" lead to the same data, and to delete one takes it from the
// other. The worst case: a map after EVERY sector that FatFs writes, and the power fails right after
// it. So the next start gets every state that FatFs goes through, in whatever the fox renames.
static bool mapAfterEverySector(int sectors, const std::function<void()> &work) { // true: it was done before that
  restart();
  sectorWritten = [&] {
    ftl->persist();
    if (--sectors == 0)
      throw PowerCut{};
  };
  bool complete = false;
  try {
    work();
    complete = true;
  } catch (const PowerCut &) {
  }
  sectorWritten = nullptr;
  overUsb = upActive = false;
  restart();
  return complete;
}
static void twoNames() {
  uint32_t r = 31;
  const auto dice = [&](uint32_t n) {
    r = r * 1664525 + 1013904223;
    return (r >> 8) % n;
  };
  typedef std::map<std::string, std::string> Files;
  const String def = "txEnable: false\n";
  const std::string was = sized("idCallsign: ON1WAS\n", 1100), next = sized("idCallsign: ON1NEXT\n", 1700), mine = sized("# by hand\n", 600), other = sized("# another\n", 900);
  const std::string SONG = "/A_song_with_a_long_name.mod", PAYLOAD = "/presets/p01.txt";
  const Files usual = {{CONFIG_PATH, was}, {CONFIG_BAK, was}, {CONFIG_OLD, mine}, {SONG, was}, {"/other.mod", other}, {PAYLOAD, was}, {"/presets/p13.txt", other}};
  const auto is = [](const std::string &path, const std::string &text) { return holds(path.c_str(), text.c_str()); };
  const auto kept = [&](const std::string &text) { return is(CONFIG_PATH, text) || is(CONFIG_BAK, text) || is(CONFIG_OLD, text) || is("/config-1.old", text) || is("/config-2m.old", text); };
  const auto saved = [&] { return (is(CONFIG_PATH, was) && is(CONFIG_BAK, was)) || (is(CONFIG_PATH, next) && is(CONFIG_BAK, next)); };
  String err;
  const struct {
    const char *what;
    std::function<void(Files &)> before;
    std::function<void()> work;
    std::function<bool()> right;
  } rows[] = {
      {"a save", [](Files &) {}, [&] { CHECK(storageSaveConfig(next.c_str(), def, err)); }, [&] { return saved() && kept(mine); }},
      {"a save without a config.bak", [](Files &f) { f.erase(CONFIG_BAK); }, [&] { CHECK(storageSaveConfig(next.c_str(), def, err)); }, [&] { return saved() && kept(mine); }},
      {"a reset", [](Files &) {}, [&] { CHECK(storageWriteDefault(def, err)); }, [&] { return (is(CONFIG_PATH, was) || is(CONFIG_PATH, def.c_str())) && kept(was) && kept(mine); }},
      {"the update trigger", [](Files &f) { f[CONFIG_PATH] = "firmwareupdate"; }, [&] { CHECK(storageRestoreBackup(err, silenced) == ConfigRestore::Restored); }, [&] { return is(CONFIG_PATH, was) && kept(mine); }},
      {"force80M", [](Files &) {}, [&] { CHECK(FatFS.rename(CONFIG_PATH, "/config-2m.old")); }, [&] { return kept(was) && kept(mine); }},
      {"a song in place of another", [](Files &) {}, [&] {
         CHECK(storageUploadBegin(SONG.substr(1).c_str(), (uint32_t)next.size(), err) && storageUploadWrite((const uint8_t *)next.data(), next.size()) && storageUploadCommit(err));
       }, [&] { return is(SONG, was) || is(SONG, next); }},
      {"a saved payload in place of another", [](Files &) {}, [&] { CHECK(storagePresetWrite("p01", next.c_str(), err)); }, [&] { return is(PAYLOAD, was) || is(PAYLOAD, next); }},
  };
  for (const auto &row : rows) {
    int states = 0, two = 0, again = 0, wrong = 0;
    for (int drive = 0; drive < 8; drive++) {
      // The files in any order, with others between them. On some drives half of those are gone again.
      Files want = usual;
      row.before(want);
      std::vector<std::pair<std::string, std::string>> files(want.begin(), want.end());
      for (size_t i = files.size(); i > 1; i--)
        std::swap(files[i - 1], files[dice((uint32_t)i)]);
      freshDrive();
      owner = STORAGE_FOX;
      CHECK(f_setlabel("SMARTFOX") == FR_OK && FatFS.mkdir(PRESET_DIR));
      std::vector<std::string> gone;
      int n = 0;
      const auto others = [&] {
        for (uint32_t k = dice(8); k; k--) {
          const std::string name = std::string(dice(2) ? "" : PRESET_DIR) + (dice(2) ? "/x" : "/Another long file name ") + std::to_string(n++);
          CHECK(writeAll(name.c_str(), ""));
          if (drive % 3 == 0 && dice(2))
            gone.push_back(name);
        }
      };
      for (const auto &f : files) {
        others();
        CHECK(writeAll(f.first.c_str(), f.second.c_str()));
      }
      others();
      for (const std::string &name : gone)
        CHECK(FatFS.remove(name.c_str()));
      ftl->persist();

      const auto start = [&] {
        oneStart(def, true);
        if (!FatFS.exists(CONFIG_PATH))
          CHECK(storageWriteDefault(def, err));
      };
      const auto right = [&] { return row.right() && is("/other.mod", other) && is("/presets/p13.txt", other) && sound() && !FatFS.exists(CONFIG_NEW) && !FatFS.exists(UPLOAD_TMP) && !FatFS.exists("/presets/p01.new"); };
      const auto initial = flash->d;
      for (int at = 1, done = 0; !done; at++, states++) {
        flash->d = initial;
        done = mapAfterEverySector(at, row.work);
        const auto cut = flash->d;
        if (!sound()) { // and the power fails again, at every sector of the next start
          two++;
          for (int second = 1, through = 0; !through; second++, again++) {
            flash->d = cut;
            through = mapAfterEverySector(second, start);
            start();
            wrong += !right();
          }
          flash->d = cut;
          restart();
        }
        start();
        wrong += !right();
      }
    }
    std::cout << "A map after every sector, " << row.what << ": " << states << " states, " << two << " times a file with two names, " << again << " times the power cut once more; something wrong " << wrong << " times\n";
    CHECK(states > 20 && two > 2 && again > two && wrong == 0);
  }
}

static int flashTests() {
  emptiedBlocks();
  wearAcrossSaves(32);
  wearAcrossSaves(64);
  for (DWORD leave : {32, 64, 128})
    littleRoom(leave);
  songOntoTheRest();
  twoNames();
  std::cout << "Flash blocks erased in these tests: " << MemFlash::erases << "\n";
  std::cout << "Which blocks the flash layer erases, and when: " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "drive"))
    return driveTests();
  if (argc > 1 && !strcmp(argv[1], "flash"))
    return flashTests();
  cutRestore();
  fullDrive();
  fullDirectory();
  readOnlyFiles();
  tightSave();
  cutReset();
  cutSave();
  refusedBackup();
  cutRefused();
  writtenSectors();
  writtenDrive();
  // ---- as rc.12 wrote them: the tables themselves reach the programming routine
  freshDrive();
  int perFile[3];
  for (size_t i = 0; i < DEMO_FILE_COUNT; i++) {
    int before = flash->fromProgramFlash;
    bool wrote = false;
    putIfAbsent(DEMO_FILES[i].name, DEMO_FILES[i].data, DEMO_FILES[i].size, wrote, false);
    perFile[i] = flash->fromProgramFlash - before;
    std::cout << "as rc.12: " << DEMO_FILES[i].name << " (" << DEMO_FILES[i].size << " bytes): " << perFile[i]
              << " sector(s) programmed straight from the table in program flash\n";
  }
  // demo.wav 8044 bytes: 15 whole sectors; demo.rtttl 44: none; demo.mod 2172: 4
  CHECK(perFile[0] == 15 && perFile[1] == 0 && perFile[2] == 4);

  // ---- through RAM: never, and the files are exact
  freshDrive();
  for (size_t i = 0; i < DEMO_FILE_COUNT; i++) {
    bool wrote = false;
    CHECK(putIfAbsent(DEMO_FILES[i].name, DEMO_FILES[i].data, DEMO_FILES[i].size, wrote, true) && wrote);
    std::vector<uint8_t> got = content((std::string("/") + DEMO_FILES[i].name).c_str());
    CHECK(got.size() == DEMO_FILES[i].size && memcmp(got.data(), DEMO_FILES[i].data, got.size()) == 0);
  }
  CHECK(flash->fromProgramFlash == 0 && flash->programs > 19);
  FILINFO fi;
  CHECK(f_stat("/small.tmp", &fi) != FR_OK);

  // ---- a name in use is left as it is, whatever it holds
  {
    File f("/other.mod", true);
    const uint8_t mine[] = {'m', 'i', 'n', 'e'};
    CHECK(f.write(mine, 4) == 4);
    f.close();
    CHECK(f_rename("/other.mod", "/keep.wav") == FR_OK);
    int p0 = flash->programs;
    bool wrote = true;
    CHECK(putIfAbsent("keep.wav", DEMO_FILES[0].data, DEMO_FILES[0].size, wrote, true) && !wrote);
    CHECK(putIfAbsent("demo.wav", DEMO_FILES[1].data, DEMO_FILES[1].size, wrote, true) && !wrote);
    CHECK(flash->programs == p0 && content("/keep.wav").size() == 4 && content("/demo.wav").size() == DEMO_FILES[0].size);
  }

  // ---- the two helpers on their own
  {
    std::vector<uint8_t> big(5000);
    for (size_t i = 0; i < big.size(); i++)
      big[i] = (uint8_t)(i * 7);
    for (size_t n : {(size_t)0, (size_t)1, (size_t)255, (size_t)256, (size_t)257, (size_t)512, (size_t)4096, (size_t)5000}) {
      File f("/t.bin", true);
      CHECK(writeThroughRam(f, big.data(), n));
      f.close();
      File r(("/t.bin"), false);
      CHECK(r.size() == n && holdsExactly(r, big.data(), n));
      r.close();
      if (n > 1) {
        File s("/t.bin", false);
        CHECK(!holdsExactly(s, big.data(), n - 1)); // longer than expected
        s.close();
        File l("/t.bin", false);
        CHECK(!holdsExactly(l, big.data() + 1, n)); // other content
        l.close();
      }
    }
    // the drive refuses a write: reported, not passed over
    struct Refuses {
      size_t write(const uint8_t *, size_t) { return (size_t)-1; }
    } no;
    CHECK(!writeThroughRam(no, big.data(), 10));
    struct Short {
      size_t write(const uint8_t *, size_t n) { return n / 2; }
    } half;
    CHECK(!writeThroughRam(half, big.data(), 300));
  }
  // survives a restart of the translation layer (what a reboot reads)
  ftl->persist();
  restart();
  for (size_t i = 0; i < DEMO_FILE_COUNT; i++) {
    std::vector<uint8_t> got = content((std::string("/") + DEMO_FILES[i].name).c_str());
    CHECK(got.size() == DEMO_FILES[i].size && memcmp(got.data(), DEMO_FILES[i].data, got.size()) == 0);
  }
  std::cout << "Flash blocks erased in these tests: " << MemFlash::erases << "\n";
  std::cout << "Config and demo files on the real FatFs and flash translation layer: " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

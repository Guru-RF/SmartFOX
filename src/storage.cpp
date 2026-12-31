#include "ramcopy.h"
#include "filecheck.h"
#include "mod.h"
#include "storage.h"
#include "rfgate.h"
#include "pwm.h"
#include <FatFS.h>
#include <FatFSUSB.h>
#include "storageprobe.h"
#include "storagefree.h"

const char *const CONFIG_PATH = "/config.txt";
const char *const CONFIG_UPDATE_WORD = "firmwareupdate";
static const char *const CONFIG_NEW = "/config.new";
static const char *const CONFIG_BAK = "/config.bak";
static const char *const CONFIG_OLD = "/config.old";
static const char *const UPLOAD_TMP = "/upload.tmp";
static const char *const SMALL_TMP = "/small.tmp";
static const char *const PRESET_DIR = "/presets";

static volatile StorageOwner owner = STORAGE_NONE;
static File upFile;
static bool upActive = false;
static String upName;
static uint32_t upSize = 0, upGot = 0;
static uint32_t hostSince = 0;
static bool hostWas = false;

StorageOwner storageOwner() { return owner; }
bool storageMine() { return owner == STORAGE_FOX; }

// ------------------------------------------------------------ USB drive

static void onUnplug(uint32_t) {
  // The computer ejected the drive: restart, so that the fox mounts what
  // the computer wrote and applies an edited config.txt.
  // (USB callback. While the exits are guarded - the transmitter is on, an RF
  // test, or the manual-RF bench firmware - the fox leaves from the main
  // loop, where the radio chip can be told and checked first: foxTick().)
  if (rfExitGuarded())
    rfExitRequest(FOX_EXIT_RESTART);
  else
    rp2040.reboot();
}

static void onPlug(uint32_t) {}

static bool driveReady(uint32_t) { return owner == STORAGE_COMPUTER && !audioBusy; }

// While the fox holds the drive the computer gets no sector, read or
// written, even if it asks without checking "ready" first.
extern "C" int32_t __real_tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize);
extern "C" int32_t __wrap_tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize) {
  if (owner != STORAGE_COMPUTER)
    return -1;
  return __real_tud_msc_read10_cb(lun, lba, offset, buffer, bufsize);
}

extern "C" int32_t __real_tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t bufsize);
extern "C" int32_t __wrap_tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t bufsize) {
  if (owner != STORAGE_COMPUTER)
    return -1;
  return __real_tud_msc_write10_cb(lun, lba, offset, buffer, bufsize);
}

void storageUsbBegin() {
  // No drive, no USB disk: the core's USB disk code starts the flash layer
  // by itself, and that layer erases what it cannot make sense of.
  if (owner == STORAGE_NONE)
    return;
  FatFSUSB.onUnplug(onUnplug);
  FatFSUSB.onPlug(onPlug);
  FatFSUSB.driveReady(driveReady);
  FatFSUSB.begin();
}

bool storageHandToComputer(String &err) {
  if (owner == STORAGE_COMPUTER)
    return true;
  if (owner != STORAGE_FOX) {
    err = "the drive is not usable";
    return false;
  }
  if (upActive || audioBusy) {
    err = "the fox is using the drive right now";
    return false;
  }
  FatFS.end();
  owner = STORAGE_COMPUTER;
  Serial.println("[usb] drive SMARTFOX handed to the computer - eject it to restart the fox");
  return true;
}

void storageTick(bool hostActive, bool hostUsesNetwork, const String &usbDisk) {
  if (!hostActive) {
    hostWas = false;
    return;
  }
  if (!hostWas) {
    hostWas = true;
    hostSince = millis();
  }
  if (owner != STORAGE_FOX || usbDisk == "off")
    return;
  uint32_t waited = millis() - hostSince;
  bool give = false;
  if (usbDisk == "on")
    give = waited >= 2000;
  else // auto: only for a computer that has not brought the network link up
    give = waited >= 20000 && !hostUsesNetwork;
  if (give) {
    String err;
    storageHandToComputer(err);
  }
}

// ----------------------------------------------------------------- files

static bool readAll(const char *path, String &out, size_t maxLen) {
  File f = FatFS.open(path, "r");
  if (!f)
    return false;
  size_t size = f.size();
  if (size > maxLen) {
    f.close();
    return false;
  }
  out = "";
  out.reserve(size + 1);
  char buf[128];
  int n;
  while ((n = f.read((uint8_t *)buf, sizeof(buf))) > 0)
    out.concat(buf, n);
  f.close();
  return out.length() == size;
}

static bool writeAll(const char *path, const String &text) {
  File f = FatFS.open(path, "w");
  if (!f)
    return false;
  size_t total = 0, len = text.length();
  while (total < len) {
    size_t want = len - total;
    if (want > 128)
      want = 128;
    size_t w = f.write((const uint8_t *)text.c_str() + total, want);
    if (w == 0 || w == (size_t)-1) {
      f.close();
      return false;
    }
    total += w;
  }
  f.close();
  String back;
  return readAll(path, back, len + 1) && back == text;
}

static void recover() {
  // A file with two names, before one of them is deleted below.
  storageEndRenames("");
  storageEndRenames(PRESET_DIR);
  // An upload that never finished.
  if (FatFS.exists(UPLOAD_TMP))
    FatFS.remove(UPLOAD_TMP);
  // A save or restore interrupted after moving or removing config.txt.
  if (!FatFS.exists(CONFIG_PATH)) {
    if (FatFS.exists(CONFIG_BAK) && FatFS.exists(CONFIG_NEW)) {
      // config.new was verified before config.txt was moved away.
      FatFS.rename(CONFIG_NEW, CONFIG_PATH);
    }
  } else if (FatFS.exists(CONFIG_NEW)) {
    FatFS.remove(CONFIG_NEW); // may be incomplete
  }
  // The same for a small file and for saved payloads.
  if (FatFS.exists(SMALL_TMP))
    FatFS.remove(SMALL_TMP);
  if (FatFS.exists(PRESET_DIR)) {
    std::vector<String> names;
    Dir pd = FatFS.openDir(PRESET_DIR);
    while (pd.next())
      names.push_back(pd.fileName());
    for (size_t i = 0; i < names.size(); i++) {
      String path = String(PRESET_DIR) + "/" + names[i];
      if (names[i].endsWith(".new")) {
        FatFS.remove(path.c_str()); // may be incomplete
      } else if (names[i].endsWith(".old")) {
        String txt = path.substring(0, path.length() - 4) + ".txt";
        if (FatFS.exists(txt.c_str()))
          FatFS.remove(path.c_str());
        else
          FatFS.rename(path.c_str(), txt.c_str());
      }
    }
  }
  // A replaced audio file: "<name>.old" is the previous copy. Only the names
  // storageUploadCommit() makes: any other ".old" in the root is somebody's
  // own, a config.txt put aside by hand, by "force80M" or by a reset above all,
  // and stays as it is.
  std::vector<String> olds;
  Dir d = FatFS.openDir("/");
  while (d.next()) {
    String name;
    if (!d.isDirectory() && audioOldCopy(d.fileName(), name))
      olds.push_back(name);
  }
  for (size_t i = 0; i < olds.size(); i++) {
    String path = "/" + olds[i];
    String oldPath = path + ".old";
    if (FatFS.exists(path.c_str()))
      FatFS.remove(oldPath.c_str());
    else
      FatFS.rename(oldPath.c_str(), path.c_str());
  }
}

// ------------------------------------------------------------- start-up

extern uint8_t _FS_start;
extern uint8_t _FS_end;
extern char __flash_binary_end;

// Where the drive has been in every SmartFOX release (platformio.ini:
// 2 MB flash, 1.5 MB file system below the 4 KB EEPROM block).
static const uintptr_t FS_FIRST = 0x1007F000u;
static const uintptr_t FS_BYTES = 0x00180000u;

// The drive's flash region as the translation layer wants to see it. The
// probe (storageprobe.h) reads through this; nothing here can write.
class XipFlash : public FlashInterface {
public:
  int size() override { return (int)(&_FS_end - &_FS_start); }
  int writeBufferSize() override { return 256; }
  const uint8_t *readEB(int eb) override { return &_FS_start + (size_t)eb * 4096; }
  bool eraseBlock(int) override { return false; }
  bool program(int, int, const void *, int) override { return false; }
  bool read(int eb, int offset, void *data, int n) override {
    if (eb < 0 || (size_t)eb * 4096 + (size_t)offset + (size_t)n > (size_t)size())
      return false;
    memcpy(data, &_FS_start + (size_t)eb * 4096 + offset, (size_t)n);
    return true;
  }
};

class FlashMedium : public StorageMedium {
public:
  bool regionSane() override {
    uintptr_t a = (uintptr_t)&_FS_start, b = (uintptr_t)&_FS_end;
    return a == FS_FIRST && b - a == FS_BYTES && (uintptr_t)&__flash_binary_end <= a;
  }
  bool hasFilesystem() override {
    XipFlash flash;
    return storageProbeFat(flash);
  }
  bool isBlank() override { return storageProbeBlank(&_FS_start, (size_t)(&_FS_end - &_FS_start)); }
  bool mount() override {
    // Without this the core formats by itself when a mount fails.
    FatFS.setConfig(FatFSConfig(false));
    return FatFS.begin();
  }
  bool format() override {
    FatFS.setConfig(FatFSConfig(false));
    // The core sets up its flash layer in begin(); format() without it
    // would write raw sectors. This begin() fails or succeeds; either way
    // the layer exists afterwards.
    FatFS.begin();
    FatFS.end();
    return FatFS.format();
  }
};

static StorageBoot bootResult = SB_HOLD_UNREADABLE;

StorageBoot storageBootResult() { return bootResult; }

static bool finishBoot() {
  Serial.print("[drive] ");
  Serial.println(storageBootText(bootResult));
  if (!storageBootUsable(bootResult)) {
    owner = STORAGE_NONE;
    return false;
  }
  owner = STORAGE_FOX;
  storageHandBackFree(); // before anything is written
  fatfs::f_setlabel("SMARTFOX");
  recover();
  return true;
}

bool storageBegin() {
  FlashMedium m;
  bootResult = storageBootRun(m, false);
  return finishBoot();
}

bool storageInitialize() {
  if (owner != STORAGE_NONE)
    return false; // a working drive is erased with "formatdisk yes"
  FlashMedium m;
  bootResult = storageBootRun(m, true);
  return finishBoot();
}

bool storageList(std::vector<StorageFile> &out) {
  if (owner != STORAGE_FOX)
    return false;
  Dir d = FatFS.openDir("/");
  while (d.next()) {
    if (d.isDirectory())
      continue;
    StorageFile f;
    f.name = d.fileName();
    f.size = d.fileSize();
    out.push_back(f);
  }
  return true;
}

bool storageInfo(uint32_t &total, uint32_t &used) {
  if (owner != STORAGE_FOX)
    return false;
  FSInfo info;
  if (!FatFS.info(info))
    return false;
  total = (uint32_t)info.totalBytes;
  used = (uint32_t)info.usedBytes;
  return true;
}

bool storageReadConfig(String &out) {
  if (owner != STORAGE_FOX)
    return false;
  return readAll(CONFIG_PATH, out, 16384);
}

void storageReadConfigStart(String &out) {
  out = "";
  if (owner != STORAGE_FOX)
    return;
  File f = FatFS.open(CONFIG_PATH, "r");
  char buf[128];
  int n;
  while (f && out.length() < 16384 && (n = f.read((uint8_t *)buf, sizeof(buf))) > 0)
    out.concat(buf, n);
  f.close();
}

// Blank, or only the update trigger. (Without a trimmed copy: one that finds no
// memory would be blank, whatever the text is.)
static bool noSettings(const String &text) {
  const char *s = text.c_str();
  size_t from = 0, to = text.length();
  while (from < to && isspace((unsigned char)s[from]))
    from++;
  while (to > from && isspace((unsigned char)s[to - 1]))
    to--;
  return from == to || (to - from == strlen(CONFIG_UPDATE_WORD) && memcmp(s + from, CONFIG_UPDATE_WORD, to - from) == 0);
}

void storageSetBackupAside(const String &def) {
  if (owner != STORAGE_FOX || !FatFS.exists(CONFIG_BAK))
    return;
  String bak, old;
  if (readAll(CONFIG_BAK, bak, 16384) &&
      (noSettings(bak) || bak == def || (readAll(CONFIG_OLD, old, 16384) && old == bak)) &&
      FatFS.remove(CONFIG_BAK))
    return; // nothing in it that would be missed
  // A config.old that is there already may be the only copy of something, and
  // the owner's own work: it gets a number.
  for (int i = 1; i < 100 && FatFS.exists(CONFIG_OLD); i++) {
    String name = "/config-" + String(i) + ".old";
    if (!FatFS.exists(name.c_str()))
      FatFS.rename(CONFIG_OLD, name.c_str());
  }
  if (FatFS.rename(CONFIG_BAK, CONFIG_OLD))
    Serial.println("config.bak kept as config.old.");
  else
    Serial.println("ERR: cannot rename config.bak to config.old");
}

// Makes way for a new config.bak. One with the read-only attribute cannot be
// deleted, only renamed.
static void clearBackup() {
  if (!FatFS.remove(CONFIG_BAK))
    storageSetBackupAside("");
}

// The mark for "with transmitting off" is a config.bak without the archive
// attribute. Every file that is written gets the attribute, so a new config.bak
// never has the mark; and it takes no room on the drive or in its directory.
static bool backupTxOff() {
  fatfs::FILINFO f;
  return fatfs::f_stat(CONFIG_BAK, &f) == fatfs::FR_OK && !(f.fattrib & AM_ARC);
}

void storageBackupTxOff(bool off) {
  if (owner != STORAGE_FOX || !FatFS.exists(CONFIG_BAK) || backupTxOff() == off)
    return;
  if (fatfs::f_chmod(CONFIG_BAK, off ? 0 : AM_ARC, AM_ARC) != fatfs::FR_OK)
    Serial.println("ERR: cannot change the attributes of config.bak");
}

enum class BackupPolicy { Rotate, Keep };

static bool replaceConfig(const String &text, String &err, BackupPolicy backup) {
  if (owner != STORAGE_FOX) {
    err = "the computer holds the SMARTFOX drive";
    return false;
  }
  if (upActive) {
    err = "an upload is running";
    return false;
  }
  FatFS.remove(CONFIG_NEW);
  if (!writeAll(CONFIG_NEW, text)) {
    FatFS.remove(CONFIG_NEW);
    err = "could not write config.new (is the drive full?)";
    return false;
  }
  const bool hadConfig = FatFS.exists(CONFIG_PATH);
  bool rotate = hadConfig && backup == BackupPolicy::Rotate, trigger = false;
  if (rotate) {
    String was;
    trigger = readAll(CONFIG_PATH, was, 16384) && noSettings(was);
    if (trigger) {
      // The update trigger, which start-up could not clear (main.cpp). The
      // settings are in config.bak only: a save over the trigger does not
      // push them out.
      storageSetBackupAside("");
      rotate = !FatFS.exists(CONFIG_BAK);
    }
  }
  if (rotate) {
    clearBackup();
    if (!FatFS.rename(CONFIG_PATH, CONFIG_BAK)) {
      FatFS.remove(CONFIG_NEW);
      err = "could not keep the previous config.txt";
      return false;
    }
  } else if (hadConfig && !FatFS.remove(CONFIG_PATH)) {
    // Only an empty file, the update trigger or a config.txt that the fox
    // refuses, and only after read-back.
    FatFS.remove(CONFIG_NEW);
    err = "could not remove config.txt";
    return false;
  }
  if (!FatFS.rename(CONFIG_NEW, CONFIG_PATH)) {
    if (rotate)
      FatFS.rename(CONFIG_BAK, CONFIG_PATH);
    err = "could not replace config.txt";
    return false;
  }
  // The trigger is no backup: out of config.bak again. Or the settings are
  // still there, because the directory was full: it has a free name now.
  if (trigger)
    storageSetBackupAside("");
  return true;
}

bool storageSaveConfig(const String &text, const String &def, String &err) {
  if (!replaceConfig(text, err, BackupPolicy::Rotate))
    return false;
  // config.bak now holds what was there before the save. The update trigger
  // would bring that back, and a fox that was just told not to transmit would
  // transmit. The next start does this too, but the trigger may come first.
  storageBackupConfig(text, def);
  return true;
}

bool storageSaveRefused(const String &text, const String &def, String &err) {
  if (owner == STORAGE_FOX) {
    String was;
    if (readAll(CONFIG_PATH, was, 16384) && noSettings(was))
      return storageSaveConfig(text, def, err); // it keeps the settings as config.old
    fatfs::f_chmod(CONFIG_PATH, 0, AM_RDO);     // a read-only file cannot be deleted
  }
  if (!replaceConfig(text, err, BackupPolicy::Keep))
    return false;
  storageBackupTxOff(true);
  return true;
}

bool storageWriteDefault(const String &text, String &err) {
  // First, so that a power cut never leaves the default beside a config.bak
  // from before the reset.
  storageSetBackupAside(text);
  return replaceConfig(text, err, BackupPolicy::Keep);
}

void storageBackupConfig(const String &text, const String &def) {
  if (owner != STORAGE_FOX || text.length() == 0)
    return;
  if (text == def) {
    storageSetBackupAside(def);
    return;
  }
  {
    String bak;
    if (readAll(CONFIG_BAK, bak, 16384) && bak == text) {
      storageBackupTxOff(false);
      return;
    }
  }
  clearBackup();
  if (!writeAll(CONFIG_BAK, text))
    FatFS.remove(CONFIG_BAK);
}

ConfigRestore storageRestoreBackup(String &err, String (*txOff)(const String &text)) {
  if (owner != STORAGE_FOX) {
    err = "the computer holds the SMARTFOX drive";
    return ConfigRestore::Failed;
  }
  if (!FatFS.exists(CONFIG_BAK))
    return ConfigRestore::NoBackup;
  String bak;
  if (!readAll(CONFIG_BAK, bak, 16384)) {
    err = "config.bak cannot be read (larger than 16 KB?)";
    return ConfigRestore::Failed;
  }
  if (noSettings(bak)) // the trigger itself would only come back
    return ConfigRestore::NoBackup;
  if (backupTxOff()) {
    Serial.println("Transmitting stays off: the last config.txt had it off.");
    bak = txOff(bak);
  }
  return replaceConfig(bak, err, BackupPolicy::Keep) ? ConfigRestore::Restored : ConfigRestore::Failed;
}

// ---------------------------------------------------------------- upload

bool storageUploading() { return upActive; }

bool storageUploadBegin(const String &name, uint32_t size, String &err) {
  if (owner != STORAGE_FOX) {
    err = "the computer holds the SMARTFOX drive";
    return false;
  }
  if (upActive || audioBusy) {
    err = "the fox is using the drive right now";
    return false;
  }
  FatFS.remove(UPLOAD_TMP);
  upFile = FatFS.open(UPLOAD_TMP, "w");
  if (!upFile) {
    err = "could not create the file";
    return false;
  }
  upActive = true;
  upName = name;
  upSize = size;
  upGot = 0;
  return true;
}

bool storageUploadWrite(const uint8_t *data, size_t n) {
  if (!upActive || upGot + n > upSize)
    return false;
  size_t w = upFile.write(data, n);
  if (w != n)
    return false;
  upGot += n;
  return true;
}

void storageUploadAbort() {
  if (!upActive)
    return;
  upFile.close();
  FatFS.remove(UPLOAD_TMP);
  upActive = false;
}

bool storageUploadCheck(String &why) {
  if (!upActive || upGot != upSize || audioKindOf(upName) != AUDIO_MOD)
    return true; // (not whole: storageUploadCommit() says so)
  upFile.close(); // what was written is on the drive, for whoever reads it
  return modHasEnd(UPLOAD_TMP, why);
}

bool storageUploadCommit(String &err) {
  if (!upActive)
    return false;
  upFile.close(); // (nothing when it is closed already)
  upActive = false;
  bool ok = (upGot == upSize);
  if (ok) {
    File f = FatFS.open(UPLOAD_TMP, "r");
    ok = f && f.size() == upSize;
    if (f)
      f.close();
  }
  if (!ok) {
    FatFS.remove(UPLOAD_TMP);
    err = "the file did not arrive complete";
    return false;
  }
  String path = "/" + upName;
  String oldPath = path + ".old";
  bool had = FatFS.exists(path.c_str());
  if (had) {
    FatFS.remove(oldPath.c_str());
    if (!FatFS.rename(path.c_str(), oldPath.c_str())) {
      FatFS.remove(UPLOAD_TMP);
      err = "could not replace the existing file";
      return false;
    }
  }
  if (!FatFS.rename(UPLOAD_TMP, path.c_str())) {
    if (had)
      FatFS.rename(oldPath.c_str(), path.c_str());
    FatFS.remove(UPLOAD_TMP);
    err = "could not store the file";
    return false;
  }
  if (had)
    FatFS.remove(oldPath.c_str());
  return true;
}

// --------------------------------------------------------- saved payloads

static String presetPath(const String &id, const char *ext) { return String(PRESET_DIR) + "/" + id + ext; }

bool storagePresetIds(std::vector<String> &ids) {
  if (owner != STORAGE_FOX)
    return false;
  if (!FatFS.exists(PRESET_DIR))
    return true;
  Dir d = FatFS.openDir(PRESET_DIR);
  while (d.next()) {
    String n = d.fileName();
    if (!d.isDirectory() && n.endsWith(".txt") && n.length() > 4)
      ids.push_back(n.substring(0, n.length() - 4));
  }
  return true;
}

bool storagePresetRead(const String &id, String &raw) {
  if (owner != STORAGE_FOX)
    return false;
  return readAll(presetPath(id, ".txt").c_str(), raw, 6000);
}

bool storagePresetWrite(const String &id, const String &raw, String &err) {
  if (owner != STORAGE_FOX) {
    err = "the computer holds the SMARTFOX drive";
    return false;
  }
  if (upActive || audioBusy) {
    err = "the fox is using the drive right now";
    return false;
  }
  if (!FatFS.exists(PRESET_DIR) && !FatFS.mkdir(PRESET_DIR)) {
    err = "could not make the folder for saved payloads";
    return false;
  }
  String neu = presetPath(id, ".new"), txt = presetPath(id, ".txt"), old = presetPath(id, ".old");
  String back;
  FatFS.remove(neu.c_str());
  if (!writeAll(neu.c_str(), raw) || !readAll(neu.c_str(), back, 6000) || back != raw) {
    FatFS.remove(neu.c_str());
    err = "could not write the saved payload (is the drive full?)";
    return false;
  }
  bool had = FatFS.exists(txt.c_str());
  if (had) {
    FatFS.remove(old.c_str());
    if (!FatFS.rename(txt.c_str(), old.c_str())) {
      FatFS.remove(neu.c_str());
      err = "could not replace the saved payload";
      return false;
    }
  }
  if (!FatFS.rename(neu.c_str(), txt.c_str())) {
    if (had)
      FatFS.rename(old.c_str(), txt.c_str());
    err = "could not store the saved payload";
    return false;
  }
  if (had)
    FatFS.remove(old.c_str());
  return true;
}

bool storagePresetRemove(const String &id) {
  if (owner != STORAGE_FOX || upActive)
    return false;
  String txt = presetPath(id, ".txt");
  return FatFS.exists(txt.c_str()) && FatFS.remove(txt.c_str());
}

bool storagePutIfAbsent(const String &name, const uint8_t *data, size_t n, bool &written, String &err) {
  written = false;
  if (owner != STORAGE_FOX) {
    err = "the computer holds the SMARTFOX drive";
    return false;
  }
  if (upActive || audioBusy) {
    err = "the fox is using the drive right now";
    return false;
  }
  String path = "/" + name;
  if (FatFS.exists(path.c_str()))
    return true; // not ours to replace
  FatFS.remove(SMALL_TMP);
  File f = FatFS.open(SMALL_TMP, "w");
  bool ok = false;
  if (f) {
    // data is a table in the program flash: never handed to the drive
    // as it is (see ramcopy.h)
    ok = writeThroughRam(f, data, n);
    f.close();
  }
  if (ok) {
    // under its final name only with exactly this content
    File c = FatFS.open(SMALL_TMP, "r");
    ok = c && c.size() == n && holdsExactly(c, data, n);
    if (c)
      c.close();
  }
  if (!ok || !FatFS.rename(SMALL_TMP, path.c_str())) {
    FatFS.remove(SMALL_TMP);
    err = "could not write " + name + " (is the drive full?)";
    return false;
  }
  written = true;
  return true;
}

bool storageRemove(const String &name) {
  if (owner != STORAGE_FOX || upActive)
    return false;
  String path = "/" + name;
  return FatFS.exists(path.c_str()) && FatFS.remove(path.c_str());
}

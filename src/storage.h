#pragma once
#include "storageboot.h"
#include <Arduino.h>
#include <vector>

// The FAT drive on the fox's flash, and who may touch it. At any moment the
// drive belongs either to the fox (config, audio playback, web uploads) or
// to the computer (USB drive SMARTFOX), never to both. The handover goes
// one way; getting the drive back means a restart, which the eject does.

enum StorageOwner { STORAGE_NONE, STORAGE_FOX, STORAGE_COMPUTER };

struct StorageFile {
  String name;
  uint32_t size;
};

// Mounts the drive and finishes or undoes whatever a power cut interrupted.
// A drive that cannot be mounted is left exactly as it is, unless the whole
// flash region is erased (storageboot.h). False: no drive; the fox must not
// transmit.
bool storageBegin();
StorageBoot storageBootResult();
// Serial port only, after a typed confirmation: makes a new empty drive
// where start-up found none it could use. Erases what is there.
bool storageInitialize();
StorageOwner storageOwner();
bool storageMine(); // owner == STORAGE_FOX

// Registers the USB drive. It reports "no disk" until handed over.
void storageUsbBegin();
// Gives the drive to the computer. Refused while the fox is using it.
bool storageHandToComputer(String &err);
// Applies the usbDisk setting: on / auto / off.
void storageTick(bool hostActive, bool hostUsesNetwork, const String &usbDisk);

bool storageList(std::vector<StorageFile> &out);
bool storageInfo(uint32_t &total, uint32_t &used);

// config.txt: written to config.new, checked, then swapped in.
bool storageReadConfig(String &out);
// The first 16 KB of one that is larger than that, or what can be read of it.
void storageReadConfigStart(String &out);
// The page and "txenable". The update trigger brings back 'text' from here on,
// also before the next start. 'def' as for storageBackupConfig().
bool storageSaveConfig(const String &text, const String &def, String &err);
// "txenable off" on a config.txt that the fox refuses, for its frequency or for
// want of a payload. 'text' is refused too: it is saved, but it never becomes
// config.bak. The update trigger still brings back the last settings that
// worked, with transmitting off. (Over the trigger itself: as any other save.)
bool storageSaveRefused(const String &text, const String &def, String &err);
// config.bak follows config.txt: it is what the update trigger brings back.
// 'text' is what config.txt holds, 'def' the default for this band. When they
// are the same, whoever wrote it, that is a reset: config.bak still has what
// was there before the default, and is set aside.
void storageBackupConfig(const String &text, const String &def);
// For a config.txt that the fox read and refused. config.bak stays as it is,
// and the update trigger brings it back: with transmitting off when 'off', or
// with what it says itself. Holds until config.bak follows config.txt again.
void storageBackupTxOff(bool off);
// A reset of the settings, or a change of band: config.bak becomes config.old.
// The owner can still fetch it, but the update trigger, which restores
// config.bak, no longer brings back what was reset. 'def' is the default that
// takes its place.
void storageSetBackupAside(const String &def);
// Start-up only, after finding config.txt missing or empty: that is a reset.
bool storageWriteDefault(const String &text, String &err);
// The update trigger: config.txt holds only this word.
extern const char *const CONFIG_UPDATE_WORD;
// Start-up only: config.bak takes the place of the trigger. Failed: the
// trigger is still there, and 'err' says why. 'txOff' is configTextTxOff(), for
// what storageBackupTxOff() has said.
enum class ConfigRestore { Restored, NoBackup, Failed };
ConfigRestore storageRestoreBackup(String &err, String (*txOff)(const String &text));

// Audio upload, one at a time: written to upload.tmp, swapped in on commit.
bool storageUploadBegin(const String &name, uint32_t size, String &err);
bool storageUploadWrite(const uint8_t *data, size_t n);
// All of it was written (2.0.0-rc.20): is it a file the fox plays, as far as
// only the whole file tells? A MOD: does its song end (mod.h). False: 'why';
// the caller then drops it (storageUploadAbort), and a file that has the
// name already stays.
bool storageUploadCheck(String &why);
bool storageUploadCommit(String &err);
void storageUploadAbort();
bool storageUploading();
bool storageRemove(const String &name);

// Saved payloads: /presets/<id>.txt, ids as presets.h defines them. Written
// to <id>.new, read back, then swapped in.
bool storagePresetIds(std::vector<String> &ids);
bool storagePresetRead(const String &id, String &raw);
bool storagePresetWrite(const String &id, const String &raw, String &err);
bool storagePresetRemove(const String &id);
// A small file in the root, only if no file of that name exists.
bool storagePutIfAbsent(const String &name, const uint8_t *data, size_t n, bool &written, String &err);

extern const char *const CONFIG_PATH;

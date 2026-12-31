#pragma once
#include <stdint.h>

// What the fox may do to its drive at start-up. Pure logic, no hardware:
// src/storage.cpp supplies the medium, test/host/tests.cpp a fake one.
//
// The rule: start-up never formats a drive that holds anything. A drive is
// formatted only
//   - when every byte of its flash region is erased (0xFF), i.e. a fox that
//     has never had a drive, or
//   - when someone typed the initialisation command on the serial port.
// In every other case where the drive cannot be used, nothing is written,
// and the fox stays in a state where it does not transmit and says why.

class StorageMedium {
public:
  virtual ~StorageMedium() {}
  // The flash region is where every SmartFOX release has had it, and is
  // clear of the program.
  virtual bool regionSane() = 0;
  // A FAT file system can be found, reading only.
  virtual bool hasFilesystem() = 0;
  // Every byte of the region is 0xFF.
  virtual bool isBlank() = 0;
  // Mounts. Must only be called when hasFilesystem() was true, or right
  // after format(): mounting anything else lets the flash layer write.
  virtual bool mount() = 0;
  virtual bool format() = 0;
};

enum StorageBoot : uint8_t {
  SB_MOUNTED,          // an existing drive, in use
  SB_PROVISIONED,      // the region was erased; a new empty drive was made
  SB_INITIALIZED,      // made new on request (serial port)
  SB_HOLD_REGION,      // the region is not where it should be: nothing touched
  SB_HOLD_UNREADABLE,  // not erased, no file system found: nothing touched
  SB_HOLD_MOUNT,       // a file system was found but does not mount: nothing touched
  SB_HOLD_FORMAT,      // making the new drive failed
};

// Start-up (explicitInit false) or the serial-port initialisation (true).
StorageBoot storageBootRun(StorageMedium &m, bool explicitInit);
bool storageBootUsable(StorageBoot r);
const char *storageBootText(StorageBoot r);

#include "storageboot.h"

StorageBoot storageBootRun(StorageMedium &m, bool explicitInit) {
  if (!m.regionSane())
    return SB_HOLD_REGION;
  if (explicitInit) {
    if (m.format() && m.mount())
      return SB_INITIALIZED;
    return SB_HOLD_FORMAT;
  }
  if (m.hasFilesystem())
    return m.mount() ? SB_MOUNTED : SB_HOLD_MOUNT;
  if (m.isBlank()) {
    if (m.format() && m.mount())
      return SB_PROVISIONED;
    return SB_HOLD_FORMAT;
  }
  return SB_HOLD_UNREADABLE;
}

bool storageBootUsable(StorageBoot r) { return r == SB_MOUNTED || r == SB_PROVISIONED || r == SB_INITIALIZED; }

const char *storageBootText(StorageBoot r) {
  switch (r) {
  case SB_MOUNTED: return "drive in use";
  case SB_PROVISIONED: return "the flash was empty: a new drive was made";
  case SB_INITIALIZED: return "a new drive was made on request";
  case SB_HOLD_REGION: return "the drive's place in the flash is not where this firmware expects it: nothing was changed, not transmitting";
  case SB_HOLD_UNREADABLE: return "the drive cannot be read and is not empty: nothing was changed, not transmitting. Back up the flash before anything else (see docs/provisioning.md)";
  case SB_HOLD_MOUNT: return "the drive has a file system that does not mount: nothing was changed, not transmitting. Back up the flash before anything else (see docs/provisioning.md)";
  case SB_HOLD_FORMAT: return "a new drive could not be made: not transmitting";
  }
  return "?";
}

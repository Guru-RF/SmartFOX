#include "mod.h"
#include "pwm.h"
#include "radiocw.h"
#include "rtttl.h"
#include "storage.h"

// Audio files in an RF test (2.0.0-rc.12). Before the test, with the
// carrier off, every file of the payload is opened and its header read
// (audioFileCheck). During the test radioPlayFile() plays one of them with
// the fox's own players, which look at the RF gate and serve the web page
// (Stop, the page reporting in) in every wait.

static int kindOf(const String &path) {
  String low = path;
  low.toLowerCase();
  if (low.endsWith(".wav"))
    return 1;
  if (low.endsWith(".rtttl") || low.endsWith(".rtx"))
    return 2;
  if (low.endsWith(".mod"))
    return 3;
  return 0;
}

bool audioFileCheck(const String &path, String &why) {
  if (!storageMine()) {
    why = "the computer holds the SMARTFOX drive";
    return false;
  }
  switch (kindOf(path)) {
  case 1: return wavCheck(path.c_str(), why);
  case 2: return rtttlCheck(path.c_str(), why);
  case 3: return modCheck(path.c_str(), why);
  }
  why = "not a .wav, .rtttl, .rtx or .mod file";
  return false;
}

void radioPlayFile(const String &path) {
  if (!storageMine())
    return;
  switch (kindOf(path)) {
  case 1: playWAV(path.c_str()); break;
  case 2: playRTTTL(path.c_str()); break;
  case 3: playMOD(path.c_str()); break;
  }
}

bool audioFilePlayMs(const String &path, uint64_t &ms, String &why) {
  ms = 0;
  if (!storageMine()) {
    why = "the computer holds the SMARTFOX drive";
    return false;
  }
  switch (kindOf(path)) {
  case 1: return wavPlayMs(path.c_str(), ms, why);
  case 2: return rtttlPlayMs(path.c_str(), ms, why);
  case 3: return modPlayMs(path.c_str(), ms, why);
  }
  why = "not a .wav, .rtttl, .rtx or .mod file";
  return false;
}

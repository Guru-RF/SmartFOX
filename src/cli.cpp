#include "txfreq.h"
#include "cli.h"
#include "band.h"
#include "config.h"
#include "cw.h"
#include "device.h"
#include "ident.h"
#include "net.h"
#include "mod.h"
#include "numfmt.h"
#include "rfgate.h"
#include "storage.h"
#include "version.h"
#include "payload.h"
#include "pots.h"
#include "pwm.h"
#include "scheduler.h"
#include "sensors.h"
#include "si5351.h"
#include <FatFS.h>

extern Si5351 si5351;

static String buf;

static long long ymdhmsToEpochLocal(int Y, int M, int D, int h, int m, int s) {
  int y = Y;
  if (M <= 2)
    y -= 1;
  long long era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = (unsigned)(y - era * 400);
  unsigned doy = (153u * (unsigned)(M + (M > 2 ? -3 : 9)) + 2) / 5 + (unsigned)D - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  long long days = era * 146097LL + (long long)doe - 719468LL;
  return days * 86400LL + (long long)h * 3600LL + (long long)m * 60LL + s;
}

// Parse EPOCH / ISO8601 / RFC 822/1036/1123/2822/3339 / "YYYY-MM-DD HH:MM:SS"
static long long parseAnyTimestampToEpoch(const String &raw) {
  String s = raw;
  s.trim();
  if (s.length() == 0)
    return -1LL;

  bool allDigits = s.length() >= 9;
  for (int i = 0; i < (int)s.length() && allDigits; i++) {
    if (!isDigit(s[i]))
      allDigits = false;
  }
  if (allDigits) {
    long long v = 0;
    for (int i = 0; i < (int)s.length(); i++)
      v = v * 10 + (s[i] - '0');
    return v;
  }

  int hmsPos = -1;
  int H = 0, M = 0, S = 0;
  for (int i = 0; i + 8 <= (int)s.length(); i++) {
    if (isDigit(s[i]) && isDigit(s[i + 1]) && s[i + 2] == ':' &&
        isDigit(s[i + 3]) && isDigit(s[i + 4]) && s[i + 5] == ':' &&
        isDigit(s[i + 6]) && isDigit(s[i + 7])) {
      if (i == 0 || !isDigit(s[i - 1])) {
        H = (s[i] - '0') * 10 + (s[i + 1] - '0');
        M = (s[i + 3] - '0') * 10 + (s[i + 4] - '0');
        S = (s[i + 6] - '0') * 10 + (s[i + 7] - '0');
        hmsPos = i;
        break;
      }
    }
  }
  if (hmsPos < 0 || H > 23 || M > 59 || S > 59)
    return -1LL;

  int Y = -1, Mo = -1, D = -1;
  String before = s.substring(0, hmsPos);

  for (int i = 0; i + 10 <= (int)before.length(); i++) {
    if (isDigit(before[i]) && isDigit(before[i + 1]) && isDigit(before[i + 2]) &&
        isDigit(before[i + 3]) && before[i + 4] == '-' &&
        isDigit(before[i + 5]) && isDigit(before[i + 6]) && before[i + 7] == '-' &&
        isDigit(before[i + 8]) && isDigit(before[i + 9])) {
      Y = (before[i] - '0') * 1000 + (before[i + 1] - '0') * 100 +
          (before[i + 2] - '0') * 10 + (before[i + 3] - '0');
      Mo = (before[i + 5] - '0') * 10 + (before[i + 6] - '0');
      D = (before[i + 8] - '0') * 10 + (before[i + 9] - '0');
      break;
    }
  }

  if (Y < 0) {
    static const char *const months[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                           "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    String beforeL = before;
    beforeL.toLowerCase();
    int mIdx = -1;
    int monStart = -1;
    for (int mi = 0; mi < 12; mi++) {
      String low = String(months[mi]);
      low.toLowerCase();
      int pos = beforeL.indexOf(low);
      if (pos >= 0) {
        mIdx = mi;
        monStart = pos;
        break;
      }
    }
    if (mIdx >= 0) {
      Mo = mIdx + 1;
      String preM = before.substring(0, monStart);
      int end = preM.length() - 1;
      while (end >= 0 && !isDigit(preM[end]))
        end--;
      int start = end;
      while (start > 0 && isDigit(preM[start - 1]))
        start--;
      if (end >= start && start >= 0)
        D = preM.substring(start, end + 1).toInt();
      String postM = before.substring(monStart + 3);
      int ys = 0;
      while (ys < (int)postM.length() && !isDigit(postM[ys]))
        ys++;
      int ye = ys;
      while (ye < (int)postM.length() && isDigit(postM[ye]))
        ye++;
      if (ye > ys) {
        String yearStr = postM.substring(ys, ye);
        Y = yearStr.toInt();
        if (yearStr.length() == 2)
          Y += (Y >= 70) ? 1900 : 2000;
      }
    }
  }

  if (Y < 1970 || Mo < 1 || Mo > 12 || D < 1 || D > 31)
    return -1LL;

  long long epoch = ymdhmsToEpochLocal(Y, Mo, D, H, M, S);

  String tail = s.substring(hmsPos + 8);
  tail.trim();
  if (tail.length() > 0 && tail[0] != 'Z') {
    String zone = tail;
    int gmt = zone.indexOf("GMT");
    int utc = zone.indexOf("UTC");
    int start = gmt >= 0 ? gmt + 3 : (utc >= 0 ? utc + 3 : 0);
    zone = zone.substring(start);
    zone.trim();
    if (zone.length() > 0 && (zone[0] == '+' || zone[0] == '-')) {
      String off = zone.substring(1);
      int oh = 0, om = 0;
      if (off.length() >= 5 && off[2] == ':') {
        oh = off.substring(0, 2).toInt();
        om = off.substring(3, 5).toInt();
      } else if (off.length() >= 4) {
        oh = off.substring(0, 2).toInt();
        om = off.substring(2, 4).toInt();
      } else if (off.length() >= 2) {
        oh = off.substring(0, 2).toInt();
      }
      long long offSec = (long long)oh * 3600LL + (long long)om * 60LL;
      if (zone[0] == '+')
        epoch -= offSec;
      else
        epoch += offSec;
    }
  }

  return epoch;
}

static String formatEpoch(long long epoch) {
  if (epoch < 0)
    return String("----/--/-- --:--:-- UTC");
  long long secOfDay = epoch % 86400LL;
  long long days = epoch / 86400LL;
  if (secOfDay < 0) {
    secOfDay += 86400LL;
    days -= 1;
  }
  int h = (int)(secOfDay / 3600);
  int m = (int)((secOfDay / 60) % 60);
  int s = (int)(secOfDay % 60);

  long long z = days + 719468LL;
  long long era = (z >= 0 ? z : z - 146096) / 146097;
  unsigned doe = (unsigned)(z - era * 146097LL);
  unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  long long y = (long long)yoe + era * 400LL;
  unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  unsigned mp = (5 * doy + 2) / 153;
  unsigned d = doy - (153 * mp + 2) / 5 + 1;
  unsigned mo = mp + (mp < 10 ? 3 : -9);
  if (mo <= 2)
    y += 1;

  char buf[32];
  snprintf(buf, sizeof(buf), "%04ld-%02u-%02u %02d:%02d:%02d UTC",
           (long)y, mo, d, h, m, s);
  return String(buf);
}

static void help() {
  bool is80 = (bandDetected() == BAND_80M);
  Serial.print(F("CLI commands ("));
  Serial.print(is80 ? F("80M") : F("2M"));
  Serial.println(F(" mode):"));
  Serial.println(F("  help                 - this list"));
  Serial.println(F("  ls                   - list files on the drive"));
  Serial.println(F("  bat                  - print battery voltage"));
  Serial.println(F("  temp                 - print RP2040 temperature"));
  Serial.println(F("  freq [MHz]           - print or retune CLK0"));
  if (!is80) {
    Serial.println(F("  play <file>          - play .wav / .rtttl / .mod from drive"));
    Serial.println(F("  random <*.ext>       - play a random matching file"));
    Serial.println(F("  tone <hz> <ms>       - emit a tone"));
    Serial.println(F("  pots <ring|busy|congestion>  (runs ~5s)"));
  }
  Serial.println(F("  cw <text>            - send arbitrary CW text"));
  Serial.println(F("  cwmsg [1|2|3]        - send a CW message slot"));
  Serial.println(F("  msg <1|2|3> <text>   - set cwMessageN (RAM only, no echo)"));
  if (!is80)
    Serial.println(F("  signal | nosignal    - toggle CLK0 output"));
  Serial.println(F("  id                   - send callsign ID now"));
  Serial.println(F("  slot [n]             - print the ARDF slot, or change it until the next start (0=off)"));
  Serial.println(F("  time                 - print current UTC wall clock"));
  Serial.println(F("  settime <timestamp>  - set the wall clock"));
  Serial.println(F("                         accepts EPOCH | ISO8601 | RFC 822/1036/1123/2822/3339"));
  Serial.println(F("  payload              - run the configured payload once"));
  Serial.println(F("  status               - print state summary"));
  Serial.println(F("  modstat              - how the MOD played last was played (memory, drive reads, sink)"));
  Serial.println(F("  !id                  - the fox's serial number, or 'none'"));
  Serial.println(F("  !id set <serial>     - store it, once (1-24 of A-Z 0-9 -); USB serial number from the next start"));
  Serial.println(F("  !id clear            - remove it"));
  Serial.println(F("  rf                   - why the transmitter is on or held off"));
  Serial.println(F("  arm <seconds>        - allow RF with a computer attached, at most 600 s"));
  Serial.println(F("  disarm               - end 'arm' now"));
  Serial.println(F("  txenable <on|off>    - fox transmits by itself (saved in config.txt)"));
  Serial.println(F("  check                - check config.txt"));
  Serial.println(F("  usbdisk              - hand the drive SMARTFOX to the computer"));
  Serial.println(F("  bootloader           - restart into UF2 update mode (config kept)"));
  Serial.println(F("  formatdisk yes       - WIPE the USB drive and reboot"));
  if (storageOwner() == STORAGE_NONE)
    Serial.println(F("  initdisk             - the drive could not be used: make a new one (asks first)"));
  Serial.println(F("  reboot               - software reset"));
  if (is80)
    Serial.println(F("  unforce80M           - revert to GP17-detected band, reboot"));
  else
    Serial.println(F("  force80M             - force 80M mode for older boards"));
  Serial.println(F("                         (no GP17 detect); persists across"));
  Serial.println(F("                         reboots; config.txt is set aside and"));
  Serial.println(F("                         a default for the other band written"));
}

static void rfLine() {
  RfState s = rfPolicy().state();
  Serial.print(F("rf:      "));
  Serial.print(rfStateText(s));
  if (s == RF_ARMED_BENCH) {
    Serial.print(F(" ("));
    Serial.print(rfPolicy().benchLeftMs(millis()) / 1000);
    Serial.print(F(" s left)"));
  }
  Serial.println();
}

static void checkConfig() {
  String text;
  if (!storageReadConfig(text)) {
    Serial.println(F("config.txt cannot be read (is the drive with the computer?)"));
    return;
  }
  Config c;
  configDefaults(c, bandDetected(), false);
  configParse(text.c_str(), c);
  ConfigIssues is;
  bool ok = configValidate(c, bandDetected(), is);
  for (size_t i = 0; i < is.size(); i++) {
    Serial.print(is[i].level == ISSUE_ERROR ? F("  ERROR ") : (is[i].level == ISSUE_WARN ? F("  warn  ") : F("  info  ")));
    Serial.print(is[i].key);
    Serial.print(F(": "));
    Serial.println(is[i].text);
  }
  Serial.println(ok ? F("config.txt: ok") : F("config.txt: has errors"));
}

static void status() {
  Serial.println(F("SmartFOX " SMARTFOX_VERSION));
  Serial.print(F("serial:  "));
  Serial.println(identSerial()[0] ? identSerial() : "none");
  Serial.print(F("chip:    "));
  Serial.println(identChip());
  Serial.print(F("band:    "));
  Serial.println(identBand());
  rfLine();
  netPrintStatus(Serial);
  Serial.print(F("drive:   "));
  Serial.println(storageOwner() == STORAGE_FOX ? F("with the fox") : (storageOwner() == STORAGE_COMPUTER ? F("with the computer (eject to restart)") : F("NOT USABLE - nothing was changed; 'initdisk' explains")));
  Serial.print(F("heap:    "));
  Serial.print(rp2040.getFreeHeap());
  Serial.println(F(" bytes free"));
  for (size_t i = 0; i < foxBootIssues().size(); i++) {
    Serial.print(F("config:  "));
    Serial.println(foxBootIssues()[i].text);
  }
  Serial.print(F("freq:    "));
  Serial.print(config.fmFreq);
  Serial.println(F(" MHz"));
  Serial.print(F("ardf:    slot="));
  Serial.print(schedulerSlot());
  Serial.print(F(" cycleMin="));
  Serial.println(config.ardfCycleMin);
  Serial.print(F("id:      "));
  Serial.print(config.idCallsign);
  Serial.print(F(" every "));
  Serial.print(config.idIntervalMin);
  Serial.println(F(" min"));
  Serial.print(F("window:  "));
  Serial.println(config.runWindow.length() ? config.runWindow : "always");
  Serial.print(F("wallUTC: "));
  Serial.println(formatEpoch(schedulerWallEpoch()));
  Serial.print(F("shouldTx:"));
  Serial.println(schedulerShouldTx() ? F(" yes") : F(" no"));
  Serial.print(F("bat:     "));
  Serial.print(readBattery(), 2);
  Serial.println(F(" V"));
  Serial.print(F("temp:    "));
  Serial.print(readTemp(), 1);
  Serial.println(F(" C"));
}

// A command that keys the transmitter is one run of the RF gate (rfgate.h):
// when RF ends in the middle of it (the time of "arm" is up, the battery is at
// its cutoff), the carrier is off at once and the command ends there, whatever
// it was in the middle of. Between sendBegin() and sendEnd().
// Whoever types it wants it now: the slot and the run window do not count, as in
// a test from the web page. (Before 2.0.0-rc.20 "payload", "id", "tone", "play"
// and "random" sent nothing while those were closed, without a word.)
// Not "signal": it leaves the carrier on, on purpose, for as long as "arm"
// lasts.
// A fox that is on its own again does what its schedule says. The computer is
// gone by then, so the line was typed before that: one that still runs without RF
// ends there and does not cost the fox its slot; one that has its turn only then
// is sent inside the slot and the window, like everything that fox sends.
static bool typedMayGoOn() { return !rfPolicy().autonomous() || (!rfWithoutRf() && schedulerShouldTx()); }

static void sendBegin() {
  rfRunBegin(typedMayGoOn);
  payloadIgnoreSchedule(true);
}

static void sendEnd() {
  if (foxAbort()) {
    Serial.print(F("(stopped: "));
    Serial.print(rfExitWanted() != FOX_EXIT_NONE ? "the fox is about to restart" : rfStateText(rfPolicy().state()));
    Serial.println(F(")"));
  }
  payloadIgnoreSchedule(false);
  rfRunEnd();
}

// One line of the payload language, with the carrier on for as long as it takes.
static void sendLine(const String &line) {
  sendBegin();
  radioSignal();
  runPayload(line.c_str());
  radioNoSignal();
  sendEnd();
}

static void exec(String line) {
  line.trim();
  if (line.length() == 0)
    return;

  int sp = line.indexOf(' ');
  String head = sp < 0 ? line : line.substring(0, sp);
  String arg = sp < 0 ? String() : line.substring(sp + 1);
  arg.trim();

  // The provisioning bench. The answer is one line (ident.h).
  if (head == "!id" || head == "!ID") {
    identCommand(arg, Serial);
    return;
  }

  // On 80M (HF CW) hardware there is no PWM audio path, so these commands
  // have no effect. Refuse them loudly so users aren't surprised.
  if (bandDetected() == BAND_80M) {
    if (head == "play" || head == "random" || head == "tone" ||
        head == "pots" || head == "signal" || head == "nosignal") {
      Serial.print(F("not available on 80M: "));
      Serial.println(head);
      return;
    }
  }

  // Commands that key the transmitter run without RF while it is held off.
  if (head == "play" || head == "random" || head == "tone" || head == "pots" || head == "cw" ||
      head == "cwmsg" || head == "signal" || head == "id" || head == "payload") {
    rfGateTick();
    if (!rfPolicy().outputAllowed()) {
      Serial.print(F("("));
      Serial.print(rfStateText(rfPolicy().state()));
      Serial.println(F(" - running without RF; 'arm <seconds>' to transmit)"));
    }
  }

  if (head == "help" || head == "?") {
    help();
  } else if (head == "rf") {
    rfGateTick();
    rfLine();
  } else if (head == "arm") {
    long sec = arg.toInt();
    if (sec < 1 || sec > 600) {
      Serial.println(F("arm <seconds>: 1 to 600. The transmitter may then key with the computer attached."));
      Serial.println(F("Only with a dummy load or an antenna you are licensed to use."));
    } else {
      // Only while a computer is there (2.0.0-rc.20). This line may have waited behind a
      // long command and have its turn when the computer has gone: what ends "arm" at the
      // unplugging (rfpolicy.cpp) was over by then, and it lasted its whole time, up to ten
      // minutes, with txEnable off and outside the slot as well. Not hostSeen(): that still
      // counts the computer as there for ten seconds after it went.
      rfGateTick();
      if (!rfUsbHostActive())
        Serial.println(F("not armed: a computer must be attached, and awake."));
      else if (rfPolicy().armBench(millis(), (uint32_t)sec * 1000UL) == 0)
        Serial.println(F("arm does not exist in this bench firmware: RF only during an RF test from the web page."));
      rfGateTick();
      rfLine();
    }
  } else if (head == "disarm") {
    rfPolicy().disarm();
    radioNoSignal();
    rfGateTick();
    rfLine();
  } else if (head == "txenable") {
    if (arg != "on" && arg != "off") {
      Serial.print(F("txEnable is "));
      Serial.println(config.txEnable ? F("on") : F("off"));
    } else {
      String err;
      if (foxSetTxEnable(arg == "on", err))
        Serial.println(F("saved in config.txt - 'reboot' to apply"));
      else {
        Serial.print(F("not saved: "));
        Serial.println(err);
      }
    }
  } else if (head == "check") {
    checkConfig();
  } else if (head == "usbdisk") {
    String err;
    if (storageHandToComputer(err))
      Serial.println(F("the computer has the drive now; eject it there and the fox restarts"));
    else
      Serial.println(err);
  } else if (head == "bootloader") {
    Serial.println(F("restarting into UF2 update mode (config.txt and files are kept)..."));
    Serial.flush();
    delay(300);
    foxExit(FOX_EXIT_BOOTSEL);
  } else if (head == "ls") {
    if (!storageMine()) {
      Serial.println(F("the computer holds the SMARTFOX drive"));
      return;
    }
    Dir d = FatFS.openDir("/");
    uint32_t count = 0, total = 0;
    while (d.next()) {
      String name = d.fileName();
      uint32_t sz = d.fileSize();
      total += sz;
      count++;
      Serial.print("  ");
      // (no "%f": the firmware's printf has no floating point, numfmt.h)
      char num[16];
      if (sz < 1024) {
        Serial.printf("%6u B  ", (unsigned)sz);
      } else if (sz < 1024 * 1024) {
        fmtFixed(num, sizeof(num), sz / 1024.0, 1);
        Serial.printf("%6s KB ", num);
      } else {
        fmtFixed(num, sizeof(num), sz / 1048576.0, 2);
        Serial.printf("%6s MB ", num);
      }
      Serial.println(name);
    }
    char tot[16];
    fmtFixed(tot, sizeof(tot), total / 1024.0, 1);
    Serial.printf("%lu file%s, %s KB total\n", (unsigned long)count, count == 1 ? "" : "s", tot);
    Serial.println();
  } else if (head == "bat") {
    Serial.print(readBattery(), 3);
    Serial.println(F(" V"));
  } else if (head == "temp") {
    Serial.print(readTemp(), 2);
    Serial.println(F(" C"));
  } else if (head == "freq") {
    if (arg.length() == 0) {
      Serial.print(config.fmFreq);
      Serial.println(F(" MHz"));
    } else {
      double mhz = arg.toFloat();
      if (mhz > 0 && !freqInAnyBand(mhz)) {
        Serial.println(F("freq: outside the 80 m and 2 m bands"));
      } else if (mhz > 0 && !rfHwTune(mhzTextToCentiHz(arg))) {
        Serial.println(F("freq: with the correction this would be asked for outside the band"));
      } else if (mhz > 0) {
        config.fmFreq = arg;
        Serial.print(F("freq -> "));
        Serial.print(mhz, 4);
        Serial.println(F(" MHz"));
      } else {
        Serial.println(F("freq: bad value"));
      }
    }
  } else if (head == "play" || head == "random" || head == "tone") {
    sendLine(head + " " + arg);
  } else if (head == "pots") {
    String sub = arg;
    sub.trim();
    if (sub == "ring" || sub == "busy" || sub == "congestion") {
      sendBegin();
      radioSignal();
      if (sub == "ring")
        ring(3);
      else if (sub == "busy")
        busy(5);
      else
        congestion(15);
      audioIdle();
      radioNoSignal();
      sendEnd();
    } else
      Serial.println(F("pots: ring | busy | congestion"));
  } else if (head == "cw") {
    if (arg.length()) {
      sendBegin();
      radioText(arg);
      radioNoSignal();
      Serial.println();
      sendEnd();
    }
  } else if (head == "cwmsg") {
    int slot = arg.length() ? arg.toInt() : 1;
    sendBegin();
    bool wasOn = rfCarrierWanted();
    radioCwMsg(slot);
    if (!wasOn) // 2 m: the message ends, and with it the carrier it was sent on
      radioNoSignal();
    Serial.println();
    sendEnd();
  } else if (head == "msg") {
    // msg <slot>          → print current value of cwMessageN
    // msg <slot> <text>   → store new value (RAM only), no echo
    int sp2 = arg.indexOf(' ');
    int slot = (sp2 < 0 ? arg : arg.substring(0, sp2)).toInt();
    if (slot < 1 || slot > 3) {
      Serial.println(F("usage: msg <1|2|3> [text]"));
    } else if (sp2 < 0) {
      String *cur =
          slot == 1 ? &config.cwMessage1
                    : (slot == 2 ? &config.cwMessage2 : &config.cwMessage3);
      Serial.print(F("cwMessage"));
      Serial.print(slot);
      Serial.print(F(": "));
      Serial.println(*cur);
    } else {
      String text = arg.substring(sp2 + 1);
      if (slot == 1) config.cwMessage1 = text;
      else if (slot == 2) config.cwMessage2 = text;
      else config.cwMessage3 = text;
      Serial.print(F("cwMessage"));
      Serial.print(slot);
      Serial.print(F(" updated ("));
      Serial.print(text.length());
      Serial.println(F(" chars, RAM only)"));
    }
  } else if (head == "signal") {
    radioSignal();
  } else if (head == "nosignal") {
    radioNoSignal();
  } else if (head == "id") {
    sendBegin();
    runPayload("id");
    Serial.println();
    sendEnd();
  } else if (head == "time") {
    Serial.println(formatEpoch(schedulerWallEpoch()));
  } else if (head == "settime") {
    if (arg.length() == 0) {
      Serial.println(F("settime: need a timestamp (EPOCH / ISO8601 / RFC 822/1036/1123/2822/3339)"));
    } else {
      long long epoch = parseAnyTimestampToEpoch(arg);
      if (epoch < 0) {
        Serial.println(F("settime: could not parse timestamp"));
      } else {
        schedulerSetWallEpoch(epoch);
        Serial.print(F("wall clock set: "));
        Serial.println(formatEpoch(epoch));
      }
    }
  } else if (head == "payload") {
    Serial.println(F("running payload..."));
    sendBegin();
    // 2 m: the carrier is on when the payload starts, as in the field (main.cpp),
    // so one without "signal" is heard. Not on 80 m: there it is the key.
    if (cwKeying() == CW_KEY_TONE)
      radioSignal();
    runPayload(config.payload.c_str());
    radioNoSignal();
    sendEnd();
    Serial.println(F("payload done"));
  } else if (head == "slot") {
    // The scheduler's own setting, at once. config.txt is not touched.
    const int last = config.ardfCycleMin > 0 ? config.ardfCycleMin : 5;
    long n;
    if (arg.length() == 0) {
      Serial.print(F("ardfSlot is "));
      Serial.println(schedulerSlot());
    } else if (!parseInteger(arg, n) || n < 0 || n > last) {
      Serial.print(F("slot: 0 (off) to "));
      Serial.print(last);
      Serial.println(F(", the minutes of the cycle"));
    } else {
      config.ardfSlot = (int)n;
      schedulerSetSlot((int)n);
      Serial.print(F("ardfSlot -> "));
      Serial.println(schedulerSlot());
      Serial.println(F("(in use now, until the next start; save it in config.txt to keep it)"));
    }
  } else if (head == "status") {
    status();
  } else if (head == "modstat") {
    // What the MOD played last did (2.0.0-rc.19): figures only.
    modPrintStats(Serial);
  } else if (head == "initdisk") {
    if (storageOwner() != STORAGE_NONE) {
      Serial.println(F("initdisk is for a fox whose drive could not be used at start-up. This drive works."));
    } else if (arg != "ERASE") {
      Serial.print(F("drive: "));
      Serial.println(storageBootText(storageBootResult()));
      Serial.println(F("initdisk makes a new empty drive. Whatever is in the drive's flash now -"));
      Serial.println(F("settings, audio files, the 80 m override - is gone for good afterwards."));
      Serial.println(F("First save the whole flash with the fox in BOOTSEL mode (docs/provisioning.md)."));
      Serial.println(F("Then, to go ahead, type: initdisk ERASE"));
    } else {
      Serial.println(F("initdisk: making a new drive..."));
      Serial.flush();
      radioNoSignal(); // "signal" left on would stay on for as long as this takes
      bool ok = storageInitialize();
      Serial.println(ok ? F("done - restarting") : F("failed - nothing usable; see 'status'"));
      Serial.flush();
      delay(500);
      if (ok)
        foxExit(FOX_EXIT_RESTART);
    }
  } else if (head == "formatdisk" && arg != "yes") {
    Serial.println(F("formatdisk erases config.txt and every audio file. Type: formatdisk yes"));
  } else if (head == "formatdisk") {
    if (!storageMine()) {
      Serial.println(F("the computer holds the SMARTFOX drive"));
      return;
    }
    Serial.println(F("formatdisk: wiping filesystem in 3s..."));
    Serial.flush();
    radioNoSignal(); // as for initdisk
    delay(3000);
    FatFS.end();
    if (FatFS.format())
      Serial.println(F("format ok, rebooting..."));
    else
      Serial.println(F("format FAILED, rebooting anyway..."));
    Serial.flush();
    delay(200);
    foxExit(FOX_EXIT_RESTART);
  } else if (head == "reboot") {
    Serial.println(F("rebooting..."));
    delay(100);
    foxExit(FOX_EXIT_RESTART);
  } else if (head == "force80M" || head == "force80") {
    // Pin /force80.flag on FatFS (persists across reboots), wipe config.txt
    // so the 80M default is written on next boot, then reboot. For boards
    // without the GP17 band-detect strap. config.bak holds settings for the
    // other band: the update trigger must not bring those back.
    if (!storageMine()) {
      Serial.println(F("the computer holds the SMARTFOX drive"));
      return;
    }
    Serial.println(F("force80M: writing /force80.flag, config.txt kept as config-2m.old, rebooting..."));
    bandWriteForceFlag();
    FatFS.remove("/config-2m.old");
    FatFS.rename("/config.txt", "/config-2m.old");
    storageSetBackupAside(configDefaultText(bandDetected()));
    delay(200);
    foxExit(FOX_EXIT_RESTART);
  } else if (head == "unforce80M" || head == "unforce80" || head == "force2m") {
    // Remove force flag, wipe config, reboot → band falls back to GP17.
    if (!storageMine()) {
      Serial.println(F("the computer holds the SMARTFOX drive"));
      return;
    }
    Serial.println(F("unforce80M: removing /force80.flag, config.txt kept as config-80m.old, rebooting..."));
    bandRemoveForceFlag();
    FatFS.remove("/config-80m.old");
    FatFS.rename("/config.txt", "/config-80m.old");
    storageSetBackupAside(configDefaultText(bandDetected()));
    delay(200);
    foxExit(FOX_EXIT_RESTART);
  } else {
    Serial.print(F("? "));
    Serial.println(line);
  }
}

void cliBegin() {
  buf.reserve(128);
  Serial.println(F("CLI ready. Type 'help'."));
}

void cliTick() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r' || c == '\n') {
      if (buf.length() > 0) {
        String line = buf;
        buf = "";
        Serial.println();
        exec(line);
      }
    } else if (c == 0x7f || c == 0x08) {
      if (buf.length() > 0) {
        buf.remove(buf.length() - 1);
        Serial.print("\b \b");
      }
    } else if (c >= 0x20 && c < 0x7f) {
      if (buf.length() < 200) {
        buf += c;
        Serial.write(c);
      }
    }
  }
}

// SmartFOX - ARDF fox transmitter for 2 m (FM) and 80 m (CW)
// Copyright (c) 2025-2026 ON6URE - RF.Guru, MIT license
//
// Start-up order matters for what leaves the antenna: the transmitter output
// stays off until the RF gate (rfgate.cpp, rfpolicy.h) allows it, and the
// gate holds for the first seconds, while a computer is on the USB cable,
// and until transmitting has been enabled in config.txt.
#include "FS.h"
#include "Wire.h"
#include "band.h"
#include "batwatch.h"
#include "cli.h"
#include "config.h"
#include "demo_audio.h"
#include "cw.h"
#include "device.h"
#include "leds.h"
#include "net.h"
#include "payload.h"
#include "pots.h"
#include "pwm.h"
#include "rfgate.h"
#include "rtttl.h"
#include "scheduler.h"
#include "sensors.h"
#include "si5351.h"
#include "storage.h"
#include "txfreq.h"
#include "version.h"
#include <Arduino.h>
#include <FatFS.h>

Config config;

Si5351 si5351;
#define PLLB_FREQ 86865000000ULL
#define LED_PIN 11

static bool batCutoff = false;
static bool vhfPath = false;

static void setRadioFreq(uint64_t hz) {
  if (!rfHwTune(hz))
    Serial.println("[freq] not changed: with the correction that frequency would be asked for outside the band");
}

static bool rmRecursive(const String &path) {
  Dir d = FatFS.openDir(path.c_str());
  while (d.next()) {
    String name = d.fileName();
    String full = path;
    if (!full.endsWith("/"))
      full += "/";
    full += name;
    if (d.isDirectory())
      rmRecursive(full);
    else
      FatFS.remove(full.c_str());
  }
  if (path != "/")
    return FatFS.rmdir(path.c_str());
  return true;
}

static void cleanMacMetadata() {
  int removed = 0;
  Dir d = FatFS.openDir("/");
  while (d.next()) {
    String name = d.fileName();
    String full = "/" + name;
    bool isMeta = name.startsWith("._") || name == ".DS_Store" ||
                  name == ".Spotlight-V100" || name == ".Trashes" ||
                  name == ".fseventsd" || name == ".TemporaryItems" ||
                  name == ".apdisk";
    if (!isMeta)
      continue;
    if (d.isDirectory()) {
      if (rmRecursive(full))
        removed++;
    } else {
      if (FatFS.remove(full.c_str()))
        removed++;
    }
  }
  if (removed > 0) {
    Serial.print("Cleaned ");
    Serial.print(removed);
    Serial.println(" macOS metadata entries.");
  }
}

// ------------------------------------------- what the fox sends by itself
// The fox may transmit now: in the field, inside its slot and window. Asked
// at every look at the gate while the fox sends, so what it sends ends with
// the slot and not with the command it is in.
static bool fieldSlotOpen() { return rfPolicy().autonomous() && schedulerShouldTx(); }

static BatWatch battery;

// The same for a pass of the payload: also over when the battery has reached
// its cutoff, which is dealt with in batteryWatchdog().
static bool passMayGoOn() { return fieldSlotOpen() && !battery.cutoff(); }

// From the RF gate, at every look (rfgate.h): one sample when one is due, so
// the battery is watched during a long pass, an RF test and a command of the
// serial port as well. Nothing here waits or prints.
static void batteryTick() {
  uint32_t now = millis();
  if (batCutoff || !battery.wants(now))
    return;
  battery.sample(now, readBatteryRaw());
  // By itself the fox says so on the air first (batteryWatchdog()). Whatever
  // else has the output loses it at once.
  if (battery.cutoff() && !rfPolicy().autonomous())
    rfGateBatteryCutoff();
}

// At every look at the gate: the battery, and SOS of a fox with a fault, which goes on
// that way in the middle of a file or a telephone tone too. On a good fox the LED shows
// the key of the command that runs.
static void gateTick() {
  batteryTick();
  if (ledGetState() == LED_ERROR)
    ledTick();
}

// A word from the fox itself. Only where and while it may transmit; the
// carrier is off afterwards. False: not sent, or not to the end.
static bool announce(const char *text) {
  if (!fieldSlotOpen())
    return false;
  rfRunBegin(fieldSlotOpen);
  radioText(text);
  bool sent = !foxAbort();
  radioNoSignal();
  rfRunEnd();
  return sent;
}

static void batteryWatchdog() {
  if (batCutoff)
    return;
  // Here nothing else runs: a reading that is due is taken in one go (19 ms).
  while (battery.wants(millis())) {
    battery.sample(millis(), readBatteryRaw());
    delay(1);
  }
  if (battery.news()) {
    float v = battery.volts();
    Serial.print("[bat] reading: ");
    Serial.print(v, 2);
    Serial.println(" V");
    if (!battery.plausible()) {
      Serial.println("[bat] reading out of plausible range - watchdog skipped");
    } else if (battery.streak() > 0) {
      Serial.print("[bat] below cutoff (");
      Serial.print(v, 2);
      Serial.print(" V), streak ");
      Serial.print(battery.streak());
      Serial.println("/3");
    } else if (battery.low()) {
      if (battery.announceDue()) {
        Serial.print("BAT low: ");
        Serial.print(v, 2);
        Serial.println(" V");
      }
      ledSetState(LED_LOBAT);
    }
  }
  if (battery.cutoff()) {
    Serial.print("BAT cutoff: ");
    Serial.print(battery.volts(), 2);
    Serial.println(" V - shutting down RF.");
    radioNoSignal();
    // Announced on the air only by a fox that is transmitting anyway, in its
    // slot; outside it the fox goes silent without a word.
    announce("LOBAT CUT");
    rfGateBatteryCutoff();
    rfHwPowerDown();
    ledSetState(LED_ERROR);
    batCutoff = true;
    return;
  }
  // Due since the first low reading. Outside the slot it waits for the next
  // one: the frequency belongs to another fox until then.
  if (battery.announceDue() && fieldSlotOpen()) {
    if (announce("LOBAT"))
      battery.sent();
    ledSetState(LED_LOBAT);
  }
}

static void addBootIssue(const char *key, const char *text) {
  ConfigIssue i;
  i.level = ISSUE_ERROR;
  i.key = key;
  i.text = text;
  foxBootIssues().push_back(i);
}

static void enterBootloader() {
  Serial.println("Rebooting into UF2 bootloader...");
  Serial.flush();
  delay(500);
  // Returns only when the radio chip did not confirm that its output is
  // off (rfExitPrepare): then the fox starts normally.
  foxExit(FOX_EXIT_BOOTSEL);
}

// An update trigger that cannot be taken off the drive (2.0.0-rc.20). In update
// mode the fox has no drive, no web page and no serial port: nobody could take
// the trigger away, and every start would end there. So the fox starts, without
// transmitting, and says why. (Not with what it could make of config.txt: the
// trigger has no "txEnable", and a file without it means "on".)
static bool triggerStays(const String &why, const char *wayOut) {
  String text = why + ". Not transmitting, and no update mode. " + wayOut;
  Serial.println(text);
  addBootIssue("config", text.c_str());
  return false;
}

// A config.txt that the fox read, and refuses. The last settings that worked
// stay in config.bak, and the update trigger brings them back; but a fox that
// was told not to transmit must not transmit after that. A file that does not
// mention it, such as a mistyped trigger, changes nothing.
static void refusedConfig(const Config &c) {
  if (c.txEnableSeen)
    storageBackupTxOff(!c.txEnable);
}

// Reads config.txt into 'config'. Returns false when the fox has no usable
// configuration; it then stays silent. 'raw' is the text of a config.txt that
// was there and could be read: what config.bak may become, once setup() has
// found that the fox can work with it.
static bool loadConfig(bool fsOk, String &raw) {
  raw = "";
  BandMode band = bandDetected();
  configDefaults(config, band, false);
  if (!fsOk) {
    addBootIssue("drive", storageBootText(storageBootResult()));
    return false;
  }

  // Update trigger that leaves config.txt alone: a file "firmwareupdate.txt".
  if (FatFS.exists("/firmwareupdate.txt")) {
    Serial.println("Firmware update requested (firmwareupdate.txt).");
    if (!FatFS.remove("/firmwareupdate.txt"))
      return triggerStays("firmwareupdate.txt cannot be deleted (read-only?)", "Delete it on the SMARTFOX drive.");
    enterBootloader();
  }

  String text;
  bool exists = FatFS.exists(CONFIG_PATH);
  Serial.print("config.txt exists: ");
  Serial.println(exists ? "yes" : "no");
  if (exists && !storageReadConfig(text)) {
    Serial.println("Could not read config.txt (too large or unreadable) - left as it is.");
    addBootIssue("config", "config.txt cannot be read (larger than 16 KB?): not transmitting");
    storageReadConfigStart(text);
    Config c;
    configDefaults(c, band, false);
    configParse(text.c_str(), c);
    refusedConfig(c);
    return false;
  }
  String trimmed = text;
  trimmed.trim();
  Serial.print("config bytes: ");
  Serial.println(trimmed.length());

  if (trimmed == CONFIG_UPDATE_WORD) {
    // The old trigger: config.txt was overwritten with this one word. The
    // settings it held are brought back from config.bak when there is one.
    Serial.println("Firmware update requested.");
    String err;
    ConfigRestore restored = storageRestoreBackup(err, configTextTxOff);
    if (restored == ConfigRestore::NoBackup && !FatFS.remove(CONFIG_PATH)) {
      restored = ConfigRestore::Failed;
      err = "it cannot be deleted (read-only?)";
    }
    if (restored == ConfigRestore::Failed)
      return triggerStays("config.txt still holds the update trigger: " + err, "Make room on the drive and restart, or save a configuration on the web page.");
    if (restored == ConfigRestore::Restored)
      Serial.println("config.txt restored from config.bak.");
    else
      Serial.println("No config.bak: config.txt removed, defaults next start.");
    enterBootloader();
  }

  if (trimmed.length() == 0) {
    // No file, or an empty one: a new default for this band, with
    // transmitting disabled until it is enabled on purpose.
    Serial.println("Config missing/empty - writing default.");
    String def = configDefaultText(band);
    String err;
    if (!storageWriteDefault(def, err)) {
      Serial.print("ERR: cannot write config.txt: ");
      Serial.println(err);
      addBootIssue("config", "config.txt could not be written: not transmitting");
      return false;
    }
    configDefaults(config, band, true);
    configParse(def.c_str(), config);
    // A drive this start made from empty flash also gets the three small
    // demo audio files (2 m). A drive that existed is given nothing: the
    // web page offers them on request.
    if (band == BAND_2M && (storageBootResult() == SB_PROVISIONED || storageBootResult() == SB_INITIALIZED)) {
      for (size_t i = 0; i < DEMO_FILE_COUNT; i++) {
        bool written = false;
        String derr;
        storagePutIfAbsent(String(DEMO_FILES[i].name), DEMO_FILES[i].data, DEMO_FILES[i].size, written, derr);
      }
      Serial.println("Demo audio files written (demo.wav, demo.rtttl, demo.mod).");
    }
    return true;
  }

  configParse(trimmed.c_str(), config);
  if (config.payload.length() == 0) {
    // Before 2.0 such a file was replaced by the default. It is kept now.
    Serial.println("config.txt has no payload - left as it is, not transmitting.");
    addBootIssue("payload", "config.txt has no payload: not transmitting. Save a configuration on the web page, or delete config.txt for the default.");
    refusedConfig(config);
    return false;
  }
  raw = text;
  return true;
}

void setup() {
  bool silenced = rfHwSilenceEarly(); // see rfgate.h: not on a fox that was just switched on
  ledBegin(LED_PIN);
  rfGateBegin();

  delay(2000);
  Serial.println("[boot] SmartFOX " SMARTFOX_VERSION " starting");
  if (!silenced)
    Serial.println("[boot] the radio chip did not confirm 'output off' at start-up (checked again after its set-up)");
  bool fsOk = storageBegin();
  if (!fsOk)
    ledSetState(LED_ERROR);
  else
    cleanMacMetadata();

  // Detect band AFTER FatFS is up so we can also check /force80.flag.
  bandBegin();

  String configText;
  bool loaded = loadConfig(fsOk, configText);
  if (!loaded) {
    Serial.println("No usable configuration: RF stays off.");
    ledSetState(LED_ERROR);
  }
  bool sane = loaded && configRfSane(config, foxBootIssues());
  if (loaded && !sane) {
    Serial.println("config.txt asks for a frequency outside the amateur bands: RF stays off.");
    refusedConfig(config);
  }
  // config.bak follows config.txt only when the fox can work with it. An
  // edit it has to refuse must not replace the last settings that did work.
  // (After a save on the fox storageSaveConfig() has done this already.)
  if (sane && configText.length())
    storageBackupConfig(configText, configDefaultText(bandDetected()));
  rfGateSetConfig(config.txEnable, sane);

  // Every USB interface back to back, so the computer sees the fox come
  // back once: serial port, drive, network.
  Serial.println("[boot] starting USB drive and network");
  Serial.flush();
  delay(200);
  storageUsbBegin();
  netBegin();
  // CDC disconnects and comes back; wait so the host tty reattaches before
  // further boot logs.
  delay(5000);
  Serial.println("[boot] USB up");

  pinMode(3, OUTPUT);
  digitalWrite(3, HIGH);
  Wire1.setSDA(26);
  Wire1.setSCL(27);
  delay(10);

  Serial.println("[boot] si5351 init");
  int32_t fmOffset = config.fmOffset.toInt();
  bool i2c_found = si5351.init(SI5351_CRYSTAL_LOAD_0PF, 250000000, fmOffset);
  if (!i2c_found)
    Serial.println("Si5351 not found on I2C bus!");

  // Output disable is a separate register and survives the reset below.
  si5351.output_enable(SI5351_CLK0, 0);
  si5351.reset();
  si5351.output_enable(SI5351_CLK0, 0);

  double freqMHz = config.fmFreq.toFloat();
  uint64_t freqHz = mhzTextToCentiHz(config.fmFreq);
  // The 2 m correction of this start: what config.txt says (or stands for
  // without the key). Not a usable number: none, and the configuration
  // check keeps the transmitter off.
  {
    long off = 0;
    if (!configTxOffset(config, off))
      off = 0;
    rfHwSetTxOffsetHz(off);
  }

  // Frequency < 30 MHz -> HF (80M) path: direct OOK CW, strong drive, no VCXO.
  // Frequency >= 30 MHz -> VHF (2M) path: VCXO FM modulation via pin-15 sidetone.
  bool hfMode = (freqMHz > 0.0 && freqMHz < 30.0);
  vhfPath = !hfMode;
  if (hfMode) {
    Serial.println("[si5351] HF CW mode (direct keying, 8 mA)");
    si5351.drive_strength(SI5351_CLK0, SI5351_DRIVE_8MA);
    cwSetKeying(CW_KEY_OUTPUT);
  } else {
    Serial.println("[si5351] VHF FM mode (VCXO + sidetone, 2 mA)");
    si5351.set_ms_source(SI5351_CLK0, SI5351_PLLB);
    si5351.pll_reset(SI5351_PLLB);
    si5351.set_vcxo(PLLB_FREQ, 50);
    si5351.drive_strength(SI5351_CLK0, SI5351_DRIVE_2MA);
    cwSetKeying(CW_KEY_TONE);
  }
  // Tuned, output off. Before 2.0 the carrier came on here.
  rfHwPrepare(freqHz);
  for (int i = 1; i <= 7; i++)
    si5351.set_clock_pwr((si5351_clock)i, 0);

  Serial.println("[boot] sensors");
  sensorsBegin();

  Serial.println("[boot] scheduler");
  ScheduleConfig sc;
  sc.ardfSlot = config.ardfSlot;
  sc.ardfCycleMin = config.ardfCycleMin > 0 ? config.ardfCycleMin : 5;
  sc.idIntervalMin = config.idIntervalMin;
  sc.idCallsign = config.idCallsign;
  sc.runWindow = config.runWindow;
  sc.freqList = config.fmFreqList;
  sc.freqCycleSec = config.freqCycleSec;
  sc.currentTime = config.currentTime;
  schedulerBegin(sc, setRadioFreq);

  randomSeed(micros());

  battery.begin(config.batLowVolts, config.batCutoffVolts);
  rfTickHook(gateTick);

  Serial.println("[boot] cli");
  foxServiceHook(netTick);
  cliBegin();
  if (loaded)
    ledSetState(LED_IDLE);
  Serial.print("[boot] done - SmartFOX");
  Serial.print(bandDetected() == BAND_80M ? "80M " : "2M ");
  Serial.println(rfStateText(rfGateTick()));
  netPrintStatus(Serial);
}

// The slot is open: the payload, pass after pass, as one run of the RF gate
// (rfgate.h). It ends with the slot or the window, when a computer is plugged
// in, at the battery's cutoff, or after a pass when a "LOBAT" is due; in the
// middle of a command if need be. The carrier is off when it returns: it is
// switched on here, while the slot is open, and nowhere else.
static void runField(bool &carrierDue) {
  if (ledGetState() == LED_OFF_SCHED)
    ledSetState(LED_IDLE);
  rfRunBegin(passMayGoOn);
  // 2 m: as before 2.0, the carrier is on when the payload starts, so a
  // payload without "signal" is still heard. In every slot, not only in the
  // first one after start-up. From one pass to the next it stays as the
  // payload left it.
  if (carrierDue && vhfPath)
    radioSignal();
  do {
    uint32_t t0 = millis();
    runPayload(config.payload.c_str());
    if (millis() == t0)
      foxDelay(2); // a payload that takes no time at all
    schedulerTick();
    ledTick();
  } while (!foxAbort() && !battery.announceDue());
  // Interrupted for a "LOBAT": the next pass goes on where this one was.
  carrierDue = foxAbort() || radioCarrierDue();
  radioNoSignal();
  rfRunEnd();
}

void loop() {
  static RfState lastState = RF_HOLD_BOOT;
  static bool carrierDue = true; // 2 m: the next pass starts with the carrier on
  static bool hostWasSeen = false;

  ledTick();
  cliTick();
  schedulerTick();
  batteryWatchdog();
  netTick();
  foxTick();

  RfState state = rfGateTick();
  if (state != lastState) {
    Serial.print("[rf] ");
    Serial.println(rfStateText(state));
    // Nothing is switched on here. Whether the fox may transmit now is for
    // the schedule to say, and when the computer had the drive the fox first
    // restarts to read it again (below).
    if (!rfPolicy().outputAllowed()) {
      // radioNoSignal() asks for the idle LED. The error pattern (battery
      // cutoff, or a start that failed) is there until the fox is switched off:
      // here, and for everybody else in ledSetState().
      const bool fault = ledGetState() == LED_ERROR;
      radioNoSignal();
      if (fault)
        ledSetState(LED_ERROR);
    }
    lastState = state;
    carrierDue = true;
  }

  bool hostActive = rfUsbHostActive();
  storageTick(hostActive, netHostUp(), config.usbDisk);
  // The cable is out again and the computer had the drive: restart, so the
  // fox mounts what the computer wrote before it goes on the air.
  if (rfPolicy().hostSeen())
    hostWasSeen = true;
  else if (hostWasSeen) {
    hostWasSeen = false;
    if (storageOwner() == STORAGE_COMPUTER) {
      Serial.println("[usb] computer gone, the drive was with it - restarting");
      Serial.flush();
      foxExit(FOX_EXIT_RESTART);
    }
  }

  if (batCutoff) {
    delay(200);
    return;
  }

  if (foxTestPending()) {
    foxTestRun();
    return;
  }

  if (state != RF_ARMED_FIELD) {
    // Held, or armed by hand from the CLI: the payload does not run by
    // itself. Short sleep so the web page stays quick.
    delay(2);
    return;
  }

  if (!schedulerShouldTx()) {
    // Said every time round, not once per closed slot (before 2.0.0-rc.20):
    // whatever asked for the carrier in the meantime does not keep it.
    rfCarrier(false);
    carrierDue = true;
    if (ledGetState() != LED_LOBAT && ledGetState() != LED_ERROR)
      ledSetState(LED_OFF_SCHED);
    if (config.sleepBetweenSlots) {
      unsigned long s = schedulerSlotEndsInMs();
      unsigned long d = s > 5000 ? 1000 : 200;
      delay(d);
    } else {
      delay(200);
    }
    return;
  }

  runField(carrierDue);
}

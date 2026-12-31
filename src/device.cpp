#include "device.h"
#include "band.h"
#include "cw.h"
#include "ident.h"
#include "leds.h"
#include "net.h"
#include "numfmt.h"
#include "payload.h"
#include "pwm.h"
#include "radiocw.h"
#include "rfgate.h"
#include "scheduler.h"
#include "sensors.h"
#include "storage.h"
#include "txfreq.h"
#include <FatFS.h>

static ConfigIssues bootIssues;
static bool restartNeeded = false;
static unsigned long restartAt = 0;

static String testKind;
static uint32_t testSeconds = 0;
static uint32_t fullPassMs = 0; // the natural time of the last RF test, as worked out before it
static bool testPending = false;
static bool testRunning = false;
static String testText;
static bool testRf = false;
static File readFile;
// The RF test asked for last, for the status (FoxStatus::rfLast*).
static bool lastAny = false, lastStarted = false;
static String lastKind, lastWhy;
static uint32_t lastKeyed = 0;
static String testFile, lastFile; // kind "file": the audio file it sends
static bool lastProg = false;     // the last RF test played a compiled program
// Least free memory seen at the start of a step of the last RF test (a MOD
// is held in memory whole; the web page needs its share next to it).
static uint32_t heapMin = 0;
static void noteHeap() {
  uint32_t h = (uint32_t)rp2040.getFreeHeap();
  if (heapMin == 0 || h < heapMin)
    heapMin = h;
}

ConfigIssues &foxBootIssues() { return bootIssues; }
void foxMarkSaved() { restartNeeded = true; }
bool foxRestartNeeded() { return restartNeeded; }
const String &foxTestKind() { return testKind; }
bool foxTestPending() { return testPending; }

bool foxRfTestBusy() { return (testPending || testRunning) && testRf; }

void foxRestartRequest() {
  // Let the answer reach the browser first.
  restartAt = millis() + 800;
  if (restartAt == 0)
    restartAt = 1;
}

// Every way the firmware itself leaves: restart, or UF2 update mode. The last
// thing the radio chip is told is "output off", and where the transmitter may
// have been on (rfExitGuarded) the chip must first confirm it (rfExitPrepare);
// if it does not, the fox stays where it is. Returns only when refused.
bool foxExit(FoxExitKind kind) {
  if (!rfExitPrepare()) {
    rfExitClear();
    Serial.println(F("[exit] REFUSED: the radio chip did not confirm that its output is off."));
    Serial.println(F("[exit] Keep the dummy load connected and remove power."));
    return false;
  }
  Serial.flush();
  if (kind == FOX_EXIT_BOOTSEL)
    reset_usb_boot(0, 0);
  else
    rp2040.reboot();
  while (true)
    ;
}

void foxTick() {
  // Asked for from a USB callback while the exits are guarded: the 1200
  // baud "touch", the computer ejecting the drive.
  FoxExitKind want = rfExitWanted();
  if (want != FOX_EXIT_NONE && !testRunning) {
    Serial.println(want == FOX_EXIT_BOOTSEL ? F("[exit] update mode asked for over USB") : F("[exit] restart asked for over USB"));
    foxExit(want);
    return;
  }
  if (restartAt && (long)(millis() - restartAt) >= 0) {
    restartAt = 0;
    Serial.println(F("restarting..."));
    Serial.flush();
    delay(50);
    foxExit(FOX_EXIT_RESTART);
  }
}


bool foxTestRf() { return testRunning && testRf; }

// (Asked for and not begun yet: there is no silence to end, and the page that
// asked must not be told that its test is over.)
bool foxTestKeepAlive() { return (testPending && testRf) || rfTestKeepAlive(); }

bool foxTestRequest(const String &kind, uint32_t seconds, const String &text, bool rf, String &err) {
  if (testPending || testRunning) {
    err = "a test is running already";
    return false;
  }
  if (audioBusy || storageUploading()) {
    err = "the fox is busy";
    return false;
  }
  if (rf) {
    // An RF test. Everything the policy will ask for when the test starts
    // is asked for now, so the page gets the reason.
    if (storageOwner() != STORAGE_FOX) {
      err = "the fox does not hold its drive: no RF test";
      return false;
    }
    if (!rfTestCapable()) {
      err = rfTestRefusalText(rfPolicy().state() == RF_HOLD_INHIBIT ? RFR_INHIBIT : RFR_NOT_BENCH);
      return false;
    }
    // Callsign, the CW messages, or a payload that compiles to keyed CW,
    // tones and pauses: the paths with a known stop time.
    // "file": one audio file of the drive, by its exact name (text). To the
    // policy and the player it is a payload of one step.
    bool oneFile = kind == "file";
    RfTestKind rk = oneFile ? RFK_PAYLOAD : rfTestKindOf(kind.c_str());
    if (rk == RFK_NONE) {
      err = rfTestRefusalText(RFR_KIND);
      return false;
    }
    // The radio chip is tuned to a frequency of this fox's band (a "freq"
    // step of an earlier run may have left it anywhere in the bands).
    if (!freqInBand((double)rfHwTunedCentiHz() / 1e8, bandDetected())) {
      err = "the fox is not tuned to a frequency of its band: restart it first";
      return false;
    }
    if (!rfOffConfirmed()) {
      err = rfTestRefusalText(RFR_HW);
      return false;
    }
    if (!rfHwTuneOk()) {
      err = "the radio chip is not on a usable frequency (transmitter correction): restart the fox first";
      return false;
    }
    if (restartAt || rfExitWanted() != FOX_EXIT_NONE) {
      err = "the fox is about to restart";
      return false;
    }
    RfState now = rfGateTick();
    RfTestRefusal r = (now == RF_HOLD_MANUAL || now == RF_HOLD_USB) ? (rfUsbHostActive() ? RFR_OK : RFR_NO_HOST)
                      : now == RF_HOLD_BOOT ? RFR_BOOT
                      : now == RF_HOLD_BATTERY ? RFR_BATTERY
                      : now == RF_HOLD_CONFIG ? RFR_CONFIG
                      : now == RF_ARMED_BENCH ? RFR_ARMED
                      : (now == RF_HOLD_DRYRUN || now == RF_ARMED_TEST) ? RFR_BUSY : RFR_NO_HOST;
    if (r != RFR_OK) {
      err = rfTestRefusalText(r);
      return false;
    }
    // No time comes from the page (2.0.0-rc.16): what is sent is sent to
    // its end, under the bound worked out below from what will be sent.
    if (seconds != 0) {
      err = "an RF test takes no time from the page: nothing was started";
      return false;
    }
    RfProgram prog;
    if (rk == RFK_PAYLOAD) {
      // Compiled now, with the carrier off: the test itself reads no text
      // and no sensor. Anything an RF test cannot send: refused.
      // Audio files: what is on the drive now; "random" is decided here;
      // every file the pass will play is opened, its header read and its
      // length taken from the file itself.
      std::vector<StorageFile> have;
      std::vector<RfFile> files;
      bool listed = storageList(have);
      for (size_t i = 0; i < have.size(); i++) {
        RfFile f;
        f.name = have[i].name;
        f.size = have[i].size;
        files.push_back(f);
      }
      if (oneFile) {
        if (!listed) {
          err = "the fox does not hold its drive: no RF test";
          return false;
        }
        if (!rfProgramForFile(text, bandDetected(), files, prog, err))
          return false;
      } else if (!rfProgramCompile(text, config, bandDetected(), readTemp(), readBattery(), prog, err, listed ? &files : nullptr,
                                   (uint32_t)micros()))
        return false;
      for (size_t i = 0; i < prog.files.size(); i++) {
        String why;
        if (!audioFileCheck(prog.files[i], why)) {
          err = String("\"") + prog.files[i].substring(1) + "\" cannot be played: " + why;
          return false;
        }
        uint64_t ms = 0;
        if (!audioFilePlayMs(prog.files[i], ms, why) || ms == 0) {
          err = String("\"") + prog.files[i].substring(1) + "\": its length cannot be told (" + why + "): not sent";
          return false;
        }
        prog.fileMs.push_back(ms);
        rfGateTick();
      }
    }
    // The bound of this transmission, from what will be sent. None can be
    // given: refused here, with the carrier off; nothing is shortened.
    RfBound bound;
    if (!rfTestBound(rk, config, rk == RFK_PAYLOAD ? &prog : nullptr, bound, err))
      return false;
    seconds = bound.seconds;
    fullPassMs = bound.passMs;
    if (rk == RFK_PAYLOAD)
      rfTestStage(prog);
    testKind = kind;
    testFile = oneFile ? text : String();
    testText = "";
    testSeconds = seconds;
    testRf = true;
    testPending = true;
    return true;
  }
  RfState s = rfPolicy().state();
  if (s == RF_ARMED_FIELD || s == RF_ARMED_BENCH) {
    err = "the transmitter is armed: tests without RF run only while it is held off";
    return false;
  }
  if (s == RF_HOLD_BATTERY) {
    err = "the battery is below its cutoff voltage";
    return false;
  }
  if (seconds < 1)
    seconds = 1;
  if (seconds > RF_DRYRUN_MAX_MS / 1000)
    seconds = RF_DRYRUN_MAX_MS / 1000;
  testKind = kind;
  testText = text;
  testRf = false;
  testSeconds = seconds;
  testPending = true;
  return true;
}

void foxTestStop() {
  if (testPending) {
    // Asked for, not started yet: nothing was sent, nothing will be.
    if (testRf)
      rfTestUnstage();
    testRf = false;
    testKind = "";
    testPending = false;
  }
  if (testRunning && testRf)
    rfTestStop(RFT_STOPPED); // output off now; the running step returns
  else if (testRunning)
    rfDryRunStop(); // the running step sees foxAbort() and returns
}

void foxTestRun() {
  if (!testPending)
    return;
  testPending = false;
  if (testRf) {
    // An RF test. Its own short path: the policy grants one kind of test,
    // rfTestPlay() sends exactly that one. The payload interpreter, audio
    // files and the schedule are not on this path. Nothing is written to
    // the serial port between the grant and the end.
    RfTestKind k = testKind == "file" ? RFK_PAYLOAD : rfTestKindOf(testKind.c_str());
    Serial.print(F("[test] RF test: "));
    Serial.println(testKind);
    Serial.flush();
    lastAny = true;
    lastKind = testKind;
    lastStarted = false;
    lastWhy = "";
    lastKeyed = 0;
    lastProg = k == RFK_PAYLOAD;
    lastFile = testFile;
    heapMin = 0;
    cwKeyedReset();
    // The grant starts here and nowhere else. Refused: nothing runs.
    RfTestRefusal r = rfTestStart(k, testSeconds);
    if (r != RFR_OK) {
      // The page was told "accepted" a moment ago: it reads this in the status.
      lastWhy = rfTestRefusalText(r);
      Serial.print(F("[test] RF test refused: "));
      Serial.println(rfTestRefusalText(r));
      rfTestUnstage();
      testRf = false;
      testKind = "";
      return;
    }
    testRunning = true;
    lastStarted = true;
    rfTestStepHook(noteHeap);
    noteHeap();
    rfTestPlay();
    audioIdle();
    rfTestStop(RFT_DONE); // keeps the reason if it ended earlier by itself
    rfTestRunEnded();
    lastKeyed = cwKeyed();
    {
      RfTestReport rp = rfTestReport();
      Serial.print(F("[test] carrier on "));
      Serial.print(rp.carrierMs);
      Serial.print(F(" ms, Morse elements keyed "));
      Serial.print(lastKeyed);
      Serial.print(F(", radio chip at switch-on: "));
      Serial.println(rp.chip == RFC_ON ? F("output on") : rp.chip == RFC_OFF ? F("OUTPUT NOT ON") : rp.chip == RFC_UNREAD ? F("NO ANSWER") : F("never switched on"));
    }
    rfTestUnstage();
    Serial.print(F("[test] RF test "));
    Serial.println(rfTestEndText(rfPolicy().rfTestEnd()));
    if (!rfOffConfirmed())
      Serial.println(F("[test] THE RADIO CHIP DID NOT CONFIRM THAT ITS OUTPUT IS OFF: remove power"));
    testRf = false;
    testRunning = false;
    testKind = "";
    return;
  }
  if (!rfDryRunStart(testSeconds))
    return;
  testRunning = true;
  Serial.print(F("[test] "));
  Serial.print(testKind);
  Serial.println(F(" without RF"));
  payloadIgnoreSchedule(true);
  if (testKind == "led") {
    LEDState before = ledGetState();
    ledSetState(LED_BOOT);
    while (!foxAbort()) {
      ledTick();
      foxService();
      delay(10);
    }
    ledSetState(before);
  } else if (testKind == "cwmsg1") {
    radioCwMsg(1);
  } else if (testKind == "cwmsg2") {
    radioCwMsg(2);
  } else if (testKind == "cwmsg3") {
    radioCwMsg(3);
  } else if (testKind == "id") {
    runPayload("id");
  } else if (testKind == "payload") {
    runPayload(config.payload.c_str());
  } else if (testKind == "text") {
    runPayload(testText.c_str());
  }
  testText = "";
  payloadIgnoreSchedule(false);
  radioNoSignal();
  audioIdle();
  rfDryRunStop();
  rfTestRunEnded();
  testRf = false;
  testRunning = false;
  testKind = "";
  Serial.println(F("[test] done"));
}

bool foxSetTxEnable(bool on, String &err) {
  String text;
  if (!storageReadConfig(text)) {
    err = "config.txt cannot be read (is the drive with the computer?)";
    return false;
  }
  Config c;
  configDefaults(c, bandDetected(), false);
  configParse(text.c_str(), c);
  c.txEnable = on;
  if (on) {
    ConfigIssues is;
    if (!configValidate(c, bandDetected(), is)) {
      for (size_t i = 0; i < is.size(); i++)
        if (is[i].level == ISSUE_ERROR) {
          err = is[i].key + ": " + is[i].text;
          break;
        }
      return false;
    }
  }
  // Off is also saved in a config.txt that start-up (main.cpp) refuses. That one
  // must not become config.bak.
  ConfigIssues why;
  const bool works = on || (c.payload.length() > 0 && configRfSane(c, why));
  const String next = configSerialize(c, bandDetected()), def = configDefaultText(bandDetected());
  if (!(works ? storageSaveConfig(next, def, err) : storageSaveRefused(next, def, err)))
    return false;
  foxMarkSaved();
  return true;
}

class RealDevice : public FoxDevice {
public:
  void status(FoxStatus &s) override {
    s.band = bandDetected();
    s.bandForced = bandForced();
    s.bandStrap = bandStrapLow();
    s.chip = identChip();
    s.serial = identSerial();
    s.uptimeSec = millis() / 1000;
    // Not measured while an RF test runs: the battery reading takes some
    // 20 ms of waiting, which an audio file playing would not survive.
    static float lastBat = 0, lastTemp = 0;
    static bool measured = false;
    if (!measured || !(testRunning && testRf)) {
      lastBat = readBattery();
      lastTemp = readTemp();
      measured = true;
    }
    s.batV = lastBat;
    s.tempC = lastTemp;
    s.epoch = schedulerWallEpoch();
    s.inSchedule = schedulerShouldTx();
    s.rf = rfPolicy().state();
    s.benchLeftMs = rfPolicy().benchLeftMs(millis());
    StorageOwner o = storageOwner();
    s.storage = o == STORAGE_FOX ? "fox" : (o == STORAGE_COMPUTER ? "computer" : "none");
    // During an RF test the status is served from inside the keying code:
    // nothing that reads the drive then, the last figures are shown.
    static uint32_t fsTotal = 0, fsUsed = 0;
    if (!foxRfTestBusy()) {
      fsTotal = fsUsed = 0;
      storageInfo(fsTotal, fsUsed);
    }
    s.fsTotal = fsTotal;
    s.fsUsed = fsUsed;
    s.busy = audioBusy || testRunning || testPending;
    s.testKind = testKind;
    s.testFile = ((testRunning || testPending) && testRf && testKind == "file") ? testFile : String();
    s.rfPassMs = fullPassMs;
    s.testLeftMs = !testRunning ? 0 : testRf ? rfPolicy().rfTestLeftMs(millis()) : rfPolicy().dryRunLeftMs(millis());
    s.rfTestCapable = rfTestCapable();
    s.rfManual = rfManualOnly();
    {
      char b[24];
      s.txFreq = fmtFixed(b, sizeof(b), (double)rfHwTunedCentiHz() / 1e8, 4) ? b : "";
    }
    s.txNominalCentiHz = rfHwTunedCentiHz();
    s.txSetCentiHz = rfHwSetpointCentiHz();
    s.txOffsetHz = rfHwTxOffsetHz();
    s.txTuneOk = rfHwTuneOk();
    s.testRf = (testRunning || testPending) && testRf;
    s.rfTestEnd = rfPolicy().rfTestEnd();
    s.rfLastAny = lastAny;
    s.rfLastKind = lastKind;
    s.rfLastStarted = lastStarted;
    s.rfLastWhy = lastWhy;
    if (lastAny)
      s.rfLastFile = lastFile;
    if (lastStarted) {
      s.rfLastKeeps = rfPolicy().rfKeeps();
      s.rfLastKeepGapMs = rfPolicy().rfKeepGapMs();
      s.rfLastKeepAgeMs = rfPolicy().rfKeepAgeMs(millis());
      if (lastProg) {
        RfProgress pg = rfTestProgress();
        s.rfLastStep = pg.step;
        s.rfLastSteps = pg.steps;
        s.rfLastOp = pg.op;
      }
      s.rfLastHeapMin = heapMin;
      RfTestReport rp = rfTestReport();
      s.rfLastCarrierMs = rp.carrierMs;
      s.rfLastCarrierOns = rp.carrierOns;
      s.rfLastKeyed = testRunning && testRf ? cwKeyed() : lastKeyed;
      s.rfLastChip = rp.chip;
      s.rfLastStat = rp.stat;
    }
    s.rfOffConfirmed = rfOffConfirmed();
    {
      RfChipInfo ci = rfChipInfo();
      s.rfCtlSet = ci.ctlSet;
      s.rfCtlNow = ci.ctlNow;
      s.rfOffAgain = ci.offAgain;
    }
    s.heapFree = rp2040.getFreeHeap();
    s.restartNeeded = restartNeeded;
  }
  const Config &running() override { return config; }
  const ConfigIssues &bootIssues() override { return ::bootIssues; }
  bool listFiles(std::vector<FoxFile> &out) override {
    std::vector<StorageFile> files;
    if (!storageList(files))
      return false;
    for (size_t i = 0; i < files.size(); i++) {
      FoxFile f;
      f.name = files[i].name;
      f.size = files[i].size;
      out.push_back(f);
    }
    return true;
  }
  bool readConfigText(String &out) override { return storageReadConfig(out); }
  bool saveConfigText(const String &text, String &err) override {
    if (!storageSaveConfig(text, configDefaultText(bandDetected()), err))
      return false;
    foxMarkSaved();
    return true;
  }
  bool setClock(long long epoch, String &err) override {
    // Never while a test runs or waits to run: the clock is the fox's
    // schedule, and an RF test serves nothing but its status and Stop.
    if (testPending || testRunning) {
      err = "a test is running: the clock is not changed now";
      return false;
    }
    schedulerSetWallEpoch(epoch);
    return true;
  }
  bool startTest(const String &kind, uint32_t seconds, const String &text, bool rf, String &err) override {
    return foxTestRequest(kind, seconds, text, rf, err);
  }
  bool testKeepAlive() override { return foxTestKeepAlive(); }
  uint32_t randomWord() override { return rp2040.hwrand32(); }
  bool presetIds(std::vector<String> &ids) override { return storagePresetIds(ids); }
  bool presetGet(const String &id, String &raw) override { return storagePresetRead(id, raw); }
  bool presetPut(const String &id, const String &raw, String &err) override { return storagePresetWrite(id, raw, err); }
  bool presetDel(const String &id) override { return storagePresetRemove(id); }
  bool putIfAbsent(const String &name, const uint8_t *data, size_t n, bool &written, String &err) override {
    return storagePutIfAbsent(name, data, n, written, err);
  }
  void stopTest() override { foxTestStop(); }
  bool rfTestBusy() override { return foxRfTestBusy(); }
  bool restart(String &err) override {
    // Not while an RF test runs: Stop first. (Every restart also goes
    // through foxExit(), which ends a test and checks the radio chip.)
    if (foxRfTestBusy()) {
      err = "an RF test is running: stop it first";
      return false;
    }
    foxRestartRequest();
    return true;
  }
  bool usbDisk(String &err) override {
    if (testRunning || testPending) {
      err = "a test is running";
      return false;
    }
    return storageHandToComputer(err);
  }
  bool fileBegin(const String &name, uint32_t size, String &err) override {
    return storageUploadBegin(name, size, err);
  }
  bool fileWrite(const uint8_t *data, size_t n) override { return storageUploadWrite(data, n); }
  bool fileCheck(String &why) override { return storageUploadCheck(why); }
  bool fileCommit(String &err) override { return storageUploadCommit(err); }
  void fileAbort() override { storageUploadAbort(); }
  bool fileRemove(const String &name, String &err) override {
    (void)err;
    return storageRemove(name);
  }
  bool fileOpen(const String &name, uint32_t &size) override {
    if (!storageMine())
      return false;
    String path = "/" + name;
    readFile = FatFS.open(path.c_str(), "r");
    if (!readFile)
      return false;
    size = readFile.size();
    return true;
  }
  int fileRead(uint8_t *buf, size_t n) override { return readFile ? readFile.read(buf, n) : -1; }
  void fileClose() override {
    if (readFile)
      readFile.close();
  }
};

FoxDevice &foxDevice() {
  static RealDevice d;
  return d;
}

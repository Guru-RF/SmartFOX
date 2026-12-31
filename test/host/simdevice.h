// A fox for the host: implements FoxDevice in memory, so the real HTTP and
// API code can be tested and the real web page can be opened in a browser
// without hardware. Synthetic data only.
#pragma once
#include "txfreq.h"
#include "api.h"
#include "rfprogram.h"
#include "audiodur.h"
#include "filecheck.h"
#include "mod.h"
#ifdef SIM_MICROMOD
extern "C" {
#include "micromod.h"
}
#endif
#include <map>
#include <string>

class SimDevice : public FoxDevice {
public:
  BandMode band = BAND_2M;
  bool forced = false;
  std::string serial; // the serial number, as ident.cpp holds it
  Config cfg;
  ConfigIssues issues;
  std::map<std::string, std::string> files; // name -> content, config.txt included
  std::string storage = "fox";
  uint32_t fsTotal = 1500000;
  bool busy = false;
  RfState rf = RF_HOLD_USB;
  long long epoch = -1; // as it was set
  unsigned long epochAt = 0;
  bool restartNeeded = false;
  int restarts = 0;
  std::string testKind;
  uint32_t testLeftMs = 0;
  // upload in progress
  bool upActive = false;
  std::string upName, upData;
  uint32_t upSize = 0;
  int aborts = 0;
  // download
  std::string rdData;
  size_t rdOff = 0;
  bool failWrites = false;
  float batV = 3.92f, tempC = 24.5f; // NaN: no valid reading

  explicit SimDevice(BandMode b) : band(b) {
    configDefaults(cfg, band, true);
    String def = configDefaultText(band);
    configParse(def.c_str(), cfg);
    files["config.txt"] = def.c_str();
  }

  uint32_t used() const {
    uint32_t n = 0;
    for (auto &f : files)
      n += (uint32_t)f.second.size();
    for (auto &p : presets)
      n += (uint32_t)p.second.size();
    return n + (uint32_t)upData.size();
  }

  void status(FoxStatus &s) override {
    tick();
    s.band = band;
    s.bandForced = forced;
    s.bandStrap = (band == BAND_80M && !forced);
    s.chip = "SIM0000000000000";
    s.serial = serial.c_str();
    s.uptimeSec = 123;
    s.batV = batV;
    s.tempC = tempC;
    s.epoch = epoch < 0 ? epoch : epoch + (long long)((unsigned long)(millis() - epochAt) / 1000); // the clock runs
    s.inSchedule = true;
    s.rf = rf;
    s.storage = storage.c_str();
    s.fsTotal = storage == "fox" ? fsTotal : 0;
    s.fsUsed = storage == "fox" ? used() : 0;
    s.busy = busy || !testKind.empty();
    s.testKind = testKind.c_str();
    s.testFile = (testWithRf && testKind == "file") ? String(lastFile.c_str()) : String();
    s.testLeftMs = testLeftMs;
    s.rfPassMs = lastFullPassMs;
    s.heapFree = 190000;
    s.restartNeeded = restartNeeded;
    s.rfTestCapable = rfCapable;
    s.rfManual = rfCapable && manual;
    s.rfLastAny = lastAny;
    s.rfLastKind = lastKind.c_str();
    s.rfLastStarted = lastStarted;
    s.rfLastWhy = lastWhy.c_str();
    if (lastAny)
      s.rfLastFile = lastFile.c_str();
    if (lastStarted) {
      s.rfLastKeeps = pol.rfKeeps();
      s.rfLastKeepGapMs = pol.rfKeepGapMs();
      s.rfLastKeepAgeMs = pol.rfKeepAgeMs((uint32_t)millis());
      if (lastKind == "file") {
        s.rfLastStep = s.rfLastSteps = 1;
        s.rfLastOp = "play";
      }
      // (no radio here: what a healthy fox reports for the time the policy allowed)
      unsigned long ran = (testWithRf ? millis() : lastEndMs) - lastStartMs;
      s.rfLastCarrierMs = ran;
      s.rfLastCarrierOns = 1;
      s.rfLastKeyed = ran / 100;
      // 80 m: the chip is not read back while the carrier is keyed
      s.rfLastChip = band == BAND_80M ? RFC_KEYED : RFC_ON;
      s.rfLastStat = band == BAND_80M ? -1 : 0x11;
    }
    s.txFreq = cfg.fmFreq + "0"; // "145.450" -> four decimals, as the fox reports it
    // The tuning as the fox's start-up makes it (main.cpp): the running
    // configuration's channel and correction through txfreq.h.
    {
      long off = 0;
      if (!configTxOffset(cfg, off))
        off = 0;
      s.txNominalCentiHz = mhzTextToCentiHz(cfg.fmFreq);
      s.txOffsetHz = txOffsetApplies(s.txNominalCentiHz) ? off : 0;
      uint64_t set = s.txNominalCentiHz;
      s.txTuneOk = txSetpoint(s.txNominalCentiHz, off, set) == TXS_OK;
      s.txSetCentiHz = set;
    }
    s.testRf = testWithRf;
    s.rfTestEnd = rfEnd;
    s.rfOffConfirmed = rfOffOk;
  }
  const Config &running() override { return cfg; }
  const ConfigIssues &bootIssues() override { return issues; }
  bool listFiles(std::vector<FoxFile> &out) override {
    if (storage != "fox")
      return false;
    for (auto &f : files) {
      FoxFile x;
      x.name = f.first.c_str();
      x.size = (uint32_t)f.second.size();
      out.push_back(x);
    }
    return true;
  }
  bool readConfigText(String &out) override {
    if (storage != "fox" || !files.count("config.txt"))
      return false;
    out = files["config.txt"].c_str();
    return true;
  }
  bool saveConfigText(const String &text, String &err) override {
    if (storage != "fox" || failWrites) {
      err = "simulated write failure";
      return false;
    }
    files["config.txt"] = files["config.bak"] = text.c_str(); // (config.bak follows at once, storage.cpp)
    restartNeeded = true;
    return true;
  }
  int clockSets = 0;
  bool setClock(long long e, String &err) override {
    tick();
    if (!testKind.empty()) {
      err = "a test is running: the clock is not changed now";
      return false;
    }
    epoch = e;
    epochAt = millis();
    clockSets++;
    return true;
  }
  std::string testText;
  std::map<std::string, std::string> presets; // id -> raw
  // The simulator has no radio. As a firmware with RF tests - the regular
  // one (rfField()) or the manual-RF bench firmware (rfBench()) - it runs
  // the real RF policy (src/rfpolicy.cpp) on simulated time and inputs, and
  // compiles a payload test with the real compiler (src/rfprogram.cpp), so
  // the page and the API see the states, limits, refusals and endings the
  // fox would produce. The gate that switches the Si5351 and the code that
  // plays a test are tested on their own (gate_tests.cpp, cw_tests.cpp).
  bool rfCapable = false, manual = false, testWithRf = false, simHost = true, simSane = true, simBattery = false;
  std::string rfSent; // the payload text the last RF payload test was given
  size_t rfSteps = 0; // and how many steps it compiled to
  void rfField() {
    rfCapable = true;
    manual = false;
    pol.begin((uint32_t)(millis() - RF_BOOT_HOLD_MS - 1));
    tick();
  }
  int keepAlives = 0, rfStarts = 0;
  uint32_t rfPick = 0;           // which match "random" takes
  std::vector<String> rfPlays;   // the audio files the last RF payload test was compiled to play
  RfTestEnd rfEnd = RFT_NONE;
  RfPolicy pol;
  void rfBench() {
    rfCapable = true;
    manual = true;
    pol.begin((uint32_t)(millis() - RF_BOOT_HOLD_MS - 1));
    tick();
  }
  RfInputs inputs() {
    RfInputs in{};
    in.nowMs = (uint32_t)millis();
    in.usbHostActive = simHost;
    in.txEnable = cfg.txEnable;
    in.configSane = simSane;
    in.batteryCutoff = simBattery;
    in.inhibit = false;
    in.manualOnly = manual;
    in.rfTests = true;
    return in;
  }
  // An RF test ends by itself when what it sends is through: after the
  // natural time the fox worked out for it (rfTestBound), as on the fox.
  // idPlayMs: a callsign test takes this long instead (browser tests).
  unsigned long idPlayMs = 0;
  uint32_t fullPassDiv = 1;                  // browser tests: a test is through this many times sooner (FOXSIM_FULLPASS_DIV)
  uint32_t slowPct = 100;                    // a fox that takes this many percent of the natural time (FOXSIM_SLOW_PCT)
  uint32_t lastFullPassMs = 0;               // the natural time worked out for the last RF test
  std::map<std::string, uint32_t> playMs;    // how long a file plays (ms); 3000 when not listed
  uint32_t lastRfSeconds = 0;                // the bound the last RF test was started with
  unsigned long naturalMs() const {
    if (testKind == "id" && idPlayMs)
      return idPlayMs;
    return (unsigned long)((uint64_t)lastFullPassMs * slowPct / 100 / fullPassDiv);
  }
  void tick() {
    if (!rfCapable)
      return;
    if (testWithRf && pol.rfTest() && (uint32_t)(millis() - lastStartMs) >= naturalMs())
      pol.stopRfTest(RFT_DONE);
    rf = pol.update(inputs());
    rfEnd = pol.rfTestEnd();
    if (testWithRf && !pol.rfTest()) {
      lastEndMs = millis();
      testWithRf = false;
      testKind.clear();
      testLeftMs = 0;
    } else if (testWithRf)
      testLeftMs = pol.rfTestLeftMs((uint32_t)millis());
  }
  bool testKeepAlive() override {
    if (!pol.rfTestKeepAlive((uint32_t)millis())) {
      tick();
      return false;
    }
    keepAlives++;
    return true;
  }
  // Random bits, the same ones in every run of the tests.
  uint32_t rnd = 0x5eed0001;
  uint32_t randomWord() override {
    rnd ^= rnd << 13;
    rnd ^= rnd >> 17;
    rnd ^= rnd << 5;
    return rnd;
  }
  // The RF test asked for last, as FoxStatus::rfLast* reports it.
  bool lastAny = false, lastStarted = false;
  std::string lastKind, lastWhy, lastFile;
  // What the fox's own players make of an audio file before they play it
  // in an RF test (pwm.cpp, rtttl.cpp, mod.cpp): is it what its name says,
  // and how long does it play. The MOD's length is the player library's own
  // count where the simulator is built with it (SIM_MICROMOD).
  // Free memory the simulated fox reports to its MOD check; 0: not modelled (FOXSIM_FREE).
  static uint32_t &simFreeHeapRef() {
    static uint32_t v = 0;
    return v;
  }
  static uint32_t simFreeHeap() { return simFreeHeapRef(); }
  // The simulated fox is a firmware that plays a MOD from the drive with
  // the transmitter on (2.0.0-rc.19: SMARTFOX_MOD_STREAM_RF, pico_bench_rf).
  static bool &simModFromDriveRef() {
    static bool v = false;
    return v;
  }
#ifdef SIM_MICROMOD
  // The length of a MOD's song with the fox's limit and its words (src/mod.cpp).
  static bool simModSamples(const std::string &d, long &samples, String &why) {
    std::string copy = d;
    samples = 0;
    if (micromod_initialise((signed char *)copy.data(), 22050) < 0) {
      why = "not a MOD file the fox can play";
      return false;
    }
    samples = micromod_calculate_song_duration((long)MOD_MAX_SECONDS * 22050, nullptr);
    if (samples < 0) {
      why = "its song does not end within 15 minutes, the longest the fox plays";
      return false;
    }
    return true;
  }
#endif
  static bool simAudioMs(const std::string &name, const std::string &d, uint64_t &ms, String &why) {
    ms = 0;
    String low = name.c_str();
    low.toLowerCase();
    auto u32 = [&](size_t at) { return (uint32_t)(uint8_t)d[at] | ((uint32_t)(uint8_t)d[at + 1] << 8) | ((uint32_t)(uint8_t)d[at + 2] << 16) | ((uint32_t)(uint8_t)d[at + 3] << 24); };
    if (low.endsWith(".wav")) {
      if (d.size() < 12 || d.compare(0, 4, "RIFF") != 0 || d.compare(8, 4, "WAVE") != 0) {
        why = "not a WAV file the fox can read";
        return false;
      }
      size_t at = 12;
      bool haveFmt = false;
      uint32_t rate = 0, bits = 0, ch = 0;
      while (at + 8 <= d.size()) {
        uint32_t n = u32(at + 4);
        if (d.compare(at, 4, "fmt ") == 0 && at + 8 + 16 <= d.size()) {
          ch = (uint8_t)d[at + 10] | ((uint8_t)d[at + 11] << 8);
          rate = u32(at + 12);
          bits = (uint8_t)d[at + 22] | ((uint8_t)d[at + 23] << 8);
          haveFmt = true;
        } else if (d.compare(at, 4, "data") == 0) {
          if (!haveFmt)
            break;
          if (bits != 16 || ch != 1) {
            why = "the fox plays 16-bit mono WAV only";
            return false;
          }
          if (rate < 4000 || rate > 48000) {
            why = "sample rate outside 4000 to 48000 Hz";
            return false;
          }
          uint32_t have = (uint32_t)(d.size() - (at + 8));
          if (n < 2 || have == 0) {
            why = "the WAV file holds no sound";
            return false;
          }
          ms = wavDurationMs(rate, n < have ? n : have);
          return true;
        }
        at += 8 + (size_t)n + (n & 1); // (a pad byte after an odd size)
      }
      why = "not a WAV file the fox can read";
      return false;
    }
    if (low.endsWith(".rtttl") || low.endsWith(".rtx")) {
      if (d.size() > 4096 || !rtttlDurationMs(String(d.c_str()), ms)) {
        why = "not an RTTTL tune of at most 4096 bytes";
        return false;
      }
      ms += 250; // (as src/rtttl.cpp: the sink's last buffers)
      return true;
    }
    if (low.endsWith(".mod")) {
      if (d.size() < 1084) {
        why = "too small to be a MOD file";
        return false;
      }
#ifdef SIM_MICROMOD
      long len = micromod_calculate_mod_file_len((signed char *)d.data());
      if (len <= 0) {
        why = "not a MOD file the fox can play";
        return false;
      }
      if ((size_t)len > d.size()) {
        why = "this MOD file is cut short";
        return false;
      }
      // The fox's memory, as far as a simulator has one: the sum that
      // src/mod.cpp does, with its words (the pieces are not modelled).
      // (2.0.0-rc.19) Where it does not fit: played from the drive by the
      // firmware that does that with RF, in at most 150,000 bytes (the
      // simulator takes that ceiling, not the file's own plan, and does
      // not go through the song for its reads: test/host/mod_stream_tests.cpp).
      if (simFreeHeap() && (uint32_t)len + 24000 > simFreeHeap()) {
        std::string no = std::string("not enough memory free to load this MOD: it needs ") + std::to_string(len) + " bytes and 24000 beside it, " + std::to_string(simFreeHeap()) + " are free";
        if (!simModFromDriveRef()) {
          why = (no + "; this firmware plays a MOD from the drive only in a test without RF").c_str();
          return false;
        }
        if (len <= 150000 || 150000u + 24000u > simFreeHeap()) {
          why = no.c_str();
          return false;
        }
      }
      long samples = 0;
      if (!simModSamples(d, samples, why))
        return false;
      ms = modDurationMs(samples, 22050);
      if (ms == 0) {
        why = "not a MOD file the fox can play";
        return false;
      }
      return true;
#else
      ms = 3000;
      return true;
#endif
    }
    why = "not a .wav, .rtttl, .rtx or .mod file";
    return false;
  }
  unsigned long lastStartMs = 0, lastEndMs = 0;
  // A fox whose dispatcher refuses a test the API accepted (device.cpp,
  // foxTestRun): nothing starts, and the status says why.
  std::string refuseAtStart;
  bool startTest(const String &kind, uint32_t seconds, const String &text, bool rfTest, String &err) override {
    tick();
    if (rfTest && !rfCapable) {
      err = "this firmware has no RF tests from the web page";
      return false;
    }
    if (rfTest) {
      if (!testKind.empty()) {
        err = rfTestRefusalText(RFR_BUSY);
        return false;
      }
      bool oneFile = kind == "file"; // as device.cpp
      RfTestKind rk = oneFile ? RFK_PAYLOAD : rfTestKindOf(kind.c_str());
      if (rk == RFK_NONE) {
        err = rfTestRefusalText(RFR_KIND);
        return false;
      }
      if (seconds != 0) { // as device.cpp
        err = "an RF test takes no time from the page: nothing was started";
        return false;
      }
      RfProgram prog;
      std::vector<RfFile> rfFiles;
      for (auto &f : files) {
        RfFile x;
        x.name = f.first.c_str();
        x.size = (uint32_t)f.second.size();
        rfFiles.push_back(x);
      }
      if (oneFile) {
        if (storage != "fox") {
          err = "the fox does not hold its drive: no RF test";
          return false;
        }
        if (!rfProgramForFile(text, band, rfFiles, prog, err))
          return false;
        // as device.cpp: the file itself is read and checked, and its
        // length taken from it, before anything is started
        uint64_t ms = 0;
        String why;
        if (!simAudioMs(text.c_str(), files[text.c_str()], ms, why) || ms == 0) {
          err = String("\"") + text + "\" cannot be played: " + why;
          return false;
        }
        rfPlays = prog.files;
        prog.fileMs.push_back(ms);
      } else {
      if (rk == RFK_PAYLOAD && !rfProgramCompile(text, cfg, band, tempC, batV, prog, err, storage == "fox" ? &rfFiles : nullptr, rfPick))
        return false;
      rfPlays = prog.files;
      for (size_t i = 0; i < prog.files.size(); i++) {
        auto it = playMs.find(prog.files[i].substring(1).c_str());
        prog.fileMs.push_back(it == playMs.end() ? 3000 : it->second);
      }
      }
      // as device.cpp: the fox works the bound out, from what will be sent
      RfBound bound;
      if (!rfTestBound(rk, cfg, rk == RFK_PAYLOAD ? &prog : nullptr, bound, err))
        return false;
      seconds = bound.seconds;
      lastFullPassMs = bound.passMs;
      lastRfSeconds = seconds;
      if (!refuseAtStart.empty()) {
        RfTestRefusal pre = pol.checkRfTest(inputs(), seconds * 1000UL, rk);
        if (pre != RFR_OK) {
          err = rfTestRefusalText(pre);
          return false;
        }
        lastAny = true;
        lastKind = kind.c_str();
        lastStarted = false;
        lastWhy = refuseAtStart;
        return true; // accepted; then not started
      }
      RfTestRefusal r = pol.startRfTest(inputs(), seconds * 1000UL, rk);
      if (r != RFR_OK) {
        err = rfTestRefusalText(r);
        return false;
      }
      lastAny = true;
      lastKind = kind.c_str();
      lastFile = oneFile ? text.c_str() : "";
      lastStarted = true;
      lastWhy.clear();
      lastStartMs = lastEndMs = millis();
      if (rk == RFK_PAYLOAD) {
        rfSent = text.c_str();
        rfSteps = prog.steps.size();
      }
      rfStarts++;
      testWithRf = true;
      testKind = kind.c_str();
      tick();
      return true;
    }
    testText = text.c_str();
    if (rf == RF_ARMED_FIELD || rf == RF_ARMED_BENCH) {
      err = "the transmitter is armed: tests without RF run only while it is held off";
      return false;
    }
    if (!testKind.empty()) {
      err = "a test is running already";
      return false;
    }
    testKind = kind.c_str();
    testLeftMs = seconds * 1000;
    return true;
  }
  void stopTest() override {
    if (testWithRf) {
      pol.stopRfTest(RFT_STOPPED);
      tick();
    }
    testKind.clear();
    testLeftMs = 0;
  }
  bool rfTestBusy() override {
    tick();
    return testWithRf;
  }
  bool rfOffOk = true;
  bool restart(String &err) override {
    tick();
    if (testWithRf) {
      err = "an RF test is running: stop it first";
      return false;
    }
    restarts++;
    // what a restart does: the saved file becomes the running configuration
    Config c;
    configDefaults(c, band, false);
    configParse(files["config.txt"].c_str(), c);
    cfg = c;
    restartNeeded = false;
    return true;
  }
  bool usbDisk(String &err) override {
    (void)err;
    storage = "computer";
    return true;
  }
  bool fileBegin(const String &name, uint32_t size, String &err) override {
    if (storage != "fox" || upActive) {
      err = "busy";
      return false;
    }
    upActive = true;
    upName = name.c_str();
    upSize = size;
    upData.clear();
    return true;
  }
  bool fileWrite(const uint8_t *data, size_t n) override {
    if (!upActive || failWrites)
      return false;
    upData.append((const char *)data, n);
    return true;
  }
  // As storageUploadCheck() (src/storage.cpp).
  bool fileCheck(String &why) override {
#ifdef SIM_MICROMOD
    long samples = 0;
    if (upActive && upData.size() == upSize && audioKindOf(upName.c_str()) == AUDIO_MOD)
      return simModSamples(upData, samples, why);
#endif
    (void)why;
    return true;
  }
  bool fileCommit(String &err) override {
    if (!upActive || upData.size() != upSize) {
      err = "incomplete";
      fileAbort();
      return false;
    }
    files[upName] = upData;
    upData.clear();
    upActive = false;
    return true;
  }
  void fileAbort() override {
    if (upActive)
      aborts++;
    upActive = false;
    upData.clear();
  }
  bool fileRemove(const String &name, String &err) override {
    (void)err;
    return files.erase(name.c_str()) > 0;
  }
  bool fileOpen(const String &name, uint32_t &size) override {
    auto it = files.find(name.c_str());
    if (storage != "fox" || it == files.end())
      return false;
    rdData = it->second;
    rdOff = 0;
    size = (uint32_t)rdData.size();
    return true;
  }
  int fileRead(uint8_t *buf, size_t n) override {
    size_t left = rdData.size() - rdOff;
    if (n > left)
      n = left;
    memcpy(buf, rdData.data() + rdOff, n);
    rdOff += n;
    return (int)n;
  }
  void fileClose() override { rdData.clear(); }
  bool presetIds(std::vector<String> &ids) override {
    if (storage != "fox")
      return false;
    for (auto &p : presets)
      ids.push_back(p.first.c_str());
    return true;
  }
  bool presetGet(const String &id, String &raw) override {
    auto it = presets.find(id.c_str());
    if (storage != "fox" || it == presets.end())
      return false;
    raw = it->second.c_str();
    return true;
  }
  bool presetPut(const String &id, const String &raw, String &err) override {
    if (storage != "fox" || failWrites) {
      err = "simulated write failure";
      return false;
    }
    presets[id.c_str()] = raw.c_str();
    return true;
  }
  bool presetDel(const String &id) override { return storage == "fox" && presets.erase(id.c_str()) > 0; }
  bool putIfAbsent(const String &name, const uint8_t *data, size_t n, bool &written, String &err) override {
    written = false;
    if (storage != "fox" || failWrites) {
      err = "simulated write failure";
      return false;
    }
    if (files.count(name.c_str()))
      return true;
    files[name.c_str()] = std::string((const char *)data, n);
    written = true;
    return true;
  }
};

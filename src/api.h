#pragma once
#include "config.h"
#include "filecheck.h"
#include "httpcore.h"
#include "payloadcheck.h"
#include "presets.h"
#include "rfpolicy.h"

// The web API: typed requests against a FoxDevice. Nothing here touches
// hardware; src/device.cpp implements FoxDevice on the fox and
// test/host/simdevice.h implements it for the host tests.

struct FoxFile {
  String name;
  uint32_t size;
};

struct FoxStatus {
  BandMode band = BAND_2M;
  bool bandForced = false;  // /force80.flag
  bool bandStrap = false;   // GP17 low
  String chip;              // the RP2040's unique id, 16 uppercase hex digits
  String serial;            // the serial number of the provisioning bench (ident.h); "": none
  uint32_t uptimeSec = 0;
  float batV = 0;
  float tempC = 0;
  long long epoch = -1;     // wall clock, -1 = not set
  bool inSchedule = true;   // run window and ARDF slot say "transmit"
  RfState rf = RF_HOLD_BOOT;
  uint32_t benchLeftMs = 0;
  String storage;           // fox | computer | none
  uint32_t fsTotal = 0, fsUsed = 0;
  bool busy = false;        // playing or testing: files cannot change
  String testKind;
  uint32_t testLeftMs = 0;
  uint32_t rfPassMs = 0;            // how long the last RF test takes by itself, as worked out before it (0: none)
  uint32_t heapFree = 0;
  bool restartNeeded = false;
  // RF tests from the web page.
  bool rfTestCapable = false;       // this firmware has them
  bool rfManual = false;            // manual-RF bench firmware: RF tests are its only RF
  String txFreq;                    // MHz the radio chip is tuned to: what an RF test transmits on
  // The tuning as it is now (rfgate.h): nominal, what the chip was asked
  // for, and the 2 m correction in use since the fox started.
  uint64_t txNominalCentiHz = 0, txSetCentiHz = 0;
  long txOffsetHz = 0;
  bool txTuneOk = true;
  bool testRf = false;              // the running test transmits
  RfTestEnd rfTestEnd = RFT_NONE;   // how the last RF test ended
  bool rfOffConfirmed = true;       // false: the radio chip did not confirm "output off"
  // The RF test asked for last since the fox started (rfLastAny), and what
  // the firmware did for it: see RfTestReport (rfgate.h).
  bool rfLastAny = false;
  String rfLastKind;
  bool rfLastStarted = false;       // false: accepted by the API, then not started
  String rfLastWhy;                 // ... and why
  uint32_t rfLastCarrierMs = 0;
  uint32_t rfLastCarrierOns = 0;
  uint32_t rfLastKeyed = 0;         // Morse elements keyed
  int rfLastChip = -1;              // RFC_*
  int rfLastStat = -1;
  // The page's reports as the fox saw them, and where the player was
  // (2.0.0-rc.17). Numbers and the name of a step; nothing of a payload's text.
  uint32_t rfLastKeeps = 0, rfLastKeepGapMs = 0, rfLastKeepAgeMs = 0;
  uint16_t rfLastStep = 0, rfLastSteps = 0; // step the player was in (1..), of how many; 0: not a payload
  String rfLastOp;                          // that step's kind ("play", "cwmsg", "wait", ...)
  String rfLastFile;                        // the audio file of that step, or the file a "file" test sends
  uint32_t rfLastHeapMin = 0;               // least free memory seen at a step's start (0: not measured)
  // The audio file an RF test of kind "file" sends (Audio files page)
  String testFile;
  // The radio chip's output set-up (register 16 without its power-down bit)
  // as set at start and as read before the last RF test; how often "off"
  // had to be said again. -1: not read.
  int rfCtlSet = -1, rfCtlNow = -1;
  uint32_t rfOffAgain = 0;
};

class FoxDevice {
public:
  virtual ~FoxDevice() {}
  virtual void status(FoxStatus &s) = 0;
  virtual const Config &running() = 0;
  virtual const ConfigIssues &bootIssues() = 0;
  virtual bool listFiles(std::vector<FoxFile> &out) = 0; // false: the fox does not hold the drive
  virtual bool readConfigText(String &out) = 0;
  virtual bool saveConfigText(const String &text, String &err) = 0;
  // False (with the reason) while a test runs.
  virtual bool setClock(long long epoch, String &err) = 0;
  // kind: led | cwmsg1 | cwmsg2 | cwmsg3 | id | payload | text. Without rf
  // it never transmits. "text" runs the payload given in 'text' instead of
  // the configured one.
  // rf: an RF test, for id, cwmsg1..3 and payload only. For "payload" the
  // payload to send is in 'text' (runnable lines); the device compiles it
  // itself (rfprogram.h) and refuses what an RF test cannot send. A
  // firmware without RF tests refuses every one.
  virtual bool startTest(const String &kind, uint32_t seconds, const String &text, bool rf, String &err) = 0;
  // The page that started an RF test reports in. False: not taken, there is
  // no test to keep alive (any more): it came after the silence limit too.
  virtual bool testKeepAlive() = 0;
  // 32 bits nobody can guess (the key of an RF test).
  virtual uint32_t randomWord() = 0;
  virtual void stopTest() = 0;
  // An RF test is asked for or running. Cheap: asked on every request.
  virtual bool rfTestBusy() = 0;
  // False (with the reason) while an RF test runs.
  virtual bool restart(String &err) = 0;
  virtual bool usbDisk(String &err) = 0;
  virtual bool fileBegin(const String &name, uint32_t size, String &err) = 0;
  virtual bool fileWrite(const uint8_t *data, size_t n) = 0;
  // Every byte was written, and the file has not taken its name yet: false,
  // with the reason, when the fox would not play it (a MOD without an end).
  virtual bool fileCheck(String &why) = 0;
  virtual bool fileCommit(String &err) = 0;
  virtual void fileAbort() = 0;
  virtual bool fileRemove(const String &name, String &err) = 0;
  virtual bool fileOpen(const String &name, uint32_t &size) = 0;
  virtual int fileRead(uint8_t *buf, size_t n) = 0;
  virtual void fileClose() = 0;
  // Saved payloads, by id ("p01".."p12"). Raw text as presetEncode() makes
  // it. All false when the fox does not hold the drive.
  virtual bool presetIds(std::vector<String> &ids) = 0;
  virtual bool presetGet(const String &id, String &raw) = 0;
  virtual bool presetPut(const String &id, const String &raw, String &err) = 0;
  virtual bool presetDel(const String &id) = 0;
  // Writes a small file unless one of that name exists. Never overwrites.
  virtual bool putIfAbsent(const String &name, const uint8_t *data, size_t n, bool &written, String &err) = 0;
};

struct ApiReply {
  int code = 200;
  const char *type = "application/json";
  String body;
  String extra;                 // more header lines, each ending in \r\n
  const uint8_t *blob = nullptr; // static body instead of 'body'
  size_t blobLen = 0;
  bool stream = false;          // body comes from FoxDevice::fileRead
  uint32_t streamLen = 0;
};

enum ApiBody { API_NO_BODY, API_BUFFER, API_UPLOAD, API_REFUSED };

struct WebPage {
  const uint8_t *gz;
  size_t gzLen;
  const char *etag;
  // The tab icon, served as it is at /favicon.ico.
  const uint8_t *ico;
  size_t icoLen;
  const char *icoEtag;
};

class FoxApi {
public:
  FoxApi(FoxDevice &dev, const WebPage &page, const String &token) : _dev(dev), _page(page), _token(token) {}

  // Called when the headers are in and passed httpCheck. Says what to do
  // with the body; for API_NO_BODY and API_REFUSED the reply is ready.
  ApiBody begin(const HttpRequest &req, ApiReply &reply);
  // API_BUFFER: the whole body has arrived.
  void finish(const HttpRequest &req, const String &body, ApiReply &reply);
  // A request the checks before the API refused (host name, origin, session
  // token). Counted for the page's reports of an RF test only (rfLast.keepDenied):
  // "the reports came and were turned away at the door" is not "none came".
  void refusedAtDoor(const HttpRequest &req) {
    if (req.path == "/api/test/keep" && _rfRun != 0 && _rfKeepDenied < 0xFFFF)
      _rfKeepDenied++;
  }
  // API_UPLOAD: a piece of the file. false = stop, the reply says why.
  bool uploadData(const uint8_t *data, size_t n, ApiReply &reply);
  void uploadEnd(ApiReply &reply);
  void uploadAbort();
  int streamRead(uint8_t *buf, size_t n) { return _dev.fileRead(buf, n); }
  void streamDone();
  bool uploading() const { return _upActive; }

  static void errorReply(ApiReply &reply, int code, const String &msg);

private:
  FoxDevice &_dev;
  WebPage _page;
  String _token;
  bool _upActive = false;
  String _upName;
  AudioKind _upKind = AUDIO_NONE;
  uint32_t _upSize = 0, _upGot = 0;
  uint8_t *_upHead = nullptr;
  size_t _upHeadLen = 0;
  bool _upChecked = false;
  bool _streaming = false;
  // An RF test request must carry this number, and every one that gets as
  // far as being looked at uses it up: a request sent twice, or again
  // later, starts nothing.
  uint32_t _rfSeq = 1;
  // The number (seq) of the RF test accepted last. Every page reads it in the
  // status, and it is no proof of anything.
  uint32_t _rfRun = 0;
  // What proves it (2.0.0-rc.20): made for that test, and told once, in the
  // "accepted" answer to the request that started it. Only reports that carry
  // it keep the test alive; the status and every other answer leave it out.
  String _rfKey;
  uint32_t _rfKeepDenied = 0;  // ... and refused before the API since then (token, origin, host name)
  uint32_t _rfKeepRefused = 0; // reports refused since that test was accepted (another number, or without its key)

  void state(ApiReply &r);
  void getConfig(ApiReply &r);
  // The settings in 'text' checked, and with save written as config.txt.
  // made (save): the revision they were made from, refused when it is not the
  // stored one; null when the caller has just read the stored settings itself.
  // rev: the revision of 'text' itself, when that is what is stored.
  void validate(const String &text, ApiReply &r, bool save, const String *made = nullptr, String rev = String());
  String storedRevision();
  void presetList(ApiReply &r);
  void presetShow(const String &id, ApiReply &r);
  void presetSave(const HttpRequest &req, const String &body, ApiReply &r);
  void presetDelete(const String &id, ApiReply &r);
  void demoFiles(ApiReply &r);
  void fieldPayload(const String &body, ApiReply &r);
  void testChoices(ApiReply &r);
  // The payload text behind a choice of the Test page: "active",
  // "sample:<id>" or "saved:<pNN>". False with code and reason.
  bool choiceText(const String &src, String &title, String &text, int &code, String &why);
  // Issues and plan for a payload text, as the running fox would see it.
  bool checkPayload(const String &text, ConfigIssues &is, PayloadPlan &plan);
  bool flushHead(ApiReply &reply, bool final);
};

static const size_t API_BODY_MAX = CONFIG_MAX_BYTES;

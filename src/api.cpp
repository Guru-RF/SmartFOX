#include "txfreq.h"
#include "api.h"
#include "numfmt.h"
#include "rfprogram.h"
#include "demo_audio.h"
#include "version.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// worker-src blob: (2.0.0-rc.16): the page's own worker that reports in
// during an RF test; its code is part of the page, nothing is fetched.
static const char *CSP =
    "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
    "connect-src 'self'; img-src 'self' data:; worker-src blob:; base-uri 'none'; form-action 'none'; frame-ancestors 'none'\r\n";

void FoxApi::errorReply(ApiReply &r, int code, const String &msg) {
  r = ApiReply();
  r.code = code;
  r.body = "{\"ok\":false,\"error\":";
  jsonEscape(r.body, msg);
  r.body += "}";
}

static void okReply(ApiReply &r) {
  r = ApiReply();
  r.body = "{\"ok\":true}";
}

static void issuesJson(const ConfigIssues &is, String &o) {
  o += '[';
  for (size_t i = 0; i < is.size(); i++) {
    if (i)
      o += ',';
    o += "{\"level\":\"";
    o += is[i].level == ISSUE_ERROR ? "error" : (is[i].level == ISSUE_WARN ? "warn" : "info");
    o += "\",\"key\":";
    jsonEscape(o, is[i].key);
    o += ",\"text\":";
    jsonEscape(o, is[i].text);
    o += '}';
  }
  o += ']';
}

// A JSON number, or null when there is no valid reading (not a number,
// infinite). Never an empty string: that is not JSON.
static void jsonNumber(String &o, double v, int decimals) {
  char b[24];
  o += fmtFixed(b, sizeof(b), v, decimals) ? b : "null";
}

// 1/100 Hz as MHz with six decimals (to the Hz), integers only.
static String mhzText(uint64_t centiHz) {
  uint64_t hz = (centiHz + 50) / 100;
  char b[32];
  snprintf(b, sizeof(b), "%lu.%06lu", (unsigned long)(hz / 1000000ULL), (unsigned long)(hz % 1000000ULL));
  return String(b);
}

static uint32_t textSum(const String &t) { return configTextSum(t); }

static String sumText(const String &t) {
  char b[12];
  snprintf(b, sizeof(b), "%08lx", (unsigned long)textSum(t));
  return String(b);
}

void FoxApi::state(ApiReply &r) {
  FoxStatus s;
  _dev.status(s);
  String &o = r.body;
  o.reserve(900);
  o += "{\"v\":\"" SMARTFOX_VERSION "\",\"token\":";
  jsonEscape(o, _token);
  o += ",\"band\":\"";
  o += s.band == BAND_80M ? "80m" : "2m";
  o += "\",\"bandForced\":";
  o += s.bandForced ? "true" : "false";
  o += ",\"bandStrap\":";
  o += s.bandStrap ? "true" : "false";
  o += ",\"chip\":";
  jsonEscape(o, s.chip);
  o += ",\"serial\":";
  jsonEscape(o, s.serial);
  o += ",\"up\":";
  o += String((unsigned long)s.uptimeSec);
  o += ",\"bat\":";
  jsonNumber(o, s.batV, 2);
  o += ",\"temp\":";
  jsonNumber(o, s.tempC, 1);
  o += ",\"epoch\":";
  {
    char b[24];
    fmtInt(b, sizeof(b), s.epoch);
    o += b;
  }
  o += ",\"inSchedule\":";
  o += s.inSchedule ? "true" : "false";
  o += ",\"rf\":\"";
  o += rfStateName(s.rf);
  o += "\",\"rfText\":";
  jsonEscape(o, rfStateText(s.rf));
  o += ",\"rfOn\":";
  o += (s.rf == RF_ARMED_FIELD || s.rf == RF_ARMED_BENCH || s.rf == RF_ARMED_TEST) ? "true" : "false";
  o += ",\"name\":\"";
  o += httpBandName(s.band == BAND_80M);
  o += ".local\"";
  o += ",\"rfCap\":";
  o += s.rfTestCapable ? "true" : "false";
  // RF tests from the web page: every firmware with this page except the
  // hard-inhibit one. rfManual: the manual-RF bench firmware.
  o += ",\"rfManual\":";
  o += s.rfManual ? "true" : "false";
  if (s.rfTestCapable) {
    o += ",\"txFreq\":";
    jsonEscape(o, s.txFreq);
    o += ",\"rfSeq\":";
    o += String((unsigned long)_rfSeq);
    // Which RF test is asked for or running: the seq it was started with
    // (0: none). A status with rfSeq beyond a test's number was sampled
    // after that test was accepted.
    o += ",\"rfRun\":";
    o += String((unsigned long)(s.testRf ? _rfRun : 0));
    // How long the last RF test takes by itself, as the fox worked it out
    // before it (s). There is no "rfMax" any more: no RF test takes a time
    // from the page (2.0.0-rc.16).
    o += ",\"rfPass\":";
    o += String((unsigned long)((s.rfPassMs + 999) / 1000));
    o += ",\"rfKeep\":";
    o += String((unsigned long)(RF_TEST_KEEPALIVE_MS / 1000));
    o += ",\"rfOff\":";
    o += s.rfOffConfirmed ? "true" : "false";
    o += ",\"testRf\":";
    o += s.testRf ? "true" : "false";
    o += ",\"rfEnd\":";
    jsonEscape(o, rfTestEndText(s.rfTestEnd));
    // What the firmware did for the RF test asked for last: started or not
    // (and why not), carrier switched on, Morse elements keyed, and what
    // the radio chip said when its output was switched on.
    o += ",\"rfLast\":";
    if (!s.rfLastAny) {
      o += "null";
    } else {
      o += "{\"kind\":";
      jsonEscape(o, s.rfLastKind);
      o += ",\"started\":";
      o += s.rfLastStarted ? "true" : "false";
      o += ",\"why\":";
      jsonEscape(o, s.rfLastWhy);
      o += ",\"carrierMs\":";
      o += String((unsigned long)s.rfLastCarrierMs);
      o += ",\"carrierOns\":";
      o += String((unsigned long)s.rfLastCarrierOns);
      o += ",\"keyed\":";
      o += String((unsigned long)s.rfLastKeyed);
      o += ",\"chip\":\"";
      o += s.rfLastChip == RFC_ON ? "on" : s.rfLastChip == RFC_OFF ? "off" : s.rfLastChip == RFC_UNREAD ? "unread" : s.rfLastChip == RFC_KEYED ? "keyed" : "";
      o += "\",\"stat\":";
      o += String((long)s.rfLastStat);
      o += ",\"keeps\":";
      o += String((unsigned long)s.rfLastKeeps);
      o += ",\"keepGapMs\":";
      o += String((unsigned long)s.rfLastKeepGapMs);
      o += ",\"keepAgeMs\":";
      o += String((unsigned long)s.rfLastKeepAgeMs);
      o += ",\"keepRefused\":";
      o += String((unsigned long)_rfKeepRefused);
      o += ",\"keepDenied\":";
      o += String((unsigned long)_rfKeepDenied);
      o += ",\"step\":";
      o += String((unsigned long)s.rfLastStep);
      o += ",\"steps\":";
      o += String((unsigned long)s.rfLastSteps);
      o += ",\"op\":";
      jsonEscape(o, s.rfLastOp);
      o += ",\"file\":";
      jsonEscape(o, s.rfLastFile);
      o += ",\"heapMin\":";
      o += String((unsigned long)s.rfLastHeapMin);
      o += '}';
    }
    o += ",\"rfChip\":{\"ctlSet\":";
    o += String((long)s.rfCtlSet);
    o += ",\"ctlNow\":";
    o += String((long)s.rfCtlNow);
    o += ",\"offAgain\":";
    o += String((unsigned long)s.rfOffAgain);
    o += '}';
  }
  // The transmitter's tuning: the channel, the 2 m correction in use since
  // the fox started, and what the radio chip is asked for (a command, not
  // a measurement). applies: false on 80 m, where there is no correction.
  o += ",\"tx\":{\"nominal\":\"";
  o += mhzText(s.txNominalCentiHz);
  o += "\",\"offsetHz\":";
  o += String((long)s.txOffsetHz);
  o += ",\"setpoint\":\"";
  o += mhzText(s.txSetCentiHz);
  o += "\",\"applies\":";
  o += (s.band == BAND_2M && txOffsetApplies(s.txNominalCentiHz)) ? "true" : "false";
  o += ",\"ok\":";
  o += s.txTuneOk ? "true" : "false";
  o += ",\"maxHz\":";
  o += String((long)TX_OFFSET_MAX_HZ);
  o += '}';
  o += ",\"benchLeft\":";
  o += String((unsigned long)(s.benchLeftMs / 1000));
  o += ",\"storage\":";
  jsonEscape(o, s.storage);
  o += ",\"fsTotal\":";
  o += String((unsigned long)s.fsTotal);
  o += ",\"fsUsed\":";
  o += String((unsigned long)s.fsUsed);
  o += ",\"busy\":";
  o += s.busy ? "true" : "false";
  o += ",\"test\":";
  jsonEscape(o, s.testKind);
  o += ",\"testFile\":";
  jsonEscape(o, s.testFile);
  o += ",\"testLeft\":";
  o += String((unsigned long)((s.testLeftMs + 999) / 1000));
  o += ",\"heap\":";
  o += String((unsigned long)s.heapFree);
  // The payload the fox is running, by its sum: the page compares it with
  // the saved one.
  o += ",\"payloadSum\":\"";
  o += configPayloadSum(_dev.running());
  o += "\",\"restartNeeded\":";
  o += s.restartNeeded ? "true" : "false";
  o += ",\"txEnable\":";
  o += _dev.running().txEnable ? "true" : "false";
  o += ",\"freq\":";
  jsonEscape(o, _dev.running().fmFreq);
  o += ",\"call\":";
  jsonEscape(o, _dev.running().idCallsign);
  o += ",\"bootIssues\":";
  issuesJson(_dev.bootIssues(), o);
  o += '}';
}

// The drive's files as the RF test compiler wants them. False: the fox does
// not hold its drive (audio files are then refused in an RF test).
static bool rfFileList(FoxDevice &dev, std::vector<RfFile> &out) {
  std::vector<FoxFile> files;
  if (!dev.listFiles(files))
    return false;
  for (size_t i = 0; i < files.size(); i++) {
    RfFile f;
    f.name = files[i].name;
    f.size = files[i].size;
    out.push_back(f);
  }
  return true;
}

static void fileNames(FoxDevice &dev, std::vector<String> &names, bool &have) {
  std::vector<FoxFile> files;
  have = dev.listFiles(files);
  for (size_t i = 0; i < files.size(); i++)
    names.push_back(files[i].name);
}

// The settings as they are stored, by their text: another page, "txenable" on
// the serial port, an edit on the drive all make another one. A restart does
// not. "none": no config.txt that can be read.
String FoxApi::storedRevision() {
  String text;
  return _dev.readConfigText(text) ? sumText(text) : String("none");
}

void FoxApi::validate(const String &text, ApiReply &r, bool save, const String *made, String rev) {
  FoxStatus s;
  _dev.status(s);
  if (text.length() > CONFIG_MAX_BYTES) {
    errorReply(r, 413, "config.txt is larger than 8 KB");
    return;
  }
  if (save && s.storage != "fox") {
    errorReply(r, 409, "the computer holds the SMARTFOX drive: eject it, then save");
    return;
  }
  if (save && s.busy) {
    errorReply(r, 409, "a test is running: stop it, then save");
    return;
  }
  // A save writes every setting, also those its page never touched. From a
  // page that shows older settings it would bring those back - transmitting
  // enabled, for one, after somebody else has switched it off.
  if (save && made && *made != storedRevision()) {
    errorReply(r, 409, "the settings on the fox were changed after this page read them (on another page, the serial port or the drive), so nothing was written. "
                       "\"Discard changes\" shows what the fox has now");
    return;
  }
  Config c;
  configDefaults(c, s.band, false);
  configParse(text.c_str(), c);
  std::vector<String> names;
  bool haveFiles = false;
  fileNames(_dev, names, haveFiles);
  ConfigIssues is;
  bool ok = configValidate(c, s.band, is, haveFiles ? &names : nullptr);
  PayloadPlan plan;
  {
    ConfigIssues ignore;
    payloadAnalyze(c, s.band, plan, ignore, haveFiles ? &names : nullptr);
  }
  // config.txt has never kept comment lines inside the payload. Say so,
  // rather than drop them without a word.
  {
    int at = text.indexOf("payload:");
    bool comment = false;
    while (at >= 0 && !comment) {
      int nl = text.indexOf('\n', (unsigned)at);
      if (nl < 0)
        break;
      unsigned i = (unsigned)nl + 1;
      while (i < text.length() && (text.charAt(i) == ' ' || text.charAt(i) == '\t'))
        i++;
      comment = i < text.length() && text.charAt(i) == '#';
      at = nl + 1 < (int)text.length() ? nl + 1 : -1;
    }
    if (comment) {
      ConfigIssue ci;
      ci.level = ISSUE_INFO;
      ci.key = "payload";
      ci.text = "lines that start with # are notes: they stay in a saved payload, but the fox's own configuration does not keep them";
      is.push_back(ci);
    }
  }
  bool saved = false;
  String err;
  String canonical = configSerialize(c, s.band);
  if (save && ok) {
    saved = _dev.saveConfigText(canonical, err);
    if (!saved) {
      errorReply(r, 507, err.length() ? err : String("could not write config.txt"));
      return;
    }
    rev = sumText(canonical);
  }
  r = ApiReply();
  r.code = (save && !ok) ? 422 : 200;
  String &o = r.body;
  o.reserve(2048 + canonical.length() * 2);
  o += "{\"ok\":";
  o += ok ? "true" : "false";
  o += ",\"saved\":";
  o += saved ? "true" : "false";
  o += ",\"issues\":";
  issuesJson(is, o);
  o += ",\"plan\":";
  payloadPlanToJson(plan, o);
  o += ",\"cfg\":";
  configToJson(c, o);
  o += ",\"text\":";
  jsonEscape(o, canonical);
  if (rev.length()) { // what a save made from this answer has to name
    o += ",\"rev\":";
    jsonEscape(o, rev);
  }
  o += '}';
}

// Setup, "Field payload": a saved payload or a sample becomes the payload
// in config.txt. An exact copy of its runnable lines is written, with a
// note where it came from (payloadFrom); the fox never runs from the saved
// payload itself. Everything else in config.txt is what the file holds now.
// Nothing is started, retuned or armed by it, and it is in use only after
// a restart, like every saved setting.
void FoxApi::fieldPayload(const String &body, ApiReply &r) {
  FoxStatus s;
  _dev.status(s);
  String src, base, title, text, why;
  int code = 422;
  if (!formValue(body, "src", src) || !(src.startsWith("sample:") || src.startsWith("saved:"))) {
    errorReply(r, 422, "src: sample:<id> or saved:<id>");
    return;
  }
  if (s.storage != "fox") {
    errorReply(r, 409, "the computer holds the SMARTFOX drive: eject it, then save");
    return;
  }
  if (s.busy) {
    errorReply(r, 409, "a test is running: stop it, then save");
    return;
  }
  String cfgText;
  if (!_dev.readConfigText(cfgText)) {
    errorReply(r, 409, "config.txt cannot be read: nothing was saved");
    return;
  }
  Config c;
  configDefaults(c, s.band, false);
  configParse(cfgText.c_str(), c);
  // The page says which saved payload it shows (base). Another page, or
  // the drive, changed it since: nothing is replaced.
  formValue(body, "base", base);
  if (base != configPayloadSum(c)) {
    errorReply(r, 409, "the payload saved on the fox was changed by another page or on the drive: reload, then choose again");
    return;
  }
  if (!choiceText(src, title, text, code, why)) {
    errorReply(r, code, why);
    return;
  }
  String run = presetRunnable(text);
  if (!presetTextOk(run, why)) {
    errorReply(r, 422, why);
    return;
  }
  c.payload = run;
  if (!c.payload.endsWith("\n"))
    c.payload += "\n";
  title.replace("\"", "'");
  c.payloadFrom = configPayloadSum(c) + " " + title;
  // The fox's own check of a payload for the field (payloadcheck.cpp), with
  // the drive's files. An audio file a step names must be there.
  {
    std::vector<String> names;
    bool haveFiles = false;
    fileNames(_dev, names, haveFiles);
    ConfigIssues is;
    PayloadPlan plan;
    payloadAnalyze(c, s.band, plan, is, haveFiles ? &names : nullptr);
    if (plan.missing.length()) {
      errorReply(r, 422, String("not saved, ") + plan.missing + ": upload the file first");
      return;
    }
    for (size_t i = 0; i < is.size(); i++) {
      if (is[i].level == ISSUE_ERROR) {
        errorReply(r, 422, String("not saved, this payload has an error: ") + is[i].text);
        return;
      }
    }
  }
  // Saved by the one path that saves settings: checked as a whole, written
  // with its backup.
  validate(configSerialize(c, s.band), r, true);
}

void FoxApi::getConfig(ApiReply &r) {
  String text, rev = "none"; // as storedRevision()
  if (_dev.readConfigText(text)) {
    rev = sumText(text);
  } else {
    // The computer holds the drive: show what the fox is running.
    FoxStatus s;
    _dev.status(s);
    text = configSerialize(_dev.running(), s.band);
  }
  validate(text, r, false, nullptr, rev);
}

// ---------------------------------------------------------- saved payloads

bool FoxApi::checkPayload(const String &text, ConfigIssues &is, PayloadPlan &plan) {
  FoxStatus s;
  _dev.status(s);
  Config c = _dev.running();
  c.payload = presetRunnable(text);
  std::vector<FoxFile> files;
  std::vector<String> names;
  bool haveFiles = _dev.listFiles(files);
  for (size_t i = 0; i < files.size(); i++)
    names.push_back(files[i].name);
  payloadAnalyze(c, s.band, plan, is, haveFiles ? &names : nullptr);
  return !configHasErrors(is);
}

struct PresetEntry {
  String id, title;
};

// The saved payloads that can be read. A file that is not one (edited by
// hand into something else) is left alone and not listed.
static bool loadPresets(FoxDevice &dev, std::vector<PresetEntry> &out) {
  std::vector<String> ids;
  if (!dev.presetIds(ids))
    return false;
  for (size_t i = 0; i < ids.size(); i++) {
    if (!presetIdOk(ids[i]))
      continue;
    // One text in memory at a time: only the titles are kept.
    String raw, text;
    PresetEntry e;
    e.id = ids[i];
    if (dev.presetGet(ids[i], raw) && presetDecode(raw, e.title, text))
      out.push_back(e);
  }
  return true;
}

void FoxApi::presetList(ApiReply &r) {
  FoxStatus s;
  _dev.status(s);
  std::vector<PresetEntry> saved;
  bool stored = loadPresets(_dev, saved);
  std::vector<FoxFile> files;
  bool haveFiles = _dev.listFiles(files);
  String &o = r.body;
  o += "{\"ok\":true,\"stored\":";
  o += stored ? "true" : "false";
  o += ",\"max\":";
  o += String((long)PRESET_MAX);
  o += ",\"items\":[";
  const BuiltinPreset *b;
  size_t nb = presetBuiltins(s.band, &b);
  for (size_t i = 0; i < nb; i++) {
    if (i)
      o += ',';
    o += "{\"id\":";
    jsonEscape(o, String(b[i].id));
    o += ",\"title\":";
    jsonEscape(o, String(b[i].title));
    o += ",\"builtin\":true}";
  }
  for (size_t i = 0; i < saved.size(); i++) {
    o += ",{\"id\":";
    jsonEscape(o, saved[i].id);
    o += ",\"title\":";
    jsonEscape(o, saved[i].title);
    o += ",\"builtin\":false}";
  }
  // The audio demo's files: there, or not. 80 m plays no audio.
  o += "],\"demo\":{\"supported\":";
  bool demo = s.band == BAND_2M;
  o += demo ? "true" : "false";
  o += ",\"known\":";
  o += haveFiles ? "true" : "false";
  o += ",\"files\":[";
  for (size_t i = 0; demo && i < DEMO_FILE_COUNT; i++) {
    bool present = false;
    for (size_t k = 0; k < files.size(); k++) {
      String n = files[k].name;
      n.toLowerCase();
      if (n == DEMO_FILES[i].name)
        present = true;
    }
    if (i)
      o += ',';
    o += "{\"name\":";
    jsonEscape(o, String(DEMO_FILES[i].name));
    o += ",\"present\":";
    o += present ? "true" : "false";
    o += '}';
  }
  o += "]}}";
}

// ------------------------------------------------- the Test page's choices
bool FoxApi::choiceText(const String &src, String &title, String &text, int &code, String &why) {
  FoxStatus s;
  _dev.status(s);
  if (src == "active") {
    title = "The payload this fox runs";
    text = _dev.running().payload;
    if (text.length() == 0) {
      code = 409;
      why = "the fox runs no payload";
      return false;
    }
    return true;
  }
  if (src.startsWith("sample:")) {
    const BuiltinPreset *b = presetBuiltin(s.band, src.substring(7));
    if (!b) {
      code = 404;
      why = "no such sample for this band";
      return false;
    }
    title = b->title;
    text = b->text ? b->text : configStarterPayload(s.band);
    return true;
  }
  if (src.startsWith("saved:")) {
    String id = src.substring(6), raw;
    std::vector<String> ids;
    if (!presetIdOk(id)) {
      code = 404;
      why = "no such saved payload";
      return false;
    }
    if (!_dev.presetIds(ids)) {
      code = 409;
      why = "the computer holds the SMARTFOX drive";
      return false;
    }
    if (!_dev.presetGet(id, raw) || !presetDecode(raw, title, text)) {
      code = 404;
      why = "no such saved payload";
      return false;
    }
    return true;
  }
  code = 422;
  why = "src: active, sample:<id> or saved:<id>";
  return false;
}

// What the Test page offers: callsign and messages of the running
// configuration, and the payloads that can be chosen, each with whether an
// RF test can send it and, if not, why. Reading it changes nothing.
void FoxApi::testChoices(ApiReply &r) {
  FoxStatus s;
  _dev.status(s);
  const Config &c = _dev.running();
  String &o = r.body;
  o += "{\"ok\":true,\"call\":";
  jsonEscape(o, c.idCallsign);
  o += ",\"msgs\":[";
  jsonEscape(o, c.cwMessage1);
  o += ',';
  jsonEscape(o, c.cwMessage2);
  o += ',';
  jsonEscape(o, c.cwMessage3);
  o += "],\"items\":[";
  std::vector<String> srcs;
  srcs.push_back("active");
  const BuiltinPreset *b;
  size_t nb = presetBuiltins(s.band, &b);
  for (size_t i = 0; i < nb; i++)
    srcs.push_back(String("sample:") + b[i].id);
  std::vector<PresetEntry> saved;
  bool stored = loadPresets(_dev, saved);
  for (size_t i = 0; i < saved.size(); i++)
    srcs.push_back(String("saved:") + saved[i].id);
  std::vector<RfFile> rfFiles;
  bool haveFiles = rfFileList(_dev, rfFiles);
  bool any = false;
  for (size_t i = 0; i < srcs.size(); i++) {
    String title, text, why;
    int code = 0;
    if (!choiceText(srcs[i], title, text, code, why))
      continue; // no payload running, or a file that went away meanwhile
    RfProgram prog;
    bool rfOk = rfProgramCompile(presetRunnable(text), c, s.band, s.tempC, s.batV, prog, why, haveFiles ? &rfFiles : nullptr);
    if (any)
      o += ',';
    any = true;
    o += "{\"src\":";
    jsonEscape(o, srcs[i]);
    o += ",\"title\":";
    jsonEscape(o, title);
    o += ",\"group\":\"";
    o += srcs[i] == "active" ? "active" : (srcs[i].startsWith("sample:") ? "sample" : "saved");
    o += "\",\"rf\":";
    o += rfOk ? "true" : "false";
    o += ",\"why\":";
    jsonEscape(o, rfOk ? String() : why);
    o += '}';
  }
  o += "],\"stored\":";
  o += stored ? "true" : "false";
  o += '}';
}

void FoxApi::presetShow(const String &id, ApiReply &r) {
  FoxStatus s;
  _dev.status(s);
  String title, text;
  bool builtin = false;
  const BuiltinPreset *b = presetBuiltin(s.band, id);
  if (b) {
    builtin = true;
    title = b->title;
    text = b->text ? b->text : configStarterPayload(s.band);
  } else if (!presetIdOk(id)) {
    errorReply(r, 404, "no such saved payload");
    return;
  } else {
    String raw;
    std::vector<String> ids;
    if (!_dev.presetIds(ids)) {
      errorReply(r, 409, "the computer holds the SMARTFOX drive");
      return;
    }
    if (!_dev.presetGet(id, raw) || !presetDecode(raw, title, text)) {
      errorReply(r, 404, "no such saved payload");
      return;
    }
  }
  ConfigIssues is;
  PayloadPlan plan;
  checkPayload(text, is, plan);
  String &o = r.body;
  o += "{\"ok\":true,\"id\":";
  jsonEscape(o, id);
  o += ",\"title\":";
  jsonEscape(o, title);
  o += ",\"builtin\":";
  o += builtin ? "true" : "false";
  o += ",\"text\":";
  jsonEscape(o, text);
  o += ",\"issues\":";
  issuesJson(is, o);
  o += ",\"plan\":";
  payloadPlanToJson(plan, o);
  o += '}';
}

// Body: first line "title: <title>", then the payload text.
// Without ?overwrite=1 an existing title is not replaced (409, with its id).
void FoxApi::presetSave(const HttpRequest &req, const String &body, ApiReply &r) {
  String text = body;
  text.replace("\r", "");
  int nl = text.indexOf('\n');
  if (!text.startsWith("title: ") || nl < 0) {
    errorReply(r, 422, "the first line must be: title: <title>");
    return;
  }
  String title = text.substring(7, (unsigned)nl);
  text = text.substring((unsigned)nl + 1);
  if (text.length() && text.charAt(text.length() - 1) != '\n')
    text += "\n";
  String why;
  if (!presetTitleOk(title, why) || !presetTextOk(text, why)) {
    errorReply(r, 422, why);
    return;
  }
  FoxStatus s;
  _dev.status(s);
  const BuiltinPreset *list;
  size_t nb = presetBuiltins(s.band, &list);
  for (size_t i = 0; i < nb; i++)
    if (title == list[i].title) {
      errorReply(r, 422, "that is the title of a built-in sample: choose another");
      return;
    }
  ConfigIssues is;
  PayloadPlan plan;
  if (!checkPayload(text, is, plan)) {
    r.code = 422;
    r.body = "{\"ok\":false,\"error\":\"the payload has errors: fix them before saving it\",\"issues\":";
    issuesJson(is, r.body);
    r.body += '}';
    return;
  }
  if (s.busy || _upActive || _streaming) {
    errorReply(r, 409, "the fox is busy: try again when it has finished");
    return;
  }
  std::vector<PresetEntry> saved;
  if (!loadPresets(_dev, saved)) {
    errorReply(r, 409, "the computer holds the SMARTFOX drive");
    return;
  }
  String overwrite;
  bool mayReplace = formValue(req.query, "overwrite", overwrite) && overwrite == "1";
  String id;
  bool replaced = false;
  for (size_t i = 0; i < saved.size(); i++)
    if (saved[i].title == title) {
      if (!mayReplace) {
        r.code = 409;
        r.body = "{\"ok\":false,\"error\":\"a saved payload with this title exists\",\"exists\":";
        jsonEscape(r.body, saved[i].id);
        r.body += '}';
        return;
      }
      id = saved[i].id;
      replaced = true;
    }
  if (!id.length()) {
    // The first slot no file occupies - also not a file that could not be
    // read as a saved payload: that one is not ours to overwrite.
    std::vector<String> ids;
    _dev.presetIds(ids);
    for (int slot = 1; slot <= PRESET_MAX && !id.length(); slot++) {
      String cand = presetIdFor(slot);
      bool taken = false;
      for (size_t k = 0; k < ids.size(); k++)
        if (ids[k] == cand)
          taken = true;
      if (!taken)
        id = cand;
    }
    if (!id.length()) {
      errorReply(r, 507, "all 12 places for saved payloads are in use: delete one first");
      return;
    }
  }
  uint32_t freeBytes = s.fsTotal > s.fsUsed ? s.fsTotal - s.fsUsed : 0;
  if (freeBytes < FS_RESERVE_BYTES + 2 * PAYLOAD_MAX_BYTES) {
    errorReply(r, 507, "not enough room on the fox");
    return;
  }
  String err;
  if (!_dev.presetPut(id, presetEncode(title, text), err)) {
    errorReply(r, 507, err.length() ? err : String("could not write to the fox"));
    return;
  }
  String &o = r.body;
  o += "{\"ok\":true,\"id\":";
  jsonEscape(o, id);
  o += ",\"title\":";
  jsonEscape(o, title);
  o += ",\"replaced\":";
  o += replaced ? "true" : "false";
  o += ",\"issues\":";
  issuesJson(is, o);
  o += '}';
}

void FoxApi::presetDelete(const String &id, ApiReply &r) {
  FoxStatus s;
  _dev.status(s);
  if (presetBuiltin(s.band, id)) {
    errorReply(r, 400, "a built-in sample cannot be deleted");
    return;
  }
  if (!presetIdOk(id)) {
    errorReply(r, 404, "no such saved payload");
    return;
  }
  if (s.busy || _upActive || _streaming) {
    errorReply(r, 409, "the fox is busy: try again when it has finished");
    return;
  }
  std::vector<String> ids;
  if (!_dev.presetIds(ids)) {
    errorReply(r, 409, "the computer holds the SMARTFOX drive");
    return;
  }
  // Only a file that reads as a saved payload is deleted.
  String raw, title, text;
  if (!_dev.presetGet(id, raw) || !presetDecode(raw, title, text) || !_dev.presetDel(id)) {
    errorReply(r, 404, "no such saved payload");
    return;
  }
  okReply(r);
}

// Puts the three demo audio files on the fox. A name that is in use is
// left as it is, whatever it holds.
void FoxApi::demoFiles(ApiReply &r) {
  FoxStatus s;
  _dev.status(s);
  if (s.band != BAND_2M) {
    errorReply(r, 409, "this fox is an 80 m CW fox: it plays no audio files");
    return;
  }
  if (s.busy || _upActive || _streaming) {
    errorReply(r, 409, "the fox is busy: try again when it has finished");
    return;
  }
  std::vector<FoxFile> files;
  if (!_dev.listFiles(files)) {
    errorReply(r, 409, "the computer holds the SMARTFOX drive");
    return;
  }
  uint32_t need = 0;
  for (size_t i = 0; i < DEMO_FILE_COUNT; i++)
    need += (uint32_t)DEMO_FILES[i].size;
  uint32_t freeBytes = s.fsTotal > s.fsUsed ? s.fsTotal - s.fsUsed : 0;
  if (freeBytes < FS_RESERVE_BYTES + need) {
    errorReply(r, 507, "not enough room on the fox");
    return;
  }
  String written = "[", kept = "[";
  for (size_t i = 0; i < DEMO_FILE_COUNT; i++) {
    bool present = false;
    for (size_t k = 0; k < files.size(); k++) {
      String n = files[k].name;
      n.toLowerCase();
      if (n == DEMO_FILES[i].name)
        present = true;
    }
    bool wrote = false;
    String err;
    if (!present && !_dev.putIfAbsent(String(DEMO_FILES[i].name), DEMO_FILES[i].data, DEMO_FILES[i].size, wrote, err)) {
      errorReply(r, 507, err.length() ? err : String("could not write to the fox"));
      return;
    }
    String &list = wrote ? written : kept;
    if (list.length() > 1)
      list += ',';
    jsonEscape(list, String(DEMO_FILES[i].name));
  }
  r.body = "{\"ok\":true,\"written\":" + written + "],\"kept\":" + kept + "]}";
}

static bool fileRoute(const String &path, String &name) {
  if (!path.startsWith("/api/files/"))
    return false;
  name = path.substring(11);
  return true;
}

ApiBody FoxApi::begin(const HttpRequest &req, ApiReply &r) {
  const String &m = req.method;
  const String &p = req.path;
  bool get = (m == "GET" || m == "HEAD");
  r = ApiReply();

  if (get && (p == "/" || p == "/index.html")) {
    r.extra = "ETag: \"";
    r.extra += _page.etag;
    r.extra += "\"\r\n";
    if (req.ifNoneMatch.length() && req.ifNoneMatch.indexOf(_page.etag) >= 0) {
      r.code = 304;
      r.type = nullptr;
      return API_NO_BODY;
    }
    r.type = "text/html; charset=utf-8";
    r.extra += "Content-Encoding: gzip\r\n";
    r.extra += CSP;
    r.blob = _page.gz;
    r.blobLen = _page.gzLen;
    return API_NO_BODY;
  }
  if (get && p == "/favicon.ico" && _page.ico) {
    // From memory, like the page: also served while an RF test runs.
    r.extra = "ETag: \"";
    r.extra += _page.icoEtag;
    r.extra += "\"\r\nCache-Control: max-age=86400\r\n";
    if (req.ifNoneMatch.length() && req.ifNoneMatch.indexOf(_page.icoEtag) >= 0) {
      r.code = 304;
      r.type = nullptr;
      return API_NO_BODY;
    }
    r.type = "image/x-icon";
    r.blob = _page.ico;
    r.blobLen = _page.icoLen;
    return API_NO_BODY;
  }
  if (get && p == "/api/state") {
    state(r);
    return API_NO_BODY;
  }
  // While an RF test runs, requests are served from inside the keying code,
  // with the carrier on. Only what is answered from memory is served then:
  // the page, the status, and the test's own keep-alive and Stop. Nothing
  // that reads or writes the drive, saves, restarts or streams.
  if (_dev.rfTestBusy() &&
      !(m == "POST" && (p == "/api/test" || p == "/api/test/keep" || p == "/api/test/stop"))) {
    errorReply(r, 409, "an RF test is running: only its status and Stop are served until it is over");
    return get ? API_NO_BODY : API_REFUSED;
  }
  if (get && p == "/api/config") {
    getConfig(r);
    return API_NO_BODY;
  }
  if (get && p == "/api/config.txt") {
    String text;
    if (!_dev.readConfigText(text)) {
      errorReply(r, 409, "the computer holds the SMARTFOX drive: copy config.txt from there");
      return API_NO_BODY;
    }
    r.type = "text/plain; charset=utf-8";
    r.extra = "Content-Disposition: attachment; filename=\"config.txt\"\r\n";
    r.body = text;
    return API_NO_BODY;
  }
  if (get && p == "/api/presets") {
    presetList(r);
    return API_NO_BODY;
  }
  if (get && p == "/api/test/choices") {
    testChoices(r);
    return API_NO_BODY;
  }
  if (p.startsWith("/api/presets/")) {
    String id = p.substring(13);
    if (get) {
      presetShow(id, r);
      return API_NO_BODY;
    }
    if (m == "DELETE") {
      presetDelete(id, r);
      return API_REFUSED; // no body wanted; the reply is ready
    }
    errorReply(r, 405, "method not allowed");
    return API_REFUSED;
  }
  if (get && p == "/api/files") {
    std::vector<FoxFile> files;
    if (!_dev.listFiles(files)) {
      errorReply(r, 409, "the computer holds the SMARTFOX drive");
      return API_NO_BODY;
    }
    FoxStatus s;
    _dev.status(s);
    String &o = r.body;
    o += "{\"ok\":true,\"total\":";
    o += String((unsigned long)s.fsTotal);
    o += ",\"used\":";
    o += String((unsigned long)s.fsUsed);
    o += ",\"reserve\":";
    o += String((unsigned long)FS_RESERVE_BYTES);
    o += ",\"files\":[";
    for (size_t i = 0; i < files.size(); i++) {
      if (i)
        o += ',';
      o += "{\"name\":";
      jsonEscape(o, files[i].name);
      o += ",\"size\":";
      o += String((unsigned long)files[i].size);
      String why;
      o += ",\"audio\":";
      o += audioNameOk(files[i].name, why) ? "true" : "false";
      o += '}';
    }
    o += "]}";
    return API_NO_BODY;
  }

  String name;
  if (fileRoute(p, name)) {
    String why;
    if (!audioNameOk(name, why)) {
      errorReply(r, 400, why);
      return API_REFUSED;
    }
    FoxStatus s;
    _dev.status(s);
    if (s.storage != "fox") {
      errorReply(r, 409, "the computer holds the SMARTFOX drive: eject it first");
      return API_REFUSED;
    }
    if (_upActive || _streaming) {
      errorReply(r, 409, "another file transfer is running");
      return API_REFUSED;
    }
    if (get) {
      uint32_t size = 0;
      if (!_dev.fileOpen(name, size)) {
        errorReply(r, 404, "no such file");
        return API_NO_BODY;
      }
      r.type = "application/octet-stream";
      r.extra = "Content-Disposition: attachment; filename=\"" + name + "\"\r\n";
      r.stream = true;
      r.streamLen = size;
      _streaming = true;
      return API_NO_BODY;
    }
    if (s.busy) {
      errorReply(r, 409, "the fox is playing or testing: stop it first");
      return API_REFUSED;
    }
    if (m == "DELETE") {
      String err;
      if (!_dev.fileRemove(name, err))
        errorReply(r, 404, err.length() ? err : String("no such file"));
      else
        okReply(r);
      return API_NO_BODY;
    }
    if (m == "PUT") {
      if (s.band == BAND_80M) {
        errorReply(r, 409, "an 80 m fox plays no audio files");
        return API_REFUSED;
      }
      AudioKind kind = audioKindOf(name);
      uint32_t size = (uint32_t)req.contentLength;
      if (req.contentLength <= 0) {
        errorReply(r, 400, "the file is empty");
        return API_REFUSED;
      }
      if (size > audioMaxBytes(kind)) {
        errorReply(r, 413, String("too large: at most ") + String((unsigned long)(audioMaxBytes(kind) / 1000)) + " kB for this type");
        return API_REFUSED;
      }
      // The old copy stays until the new one is complete, so both must fit.
      uint32_t freeBytes = s.fsTotal > s.fsUsed ? s.fsTotal - s.fsUsed : 0;
      if (freeBytes < FS_RESERVE_BYTES || size > freeBytes - FS_RESERVE_BYTES) {
        errorReply(r, 507, "not enough room on the fox: delete a file first");
        return API_REFUSED;
      }
      String err;
      if (!_dev.fileBegin(name, size, err)) {
        errorReply(r, 507, err.length() ? err : String("could not start the upload"));
        return API_REFUSED;
      }
      _upHead = (uint8_t *)malloc(AUDIO_HEAD_BYTES);
      if (!_upHead) {
        _dev.fileAbort();
        errorReply(r, 503, "out of memory");
        return API_REFUSED;
      }
      _upActive = true;
      _upName = name;
      _upKind = kind;
      _upSize = size;
      _upGot = 0;
      _upHeadLen = 0;
      _upChecked = false;
      return API_UPLOAD;
    }
    errorReply(r, 405, "method not allowed");
    return API_REFUSED;
  }

  if (m == "POST" && (p == "/api/config" || p == "/api/config/validate" || p == "/api/time" ||
                      p == "/api/test" || p == "/api/test/stop" || p == "/api/test/keep" || p == "/api/restart" ||
                      p == "/api/usbdisk" || p == "/api/presets" || p == "/api/demo-files" || p == "/api/config/payload")) {
    if (req.contentLength > (long)API_BODY_MAX) {
      errorReply(r, 413, "request too large");
      return API_REFUSED;
    }
    return API_BUFFER;
  }

  errorReply(r, 404, "not found");
  return get ? API_NO_BODY : API_REFUSED;
}

void FoxApi::finish(const HttpRequest &req, const String &body, ApiReply &r) {
  const String &p = req.path;
  r = ApiReply();
  if (p == "/api/config/validate" || p == "/api/config") {
    // Only incoming config text must be ASCII. Firmware 1.x wrote UTF-8
    // dashes in the comments of the config.txt we still read after an update.
    for (unsigned i = 0; i < body.length(); i++) {
      unsigned char c = (unsigned char)body.charAt(i);
      if (c != '\n' && c != '\r' && c != '\t' && (c < 0x20 || c > 0x7e)) {
        errorReply(r, 422, "config.txt holds plain text only (a character outside ASCII was found)");
        return;
      }
    }
    if (p == "/api/config/validate") {
      validate(body, r, false);
      return;
    }
    String made; // left out: refused like a wrong one
    formValue(req.query, "rev", made);
    validate(body, r, true, &made);
  } else if (p == "/api/config/payload") {
    fieldPayload(body, r);
  } else if (p == "/api/time") {
    String v;
    long long epoch = 0;
    bool ok = formValue(body, "epoch", v) && v.length() >= 9 && v.length() <= 11;
    for (int i = 0; ok && i < (int)v.length(); i++) {
      char c = v.charAt(i);
      if (c < '0' || c > '9')
        ok = false;
      else
        epoch = epoch * 10 + (c - '0');
    }
    // 2024-01-01 .. 2100-01-01
    if (!ok || epoch < 1704067200LL || epoch > 4102444800LL) {
      errorReply(r, 422, "not a time between 2024 and 2100");
      return;
    }
    // auto=1: the page sets the clock by itself when it opens. Never while
    // the transmitter is on; the button on the Status page has no such limit
    // (as before), except during a test.
    String au;
    if (formValue(body, "auto", au)) {
      FoxStatus s;
      _dev.status(s);
      if (au != "1") {
        errorReply(r, 422, "auto: leave it out, or 1");
        return;
      }
      if (s.rf == RF_ARMED_FIELD || s.rf == RF_ARMED_BENCH || s.rf == RF_ARMED_TEST || s.busy) {
        errorReply(r, 409, "the fox is transmitting or testing: the clock is not set automatically now");
        return;
      }
    }
    String err;
    if (!_dev.setClock(epoch, err)) {
      errorReply(r, 409, err.length() ? err : String("the clock cannot be set now"));
      return;
    }
    okReply(r);
  } else if (p == "/api/test") {
    // An RF test: asked for in so many words, with the antenna warning of
    // this page acknowledged, once. Checked before anything else in the
    // request is. A request without "rf" never transmits, in any firmware.
    String rfS, rfText;
    bool rf = formValue(body, "rf", rfS);
    if (rf) {
      FoxStatus s;
      _dev.status(s);
      String ack, seq, rfKind, rfSec;
      formValue(body, "ack", ack);
      formValue(body, "seq", seq);
      formValue(body, "kind", rfKind);
      if (!s.rfTestCapable) {
        errorReply(r, 403, "this firmware has no RF tests from the web page");
        return;
      }
      // Looked at: the number is used up, whatever follows.
      String want = String((unsigned long)_rfSeq);
      _rfSeq++;
      if (seq != want) {
        errorReply(r, 409, "this request was made for an earlier state of the page: nothing was started");
        return;
      }
      if (rfS != "1") {
        errorReply(r, 422, "rf: leave it out for a test without RF, or 1");
        return;
      }
      if (ack != "antenna-v1") {
        errorReply(r, 422, "an RF test needs the antenna or dummy load warning acknowledged");
        return;
      }
      // What was removed in 2.0.0-rc.16 is refused by name, so that a page
      // from before (or anything else that still asks for it) is told, and
      // nothing of an old request is read as a new one: an RF test with a
      // time from the page ("sec"), and the frequency test.
      if (rfKind == "freqtest") {
        errorReply(r, 422, "the frequency test was removed in firmware 2.0.0-rc.16: nothing was started. Reload this page");
        return;
      }
      if (formValue(body, "sec", rfSec)) {
        errorReply(r, 422, "RF tests with a time from the page were removed in firmware 2.0.0-rc.16: nothing was started. Reload this page");
        return;
      }
      // Callsign, the CW messages, or a payload chosen on the page.
      // Unsaved text, the LED and everything else: no RF test.
      // Or one audio file of the drive, by its name (2.0.0-rc.17).
      if (rfTestKindOf(rfKind.c_str()) == RFK_NONE && rfKind != "file") {
        errorReply(r, 422, rfTestRefusalText(RFR_KIND));
        return;
      }
      // full=1, in so many words: sent once, to its own end. The fox works
      // out the bound it runs under; nothing in the request can set one.
      String fullS;
      if (!formValue(body, "full", fullS) || fullS != "1") {
        errorReply(r, 422, "an RF test is asked for with full=1 (sent once, to its end): nothing was started");
        return;
      }
      if (_upActive || _streaming) {
        errorReply(r, 409, "a file transfer is running: no RF test");
        return;
      }
      if (s.storage != "fox" || configHasErrors(_dev.bootIssues())) {
        errorReply(r, 409, "the fox has no usable drive or configuration: no RF test");
        return;
      }
      if (rfKind == "file") {
        // "Transmit" on the Audio files page: exactly the file named, once.
        // The name is one the page may name at all (as for reading or
        // deleting a file), and must be, character for character, a file
        // the drive lists; nothing is looked for under another spelling,
        // and no payload, setting or file is read as text or written.
        String name, why;
        if (s.band == BAND_80M) {
          errorReply(r, 422, "an 80 m fox transmits no audio files: nothing was started");
          return;
        }
        if (!formValue(body, "name", name) || !audioNameOk(name, why)) {
          errorReply(r, 422, String("not sent: ") + (why.length() ? why : String("name: the audio file to transmit")));
          return;
        }
        std::vector<RfFile> rfFiles;
        if (!rfFileList(_dev, rfFiles)) {
          errorReply(r, 409, "the fox does not hold its drive: no RF test");
          return;
        }
        RfProgram prog;
        if (!rfProgramForFile(name, s.band, rfFiles, prog, why)) {
          errorReply(r, why.indexOf("not on the fox") >= 0 ? 404 : 422, String("\"") + name + "\" not sent: " + why);
          return;
        }
        rfText = name;
      }
      if (rfKind == "payload") {
        // Which payload: loaded, checked and compiled here, before anything
        // is asked of the device. Nothing on the fox is changed by it.
        String src, title, text, why;
        int code = 422;
        if (!formValue(body, "src", src)) {
          errorReply(r, 422, "a payload test needs src: active, sample:<id> or saved:<id>");
          return;
        }
        if (src == "stored") {
          // The payload saved in config.txt, and only if it is the text the
          // page shows: the page names its text (sum), the fox compares.
          // Read here, at the request; never the editor's text itself.
          String cfgText, sum;
          if (!_dev.readConfigText(cfgText)) {
            errorReply(r, 409, "the fox does not hold its drive: the saved payload cannot be read");
            return;
          }
          Config stored;
          configDefaults(stored, s.band, false);
          configParse(cfgText.c_str(), stored);
          text = stored.payload;
          text.trim();
          if (!formValue(body, "sum", sum) || sum != sumText(text)) {
            errorReply(r, 409, "the payload saved on the fox is not the one in this editor: save it first");
            return;
          }
          if (text.length() == 0) {
            errorReply(r, 409, "the saved payload is empty");
            return;
          }
          ConfigIssues pis;
          PayloadPlan pplan;
          if (!checkPayload(text, pis, pplan)) {
            errorReply(r, 422, "the saved payload has errors: fix them first");
            return;
          }
        } else if (!choiceText(src, title, text, code, why)) {
          errorReply(r, code, why);
          return;
        }
        rfText = presetRunnable(text);
        RfProgram prog;
        std::vector<RfFile> rfFiles;
        bool haveFiles = rfFileList(_dev, rfFiles);
        if (!rfProgramCompile(rfText, _dev.running(), s.band, s.tempC, s.batV, prog, why, haveFiles ? &rfFiles : nullptr)) {
          errorReply(r, 422, String("not sent, ") + why);
          return;
        }
      }
    }
    String kind, sec;
    formValue(body, "kind", kind);
    long seconds = 30;
    if (formValue(body, "sec", sec) && (!parseInteger(sec, seconds) || seconds < 1 || seconds > 180)) {
      errorReply(r, 422, "sec: 1 to 180");
      return;
    }
    if (kind != "led" && kind != "cwmsg1" && kind != "cwmsg2" && kind != "cwmsg3" && kind != "id" &&
        kind != "payload" && kind != "text" && !(rf && kind == "file")) {
      errorReply(r, 422, "kind: led, cwmsg1, cwmsg2, cwmsg3, id, payload or text");
      return;
    }
    String runText;
    if (kind == "text") {
      // The payload in the editor, not yet saved. Checked like a saved one;
      // run without RF like every test.
      String raw, why;
      formValue(body, "text", raw);
      raw.replace("\r", "");
      if (!presetTextOk(raw, why)) {
        errorReply(r, 422, why);
        return;
      }
      ConfigIssues is;
      PayloadPlan plan;
      if (!checkPayload(raw, is, plan)) {
        errorReply(r, 422, "the payload has errors: fix them first");
        return;
      }
      runText = presetRunnable(raw);
    }
    if (_upActive || _streaming) {
      errorReply(r, 409, "a file transfer is running");
      return;
    }
    if (rf)
      runText = rfText;
    String err;
    // An RF test: no time is handed to the device (0); the device refuses any other.
    if (!_dev.startTest(kind, rf ? 0 : (uint32_t)seconds, runText, rf, err)) {
      errorReply(r, 409, err.length() ? err : String("cannot start the test now"));
      return;
    }
    okReply(r);
    if (rf) {
      _rfRun = _rfSeq - 1; // the number this request used
      _rfKeepRefused = 0;
      _rfKeepDenied = 0;
      char key[20];
      snprintf(key, sizeof(key), "%08lx%08lx", (unsigned long)_dev.randomWord(), (unsigned long)_dev.randomWord());
      _rfKey = key;
      r.body = "{\"ok\":true,\"key\":\"";
      r.body += _rfKey;
      r.body += "\"}";
    }
  } else if (p == "/api/test/keep") {
    // "I am still here", from the page that started the RF test, for that
    // test only: run is the number it was started with, key what the fox
    // answered to that page alone. Anything else is refused and keeps nothing
    // alive, and so is a report that comes when the test is over, by the
    // silence limit too. It never adds time to a test. (The status is not
    // read here: that would measure the battery in the middle of a
    // transmission.)
    String run, key;
    formValue(body, "run", run);
    formValue(body, "key", key);
    const char *no = nullptr;
    if (_rfRun == 0 || run != String((unsigned long)_rfRun))
      no = "no RF test was started with this number: nothing is kept alive";
    else if (key != _rfKey)
      no = "this RF test was not started from this page: nothing is kept alive";
    if (no) {
      if (_rfKeepRefused < 0xFFFF)
        _rfKeepRefused++;
      errorReply(r, 409, no);
      return;
    }
    // From the right page, but too late. Not counted: every page that is told
    // of the end a moment after it sends one of these.
    if (!_dev.testKeepAlive()) {
      errorReply(r, 409, "this RF test is over: nothing is kept alive");
      return;
    }
    okReply(r);
  } else if (p == "/api/test/stop") {
    _dev.stopTest();
    okReply(r);
  } else if (p == "/api/presets") {
    presetSave(req, body, r);
  } else if (p == "/api/demo-files") {
    demoFiles(r);
  } else if (p == "/api/restart") {
    String err;
    if (!_dev.restart(err)) {
      errorReply(r, 409, err);
      return;
    }
    okReply(r);
  } else if (p == "/api/usbdisk") {
    String err;
    if (_upActive || _streaming) {
      errorReply(r, 409, "a file transfer is running");
      return;
    }
    if (!_dev.usbDisk(err)) {
      errorReply(r, 409, err.length() ? err : String("cannot hand over the drive now"));
      return;
    }
    okReply(r);
  } else {
    errorReply(r, 404, "not found");
  }
}

bool FoxApi::flushHead(ApiReply &reply, bool final) {
  size_t want = _upSize < AUDIO_HEAD_BYTES ? _upSize : AUDIO_HEAD_BYTES;
  if (_upChecked || (_upHeadLen < want && !final))
    return true;
  String why;
  if (!audioHeadOk(_upKind, _upHead, _upHeadLen, _upSize, why)) {
    uploadAbort();
    errorReply(reply, 422, why);
    return false;
  }
  _upChecked = true;
  if (_upHeadLen && !_dev.fileWrite(_upHead, _upHeadLen)) {
    uploadAbort();
    errorReply(reply, 507, "writing to the fox failed");
    return false;
  }
  return true;
}

bool FoxApi::uploadData(const uint8_t *data, size_t n, ApiReply &reply) {
  if (!_upActive)
    return false;
  if (_upGot + n > _upSize) {
    uploadAbort();
    errorReply(reply, 400, "more data than announced");
    return false;
  }
  _upGot += n;
  if (!_upChecked) {
    size_t want = _upSize < AUDIO_HEAD_BYTES ? _upSize : AUDIO_HEAD_BYTES;
    size_t take = want - _upHeadLen;
    if (take > n)
      take = n;
    memcpy(_upHead + _upHeadLen, data, take);
    _upHeadLen += take;
    data += take;
    n -= take;
    if (!flushHead(reply, false))
      return false;
  }
  if (n && !_dev.fileWrite(data, n)) {
    uploadAbort();
    errorReply(reply, 507, "writing to the fox failed");
    return false;
  }
  return true;
}

void FoxApi::uploadEnd(ApiReply &reply) {
  if (!_upActive) {
    return;
  }
  if (_upGot != _upSize) {
    uploadAbort();
    errorReply(reply, 400, "the upload was cut short");
    return;
  }
  if (!flushHead(reply, true))
    return;
  String why;
  if (!_dev.fileCheck(why)) {
    uploadAbort();
    errorReply(reply, 422, why);
    return;
  }
  String err;
  bool ok = _dev.fileCommit(err);
  free(_upHead);
  _upHead = nullptr;
  _upActive = false;
  if (!ok) {
    errorReply(reply, 507, err.length() ? err : String("could not store the file"));
    return;
  }
  okReply(reply);
}

void FoxApi::uploadAbort() {
  if (!_upActive)
    return;
  _dev.fileAbort();
  free(_upHead);
  _upHead = nullptr;
  _upActive = false;
}

void FoxApi::streamDone() {
  if (_streaming) {
    _dev.fileClose();
    _streaming = false;
  }
}

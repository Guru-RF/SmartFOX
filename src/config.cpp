#include "txfreq.h"
#include "config.h"
#include "numfmt.h"
#include "payloadcheck.h"
#include "version.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------- defaults

void configDefaults(Config &c, BandMode band, bool fresh) {
  bool is80 = (band == BAND_80M);
  c.fmFreq = is80 ? "3.580" : "145.450";
  c.fmFreqList = "";
  c.fmOffset = is80 ? "2000" : "30000";
  // 2 m: the correction a file without the key stands for as well.
  c.txOffsetHz = is80 ? "0" : String(TX_OFFSET_DEFAULT_2M_HZ);
  c.cwWPM = 24;
  c.cwFreq = "750";
  c.cwVolume = 100;
  c.modVolume = 32;
  c.cwMessage = "";
  // A file from firmware 1.x without this key gets the old long text, as it
  // always did; a new fox starts with the short ARDF classic.
  if (fresh)
    c.cwMessage1 = "MOE";
  else
    c.cwMessage1 = is80 ? "VVV de ON6URE  QRP CW BEACON ON 80M"
                        : "VVV de ON6URE  LOCATOR IS JO20cw  PWR IS 32mW  ANT "
                          "IS A NAGOYA MINI VERTICAL";
  // Messages 2 and 3: a new fox gets two test texts (config.h). A file that
  // exists is never given them: a key that is missing or empty stays empty,
  // so no fox starts sending something its owner did not put there.
  c.cwMessage2 = fresh ? CONFIG_TEST_MESSAGE2 : "";
  c.cwMessage3 = fresh ? CONFIG_TEST_MESSAGE3 : "";
  c.idCallsign = "ON6URE";
  c.payload = "";
  c.ardfSlot = 0;
  c.ardfCycleMin = 5;
  c.idIntervalMin = 10;
  c.freqCycleSec = 0;
  c.runWindow = "";
  c.currentTime = "";
  c.batLowVolts = 3.5f;
  c.batCutoffVolts = 3.0f;
  c.sleepBetweenSlots = true;
  c.txEnable = fresh ? false : SMARTFOX_LEGACY_TX_ENABLE;
  c.usbDisk = "auto";
  c.txEnableSeen = false;
}

// What a new fox is given: short, the same every time, and nothing in it
// needs a file. (Before 2.0.0-rc.4 the 2 m default picked files at random
// from a drive that a new fox does not have.)
const char *configStarterPayload(BandMode band) {
  if (band == BAND_80M)
    return "cwmsg1\nwait 5\nid\nwait 20\n";
  return "signal\ncwmsg1\nwait 1\nid\nnosignal\nwait 20\n";
}

static const char *defaultPayload(BandMode band) { return configStarterPayload(band); }

String configDefaultText(BandMode band) {
  Config c;
  configDefaults(c, band, true);
  c.payload = defaultPayload(band);
  return configSerialize(c, band);
}

uint32_t configTextSum(const String &t) {
  uint32_t h = 2166136261UL;
  for (size_t i = 0; i < t.length(); i++) {
    h ^= (uint8_t)t.charAt(i);
    h *= 16777619UL;
  }
  return h;
}

String configPayloadSum(const Config &c) {
  String t = c.payload;
  t.trim();
  char b[12];
  snprintf(b, sizeof(b), "%08lx", (unsigned long)configTextSum(t));
  return String(b);
}

String configPayloadFrom(const Config &c) {
  const String &f = c.payloadFrom;
  if (f.length() < 10 || f.length() > 8 + 1 + 40 || f.charAt(8) != ' ' || f.substring(0, 8) != configPayloadSum(c))
    return "";
  for (unsigned i = 9; i < f.length(); i++) {
    unsigned char ch = (unsigned char)f.charAt(i);
    if (ch < 0x20 || ch > 0x7e || ch == '"')
      return "";
  }
  return f;
}

// ------------------------------------------------------------------- parse

static bool isTrue(const String &v) { return v == "true" || v == "1"; }

void configParse(const char *yaml, Config &cfg) {
  String line;
  String payloadBlock = "";
  bool inPayload = false;

  while (*yaml) {
    line = "";
    while (*yaml && *yaml != '\n')
      line += *yaml++;
    if (*yaml == '\n')
      yaml++;

    line.trim();
    if (line.startsWith("#") || line.length() == 0)
      continue;

    if (inPayload) {
      payloadBlock += line + "\n";
      continue;
    }

    int colonIndex = line.indexOf(':');
    if (colonIndex <= 0)
      continue;
    String key = line.substring(0, colonIndex);
    String value = line.substring(colonIndex + 1);
    key.trim();
    value.trim();

    if (value == "|") {
      if (key == "payload")
        inPayload = true;
      continue;
    }

    // A '#' outside quotes starts a comment.
    {
      bool inQuote = false;
      int cut = -1;
      for (int i = 0; i < (int)value.length(); i++) {
        char c = value.charAt(i);
        if (c == '"')
          inQuote = !inQuote;
        else if (c == '#' && !inQuote) {
          cut = i;
          break;
        }
      }
      if (cut >= 0)
        value = value.substring(0, cut);
      value.trim();
    }
    value.replace("\"", "");
    value.trim();

    if (key == "fmFreq") cfg.fmFreq = value;
    else if (key == "fmFreqList") cfg.fmFreqList = value;
    else if (key == "fmOffset") cfg.fmOffset = value;
    // An empty value keeps the default, like a missing key.
    else if (key == "txOffsetHz") { if (value.length()) cfg.txOffsetHz = value; }
    else if (key == "cwWPM") cfg.cwWPM = value.toInt();
    else if (key == "cwFreq") cfg.cwFreq = value;
    // Nothing that is a number keeps the default too: 0 is a setting of its
    // own (a carrier without a tone), and "cwVolume:" does not ask for it.
    else if (key == "cwVolume") { if (value.length() && (isdigit((unsigned char)value.charAt(0)) || value.charAt(0) == '-')) cfg.cwVolume = value.toInt(); }
    else if (key == "modVolume") cfg.modVolume = value.toInt();
    else if (key == "cwMessage") cfg.cwMessage = value;
    else if (key == "cwMessage1") cfg.cwMessage1 = value;
    else if (key == "cwMessage2") cfg.cwMessage2 = value;
    else if (key == "cwMessage3") cfg.cwMessage3 = value;
    else if (key == "idCallsign") cfg.idCallsign = value;
    else if (key == "ardfSlot") cfg.ardfSlot = value.toInt();
    else if (key == "ardfCycleMin") cfg.ardfCycleMin = value.toInt();
    else if (key == "idIntervalMin") cfg.idIntervalMin = value.toInt();
    else if (key == "freqCycleSec") cfg.freqCycleSec = value.toInt();
    else if (key == "runWindow") cfg.runWindow = value;
    else if (key == "currentTime") cfg.currentTime = value;
    // An empty value keeps the default. (2.0.0-rc.2 wrote "batLowVolts: "
    // with nothing after it when it saved; that must not switch the
    // battery protection off.)
    else if (key == "batLowVolts") { if (value.length()) cfg.batLowVolts = value.toFloat(); }
    else if (key == "batCutoffVolts") { if (value.length()) cfg.batCutoffVolts = value.toFloat(); }
    else if (key == "sleepBetweenSlots") cfg.sleepBetweenSlots = isTrue(value);
    else if (key == "txEnable") {
      cfg.txEnable = isTrue(value);
      cfg.txEnableSeen = true;
    } else if (key == "usbDisk") cfg.usbDisk = value;
    else if (key == "payload") cfg.payload = value;
    else if (key == "payloadFrom") cfg.payloadFrom = value;
  }

  if (payloadBlock.length() > 0)
    cfg.payload = payloadBlock;

  if (cfg.cwMessage1.length() == 0 && cfg.cwMessage.length() > 0)
    cfg.cwMessage1 = cfg.cwMessage;
}

// Line by line, as configParse() reads it. Not configSerialize(): that adds its
// comments, and a text of 15 KB would no longer fit in the 16 KB of config.txt.
String configTextTxOff(const String &text) {
  Config was;
  was.txEnableSeen = was.txEnable = false;
  configParse(text.c_str(), was);
  if (was.txEnableSeen && !was.txEnable)
    return text;
  const String off = text.indexOf("\r\n") >= 0 ? "txEnable: false\r\n" : "txEnable: false\n";
  String out;
  out.reserve(text.length() + off.length() + 1);
  bool done = false;
  const char *p = text.c_str();
  while (*p) {
    const char *end = p;
    while (*end && *end != '\n')
      end++;
    if (*end)
      end++;
    String line;
    line.concat(p, end - p);
    const int colon = line.indexOf(':');
    String key = line.substring(0, colon), value = line.substring(colon + 1);
    key.trim();
    value.trim();
    if (key == "payload" && value == "|")
      break; // no more settings after this line
    done = done || key == "txEnable";
    out += key == "txEnable" ? off : line;
    p = end;
  }
  if (!done) {
    if (out.length() && !out.endsWith("\n"))
      out += "\n";
    out += off;
  }
  out += p;
  return out;
}

// --------------------------------------------------------------- serialize

// "3.5", "3.25". A value that is not a number is written as 0 (= off), never as
// nothing: an empty value would not survive being read back.
static String fmtVolts(float v) {
  char b[16];
  if (!fmtFixed(b, sizeof(b), (double)v, 2))
    return String("0.0");
  // 3.50 -> 3.5, 3.00 -> 3.0
  size_t n = strlen(b);
  if (n > 1 && b[n - 1] == '0')
    b[n - 1] = 0;
  return String(b);
}

static void kvS(String &o, const char *k, const String &v) {
  o += k;
  o += ": \"";
  o += v;
  o += "\"\n";
}

static void kvI(String &o, const char *k, long v) {
  o += k;
  o += ": ";
  o += String(v);
  o += "\n";
}

String configSerialize(const Config &c, BandMode band) {
  bool is80 = (band == BAND_80M);
  String o;
  o.reserve(2600);
  o += is80 ? "# SmartFOX 80M - HF CW beacon (3.5 MHz band)\n"
            : "# SmartFOX 2M - VHF FM beacon (145 MHz band)\n";
  o += "# Edit on the fox's web page: plug in USB, open http://" SMARTFOX_IP_STR "/\n";
  o += "\n# Transmitting. false = the fox stays silent until it is enabled on\n"
       "# the web page or with \"txenable on\" on the serial port.\n";
  o += "txEnable: ";
  o += c.txEnable ? "true\n" : "false\n";
  o += "\n# RF\n";
  kvS(o, "fmFreq", c.fmFreq);
  o += is80 ? "# comma list e.g. \"3.560,3.580\" enables rotation; empty = no rotation\n"
            : "# comma list e.g. \"145.450,145.550\" enables rotation; empty = no rotation\n";
  kvS(o, "fmFreqList", c.fmFreqList);
  kvS(o, "fmOffset", c.fmOffset);
  if (!is80) {
    o += "# Whole Hz added to every frequency asked of the radio chip, -5000 to 5000.\n"
         "# This unit's own correction: measure it, then set it. 0 = none.\n";
    o += "txOffsetHz: ";
    o += c.txOffsetHz;
    o += "\n";
  }
  o += "# 0 = no rotation, else seconds per freq in fmFreqList\n";
  kvI(o, "freqCycleSec", c.freqCycleSec);
  if (is80) {
    o += "\n# CW (carrier is keyed directly on HF - no sidetone / volume settings)\n";
    kvI(o, "cwWPM", c.cwWPM);
  } else {
    o += "\n# CW (sidetone-keyed over FM carrier)\n";
    kvI(o, "cwWPM", c.cwWPM);
    kvS(o, "cwFreq", c.cwFreq);
    o += "# CW tone volume 0-100 (% of max). Lower if your receiver crackles.\n"
         "# 0 = no tone: the carrier alone.\n";
    kvI(o, "cwVolume", c.cwVolume);
    o += "# MOD playback gain (micromod). 256 = unity. 64 = no-distortion for\n"
         "# 4-channel MODs, 32 or less for 8-channel. Lower if playback clips.\n";
    kvI(o, "modVolume", c.modVolume);
  }
  kvS(o, "cwMessage1", c.cwMessage1);
  kvS(o, "cwMessage2", c.cwMessage2);
  kvS(o, "cwMessage3", c.cwMessage3);
  o += "\n# Legal callsign ID watchdog (0 = disabled)\n";
  kvS(o, "idCallsign", c.idCallsign);
  kvI(o, "idIntervalMin", c.idIntervalMin);
  o += "\n# ARDF: 0 = continuous TX, 1..5 = which slot in the cycle\n";
  kvI(o, "ardfSlot", c.ardfSlot);
  kvI(o, "ardfCycleMin", c.ardfCycleMin);
  o += "\n# Schedule (RTC seeded once at boot from currentTime)\n";
  kvS(o, "runWindow", c.runWindow);
  kvS(o, "currentTime", c.currentTime);
  o += "\n# Battery watchdog (1S 3.7 V LiPo) - set both to 0 to disable.\n";
  o += "batLowVolts: " + fmtVolts(c.batLowVolts) + "\n";
  o += "batCutoffVolts: " + fmtVolts(c.batCutoffVolts) + "\n";
  o += "sleepBetweenSlots: ";
  o += c.sleepBetweenSlots ? "true\n" : "false\n";
  o += "\n# USB drive SMARTFOX: auto = only when the computer does not use the\n"
       "# web page's network link, on = always, off = only on request.\n";
  kvS(o, "usbDisk", c.usbDisk);
  if (is80) {
    o += "\n# Payload commands (80M CW-only, no audio playback):\n"
         "#   wait <s> | freq <MHz> | repeat <n> ... end\n"
         "#   cwmsg1 | cwmsg2 | cwmsg3 | cw0 | cw1 | id | temp | bat\n";
  } else {
    o += "\n# Payload commands:\n"
         "#   signal | nosignal | wait <s>\n"
         "#   play <file.wav|file.rtttl|file.mod> | random *.wav | random *.rtttl\n"
         "#   tone <hz> <ms> | homing <s> | freq <MHz>\n"
         "#   repeat <n> ... end\n"
         "#   cwmsg1 | cwmsg2 | cwmsg3 | cw0 | cw1 | id | temp | bat\n"
         "#   ring | busy | congestion | pwm\n";
  }
  {
    // A note only: nothing runs from it. Kept while it names this payload.
    String from = configPayloadFrom(c);
    if (from.length()) {
      o += "# Where the payload below was copied from (Setup, Field payload).\n";
      kvS(o, "payloadFrom", from);
    }
  }
  o += "payload: |\n";
  const char *p = c.payload.c_str();
  while (*p) {
    String line;
    while (*p && *p != '\n')
      line += *p++;
    if (*p == '\n')
      p++;
    line.trim();
    if (line.length() == 0)
      continue;
    o += "  ";
    o += line;
    o += "\n";
  }
  return o;
}

// -------------------------------------------------------------------- json

void jsonEscape(String &out, const String &s) {
  out += '"';
  for (int i = 0; i < (int)s.length(); i++) {
    char c = s.charAt(i);
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (c == '\n') {
      out += "\\n";
    } else if ((unsigned char)c < 0x20) {
      char b[8];
      snprintf(b, sizeof(b), "\\u%04x", (unsigned)(unsigned char)c);
      out += b;
    } else {
      out += c;
    }
  }
  out += '"';
}

static void jS(String &o, const char *k, const String &v, bool comma = true) {
  o += '"';
  o += k;
  o += "\":";
  jsonEscape(o, v);
  if (comma)
    o += ',';
}

static void jI(String &o, const char *k, long v) {
  o += '"';
  o += k;
  o += "\":";
  o += String(v);
  o += ',';
}

static void jB(String &o, const char *k, bool v) {
  o += '"';
  o += k;
  o += "\":";
  o += v ? "true" : "false";
  o += ',';
}

void configToJson(const Config &c, String &o) {
  o += '{';
  jB(o, "txEnable", c.txEnable);
  jS(o, "fmFreq", c.fmFreq);
  jS(o, "fmFreqList", c.fmFreqList);
  jS(o, "fmOffset", c.fmOffset);
  jS(o, "txOffsetHz", c.txOffsetHz);
  jI(o, "freqCycleSec", c.freqCycleSec);
  jI(o, "cwWPM", c.cwWPM);
  jS(o, "cwFreq", c.cwFreq);
  jI(o, "cwVolume", c.cwVolume);
  jI(o, "modVolume", c.modVolume);
  jS(o, "cwMessage1", c.cwMessage1);
  jS(o, "cwMessage2", c.cwMessage2);
  jS(o, "cwMessage3", c.cwMessage3);
  jS(o, "idCallsign", c.idCallsign);
  jI(o, "idIntervalMin", c.idIntervalMin);
  jI(o, "ardfSlot", c.ardfSlot);
  jI(o, "ardfCycleMin", c.ardfCycleMin);
  jS(o, "runWindow", c.runWindow);
  jS(o, "currentTime", c.currentTime);
  jS(o, "batLowVolts", fmtVolts(c.batLowVolts));
  jS(o, "batCutoffVolts", fmtVolts(c.batCutoffVolts));
  jB(o, "sleepBetweenSlots", c.sleepBetweenSlots);
  jS(o, "usbDisk", c.usbDisk);
  jS(o, "payloadFrom", configPayloadFrom(c));
  jS(o, "payload", c.payload, false);
  o += '}';
}

// ---------------------------------------------------------------- parsers

bool parseDecimal(const String &s, double &out) {
  const char *p = s.c_str();
  if (!*p)
    return false;
  int digits = 0, dots = 0;
  for (const char *q = p; *q; q++) {
    if (*q >= '0' && *q <= '9')
      digits++;
    else if (*q == '.')
      dots++;
    else
      return false;
  }
  if (digits == 0 || dots > 1 || s.length() > 12)
    return false;
  out = strtod(p, nullptr);
  return true;
}

bool parseInteger(const String &s, long &out) {
  const char *p = s.c_str();
  if (*p == '-')
    p++;
  if (!*p || s.length() > 9)
    return false;
  for (const char *q = p; *q; q++)
    if (*q < '0' || *q > '9')
      return false;
  out = strtol(s.c_str(), nullptr, 10);
  return true;
}

static bool twoDigits(const char *p, int &v) {
  if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9')
    return false;
  v = (p[0] - '0') * 10 + (p[1] - '0');
  return true;
}

bool parseRunWindow(const String &s, int &startMin, int &endMin) {
  // HH:MM-HH:MM
  if (s.length() != 11)
    return false;
  const char *p = s.c_str();
  int h1, m1, h2, m2;
  if (!twoDigits(p, h1) || p[2] != ':' || !twoDigits(p + 3, m1) || p[5] != '-' ||
      !twoDigits(p + 6, h2) || p[8] != ':' || !twoDigits(p + 9, m2))
    return false;
  if (h1 > 23 || h2 > 23 || m1 > 59 || m2 > 59)
    return false;
  startMin = h1 * 60 + m1;
  endMin = h2 * 60 + m2;
  return true;
}

bool parseClockText(const String &s) {
  // YYYY-MM-DD HH:MM:SS
  if (s.length() != 19)
    return false;
  const char *p = s.c_str();
  int yh, yl, mo, d, h, m, sec;
  if (!twoDigits(p, yh) || !twoDigits(p + 2, yl) || p[4] != '-' || !twoDigits(p + 5, mo) ||
      p[7] != '-' || !twoDigits(p + 8, d) || (p[10] != ' ' && p[10] != 'T') ||
      !twoDigits(p + 11, h) || p[13] != ':' || !twoDigits(p + 14, m) || p[16] != ':' ||
      !twoDigits(p + 17, sec))
    return false;
  int y = yh * 100 + yl;
  return y >= 1970 && mo >= 1 && mo <= 12 && d >= 1 && d <= 31 && h <= 23 && m <= 59 && sec <= 59;
}

bool freqInBand(double mhz, BandMode band) {
  if (band == BAND_80M)
    return mhz >= 3.5 && mhz <= 4.0;
  return mhz >= 144.0 && mhz <= 148.0;
}

// A whole number of Hz; "+520" is taken as 520.
static bool parseOffsetText(const String &t, long &v) {
  if (t.length() > 1 && t.charAt(0) == '+' && t.charAt(1) >= '0' && t.charAt(1) <= '9')
    return parseInteger(t.substring(1), v);
  return parseInteger(t, v);
}

bool configTxOffset(const Config &c, long &hz) {
  long v;
  if (!parseOffsetText(c.txOffsetHz, v) || v < -TX_OFFSET_MAX_HZ || v > TX_OFFSET_MAX_HZ)
    return false;
  hz = v;
  return true;
}

// A 2 m frequency with the correction must still be in the band.
static bool setpointInBand(double mhz, long offsetHz) {
  uint64_t set;
  return txSetpoint(mhzToCentiHz(mhz), offsetHz, set) == TXS_OK; // (a double here: exact to well under 1 Hz)
}

bool freqInAnyBand(double mhz) { return freqInBand(mhz, BAND_80M) || freqInBand(mhz, BAND_2M); }

// ---------------------------------------------------------------- validate

static void add(ConfigIssues &is, IssueLevel l, const char *key, const String &text) {
  ConfigIssue i;
  i.level = l;
  i.key = key;
  i.text = text;
  is.push_back(i);
}

bool configHasErrors(const ConfigIssues &issues) {
  for (size_t i = 0; i < issues.size(); i++)
    if (issues[i].level == ISSUE_ERROR)
      return true;
  return false;
}

static const char *bandName(BandMode b) { return b == BAND_80M ? "80 m" : "2 m"; }

static void checkFreq(ConfigIssues &is, const char *key, const String &v, BandMode band) {
  double mhz;
  if (!parseDecimal(v, mhz)) {
    add(is, ISSUE_ERROR, key, "\"" + v + "\" is not a frequency in MHz, e.g. " +
                                  (band == BAND_80M ? "3.580" : "145.450"));
    return;
  }
  if (!freqInBand(mhz, band)) {
    add(is, ISSUE_ERROR, key,
        v + " MHz is outside the " + bandName(band) + " band of this fox (" +
            (band == BAND_80M ? "3.500 to 4.000" : "144.000 to 148.000") + " MHz)");
    return;
  }
  if (band == BAND_2M && mhz > 146.0)
    add(is, ISSUE_WARN, key, v + " MHz is above 146 MHz: outside the 2 m band in IARU Region 1");
  if (band == BAND_80M && mhz > 3.8)
    add(is, ISSUE_WARN, key, v + " MHz is above 3.8 MHz: outside the 80 m band in IARU Region 1");
}

static void checkText(ConfigIssues &is, const char *key, const String &v, size_t maxLen) {
  if (v.length() > maxLen)
    add(is, ISSUE_ERROR, key, String("longer than ") + String((long)maxLen) + " characters");
  for (int i = 0; i < (int)v.length(); i++) {
    unsigned char c = (unsigned char)v.charAt(i);
    if (c == '"' || c < 0x20 || c > 0x7e) {
      add(is, ISSUE_ERROR, key, "only plain text without double quotes can be stored");
      return;
    }
  }
}

static void checkMessage(ConfigIssues &is, const char *key, const String &v) {
  checkText(is, key, v, 200);
  String bad;
  for (int i = 0; i < (int)v.length(); i++) {
    char c = v.charAt(i);
    if (c == ' ' || payloadMorseKnown(c) || bad.indexOf(c) >= 0)
      continue;
    if (bad.length() < 12)
      bad += c;
  }
  if (bad.length())
    add(is, ISSUE_WARN, key, "has no Morse code and is skipped: " + bad);
}

static bool callsignOk(const String &s) {
  if (s.length() < 3 || s.length() > 12)
    return false;
  bool letter = false, digit = false;
  for (int i = 0; i < (int)s.length(); i++) {
    char c = s.charAt(i);
    if (c >= 'a' && c <= 'z')
      c = (char)(c - 32);
    if (c >= 'A' && c <= 'Z')
      letter = true;
    else if (c >= '0' && c <= '9')
      digit = true;
    else if (c != '/')
      return false;
  }
  return letter && digit;
}

static void checkRange(ConfigIssues &is, const char *key, long v, long lo, long hi) {
  if (v < lo || v > hi)
    add(is, ISSUE_ERROR, key,
        String(v) + " is outside " + String(lo) + " to " + String(hi));
}

bool configValidate(const Config &c, BandMode band, ConfigIssues &is,
                    const std::vector<String> *files) {
  bool is80 = (band == BAND_80M);

  checkFreq(is, "fmFreq", c.fmFreq, band);

  // frequency list
  int nFreq = 0;
  {
    int start = 0;
    const String &csv = c.fmFreqList;
    while (start < (int)csv.length()) {
      int comma = csv.indexOf(',', start);
      if (comma < 0)
        comma = csv.length();
      String piece = csv.substring(start, comma);
      piece.trim();
      if (piece.length() > 0) {
        nFreq++;
        checkFreq(is, "fmFreqList", piece, band);
      }
      start = comma + 1;
    }
    if (nFreq > FREQ_LIST_MAX)
      add(is, ISSUE_ERROR, "fmFreqList", String("more than ") + String((long)FREQ_LIST_MAX) + " frequencies");
  }
  checkRange(is, "freqCycleSec", c.freqCycleSec, 0, 86400);
  if (c.freqCycleSec > 0 && nFreq < 2)
    add(is, ISSUE_WARN, "freqCycleSec", "rotation needs at least two frequencies in fmFreqList");
  if (c.freqCycleSec == 0 && nFreq >= 2)
    add(is, ISSUE_INFO, "fmFreqList", "the list is not used while freqCycleSec is 0");

  long off;
  if (!parseInteger(c.fmOffset, off))
    add(is, ISSUE_ERROR, "fmOffset", "\"" + c.fmOffset + "\" is not a whole number");
  else
    checkRange(is, "fmOffset", off, -2000000, 2000000);

  // 2 m only: the transmitter correction, and every frequency with it.
  if (!is80) {
    long txOff;
    if (!parseOffsetText(c.txOffsetHz, txOff))
      add(is, ISSUE_ERROR, "txOffsetHz", "\"" + c.txOffsetHz + "\" is not a whole number of Hz");
    else if (txOff < -TX_OFFSET_MAX_HZ || txOff > TX_OFFSET_MAX_HZ)
      add(is, ISSUE_ERROR, "txOffsetHz", String(txOff) + " is outside -5000 to 5000 Hz");
    else if (txOff != 0) {
      double mhz;
      if (parseDecimal(c.fmFreq, mhz) && freqInBand(mhz, band) && !setpointInBand(mhz, txOff))
        add(is, ISSUE_ERROR, "txOffsetHz", "with this correction " + c.fmFreq + " MHz would be asked for outside the 2 m band");
      int start = 0;
      const String &csv = c.fmFreqList;
      while (start < (int)csv.length()) {
        int comma = csv.indexOf(',', start);
        if (comma < 0)
          comma = csv.length();
        String piece = csv.substring(start, comma);
        piece.trim();
        if (piece.length() > 0 && parseDecimal(piece, mhz) && freqInBand(mhz, band) && !setpointInBand(mhz, txOff))
          add(is, ISSUE_ERROR, "txOffsetHz", "with this correction " + piece + " MHz (frequency list) would be asked for outside the 2 m band");
        start = comma + 1;
      }
      // "freq <MHz>" steps of the payload are tuned with it as well
      const char *p = c.payload.c_str();
      while (*p) {
        String line;
        while (*p && *p != '\n')
          line += *p++;
        if (*p == '\n')
          p++;
        int hash = line.indexOf('#');
        if (hash >= 0)
          line = line.substring(0, hash);
        line.trim();
        if (!line.startsWith("freq "))
          continue;
        String v = line.substring(5);
        v.trim();
        if (parseDecimal(v, mhz) && freqInBand(mhz, band) && !setpointInBand(mhz, txOff))
          add(is, ISSUE_ERROR, "txOffsetHz", "with this correction the payload step \"freq " + v + "\" would be asked for outside the 2 m band");
      }
    }
  }

  checkRange(is, "cwWPM", c.cwWPM, 5, 60);
  if (!is80) {
    long tone;
    if (!parseInteger(c.cwFreq, tone))
      add(is, ISSUE_ERROR, "cwFreq", "\"" + c.cwFreq + "\" is not a tone in Hz");
    else
      checkRange(is, "cwFreq", tone, 300, 3000);
    checkRange(is, "cwVolume", c.cwVolume, 0, 100);
    if (c.cwVolume == 0)
      add(is, ISSUE_WARN, "cwVolume", "0: CW messages and the callsign go out as a carrier without a tone");
    checkRange(is, "modVolume", c.modVolume, 1, 256);
  }

  checkMessage(is, "cwMessage1", c.cwMessage1);
  checkMessage(is, "cwMessage2", c.cwMessage2);
  checkMessage(is, "cwMessage3", c.cwMessage3);

  checkText(is, "idCallsign", c.idCallsign, 12);
  if (c.idCallsign.length() == 0) {
    if (c.txEnable)
      add(is, ISSUE_ERROR, "idCallsign", "a callsign is needed before transmitting is enabled");
    else
      add(is, ISSUE_WARN, "idCallsign", "no callsign: the fox does not identify");
  } else if (!callsignOk(c.idCallsign)) {
    add(is, ISSUE_ERROR, "idCallsign", "\"" + c.idCallsign + "\" does not look like a callsign (letters, digits and /)");
  }
  checkRange(is, "idIntervalMin", c.idIntervalMin, 0, 60);
  if (c.idIntervalMin == 0)
    add(is, ISSUE_WARN, "idIntervalMin", "0: the callsign is only sent where the payload says \"id\"");

  checkRange(is, "ardfCycleMin", c.ardfCycleMin, 1, 60);
  checkRange(is, "ardfSlot", c.ardfSlot, 0, 60);
  if (c.ardfSlot > c.ardfCycleMin && c.ardfCycleMin >= 1)
    add(is, ISSUE_ERROR, "ardfSlot",
        String("slot ") + String((long)c.ardfSlot) + " never comes up in a cycle of " +
            String((long)c.ardfCycleMin) + " minutes");

  if (c.runWindow.length()) {
    int a, b;
    if (!parseRunWindow(c.runWindow, a, b))
      add(is, ISSUE_ERROR, "runWindow", "write it as HH:MM-HH:MM, e.g. 09:00-17:00, or leave it empty");
    else if (a == b)
      add(is, ISSUE_ERROR, "runWindow", "start and end are the same: the fox would never transmit");
    else if (c.currentTime.length() == 0)
      add(is, ISSUE_WARN, "runWindow", "needs the clock: set the time before the fox goes out, it is lost at power off");
  }
  if (c.currentTime.length() && !parseClockText(c.currentTime))
    add(is, ISSUE_ERROR, "currentTime", "write it as YYYY-MM-DD HH:MM:SS (UTC), or leave it empty");

  float lo = c.batLowVolts, cut = c.batCutoffVolts;
  if (lo != 0 && (lo < 2.5f || lo > 4.5f))
    add(is, ISSUE_ERROR, "batLowVolts", "0 (off) or 2.5 to 4.5 V");
  if (cut != 0 && (cut < 2.5f || cut > 4.5f))
    add(is, ISSUE_ERROR, "batCutoffVolts", "0 (off) or 2.5 to 4.5 V");
  if (lo > 0 && cut > 0 && cut >= lo)
    add(is, ISSUE_ERROR, "batCutoffVolts", "must be below batLowVolts");
  if (cut == 0)
    add(is, ISSUE_WARN, "batCutoffVolts", "0: nothing protects the battery from deep discharge");

  if (c.usbDisk != "auto" && c.usbDisk != "on" && c.usbDisk != "off")
    add(is, ISSUE_ERROR, "usbDisk", "auto, on or off");

  PayloadPlan plan;
  payloadAnalyze(c, band, plan, is, files);

  return !configHasErrors(is);
}

bool configRfSane(const Config &c, ConfigIssues &is) {
  bool ok = true;
  double mhz;
  if (!parseDecimal(c.fmFreq, mhz) || !freqInAnyBand(mhz)) {
    add(is, ISSUE_ERROR, "fmFreq", "\"" + c.fmFreq + "\" MHz is not in the 80 m or the 2 m band: not transmitting");
    ok = false;
  }
  // The 2 m correction (it is not used below 30 MHz, whatever it says):
  // a number in range, and no frequency pushed out of the band by it.
  long txOff = 0;
  bool vhf = parseDecimal(c.fmFreq, mhz) && mhz >= 30.0;
  bool offOk = true;
  if (vhf && !configTxOffset(c, txOff)) {
    add(is, ISSUE_ERROR, "txOffsetHz", "\"" + c.txOffsetHz + "\" is not a whole number from -5000 to 5000 Hz: not transmitting");
    ok = false;
    offOk = false;
  }
  if (vhf && offOk && freqInAnyBand(mhz) && !setpointInBand(mhz, txOff)) {
    add(is, ISSUE_ERROR, "txOffsetHz", "with the correction of " + String(txOff) + " Hz, " + c.fmFreq + " MHz would be asked for outside the 2 m band: not transmitting");
    ok = false;
  }
  int start = 0;
  const String &csv = c.fmFreqList;
  while (start < (int)csv.length()) {
    int comma = csv.indexOf(',', start);
    if (comma < 0)
      comma = csv.length();
    String piece = csv.substring(start, comma);
    piece.trim();
    if (piece.length() > 0 && (!parseDecimal(piece, mhz) || !freqInAnyBand(mhz))) {
      add(is, ISSUE_ERROR, "fmFreqList", "\"" + piece + "\" MHz is not in the 80 m or the 2 m band: not transmitting");
      ok = false;
    } else if (piece.length() > 0 && vhf && offOk && !setpointInBand(mhz, txOff)) {
      add(is, ISSUE_ERROR, "txOffsetHz", "with the correction of " + String(txOff) + " Hz, " + piece + " MHz would be asked for outside the 2 m band: not transmitting");
      ok = false;
    }
    start = comma + 1;
  }
  // "freq <MHz>" steps of the payload retune the transmitter as well.
  const char *p = c.payload.c_str();
  while (*p) {
    String line;
    while (*p && *p != '\n')
      line += *p++;
    if (*p == '\n')
      p++;
    int hash = line.indexOf('#');
    if (hash >= 0)
      line = line.substring(0, hash);
    line.trim();
    if (!line.startsWith("freq "))
      continue;
    String v = line.substring(5);
    v.trim();
    if (!parseDecimal(v, mhz) || !freqInAnyBand(mhz)) {
      add(is, ISSUE_ERROR, "payload", "\"freq " + v + "\" is not in the 80 m or the 2 m band: not transmitting");
      ok = false;
    } else if (vhf && offOk && !setpointInBand(mhz, txOff)) {
      add(is, ISSUE_ERROR, "payload", "\"freq " + v + "\" with the correction of " + String(txOff) + " Hz would be asked for outside the 2 m band: not transmitting");
      ok = false;
    }
  }
  return ok;
}

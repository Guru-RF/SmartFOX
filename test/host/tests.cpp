// Host tests for SmartFOX's hardware-free modules. Build and run with
// test/host/run.sh. Synthetic data only; nothing here touches a fox.
#include "api.h"
#include "audiodur.h"
#include "batwatch.h"
#include "demo_audio.h"
#include "config.h"
#include "filecheck.h"
#include "httpconn.h"
#include "httpcore.h"
#include "loopmod.h"
#include "morse.h"
#include "numfmt.h"
#include "payloadcheck.h"
#include "rfpolicy.h"
#include "scheduler.h"
#include "storageboot.h"
#ifdef HAVE_SPIFTL
#include "storageprobe.h"
#endif
#include "simdevice.h"
#include "legacy_morse.inc"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>
#include <vector>

unsigned long shimMillis = 0;
ShimSerial Serial;

static int failures = 0, checks = 0;
#define CHECK(cond)                                                                    \
  do {                                                                                 \
    checks++;                                                                          \
    if (!(cond)) {                                                                     \
      failures++;                                                                      \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  " << #cond << "\n";   \
    }                                                                                  \
  } while (0)

static bool hasIssue(const ConfigIssues &is, IssueLevel l, const char *keyPrefix) {
  for (auto &i : is)
    if (i.level == l && i.key.startsWith(keyPrefix))
      return true;
  return false;
}

static std::string slurp(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

// ------------------------------------------------------------ strict JSON
// RFC 8259, nothing more: what JSON.parse in a browser accepts. Used on
// every JSON reply the API produces in these tests.
struct Json {
  const char *p, *end;
  explicit Json(const std::string &s) : p(s.data()), end(s.data() + s.size()) {}
  void ws() { while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++; }
  bool lit(const char *w) {
    size_t n = strlen(w);
    if ((size_t)(end - p) < n || memcmp(p, w, n) != 0)
      return false;
    p += n;
    return true;
  }
  bool string() {
    if (p >= end || *p != '"')
      return false;
    for (p++; p < end; p++) {
      unsigned char c = (unsigned char)*p;
      if (c == '"') {
        p++;
        return true;
      }
      if (c < 0x20)
        return false;
      if (c == '\\') {
        if (++p >= end)
          return false;
        if (*p == 'u') {
          for (int i = 0; i < 4; i++)
            if (++p >= end || !isxdigit((unsigned char)*p))
              return false;
        } else if (!strchr("\"\\/bfnrt", *p)) {
          return false;
        }
      }
    }
    return false;
  }
  bool number() {
    const char *s = p;
    if (p < end && *p == '-')
      p++;
    if (p >= end || !isdigit((unsigned char)*p))
      return false;
    if (*p == '0')
      p++;
    else
      while (p < end && isdigit((unsigned char)*p))
        p++;
    if (p < end && *p == '.') {
      p++;
      if (p >= end || !isdigit((unsigned char)*p))
        return false;
      while (p < end && isdigit((unsigned char)*p))
        p++;
    }
    if (p < end && (*p == 'e' || *p == 'E')) {
      p++;
      if (p < end && (*p == '+' || *p == '-'))
        p++;
      if (p >= end || !isdigit((unsigned char)*p))
        return false;
      while (p < end && isdigit((unsigned char)*p))
        p++;
    }
    return p > s;
  }
  bool value() {
    ws();
    if (p >= end)
      return false;
    if (*p == '{') {
      p++;
      ws();
      if (p < end && *p == '}') {
        p++;
        return true;
      }
      for (;;) {
        ws();
        if (!string())
          return false;
        ws();
        if (p >= end || *p++ != ':')
          return false;
        if (!value())
          return false;
        ws();
        if (p < end && *p == ',') {
          p++;
          continue;
        }
        if (p < end && *p == '}') {
          p++;
          return true;
        }
        return false;
      }
    }
    if (*p == '[') {
      p++;
      ws();
      if (p < end && *p == ']') {
        p++;
        return true;
      }
      for (;;) {
        if (!value())
          return false;
        ws();
        if (p < end && *p == ',') {
          p++;
          continue;
        }
        if (p < end && *p == ']') {
          p++;
          return true;
        }
        return false;
      }
    }
    if (*p == '"')
      return string();
    if (lit("true") || lit("false") || lit("null"))
      return true;
    return number();
  }
};

static bool jsonValid(const std::string &s) {
  Json j(s);
  if (!j.value())
    return false;
  j.ws();
  return j.p == j.end;
}

static void testJsonChecker() {
  for (const char *good : {"{}", "[]", "{\"a\":1}", "{\"a\":-0.5,\"b\":null,\"c\":[true,false,\"x\\n\\u00e9\"]}", " {\"a\" : 3.92 } ", "0"})
    CHECK(jsonValid(good));
  // the first is, byte for byte, the shape rc.2 sent from the fox
  for (const char *bad : {"{\"up\":123,\"bat\":,\"temp\":,\"epoch\":-1}", "{\"a\":}", "{\"a\":nan}", "{\"a\":NaN}", "{\"a\":inf}",
                          "{\"a\":.5}", "{\"a\":1.}", "{\"a\":01}", "{\"a\":1,}", "{a:1}", "{\"a\":1}x", "", "{\"a\":\"\x01\"}", "[1,]",
                          "{\"a\":+1}"})
    CHECK(!jsonValid(bad));
}

// ---------------------------------------------------------------- numbers
static std::string fx(double v, int d) {
  char b[32];
  bool ok = fmtFixed(b, sizeof(b), v, d);
  return ok ? std::string(b) : std::string("<none>");
}

static void testNumFmt(const std::string &srcDir) {
  // This build's snprintf is the fox's: floats print nothing. The line
  // below is what rc.2's api.cpp did for "bat".
  {
    char b[24];
    snprintf(b, sizeof(b), "%.*f", 2, 3.92);
    CHECK(b[0] == 0);
    snprintf(b, sizeof(b), "[%d|%5.1f|%s|%lu]", 7, 2.5, "x", 9UL);
    CHECK(strcmp(b, "[7||x|9]") == 0);
  }
  CHECK(fx(3.92, 2) == "3.92" && fx(3.917, 2) == "3.92" && fx(3.914, 2) == "3.91");
  CHECK(fx(0, 2) == "0.00" && fx(0, 0) == "0" && fx(24.5, 1) == "24.5" && fx(24.96, 1) == "25.0");
  CHECK(fx(-5.25, 1) == "-5.3" && fx(-0.001, 2) == "0.00" && fx(-0.5, 0) == "-1");
  CHECK(fx(0.05, 1) == "0.1" && fx(9.999, 2) == "10.00" && fx(145.45, 3) == "145.450");
  CHECK(fx(999999999.0, 0) == "999999999" && fx(1e9, 0) == "<none>" && fx(-1e9, 2) == "<none>");
  CHECK(fx(NAN, 2) == "<none>" && fx(INFINITY, 2) == "<none>" && fx(-INFINITY, 1) == "<none>");
  CHECK(fx(1.5, 9) == "1.500000" && fx(1.5, -3) == "2");
  // every value a sensor could plausibly give is a strict JSON number
  for (double v = -60.0; v < 130.0; v += 0.037)
    for (int d = 0; d <= 3; d++)
      CHECK(jsonValid(fx(v, d)));
  {
    char small[4];
    CHECK(!fmtFixed(small, sizeof(small), 123.45, 2) && small[0] == 0);
    CHECK(fmtFixed(small, sizeof(small), 1.5, 1) && strcmp(small, "1.5") == 0);
    char b[32];
    CHECK(fmtInt(b, sizeof(b), 0) && strcmp(b, "0") == 0);
    CHECK(fmtInt(b, sizeof(b), -1) && strcmp(b, "-1") == 0);
    CHECK(fmtInt(b, sizeof(b), 1777000000LL) && strcmp(b, "1777000000") == 0);
    CHECK(fmtInt(b, sizeof(b), 4102444800LL) && strcmp(b, "4102444800") == 0); // above 32 bits
    CHECK(fmtInt(b, sizeof(b), (long long)(-9223372036854775807LL - 1)) && strcmp(b, "-9223372036854775808") == 0);
  }
  // What "bat" and "temp" send: the whole reading rounded once, so a carry
  // gets to the digit in front of the point, and the sign and the point are
  // characters the keyer knows.
  {
    char b[24];
    struct Said {
      float v;
      const char *want;
    };
    for (const Said &x : {Said{3.96f, "B 4.0 V"}, Said{3.94f, "B 3.9 V"}, Said{4.0f, "B 4.0 V"}, Said{0.0f, "B 0.0 V"}, Said{9.97f, "B 10.0 V"}, Said{3.04f, "B 3.0 V"},
                          Said{3.449f, "B 3.4 V"}, Said{12.3f, "B 12.3 V"}})
      CHECK(fmtBatCw(b, sizeof(b), x.v) && strcmp(b, x.want) == 0);
    for (const Said &x : {Said{-2.0f, "T -2 C"}, Said{-0.4f, "T 0 C"}, Said{0.0f, "T 0 C"}, Said{0.4f, "T 0 C"}, Said{0.6f, "T 1 C"}, Said{-0.6f, "T -1 C"}, Said{-11.7f, "T -12 C"},
                          Said{24.6f, "T 25 C"}, Said{-2.4f, "T -2 C"}, Said{99.6f, "T 100 C"}})
      CHECK(fmtTempCw(b, sizeof(b), x.v) && strcmp(b, x.want) == 0);
    // every reading: what is sent is within half a digit of what was measured,
    // and not a character of it gets lost at the keyer
    auto allKeyed = [&] {
      for (const char *q = b; *q; q++)
        if (*q != ' ' && (!morseFor(*q) || !payloadMorseKnown(*q)))
          return false;
      return true;
    };
    for (int mv = 0; mv < 6000; mv += 7)
      CHECK(fmtBatCw(b, sizeof(b), (float)mv / 1000.0f) && std::fabs(atof(b + 2) - mv / 1000.0) < 0.0501 && allKeyed());
    for (int t = -400; t < 900; t += 3)
      CHECK(fmtTempCw(b, sizeof(b), (float)t / 10.0f) && std::fabs(atof(b + 2) - t / 10.0) < 0.501 && allKeyed());
    // no reading: nothing, not a zero
    for (float v : {(float)NAN, (float)INFINITY, -(float)INFINITY, 1e9f}) {
      CHECK(!fmtBatCw(b, sizeof(b), v) && b[0] == 0);
      CHECK(!fmtTempCw(b, sizeof(b), v) && b[0] == 0);
    }
    CHECK(!fmtBatCw(b, sizeof(b), -0.1f));
    char small[8];
    CHECK(fmtBatCw(small, sizeof(small), 3.7f) && strcmp(small, "B 3.7 V") == 0);
    CHECK(!fmtBatCw(small, sizeof(small), 12.3f) && small[0] == 0);
  }
  // the formatter itself must not lean on printf of any kind
  std::string src = slurp(srcDir + "/numfmt.cpp");
  CHECK(src.size() > 500);
  CHECK(src.find("printf") == std::string::npos && src.find("#include <stdio") == std::string::npos &&
        src.find("cstdio") == std::string::npos && src.find("dtostr") == std::string::npos);
}

// ------------------------------------------------------------------ morse
static void testMorse() {
  int n = 0;
  for (auto &e : LEGACY_MORSE) {
    const char *m = morseFor(e.c);
    CHECK(m && strcmp(m, e.code) == 0);
    n++;
  }
  CHECK(n == 40);
  CHECK(strcmp(morseFor('a'), ".-") == 0);
  CHECK(morseFor('!') == nullptr && morseFor(' ') == nullptr && morseFor('{') == nullptr);
  // the two that the readings need ("B 3.7 V", "T -2 C")
  CHECK(strcmp(morseFor('.'), ".-.-.-") == 0 && strcmp(morseFor('-'), "-....-") == 0);
  // As the keyer sends it: 43 units of PARIS, plus the 3 units it leaves
  // after every character. (A space then adds 6: the keyer's word gap is 9
  // units, not the textbook 7, and the estimate follows the keyer.)
  CHECK(morseUnits("PARIS") == 46);
  CHECK(morseUnits("E E") == 4 + 6 + 4);
  CHECK(morseUnits("!") == 0);
  // something to send, or not a single element
  CHECK(morseSends("E") && morseSends("! e") && morseSends(" .") && morseSends("5"));
  CHECK(!morseSends("") && !morseSends("   ") && !morseSends("+") && !morseSends("! +") && !morseSends(nullptr));
}

// ----------------------------------------------------------------- config
static void testConfig() {
  for (BandMode band : {BAND_2M, BAND_80M}) {
    String def = configDefaultText(band);
    Config c;
    configDefaults(c, band, false);
    configParse(def.c_str(), c);
    // A new default never transmits by itself.
    CHECK(c.txEnable == false && c.txEnableSeen);
    CHECK(c.payload.length() > 0);
    ConfigIssues is;
    CHECK(configValidate(c, band, is));
    CHECK(!configHasErrors(is));
    ConfigIssues sane;
    CHECK(configRfSane(c, sane));
    // serialize -> parse -> serialize is stable
    String again = configSerialize(c, band);
    CHECK(again == def);
    CHECK(def.length() < CONFIG_MAX_BYTES);
    // enabling with the default callsign is valid
    c.txEnable = true;
    ConfigIssues is2;
    CHECK(configValidate(c, band, is2));
  }

  // A config.txt as firmware 1.x wrote it: no txEnable, no usbDisk.
  const char *legacy = "# SmartFOX 2M\nfmFreq: \"145.450\"\nfmFreqList: \"\"\nfmOffset: \"30000\"\n"
                       "cwWPM: 24\ncwFreq: \"750\"\ncwVolume: 100 # loud\nmodVolume: 32\n"
                       "cwMessage1: \"VVV de ON6URE # not a comment\"\nidCallsign: \"ON6URE\"\n"
                       "idIntervalMin: 10\nardfSlot: 2\nardfCycleMin: 5\nsomethingUnknown: 1\n"
                       "batLowVolts: 3.5\nbatCutoffVolts: 3.0\nsleepBetweenSlots: true\n"
                       "payload: |\n  signal\n  cwmsg1\n  # comment\n  wait 20\n";
  Config c;
  configDefaults(c, BAND_2M, false);
  configParse(legacy, c);
  CHECK(c.txEnable == SMARTFOX_LEGACY_TX_ENABLE && !c.txEnableSeen);
  CHECK(c.usbDisk == "auto");
  CHECK(c.cwVolume == 100);
  CHECK(c.cwMessage1 == "VVV de ON6URE # not a comment");
  CHECK(c.ardfSlot == 2);
  CHECK(c.payload == "signal\ncwmsg1\nwait 20\n");
  ConfigIssues is;
  CHECK(configValidate(c, BAND_2M, is));

  // 0 is a volume (a carrier without a tone), and only when it is written there
  {
    struct Vol {
      const char *line;
      int want;
    };
    for (const Vol &x : {Vol{"cwVolume: 0\n", 0}, Vol{"cwVolume: 0 # quiet\n", 0}, Vol{"cwVolume: \"0\"\n", 0}, Vol{"cwVolume: 55\n", 55}, Vol{"cwVolume:\n", 100},
                         Vol{"cwVolume: \"\"\n", 100}, Vol{"cwVolume: loud\n", 100}, Vol{"", 100}}) {
      Config v;
      configDefaults(v, BAND_2M, false);
      configParse(x.line, v);
      CHECK(v.cwVolume == x.want);
    }
    Config v;
    configDefaults(v, BAND_2M, false);
    configParse(configDefaultText(BAND_2M).c_str(), v);
    v.cwVolume = 0;
    ConfigIssues i;
    CHECK(configValidate(v, BAND_2M, i) && hasIssue(i, ISSUE_WARN, "cwVolume"));
    Config back;
    configDefaults(back, BAND_2M, false);
    configParse(configSerialize(v, BAND_2M).c_str(), back);
    CHECK(back.cwVolume == 0); // it survives being saved
  }

  // legacy alias cwMessage -> cwMessage1
  Config d;
  configDefaults(d, BAND_2M, false);
  d.cwMessage1 = "";
  configParse("cwMessage1: \"\"\ncwMessage: \"HELLO\"\n", d);
  CHECK(d.cwMessage1 == "HELLO");

  // band-aware errors
  auto bad = [&](BandMode band, void (*edit)(Config &), const char *key) {
    Config x;
    configDefaults(x, band, false);
    configParse(configDefaultText(band).c_str(), x);
    edit(x);
    ConfigIssues i;
    bool ok = configValidate(x, band, i);
    CHECK(!ok);
    CHECK(hasIssue(i, ISSUE_ERROR, key));
  };
  bad(BAND_2M, [](Config &x) { x.fmFreq = "3.580"; }, "fmFreq");
  bad(BAND_80M, [](Config &x) { x.fmFreq = "145.450"; }, "fmFreq");
  bad(BAND_2M, [](Config &x) { x.fmFreq = "14.545"; }, "fmFreq");
  bad(BAND_2M, [](Config &x) { x.fmFreq = "145,450"; }, "fmFreq");
  bad(BAND_2M, [](Config &x) { x.fmFreq = ""; }, "fmFreq");
  bad(BAND_2M, [](Config &x) { x.fmFreqList = "145.450,433.500"; }, "fmFreqList");
  bad(BAND_80M, [](Config &x) { x.fmFreqList = "3.5,3.51,3.52,3.53,3.54,3.55,3.56,3.57,3.58"; }, "fmFreqList");
  bad(BAND_2M, [](Config &x) { x.cwWPM = 0; }, "cwWPM");
  bad(BAND_2M, [](Config &x) { x.cwWPM = 99; }, "cwWPM");
  bad(BAND_2M, [](Config &x) { x.cwFreq = "abc"; }, "cwFreq");
  bad(BAND_2M, [](Config &x) { x.cwVolume = 101; }, "cwVolume");
  bad(BAND_2M, [](Config &x) { x.idCallsign = "NOCALL"; }, "idCallsign");
  bad(BAND_2M, [](Config &x) { x.idCallsign = "ON6 URE"; }, "idCallsign");
  bad(BAND_2M, [](Config &x) { x.idCallsign = ""; x.txEnable = true; }, "idCallsign");
  bad(BAND_2M, [](Config &x) { x.ardfSlot = 6; }, "ardfSlot");
  bad(BAND_2M, [](Config &x) { x.ardfCycleMin = 0; }, "ardfCycleMin");
  bad(BAND_2M, [](Config &x) { x.runWindow = "9-17"; }, "runWindow");
  bad(BAND_2M, [](Config &x) { x.runWindow = "25:00-26:00"; }, "runWindow");
  bad(BAND_2M, [](Config &x) { x.runWindow = "09:00-09:00"; }, "runWindow");
  bad(BAND_2M, [](Config &x) { x.currentTime = "tomorrow"; }, "currentTime");
  bad(BAND_2M, [](Config &x) { x.batCutoffVolts = 3.6f; }, "batCutoffVolts");
  bad(BAND_2M, [](Config &x) { x.batLowVolts = 9.0f; }, "batLowVolts");
  bad(BAND_2M, [](Config &x) { x.usbDisk = "maybe"; }, "usbDisk");
  bad(BAND_2M, [](Config &x) { x.cwMessage1 = "SAY \"HI\""; }, "cwMessage1");
  bad(BAND_2M, [](Config &x) { x.payload = ""; }, "payload");
  bad(BAND_2M, [](Config &x) { x.payload = "launch\n"; }, "payload");
  bad(BAND_2M, [](Config &x) { x.payload = "freq 3.58\ncwmsg1\nwait 5\n"; }, "payload");
  bad(BAND_2M, [](Config &x) { x.fmOffset = "x"; }, "fmOffset");

  // no callsign while disabled: a warning, not an error
  {
    Config x;
    configDefaults(x, BAND_80M, true);
    configParse(configDefaultText(BAND_80M).c_str(), x);
    x.idCallsign = "";
    ConfigIssues i;
    CHECK(configValidate(x, BAND_80M, i));
    CHECK(hasIssue(i, ISSUE_WARN, "idCallsign"));
  }
  // Region 1 edge: allowed with a warning
  {
    Config x;
    configDefaults(x, BAND_2M, false);
    configParse(configDefaultText(BAND_2M).c_str(), x);
    x.fmFreq = "147.000";
    ConfigIssues i;
    CHECK(configValidate(x, BAND_2M, i));
    CHECK(hasIssue(i, ISSUE_WARN, "fmFreq"));
  }

  // The start-up check: tolerant of an old file on the "wrong" band,
  // strict about anything outside both bands.
  {
    Config x;
    configDefaults(x, BAND_2M, false);
    x.payload = "cwmsg1\nwait 5\n";
    x.fmFreq = "3.580"; // 80 m board without strap, before force80M existed
    ConfigIssues i;
    CHECK(configRfSane(x, i));
    x.fmFreq = "14.545";
    CHECK(!configRfSane(x, i));
    x.fmFreq = "abc";
    CHECK(!configRfSane(x, i));
    x.fmFreq = "145.450";
    x.fmFreqList = "145.450,155.000";
    CHECK(!configRfSane(x, i));
    x.fmFreqList = "";
    x.payload = "freq 27.5\ncwmsg1\n";
    CHECK(!configRfSane(x, i));
  }

  // battery thresholds as text, with the fox's printf (no floats)
  {
    Config x;
    configDefaults(x, BAND_2M, false);
    configParse(configDefaultText(BAND_2M).c_str(), x);
    x.batLowVolts = 3.45f;
    x.batCutoffVolts = 3.0f;
    String t = configSerialize(x, BAND_2M);
    CHECK(t.indexOf("batLowVolts: 3.45\n") > 0 && t.indexOf("batCutoffVolts: 3.0\n") > 0);
    String j;
    configToJson(x, j);
    CHECK(j.indexOf("\"batLowVolts\":\"3.45\"") > 0 && j.indexOf("\"batCutoffVolts\":\"3.0\"") > 0);
    CHECK(jsonValid(j.c_str()));
    Config y;
    configDefaults(y, BAND_2M, false);
    configParse(t.c_str(), y);
    CHECK(y.batLowVolts > 3.44f && y.batLowVolts < 3.46f && y.batCutoffVolts == 3.0f);
    x.batLowVolts = NAN;
    t = configSerialize(x, BAND_2M);
    CHECK(t.indexOf("batLowVolts: 0.0\n") > 0);
    // what rc.2 wrote on a fox: the key with nothing after it. The
    // protection must stay on (defaults), not drop to 0 = off.
    Config z;
    configDefaults(z, BAND_2M, false);
    configParse("fmFreq: \"145.450\"\nbatLowVolts: \nbatCutoffVolts: \npayload: |\n  cwmsg1\n", z);
    CHECK(z.batLowVolts == 3.5f && z.batCutoffVolts == 3.0f);
    configParse("batLowVolts: 0\nbatCutoffVolts: 0\n", z); // a deliberate "off" still works
    CHECK(z.batLowVolts == 0.0f && z.batCutoffVolts == 0.0f);
  }

  // strict parsers
  double dd;
  long ll;
  int a, b;
  CHECK(parseDecimal("145.450", dd) && dd > 145.44 && dd < 145.46);
  CHECK(!parseDecimal("1e3", dd) && !parseDecimal("-1", dd) && !parseDecimal("1.2.3", dd) && !parseDecimal(".", dd));
  CHECK(parseInteger("-2000", ll) && ll == -2000 && !parseInteger("12a", ll) && !parseInteger("", ll));
  CHECK(parseRunWindow("09:00-17:30", a, b) && a == 540 && b == 1050);
  CHECK(!parseRunWindow("9:00-17:30", a, b));
  CHECK(parseClockText("2026-04-21 09:00:00") && !parseClockText("2026-13-21 09:00:00"));

  // JSON escaping
  String j;
  jsonEscape(j, String("a\"b\\c\n\x01"));
  CHECK(j == "\"a\\\"b\\\\c\\n\\u0001\"");
}

// ---------------------------------------------------------------- payload
// The text that the update trigger brings back when the fox is to stay silent (main.cpp).
static void testConfigTxOff() {
  const auto parsed = [](const String &text) {
    Config c;
    configDefaults(c, BAND_2M, false);
    configParse(text.c_str(), c);
    return c;
  };
  // What it is for: the file as the fox writes it, and only the one line is another.
  for (BandMode band : {BAND_2M, BAND_80M}) {
    Config c;
    configDefaults(c, band, true);
    c.payload = configStarterPayload(band);
    c.txEnable = true;
    const String on = configSerialize(c, band);
    c.txEnable = false;
    const String off = configSerialize(c, band);
    CHECK(on != off && configTextTxOff(on) == off && configTextTxOff(off) == off);
  }
  const struct {
    const char *text, *off;
  } rows[] = {{"txEnable: true\npayload: |\n  id\n", "txEnable: false\npayload: |\n  id\n"},
              // The last one counts for the fox, so all of them say it.
              {"txEnable: false\n  txEnable : \"1\" # Sunday\nfmFreq: 145.45\n", "txEnable: false\ntxEnable: false\nfmFreq: 145.45\n"},
              // Off already: not touched, comment and all.
              {"txEnable: true\ntxEnable: no # rain\npayload: |\n  id", "txEnable: true\ntxEnable: no # rain\npayload: |\n  id"},
              // Firmware 1.x: no such line, and it transmits. Before the payload, or it would be one of its steps.
              {"fmFreq: 145.45\npayload: |\n  id\n  txEnable: true\n", "fmFreq: 145.45\ntxEnable: false\npayload: |\n  id\n  txEnable: true\n"},
              {"# txEnable: true\r\npayload: |\r\n  id\r\n", "# txEnable: true\r\ntxEnable: false\r\npayload: |\r\n  id\r\n"},
              {"payload: id", "payload: id\ntxEnable: false\n"},
              {"", "txEnable: false\n"}};
  for (const auto &row : rows)
    CHECK(configTextTxOff(row.text) == row.off);
  // The fox reads a text up to a zero byte.
  String zero = "payload: id\n";
  zero.concat("\0fmFreq: 145.45\n", 17);
  CHECK(configTextTxOff(zero) == "payload: id\ntxEnable: false\n");
  // Any text: off, and all other settings the same.
  static const char *const LINES[] = {"txEnable: true", " txEnable:1", "txEnable: false", "txEnable: \"true\" # x", "# txEnable: true", "txEnable", "txEnable: |", ":", "", "payload: |", "payload: id", "payload: | # x", "payload:|", "#payload: |", "wait 3", "  cwmsg1", "fmFreq: 145.500", "idCallsign: \"ON1X\"", "ardfSlot: 3", "\xEF\xBB\xBFtxEnable: true"};
  unsigned seed = 1;
  const auto rnd = [&](unsigned n) { return (unsigned)((seed = seed * 1103515245u + 12345u) >> 16) % n; };
  int wrong = 0, on = 0;
  for (int i = 0; i < 20000; i++) {
    String text;
    const char *nl = rnd(3) ? "\n" : "\r\n";
    for (unsigned n = rnd(9); n > 0; n--) {
      text += LINES[rnd(sizeof(LINES) / sizeof(LINES[0]))];
      if (n > 1 || rnd(2))
        text += nl;
    }
    const String off = configTextTxOff(text);
    Config a = parsed(text), b = parsed(off);
    on += a.txEnable;
    const bool silent = b.txEnableSeen && !b.txEnable;
    a.txEnable = false;
    wrong += !silent || configSerialize(a, BAND_2M) != configSerialize(b, BAND_2M) || configTextTxOff(off) != off;
  }
  CHECK(wrong == 0 && on > 5000);
}

static void testPayload() {
  Config c;
  configDefaults(c, BAND_80M, false);
  c.cwWPM = 24; // dit 50 ms
  c.cwMessage1 = "E";  // 4 units = 200 ms
  c.idCallsign = "T1T"; // T=4+2, 1=.---- 2+4*4+2=20, T=6 -> 32 units
  c.payload = "cwmsg1\nwait 5\nrepeat 3\n  id\n  repeat 2\n    wait 1\n  end\nend\n";
  PayloadPlan plan;
  ConfigIssues is;
  payloadAnalyze(c, BAND_80M, plan, is);
  CHECK(!configHasErrors(is));
  CHECK(plan.totalMs == 200 + 5000 + 3 * (32 * 50) + 6 * 1000);
  CHECK(plan.cwMs == 200 + 3 * 1600);
  CHECK(plan.sendsId && !plan.hasUnknown);
  CHECK(plan.steps.size() == 8 && plan.steps[1].line == 2);

  // 80 m: audio steps are skipped with a warning, like the firmware does
  c.payload = "signal\ncwmsg1\nplay x.wav\ntone 800 500\nwait 5\n";
  ConfigIssues is2;
  payloadAnalyze(c, BAND_80M, plan, is2);
  CHECK(!configHasErrors(is2));
  CHECK(hasIssue(is2, ISSUE_WARN, "payload:1") && hasIssue(is2, ISSUE_WARN, "payload:3") && hasIssue(is2, ISSUE_WARN, "payload:4"));
  CHECK(plan.totalMs == 200 + 5000);

  // 2 m: files, carrier tracking
  Config m;
  configDefaults(m, BAND_2M, false);
  std::vector<String> files = {"Nokia.rtttl", "sample.wav"};
  m.payload = "nosignal\nplay nokia.rtttl\nsignal\nplay missing.wav\nrandom *.mod\nplay song.mp3\nwait 2\n";
  ConfigIssues is3;
  payloadAnalyze(m, BAND_2M, plan, is3, &files);
  CHECK(plan.hasUnknown);
  CHECK(hasIssue(is3, ISSUE_WARN, "payload:2"));  // carrier off
  CHECK(hasIssue(is3, ISSUE_WARN, "payload:4"));  // missing file
  CHECK(hasIssue(is3, ISSUE_WARN, "payload:5"));  // no .mod
  CHECK(hasIssue(is3, ISSUE_ERROR, "payload:6")); // not an audio type
  CHECK(!hasIssue(is3, ISSUE_ERROR, "payload:2"));

  // loops: "repeat 1" is one, with an "end" of its own
  {
    ConfigIssues i;
    m.payload = "repeat 2\nrepeat 1\nwait 1\nend\nwait 10\nend\n";
    payloadAnalyze(m, BAND_2M, plan, i);
    CHECK(!configHasErrors(i) && plan.totalMs == 22000);
    m.payload = "repeat 1\nrepeat 3\nwait 1\nend\nrepeat 1\nend\nwait 2\nend\nwait 4\n";
    payloadAnalyze(m, BAND_2M, plan, i);
    CHECK(!configHasErrors(i) && plan.totalMs == 9000);
  }
  m.payload = "end\nrepeat 2\nwait 1\n";
  ConfigIssues is4;
  payloadAnalyze(m, BAND_2M, plan, is4);
  CHECK(hasIssue(is4, ISSUE_WARN, "payload:1") && hasIssue(is4, ISSUE_WARN, "payload:2"));
  m.payload = "repeat 0\nwait 1\nend\n";
  ConfigIssues is5;
  payloadAnalyze(m, BAND_2M, plan, is5);
  CHECK(hasIssue(is5, ISSUE_ERROR, "payload:1"));
  m.payload = "wait 99999\n";
  ConfigIssues is6;
  payloadAnalyze(m, BAND_2M, plan, is6);
  CHECK(hasIssue(is6, ISSUE_ERROR, "payload:1"));
  m.payload = "tone 800\n";
  ConfigIssues is7;
  payloadAnalyze(m, BAND_2M, plan, is7);
  CHECK(!configHasErrors(is7) && plan.totalMs == 200);

  String js;
  payloadPlanToJson(plan, js);
  CHECK(js.indexOf("\"steps\":[{\"line\":1") > 0);

  // A text after a key-down begins after a word space (2.0.0-rc.20, src/cwkey.h),
  // and the plan has it in the time of that step. 24 wpm: 7 dits are 350 ms, "E" is
  // 200 ms. The last step of each payload here is that text.
  const struct {
    const char *payload;
    long ms2, ms80;     // of the last step
    bool sound = false; // 2 m: after the sound of "tone", "homing" or a file, whatever "cwVolume" is
  } keyDowns[] = {
      {"cwmsg1\n", 200, 200},
      {"cw1\ncwmsg1\n", 550, 550},
      {"cw1\nwait 5\ncwmsg1\n", 550, 550},
      {"cw1\nwait 5\ncw0\ncwmsg1\n", 550, 550},
      {"cw1\nwait 5\ncw0\nwait 1\ncwmsg1\n", 200, 200},
      {"cw0\ncwmsg1\n", 200, 200},
      {"cw1\ncwmsg1\ncwmsg1\n", 200, 200},
      {"cw1\nid\n", 1950, 1950},
      {"cw1\ntemp\n", 0, 0}, // (below)
      {"cw1\nbat\n", 0, 0},
      {"cw1\ncwmsg2\ncwmsg1\n", 550, 550}, // an empty message: 80 m lets the key up, just now
      {"cw1\ncwmsg3\ncwmsg1\n", 550, 550}, // "+"
      {"cw1\ncwmsg3\nwait 1\ncwmsg1\n", 550, 200}, // ... on 2 m the tone goes on
      {"cw1\nid\ncwmsg1\n", 200, 200},
      {"repeat 3\ncw1\nend\ncwmsg1\n", 550, 550},
      {"cw1\ncwmsg2\n", 0, 0},
      {"cw1\ncwmsg3\n", 0, 0},
      {"cw1\nnosignal\ncwmsg1\n", 550, 550},
      {"cw1\nnosignal\nwait 1\ncwmsg1\n", 200, 550}, // 80 m skips the line: the key is still down
      {"cw1\nnosignal\nwait 1\nsignal\ncwmsg1\n", 550, 550}, // 2 m: the tone is back with the carrier
      {"cw1\ntone 800 500\ncwmsg1\n", 550, 550, true},
      {"cw1\nhoming 1\ncwmsg1\n", 550, 550, true},
      {"cw1\nring\ncwmsg1\n", 200, 550},
      {"cw1\nplay nokia.rtttl\ncwmsg1\n", 550, 550, true},
      {"cw1\ncw0\nplay nokia.rtttl\ncwmsg1\n", 550, 550, true},
      {"cw1\nplay missing.wav\ncwmsg1\n", 550, 550}, // nothing plays: the tone goes on
      {"cw1\nrandom *.wav\ncwmsg1\n", 550, 550, true},
      {"cw1\nrandom *.mod\ncwmsg1\n", 550, 550},
      {"cw1\npwm\ncwmsg1\n", 550, 550, true},
      // the sound of "tone" and "homing" is a key-down that ends by itself (2 m)
      {"tone 800 500\ncwmsg1\n", 550, 200, true},
      {"homing 1\ncwmsg1\n", 550, 200, true},
      {"tone 800\ncwmsg1\n", 550, 200, true}, // (200 ms)
      {"repeat 2\ntone 800 500\nend\ncwmsg1\n", 550, 200, true},
      {"tone 800 500\ncw0\ncwmsg1\n", 550, 200, true},
      {"tone 800 500\nnosignal\ncwmsg1\n", 550, 200, true},
      {"tone 800 500\ncwmsg3\ncwmsg1\n", 550, 200, true},          // "+" takes no time
      {"tone 800 500\nplay missing.wav\ncwmsg1\n", 550, 200, true}, // nor does a file that is not there
      // so is an audio file that is on the fox: it may sound to its last sample
      {"play nokia.rtttl\ncwmsg1\n", 550, 200, true},
      {"random *.wav\ncwmsg1\n", 550, 200, true},
      {"pwm\ncwmsg1\n", 550, 200, true},
      {"repeat 2\nplay sample.wav\nend\ncwmsg1\n", 550, 200, true},
      {"play sample.wav\nnosignal\ncwmsg1\n", 550, 200, true},
      {"play sample.wav\ncw0\ncwmsg1\n", 550, 200, true},
      {"play sample.wav\nplay missing.wav\ncwmsg1\n", 550, 200, true},
      {"tone 800 500\nplay nokia.rtttl\ncwmsg1\n", 550, 200, true},
      {"nosignal\nsignal\nplay sample.wav\ncwmsg1\n", 550, 200, true},
      // and a text that follows silence, or another text, begins at once
      {"tone 800 500\nwait 1\ncwmsg1\n", 200, 200},
      {"homing 1\nwait 1\ncwmsg1\n", 200, 200},
      {"tone 800 500\ncwmsg1\ncwmsg1\n", 200, 200},
      {"play nokia.rtttl\nwait 1\ncwmsg1\n", 200, 200},
      {"cw1\nplay nokia.rtttl\nwait 1\ncwmsg1\n", 200, 550}, // (the tone of "cw1" ends as the file begins)
      {"play nokia.rtttl\ncwmsg1\ncwmsg1\n", 200, 200},
      {"play nokia.rtttl\nring\ncwmsg1\n", 200, 200},
      {"play missing.wav\ncwmsg1\n", 200, 200},
      {"random *.mod\ncwmsg1\n", 200, 200},
      {"nosignal\nplay nokia.rtttl\ncwmsg1\n", 200, 200},
      {"nosignal\npwm\ncwmsg1\n", 200, 200},
      {"tone 800 500\nnosignal\nplay nokia.rtttl\ncwmsg1\n", 200, 200}, // it took longer than a dit
      {"tone 800 500\nring\ncwmsg1\n", 200, 200},
      {"tone 800 0\ncwmsg1\n", 200, 200},
      {"homing 0\ncwmsg1\n", 200, 200},
      {"nosignal\ntone 800 500\ncwmsg1\n", 200, 200}, // nobody heard that one
      {"nosignal\nhoming 1\ncwmsg1\n", 200, 200},
      {"cw1\nnosignal\ntone 800 500\ncwmsg1\n", 200, 550}, // 80 m skips both lines: the key is still down
      {"cw1\ntone 800 0\ncwmsg1\n", 550, 550},             // it was "cw1" that was heard
  };
  for (BandMode band : {BAND_2M, BAND_80M})
    for (int volume : {100, 0})
      for (auto &k : keyDowns) {
        Config d;
        configDefaults(d, band, false);
        d.cwWPM = 24;
        d.cwVolume = volume;
        d.cwMessage1 = "E";
        d.cwMessage2 = "";
        d.cwMessage3 = "+";
        d.idCallsign = "T1T";
        d.payload = k.payload;
        ConfigIssues i;
        payloadAnalyze(d, band, plan, i, &files);
        CHECK(!configHasErrors(i));
        const PayloadStep &text = plan.steps.back();
        long want = band == BAND_2M ? k.ms2 : k.ms80;
        if (text.text == "temp" || text.text == "bat")
          want = 350 + morseUnits(text.text == "temp" ? "T 25 C" : "B 3.7 V") * 50;
        if (band == BAND_2M && volume == 0 && want > 200 && !k.sound) // "cw1" makes no tone: there is nothing to end
          want -= 350;
        if (text.ms != want)
          std::cerr << "  " << (band == BAND_2M ? "2 m" : "80 m") << ", volume " << volume << ": " << k.payload << text.ms << " ms\n";
        CHECK(text.kind == "cw" && text.ms == want);
      }
}

// -------------------------------------------------------------- RF policy
static void testRfPolicy() {
  RfPolicy p;
  RfInputs in{};
  in.txEnable = true;
  in.configSane = true;
  uint32_t t = 4294960000u; // close to the 32-bit wrap on purpose
  p.begin(t);

  in.nowMs = t;
  CHECK(p.update(in) == RF_HOLD_BOOT && !p.outputAllowed());
  in.nowMs = t + RF_BOOT_HOLD_MS - 1;
  CHECK(p.update(in) == RF_HOLD_BOOT);
  in.nowMs = t + RF_BOOT_HOLD_MS;
  CHECK(p.update(in) == RF_ARMED_FIELD && p.outputAllowed() && p.autonomous());

  // a computer shows up: off at once
  in.usbHostActive = true;
  in.nowMs += 1;
  CHECK(p.update(in) == RF_HOLD_USB && !p.outputAllowed());
  // bus idle (sleeping computer, pulled cable): still held for the release time
  in.usbHostActive = false;
  in.nowMs += RF_USB_RELEASE_MS - 1;
  CHECK(p.update(in) == RF_HOLD_USB);
  in.nowMs += 1;
  CHECK(p.update(in) == RF_ARMED_FIELD);
  // (this run crossed the millis() wrap)
  CHECK(in.nowMs < t);

  // a computer present from the very first moment
  RfPolicy q;
  RfInputs i2{};
  i2.txEnable = true;
  i2.configSane = true;
  i2.usbHostActive = true;
  q.begin(0);
  for (uint32_t ms = 0; ms < 120000; ms += 500) {
    i2.nowMs = ms;
    q.update(i2);
    CHECK(!q.outputAllowed());
  }
  CHECK(q.state() == RF_HOLD_USB);

  // bench arming: explicit, bounded, ends by itself
  CHECK(q.armBench(i2.nowMs, 0) == 0);
  CHECK(q.armBench(i2.nowMs, 99999999) == RF_BENCH_MAX_MS);
  CHECK(q.armBench(i2.nowMs, 30000) == 30000);
  CHECK(q.update(i2) == RF_ARMED_BENCH && q.outputAllowed() && !q.autonomous());
  CHECK(q.benchLeftMs(i2.nowMs + 10000) == 20000);
  // a dry run wins over the arming
  q.startDryRun(i2.nowMs, 5000);
  CHECK(q.update(i2) == RF_HOLD_DRYRUN && !q.outputAllowed());
  q.stopDryRun();
  CHECK(q.update(i2) == RF_ARMED_BENCH);
  i2.nowMs += 30000;
  CHECK(q.update(i2) == RF_HOLD_USB && !q.outputAllowed());
  // disarm
  q.armBench(i2.nowMs, 30000);
  q.disarm();
  CHECK(q.update(i2) == RF_HOLD_USB);
  // unplugging ends an arming too
  q.armBench(i2.nowMs, 600000);
  i2.usbHostActive = false;
  i2.txEnable = false;
  i2.nowMs += RF_USB_RELEASE_MS;
  CHECK(q.update(i2) == RF_HOLD_DISABLED && !q.outputAllowed());
  i2.usbHostActive = true;
  i2.nowMs += 10;
  CHECK(q.update(i2) == RF_HOLD_USB);

  // dry run runs out by itself and is capped
  CHECK(q.startDryRun(i2.nowMs, 999999999) == RF_DRYRUN_MAX_MS);
  i2.nowMs += RF_DRYRUN_MAX_MS;
  q.update(i2);
  CHECK(!q.dryRun());

  // txEnable false: never the field state
  RfPolicy r;
  RfInputs i3{};
  i3.configSane = true;
  r.begin(0);
  i3.nowMs = 60000;
  CHECK(r.update(i3) == RF_HOLD_DISABLED);
  i3.txEnable = true;
  i3.configSane = false;
  CHECK(r.update(i3) == RF_HOLD_CONFIG);
  // not even bench arming gets past a bad frequency or an empty battery
  r.armBench(i3.nowMs, 10000);
  CHECK(r.update(i3) == RF_HOLD_CONFIG && !r.outputAllowed());
  i3.configSane = true;
  CHECK(r.update(i3) == RF_ARMED_BENCH);
  i3.batteryCutoff = true;
  CHECK(r.update(i3) == RF_HOLD_BATTERY);
  i3.batteryCutoff = false; // latched until power-off
  CHECK(r.update(i3) == RF_HOLD_BATTERY && !r.outputAllowed());

  // Bench firmware: nothing gets the output on. Not time, not txEnable, not
  // unplugging, not "arm".
  RfPolicy b;
  RfInputs i4{};
  i4.inhibit = true;
  i4.txEnable = true;
  i4.configSane = true;
  b.begin(0);
  for (uint32_t ms = 0; ms < 3600000; ms += 7001) {
    i4.nowMs = ms;
    i4.usbHostActive = (ms / 60000) % 2;
    if (ms % 5 == 0)
      b.armBench(ms, 600000);
    CHECK(b.update(i4) == RF_HOLD_INHIBIT && !b.outputAllowed() && !b.autonomous());
  }
  CHECK(strcmp(rfStateName(RF_HOLD_INHIBIT), "inhibit") == 0);
}

// ----------------------------------------------------------- drive start-up
// A drive made of flags, recording everything that is done to it.
struct FakeMedium : StorageMedium {
  bool sane = true, fs = false, blank = false, mountOk = true, formatOk = true;
  int formats = 0, mounts = 0, probes = 0;
  std::string log;
  bool regionSane() override { return sane; }
  bool hasFilesystem() override { probes++; return fs; }
  bool isBlank() override { probes++; return blank; }
  bool mount() override { mounts++; log += 'm'; return mountOk; }
  bool format() override { formats++; log += 'F'; if (formatOk) { fs = true; blank = false; } return formatOk; }
};

static void testStorageBoot() {
  // a normal fox
  {
    FakeMedium m;
    m.fs = true;
    CHECK(storageBootRun(m, false) == SB_MOUNTED && m.formats == 0 && m.log == "m");
  }
  // THE regression: content that cannot be read is never formatted, and not
  // even mounted (mounting lets the flash layer below FAT write).
  {
    FakeMedium m; // not blank, no file system
    StorageBoot r = storageBootRun(m, false);
    CHECK(r == SB_HOLD_UNREADABLE && m.formats == 0 && m.mounts == 0 && m.log.empty());
    CHECK(!storageBootUsable(r));
    // every later start: the same, still untouched
    for (int i = 0; i < 5; i++)
      CHECK(storageBootRun(m, false) == SB_HOLD_UNREADABLE);
    CHECK(m.formats == 0 && m.mounts == 0);
  }
  // a file system is there but does not mount: no format either
  {
    FakeMedium m;
    m.fs = true;
    m.mountOk = false;
    StorageBoot r = storageBootRun(m, false);
    CHECK(r == SB_HOLD_MOUNT && m.formats == 0 && m.log == "m" && !storageBootUsable(r));
  }
  // proven blank: exactly one format, then the mount
  {
    FakeMedium m;
    m.blank = true;
    CHECK(storageBootRun(m, false) == SB_PROVISIONED && m.formats == 1 && m.log == "Fm");
    // the next start finds the new drive and formats nothing
    CHECK(storageBootRun(m, false) == SB_MOUNTED && m.formats == 1);
  }
  // blank, and the format fails (power, flash): held; nothing loops
  {
    FakeMedium m;
    m.blank = true;
    m.formatOk = false;
    CHECK(storageBootRun(m, false) == SB_HOLD_FORMAT && m.formats == 1 && m.mounts == 0);
    // power was cut during that format: the flash is no longer blank and
    // has no file system. Start-up leaves it; only the typed command helps.
    m.blank = false;
    m.formatOk = true;
    CHECK(storageBootRun(m, false) == SB_HOLD_UNREADABLE && m.formats == 1);
    CHECK(storageBootRun(m, true) == SB_INITIALIZED && m.formats == 2 && m.log == "FFm");
  }
  // the typed command on unreadable content: the one intended action
  {
    FakeMedium m;
    CHECK(storageBootRun(m, true) == SB_INITIALIZED && m.formats == 1 && m.log == "Fm" && m.probes == 0);
  }
  // the region is not where it belongs: nothing at all, not even on request
  for (bool explicitInit : {false, true}) {
    FakeMedium m;
    m.sane = false;
    m.blank = true;
    m.fs = true;
    CHECK(storageBootRun(m, explicitInit) == SB_HOLD_REGION && m.formats == 0 && m.mounts == 0 && m.probes == 0);
  }
  // all 32 combinations: start-up formats only when blank is proven and no
  // file system was found, and never more than once
  for (int bits = 0; bits < 32; bits++) {
    FakeMedium m;
    m.sane = bits & 1;
    m.fs = bits & 2;
    m.blank = bits & 4;
    m.mountOk = bits & 8;
    m.formatOk = bits & 16;
    bool mayFormat = m.sane && !m.fs && m.blank;
    StorageBoot r = storageBootRun(m, false);
    CHECK(m.formats == (mayFormat ? 1 : 0));
    if (!mayFormat && !(m.sane && (bits & 2)))
      CHECK(m.mounts == 0);
    CHECK(storageBootUsable(r) == (m.sane && (bits & 8) && ((bits & 2) || ((bits & 4) && (bits & 16)))));
    CHECK(strlen(storageBootText(r)) > 5);
    if (!storageBootUsable(r))
      CHECK(strstr(storageBootText(r), "not transmitting") != nullptr);
  }
}

// ------------------------------------- the real probe, on an in-memory flash
#ifdef HAVE_SPIFTL
// 1.5 MB of "flash" with NOR behaviour: erase sets a block to 0xFF,
// programming can only clear bits. Counts what is done to it.
struct MemFlash : FlashInterface {
  std::vector<uint8_t> d;
  int erases = 0, programs = 0;
  MemFlash() : d(0x180000, 0xFF) {}
  int size() override { return (int)d.size(); }
  int writeBufferSize() override { return 256; }
  const uint8_t *readEB(int eb) override { return d.data() + (size_t)eb * 4096; }
  bool eraseBlock(int eb) override {
    erases++;
    memset(d.data() + (size_t)eb * 4096, 0xFF, 4096);
    return true;
  }
  bool program(int eb, int off, const void *data, int n) override {
    programs++;
    for (int i = 0; i < n; i++)
      d[(size_t)eb * 4096 + off + i] &= ((const uint8_t *)data)[i];
    return true;
  }
  bool read(int eb, int off, void *data, int n) override {
    memcpy(data, d.data() + (size_t)eb * 4096 + off, (size_t)n);
    return true;
  }
};

static void bootSector(uint8_t *sec) {
  memset(sec, 0, 512);
  sec[0] = 0xEB;
  sec[11] = 0x00;
  sec[12] = 0x02; // 512 bytes per sector
  memcpy(sec + 54, "FAT12   ", 8);
  sec[510] = 0x55;
  sec[511] = 0xAA;
}

// The production adapter of storage.cpp with the flash swapped for memory:
// the same probe functions, and a mount/format that record and would write.
struct ProbedMedium : StorageMedium {
  MemFlash &f;
  int formats = 0, mounts = 0;
  explicit ProbedMedium(MemFlash &flash) : f(flash) {}
  bool regionSane() override { return true; }
  bool hasFilesystem() override { return storageProbeFat(f); }
  bool isBlank() override { return storageProbeBlank(f.d.data(), f.d.size()); }
  bool mount() override { mounts++; return true; }
  bool format() override {
    formats++;
    SPIFTL ftl(&f);
    ftl.start();
    uint8_t sec[512];
    bootSector(sec);
    ftl.write(0, sec);
    ftl.persist();
    return true;
  }
};

static void testStorageProbe() {
  uint8_t sec[512];
  int refused = -1;

  // erased flash: no file system, blank, untouched by looking
  {
    MemFlash f;
    CHECK(!storageProbeFat(f, &refused) && f.erases == 0 && f.programs == 0);
    CHECK(storageProbeBlank(f.d.data(), f.d.size()));
    f.d[0x17FFFF] = 0xFE; // one bit, last byte
    CHECK(!storageProbeBlank(f.d.data(), f.d.size()));
    f.d[0x17FFFF] = 0xFF;
    f.d[0] = 0x7F; // first byte
    CHECK(!storageProbeBlank(f.d.data(), f.d.size()));
  }

  // a drive as the fox makes it
  MemFlash good;
  {
    SPIFTL ftl(&good);
    ftl.start();
    bootSector(sec);
    CHECK(ftl.write(0, sec));
    memset(sec, 0x42, 512); // some file content further in
    for (int lba = 40; lba < 300; lba++)
      ftl.write(lba, sec);
    ftl.persist();
  }
  CHECK(good.programs > 0);
  {
    std::vector<uint8_t> before = good.d;
    int e = good.erases, p = good.programs;
    CHECK(storageProbeFat(good, &refused));
    CHECK(good.d == before && good.erases == e && good.programs == p);
    CHECK(!storageProbeBlank(good.d.data(), good.d.size()));
    ProbedMedium m(good);
    CHECK(storageBootRun(m, false) == SB_MOUNTED && m.formats == 0 && good.d == before);
  }

  // reformatted from a computer: partition table first, boot sector at LBA 8
  {
    MemFlash f;
    {
      SPIFTL ftl(&f);
      ftl.start();
      memset(sec, 0, 512);
      sec[446 + 4] = 0x01; // FAT12 partition
      sec[446 + 8] = 8;    // first LBA
      sec[510] = 0x55;
      sec[511] = 0xAA;
      ftl.write(0, sec);
      bootSector(sec);
      ftl.write(8, sec);
      ftl.persist();
    }
    std::vector<uint8_t> before = f.d;
    CHECK(storageProbeFat(f));
    CHECK(f.d == before);
  }

  // bookkeeping intact, but sector 0 is not a boot sector
  {
    MemFlash f;
    {
      SPIFTL ftl(&f);
      ftl.start();
      memset(sec, 0x5A, 512);
      ftl.write(0, sec);
      ftl.persist();
    }
    std::vector<uint8_t> before = f.d;
    ProbedMedium m(f);
    CHECK(storageBootRun(m, false) == SB_HOLD_UNREADABLE && m.formats == 0 && m.mounts == 0);
    CHECK(f.d == before);
  }

  // THE regression, on the production probe: the good drive with its
  // bookkeeping damaged (one bit in every block that carries it). The
  // translation layer left to itself erases such blocks; the probe must
  // not, start-up must hold, and every byte must still be there.
  {
    MemFlash bad;
    bad.d = good.d;
    int damaged = 0;
    for (size_t eb = 0; eb < bad.d.size() / 4096; eb++)
      if (memcmp(bad.d.data() + eb * 4096, "SPIFTL01", 8) == 0) {
        bad.d[eb * 4096 + 100] ^= 0x01;
        damaged++;
      }
    CHECK(damaged > 0);
    std::vector<uint8_t> before = bad.d;
    ProbedMedium m(bad);
    StorageBoot r = storageBootRun(m, false);
    CHECK(r == SB_HOLD_UNREADABLE && !storageBootUsable(r));
    CHECK(m.formats == 0 && m.mounts == 0);
    CHECK(bad.erases == 0 && bad.programs == 0 && bad.d == before);
    CHECK(!storageProbeFat(bad, &refused));
    CHECK(refused > 0); // the layer did try to erase; it was not allowed to
    // ... and this is what would have happened without the probe:
    MemFlash unprotected;
    unprotected.d = before;
    {
      SPIFTL ftl(&unprotected);
      ftl.start();
    }
    CHECK(unprotected.erases > 0 && unprotected.d != before);
    // the typed command is the only way on, and does exactly one format
    CHECK(storageBootRun(m, true) == SB_INITIALIZED && m.formats == 1);
    CHECK(storageProbeFat(bad));
  }

  // noise in the whole region
  {
    MemFlash f;
    uint32_t x = 12345;
    for (auto &b : f.d) {
      x = x * 1664525u + 1013904223u;
      b = (uint8_t)(x >> 24);
    }
    memcpy(f.d.data() + 7 * 4096, "SPIFTL01", 8); // looks like bookkeeping, is not
    std::vector<uint8_t> before = f.d;
    ProbedMedium m(f);
    CHECK(storageBootRun(m, false) == SB_HOLD_UNREADABLE && m.formats == 0 && m.mounts == 0);
    CHECK(f.d == before && f.erases == 0 && f.programs == 0);
  }

  // proven blank: one format, and the next start finds the drive
  {
    MemFlash f;
    ProbedMedium m(f);
    CHECK(storageBootRun(m, false) == SB_PROVISIONED && m.formats == 1);
    CHECK(storageBootRun(m, false) == SB_MOUNTED && m.formats == 1);
  }
}
#endif

// ---------------------------------------------------------- battery watch
// Feeds one reading, a sample every 'everyMs' from the moment one is wanted.
// Returns how long it took.
static uint32_t batReading(BatWatch &b, uint32_t &now, float volts, uint32_t everyMs = 1) {
  int raw = (int)(volts / 2 / 3.3f * 4095 + 0.5f);
  while (!b.wants(now))
    now += everyMs;
  uint32_t t0 = now;
  (void)b.news();
  for (int i = 0; i < 1000 && !b.news(); i++) {
    b.sample(now, raw);
    now += everyMs;
  }
  return now - t0;
}
static void testBatWatch() {
  for (uint32_t start : {0u, 7210u, 4294960000u}) { // the last one crosses the wrap of millis()
    BatWatch b;
    b.begin(3.5f, 3.0f);
    uint32_t now = start;
    CHECK(b.wants(now) && !b.news() && !b.cutoff() && !b.announceDue()); // the first reading at once
    CHECK(batReading(b, now, 3.9f) <= 20 && b.plausible() && std::fabs(b.volts() - 3.9f) < 0.01f && !b.low());
    // the next one 30 s after it, not before
    while (!b.wants(now))
      now++;
    CHECK(now - start == BAT_PERIOD_MS);
    // low: due until it was said, once; again only after a reading that was not
    batReading(b, now, 3.4f);
    CHECK(b.low() && b.announceDue() && b.streak() == 0 && !b.cutoff());
    batReading(b, now, 3.4f);
    CHECK(b.announceDue()); // still: the fox may not have been able to say it
    b.sent();
    CHECK(!b.announceDue());
    batReading(b, now, 3.4f);
    CHECK(b.low() && !b.announceDue());
    batReading(b, now, 3.8f);
    CHECK(!b.low() && !b.announceDue());
    batReading(b, now, 3.4f);
    CHECK(b.announceDue());
    // the cutoff: three readings in a row, one good one in between starts again
    batReading(b, now, 2.9f);
    batReading(b, now, 2.9f);
    CHECK(b.streak() == 2 && !b.cutoff());
    batReading(b, now, 3.1f);
    CHECK(b.streak() == 0 && !b.cutoff());
    // a reading that cannot be one (a floating pin) counts neither way
    batReading(b, now, 2.9f);
    batReading(b, now, 2.9f);
    batReading(b, now, 0.2f);
    CHECK(!b.plausible() && b.streak() == 2 && !b.cutoff());
    uint32_t t0 = now;
    batReading(b, now, 2.9f, 5); // a sample every 5 ms, as from inside a player
    CHECK(b.cutoff() && b.streak() == BAT_CUTOFF_READINGS && !b.announceDue() && now - t0 <= BAT_PERIOD_MS + 200);
    // for good: a battery that recovers without its load does not count
    CHECK(!b.wants(now + 10 * BAT_PERIOD_MS));
    b.sample(now + 10 * BAT_PERIOD_MS, 4000);
    CHECK(b.cutoff() && !b.news());
  }
  // asked twice in one millisecond: one sample counts
  {
    BatWatch b;
    b.begin(3.5f, 3.0f);
    b.sample(100, 0);
    CHECK(!b.wants(100) && b.wants(101));
    for (int i = 0; i < 100; i++)
      b.sample(100, 0);
    CHECK(!b.news());
  }
  // either limit alone, and none
  {
    BatWatch b;
    b.begin(0, 0);
    CHECK(!b.wants(0) && !b.wants(1000000));
    b.begin(3.5f, 0);
    uint32_t now = 0;
    for (int i = 0; i < 5; i++)
      batReading(b, now, 2.0f);
    CHECK(!b.cutoff() && b.low() && b.announceDue());
    b.begin(0, 3.0f);
    now = 0;
    batReading(b, now, 3.2f);
    CHECK(!b.low() && !b.announceDue());
    for (int i = 0; i < 3; i++)
      batReading(b, now, 2.0f);
    CHECK(b.cutoff());
  }
}

// -------------------------------------------------------------- scheduler
static uint64_t lastFreq = 0;
static void freqFn(uint64_t hz) { lastFreq = hz; }

static void testScheduler() {
  ScheduleConfig sc;
  sc.ardfSlot = 2;
  sc.ardfCycleMin = 5;
  sc.idIntervalMin = 10;
  sc.idCallsign = "ON6URE";
  sc.runWindow = "";
  sc.freqList = "3.560, 3.580";
  sc.freqCycleSec = 30;
  sc.currentTime = "";
  shimMillis = 7210; // start-up takes at least this long before it gets here
  schedulerBegin(sc, freqFn);
  // no clock: slots count from power-on. Slot 2 = second minute of five.
  CHECK(!schedulerShouldTx());
  shimMillis = 59999;
  CHECK(!schedulerShouldTx());
  shimMillis = 60000;
  CHECK(schedulerShouldTx());
  CHECK(schedulerSlotEndsInMs() == 60000);
  shimMillis = 119000;
  CHECK(schedulerShouldTx() && schedulerSlotEndsInMs() == 1000);
  shimMillis = 119999;
  CHECK(schedulerShouldTx());
  shimMillis = 120000;
  CHECK(!schedulerShouldTx());
  shimMillis = 300000 + 60000;
  CHECK(schedulerShouldTx());
  // another slot, now: the scheduler's own setting
  CHECK(schedulerSlot() == 2);
  schedulerSetSlot(4);
  CHECK(schedulerSlot() == 4 && !schedulerShouldTx());
  shimMillis = 300000 + 180000;
  CHECK(schedulerShouldTx() && schedulerSlotEndsInMs() == 60000);
  shimMillis = 300000 + 240000;
  CHECK(!schedulerShouldTx());
  schedulerSetSlot(0); // no slots: always
  CHECK(schedulerSlot() == 0 && schedulerShouldTx() && schedulerSlotEndsInMs() == 0xFFFFFFFFUL);
  schedulerSetSlot(-3);
  CHECK(schedulerSlot() == 0);
  schedulerSetSlot(2);
  shimMillis = 600000 + 60000;
  CHECK(schedulerSlot() == 2 && schedulerShouldTx());
  // ID timer
  shimMillis = 1000;
  schedulerNoteIDSent();
  CHECK(!schedulerIDDue());
  shimMillis = 1000 + 600000;
  CHECK(schedulerIDDue());
  schedulerNoteIDSent();
  CHECK(!schedulerIDDue());
  // frequency rotation
  lastFreq = 0;
  schedulerTick();
  // (the frequency text goes through a float, as on the fox: a few Hz/100 off)
  auto near = [](uint64_t f, uint64_t want) { return f + 100 > want && f < want + 100; };
  CHECK(near(lastFreq, 356000000ULL) || near(lastFreq, 358000000ULL));
  uint64_t first = lastFreq;
  shimMillis += 30000;
  schedulerTick();
  CHECK(lastFreq != first);

  // wall clock: foxes synchronise on UTC minutes
  schedulerSetWallEpoch(1777000000LL - (1777000000LL % 300) + 60); // start of slot 2
  CHECK(schedulerShouldTx());
  CHECK(schedulerWallEpoch() % 300 == 60);
  shimMillis += 60000;
  CHECK(!schedulerShouldTx());

  // run window, also across midnight
  ScheduleConfig w = sc;
  w.ardfSlot = 0;
  w.runWindow = "22:00-02:00";
  w.currentTime = "2026-04-21 21:59:00";
  // (currentTime is the time at power-on too, however long start-up takes)
  shimMillis = 7210;
  schedulerBegin(w, freqFn);
  CHECK(schedulerWallEpoch() % 86400 == 21 * 3600 + 59 * 60 + 7);
  CHECK(!schedulerShouldTx());
  shimMillis = 59999;
  CHECK(!schedulerShouldTx());
  shimMillis = 61000;
  CHECK(schedulerShouldTx());
  shimMillis = 61000 + 4 * 3600000UL;
  CHECK(!schedulerShouldTx());
  CHECK(schedulerSlotEndsInMs() == 0xFFFFFFFFUL);
}

// ------------------------------------------------------------- file check
static std::string wav(int bits, int channels, int rate, int fmt = 1) {
  std::string h = "RIFF";
  auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; i++) h += (char)(v >> (8 * i)); };
  auto u16 = [&](uint16_t v) { h += (char)v; h += (char)(v >> 8); };
  u32(36 + 200);
  h += "WAVEfmt ";
  u32(16);
  u16((uint16_t)fmt);
  u16((uint16_t)channels);
  u32((uint32_t)rate);
  u32((uint32_t)(rate * channels * bits / 8));
  u16((uint16_t)(channels * bits / 8));
  u16((uint16_t)bits);
  h += "data";
  u32(200);
  h += std::string(200, '\0');
  return h;
}

static std::string mod(int patterns, int sampleWords) {
  std::string h(1084, '\0');
  h[950] = 1;
  h[952] = (char)(patterns - 1);
  h[20 + 22] = (char)(sampleWords >> 8);
  h[20 + 23] = (char)sampleWords;
  memcpy(&h[1080], "M.K.", 4);
  h += std::string((size_t)patterns * 1024 + (size_t)sampleWords * 2, '\x11');
  return h;
}

static bool has(const std::string &s, const char *needle);
static void testFileCheck(const std::string &dataDir) {
  String why;
  CHECK(audioNameOk("nokia.rtttl", why) && audioNameOk("My_Song-2.MOD", why) && audioNameOk("a.wav", why));
  for (const char *bad : {"", ".wav", "config.txt", "force80.flag", "../x.wav", "a/b.wav", "a\\b.wav", ".hidden.wav",
                          "x.wav.old", "upload.tmp", "song.mp3", "a b.wav", "x..wav", "-x.wav", "firmware.uf2",
                          "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.wav", "caf\xc3\xa9.wav", "x.wav\n"})
    CHECK(!audioNameOk(bad, why));
  CHECK(audioKindOf("A.WAV") == AUDIO_WAV && audioKindOf("a.rtx") == AUDIO_RTTTL && audioKindOf("a.txt") == AUDIO_NONE);

  auto ok = [&](AudioKind k, const std::string &d) {
    size_t n = d.size() < AUDIO_HEAD_BYTES ? d.size() : AUDIO_HEAD_BYTES;
    return audioHeadOk(k, (const uint8_t *)d.data(), n, (uint32_t)d.size(), why);
  };
  CHECK(ok(AUDIO_WAV, wav(16, 1, 22050)));
  CHECK(!ok(AUDIO_WAV, wav(8, 1, 22050)));
  CHECK(!ok(AUDIO_WAV, wav(16, 2, 44100)));
  CHECK(!ok(AUDIO_WAV, wav(16, 1, 96000)));
  CHECK(!ok(AUDIO_WAV, wav(16, 1, 22050, 3)));
  CHECK(!ok(AUDIO_WAV, std::string("RIFFxxxxWAVE")));
  CHECK(!ok(AUDIO_WAV, std::string(200, 'A')));
  CHECK(ok(AUDIO_MOD, mod(2, 100)));
  // to the byte: what the player refuses as cut short is refused here, before
  // it takes the place of a copy that plays
  for (size_t less = 1; less <= 4; less++) {
    std::string cut = mod(2, 100);
    cut.resize(cut.size() - less);
    CHECK(!ok(AUDIO_MOD, cut) && has(why.c_str(), "cut short"));
  }
  CHECK(ok(AUDIO_MOD, mod(2, 100) + "x")); // (something after its end does not matter)
  // the previous copy of an upload, and nothing else that is called ".old"
  {
    String name = "untouched";
    for (const char *no : {"config.txt.old", "config-2m.old", "config-80m.old", "config.old", "config-1.old", "config.bak.old", "force80.flag.old", ".old", "demo.wav", "demo.wav.OLD",
                           "notes.old", "demo.wav.old.old", "demo.wav.bak", ".demo.wav.old", "a b.wav.old", "demo.mp3.old", ""})
      CHECK(!audioOldCopy(no, name) && name == "untouched");
    CHECK(audioOldCopy("demo.wav.old", name) && name == "demo.wav");
    CHECK(audioOldCopy("My_Song-2.MOD.old", name) && name == "My_Song-2.MOD");
    CHECK(audioOldCopy("nokia.rtttl.old", name) && name == "nokia.rtttl");
  }
  {
    std::string cut = mod(2, 100);
    cut.resize(cut.size() - 50);
    CHECK(!ok(AUDIO_MOD, cut));
    std::string nosig = mod(1, 10);
    memcpy(&nosig[1080], "XXXX", 4);
    CHECK(!ok(AUDIO_MOD, nosig));
    CHECK(!ok(AUDIO_MOD, std::string(500, 'x')));
  }
  CHECK(ok(AUDIO_RTTTL, std::string("Nokia:d=4,o=5,b=180:8e6,8d6,f#,g#")));
  CHECK(!ok(AUDIO_RTTTL, std::string("just text")));
  CHECK(!ok(AUDIO_RTTTL, std::string("a:b:c\x00\x01", 7)));

  // The files that ship in data/ must pass: an upload check that refuses
  // what the fox already plays would be a regression.
  int shipped = 0;
  for (const char *f : {"aurora.mod", "delay.mod", "elysium.mod", "musiklinjen.mod", "stardstm.mod", "toytitle.mod",
                        "sample.wav", "doom.rtttl", "doom-map.rtttl", "mario.rtttl", "nokia.rtttl", "pacman.rtttl"}) {
    std::string d = slurp(dataDir + "/" + f);
    CHECK(!d.empty());
    CHECK(audioNameOk(f, why));
    AudioKind k = audioKindOf(f);
    bool good = ok(k, d);
    if (!good)
      std::cerr << "  " << f << ": " << why.c_str() << "\n";
    CHECK(good);
    CHECK(d.size() <= audioMaxBytes(k));
    shipped++;
  }
  CHECK(shipped == 12);
}

// ------------------------------------------------------------------- HTTP
static HttpPolicy testPolicy() {
  HttpPolicy p;
  httpPolicyHosts(p, false); // a 2 m fox
  p.port = 80;
  p.token = "synthetic-test-token";
  return p;
}

static int checkRaw(const std::string &raw, std::string *whyOut = nullptr) {
  HttpRequest r;
  size_t n = 0;
  HttpParse pr = httpParseHead(raw.data(), raw.size(), r, n);
  if (pr != HTTP_OK)
    return -(int)pr;
  String why;
  HttpPolicy p = testPolicy();
  int code = httpCheck(r, p, why);
  if (whyOut)
    *whyOut = why.c_str();
  return code;
}

static void testHttpCore() {
  HttpRequest r;
  size_t n = 0;
  std::string raw = "POST /api/time?x=1 HTTP/1.1\r\nhost: 10.73.80.1\r\nContent-Length: 16\r\nX-Fox-Token:  synthetic-test-token \r\n\r\nepoch=1777000000";
  CHECK(httpParseHead(raw.data(), raw.size(), r, n) == HTTP_OK);
  CHECK(r.method == "POST" && r.path == "/api/time" && r.query == "x=1" && r.host == "10.73.80.1");
  CHECK(r.contentLength == 16 && r.token == "synthetic-test-token" && n == raw.size() - 16);
  CHECK(httpParseHead(raw.data(), 20, r, n) == HTTP_MORE);
  std::string big = "GET / HTTP/1.1\r\nX: " + std::string(3000, 'a');
  CHECK(httpParseHead(big.data(), big.size(), r, n) == HTTP_TOO_LARGE);
  CHECK(checkRaw("GARBAGE\r\n\r\n") == -(int)HTTP_BAD);
  CHECK(checkRaw("GET / FTP/1.0\r\nHost: 10.73.80.1\r\n\r\n") == -(int)HTTP_BAD);
  CHECK(checkRaw("POST / HTTP/1.1\r\nHost: 10.73.80.1\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n") == -(int)HTTP_BAD);
  CHECK(checkRaw("POST / HTTP/1.1\r\nHost: 10.73.80.1\r\nContent-Length: -5\r\n\r\n") == -(int)HTTP_BAD);

  const std::string T = "X-Fox-Token: synthetic-test-token\r\n";
  CHECK(checkRaw("GET / HTTP/1.1\r\nHost: 10.73.80.1\r\n\r\n") == 0);
  CHECK(checkRaw("GET /api/state HTTP/1.1\r\nHost: 10.73.80.1:80\r\n\r\n") == 0);
  // DNS rebinding: another name pointing at the fox (its own: testHostNames)
  CHECK(checkRaw("GET /api/state HTTP/1.1\r\nHost: SmartFOX.local:80\r\n\r\n") == 403);
  CHECK(checkRaw("GET /api/state HTTP/1.1\r\nHost: evil.example\r\n\r\n") == 403);
  CHECK(checkRaw("GET /api/state HTTP/1.1\r\nHost: 10.73.80.1.evil.example\r\n\r\n") == 403);
  CHECK(checkRaw("GET /api/state HTTP/1.1\r\nHost: 10.73.80.1:8080\r\n\r\n") == 403);
  CHECK(checkRaw("GET /api/state HTTP/1.1\r\n\r\n") == 403);
  // cross-site
  CHECK(checkRaw("GET /api/state HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://evil.example\r\n\r\n") == 403);
  CHECK(checkRaw("GET /api/state HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: null\r\n\r\n") == 403);
  CHECK(checkRaw("GET /api/state HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: https://10.73.80.1\r\n\r\n") == 403);
  CHECK(checkRaw("GET /api/state HTTP/1.1\r\nHost: 10.73.80.1\r\nSec-Fetch-Site: cross-site\r\n\r\n") == 403);
  CHECK(checkRaw("GET /api/state HTTP/1.1\r\nHost: 10.73.80.1\r\nSec-Fetch-Site: same-site\r\n\r\n") == 403);
  CHECK(checkRaw("GET /api/state HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://10.73.80.1\r\nSec-Fetch-Site: same-origin\r\n\r\n") == 0);
  // a link to the page from the manual is fine, the API is not
  CHECK(checkRaw("GET / HTTP/1.1\r\nHost: 10.73.80.1\r\nSec-Fetch-Site: cross-site\r\n\r\n") == 0);
  // changes need the session token
  CHECK(checkRaw("POST /api/restart HTTP/1.1\r\nHost: 10.73.80.1\r\nContent-Length: 0\r\n\r\n") == 403);
  CHECK(checkRaw("POST /api/restart HTTP/1.1\r\nHost: 10.73.80.1\r\nContent-Length: 0\r\nX-Fox-Token: synthetic-test-tokem\r\n\r\n") == 403);
  CHECK(checkRaw("POST /api/restart HTTP/1.1\r\nHost: 10.73.80.1\r\nContent-Length: 0\r\n" + T + "\r\n") == 0);
  CHECK(checkRaw("POST /api/restart HTTP/1.1\r\nHost: 10.73.80.1\r\nContent-Length: 0\r\nOrigin: http://evil.example\r\n" + T + "\r\n") == 403);
  CHECK(checkRaw("POST /api/restart HTTP/1.1\r\nHost: 10.73.80.1\r\n" + T + "\r\n") == 411);
  CHECK(checkRaw("POST /api/restart HTTP/1.1\r\nHost: 10.73.80.1\r\nTransfer-Encoding: chunked\r\n" + T + "\r\n") == 411);
  CHECK(checkRaw("DELETE /api/files/a.wav HTTP/1.1\r\nHost: 10.73.80.1\r\n" + T + "\r\n") == 0);
  // preflight and odd methods
  CHECK(checkRaw("OPTIONS /api/restart HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://evil.example\r\n\r\n") == 405);
  CHECK(checkRaw("TRACE / HTTP/1.1\r\nHost: 10.73.80.1\r\n\r\n") == 405);
  // paths
  for (const char *p : {"/api/files/../config.txt", "/api/files/%2e%2e/x", "/api//state", "api/state", "/a b",
                        "/api/files/x.wav;y", "/api/files/a\\b.wav"}) {
    std::string req = std::string("GET ") + p + " HTTP/1.1\r\nHost: 10.73.80.1\r\n\r\n";
    int code = checkRaw(req);
    CHECK(code == 400 || code == -(int)HTTP_BAD);
  }
  String v;
  CHECK(formValue("kind=cwmsg1&sec=30", "sec", v) && v == "30");
  CHECK(formValue("a=1&text=a%20b+c%3D", "text", v) && v == "a b c=");
  CHECK(!formValue("xsec=1", "sec", v) && !formValue("", "sec", v));
}

// --------------------------------------------------------- API over HTTP
struct Reply {
  int code = 0;
  std::string head, body;
};

static const uint8_t PAGE[] = {0x1f, 0x8b, 'p', 'a', 'g', 'e'};
static const uint8_t ICON[] = {0, 0, 1, 0, 'i', 'c', 'o', 0, 0xff};

static int jsonReplies = 0;

struct Rig {
  SimDevice dev;
  HttpPolicy policy = testPolicy();
  WebPage page{PAGE, sizeof(PAGE), "etag123", ICON, sizeof(ICON), "icotag9"};
  FoxApi api;
  // What a page remembers of the fox's answers (web/app.js): the revision of
  // the settings it shows, and the key of the RF test it started.
  std::string rev, key;
  explicit Rig(BandMode b) : dev(b), api(dev, page, policy.token) {}

  // Sends raw bytes in pieces of 'chunk'; cut > 0 closes the connection
  // after that many bytes.
  Reply raw(const std::string &req, size_t chunk = 7, size_t cut = 0) {
    HttpConn c(api, policy);
    size_t limit = cut ? cut : req.size();
    for (size_t off = 0; off < limit && !c.replying(); off += chunk) {
      size_t n = std::min(chunk, limit - off);
      c.feed((const uint8_t *)req.data() + off, n);
    }
    Reply r;
    if (!c.replying()) {
      c.closed();
      return r;
    }
    std::string out;
    uint8_t buf[333];
    size_t n;
    while ((n = c.pull(buf, sizeof(buf))) > 0)
      out.append((const char *)buf, n);
    CHECK(c.done());
    size_t sep = out.find("\r\n\r\n");
    r.head = out.substr(0, sep);
    r.body = out.substr(sep + 4);
    r.code = atoi(out.c_str() + 9);
    if (r.head.find("application/json") != std::string::npos && req.compare(0, 5, "HEAD ") != 0) {
      jsonReplies++;
      bool valid = jsonValid(r.body);
      if (!valid)
        std::cerr << "  not JSON: " << r.body.substr(0, 200) << "\n";
      CHECK(valid);
      remember(r.body, "\"rev\":\"", rev);
      remember(r.body, "{\"ok\":true,\"key\":\"", key);
    }
    return r;
  }
  static void remember(const std::string &body, const char *what, std::string &in) {
    size_t at = body.rfind(what);
    if (at != std::string::npos) {
      at += strlen(what);
      in = body.substr(at, body.find('"', at) - at);
    }
  }
  Reply get(const std::string &path, const std::string &extra = "") {
    return raw("GET " + path + " HTTP/1.1\r\nHost: 10.73.80.1\r\n" + extra + "\r\n");
  }
  Reply send(const std::string &method, const std::string &path, const std::string &body, size_t chunk = 7) {
    return raw(method + " " + path + " HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://10.73.80.1\r\nX-Fox-Token: " +
                   std::string(policy.token.c_str()) + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body,
               chunk);
  }
  // A page that has just read the settings saves them as 'text'.
  Reply save(const std::string &text, size_t chunk = 7) {
    get("/api/config");
    return send("POST", "/api/config?rev=" + rev, text, chunk);
  }
  // The page that started the last accepted RF test reports in for test 'run'.
  Reply keep(const std::string &run) { return send("POST", "/api/test/keep", "run=" + run + "&key=" + key); }
};

static bool has(const std::string &s, const char *needle) { return s.find(needle) != std::string::npos; }
static bool has(const std::string &s, const std::string &needle) { return s.find(needle) != std::string::npos; }

static void testLegacyConfigApi(BandMode band, const std::string &srcDir) {
  Rig rig(band);
  // defaultYaml2M / defaultYaml80M from v1.2.3, including the UTF-8 comments.
  std::string file = band == BAND_2M ? "config-v1.2.3-2m.txt" : "config-v1.2.3-80m.txt";
  std::string legacy = slurp(srcDir + "/../test/host/fixtures/" + file);
  CHECK(has(legacy, "—"));
  rig.dev.files["config.txt"] = legacy;
  Reply r = rig.get("/api/config");
  CHECK(r.code == 200 && has(r.body, "\"cfg\":{") && !rig.rev.empty());
  CHECK(has(r.body, "\"txEnable\":true") && has(r.body, "\"idCallsign\":\"ON6URE\""));
  CHECK(has(r.body, band == BAND_2M ? "\"fmFreq\":\"145.450\"" : "\"fmFreq\":\"3.580\""));
  CHECK(rig.dev.files["config.txt"] == legacy);

  // The same bytes sent by a client are still refused, even for validation.
  std::string save = "/api/config?rev=" + rig.rev;
  CHECK(rig.send("POST", "/api/config/validate", legacy).code == 422);
  CHECK(rig.send("POST", save, legacy).code == 422);
  // The form sends settings without the old comments, using the revision it read.
  std::istringstream lines(legacy);
  std::string line, settings;
  while (std::getline(lines, line))
    if (!line.empty() && line[0] != '#')
      settings += line + "\n";
  r = rig.send("POST", save, settings);
  CHECK(r.code == 200 && has(r.body, "\"saved\":true"));
  CHECK(rig.dev.files["config.txt"] != legacy && rig.dev.files["config.bak"] == rig.dev.files["config.txt"]);
}

static void testApi(BandMode band) {
  Rig rig(band);
  bool is80 = band == BAND_80M;

  // the page
  Reply r = rig.get("/");
  CHECK(r.code == 200 && r.body == std::string((const char *)PAGE, sizeof(PAGE)));
  CHECK(has(r.head, "Content-Encoding: gzip") && has(r.head, "Content-Security-Policy:") && has(r.head, "ETag: \"etag123\""));
  CHECK(has(r.head, "img-src 'self' data:"));
  // the tab icon: its bytes as they are, typed, cacheable for a day, revalidated by tag
  r = rig.get("/favicon.ico");
  CHECK(r.code == 200 && r.body == std::string((const char *)ICON, sizeof(ICON)) && has(r.head, "Content-Type: image/x-icon") &&
        has(r.head, "ETag: \"icotag9\"") && has(r.head, "Cache-Control: max-age=86400") && !has(r.head, "Content-Encoding") &&
        !has(r.head, "no-store") && r.head.find("Cache-Control:") == r.head.rfind("Cache-Control:") && has(r.head, "X-Content-Type-Options: nosniff") &&
        has(r.head, "Content-Length: 9"));
  r = rig.get("/favicon.ico", "If-None-Match: \"icotag9\"\r\n");
  CHECK(r.code == 304 && r.body.empty() && has(r.head, "ETag: \"icotag9\""));
  // everything else is still not to be kept
  for (const char *path : {"/", "/api/state", "/api/config", "/nothing"}) {
    r = rig.get(path);
    CHECK(has(r.head, "Cache-Control: no-store") && !has(r.head, "max-age"));
  }
  r = rig.get("/favicon.ico", "If-None-Match: \"other\"\r\n");
  CHECK(r.code == 200 && r.body.size() == sizeof(ICON));
  r = rig.send("POST", "/favicon.ico", "x");
  CHECK(r.code == 404 || r.code == 405);
  r = rig.raw("GET /favicon.ico HTTP/1.1\r\nHost: evil.example\r\n\r\n");
  CHECK(r.code == 403 || r.code == 421 || r.code == 400);
  CHECK(has(r.head, "X-Frame-Options: DENY") && has(r.head, "X-Content-Type-Options: nosniff"));
  CHECK(!has(r.head, "Access-Control-Allow"));
  r = rig.get("/", "If-None-Match: \"etag123\"\r\n");
  CHECK(r.code == 304 && r.body.empty());
  r = rig.raw("HEAD / HTTP/1.1\r\nHost: 10.73.80.1\r\n\r\n");
  CHECK(r.code == 200 && r.body.empty() && has(r.head, "Content-Length: 6"));

  // state
  r = rig.get("/api/state");
  CHECK(r.code == 200 && has(r.body, is80 ? "\"band\":\"80m\"" : "\"band\":\"2m\""));
  CHECK(has(r.body, "\"rf\":\"usb\"") && has(r.body, "\"rfOn\":false") && has(r.body, "\"token\":\"synthetic-test-token\""));
  CHECK(has(r.body, "\"txEnable\":false"));
  // what the provisioning bench reads: none stored, then one
  CHECK(has(r.body, "\"chip\":\"SIM0000000000000\",\"serial\":\"\","));
  rig.dev.serial = "SFX-00001";
  CHECK(has(rig.get("/api/state").body, "\"chip\":\"SIM0000000000000\",\"serial\":\"SFX-00001\","));
  rig.dev.serial.clear();
  CHECK(has(r.body, "\"bat\":3.92,") && has(r.body, "\"temp\":24.5,") && has(r.body, "\"epoch\":-1,"));
  // no valid reading: null, which is JSON, and neither 0 nor nothing
  rig.dev.batV = NAN;
  rig.dev.tempC = INFINITY;
  rig.dev.epoch = 4102444799LL;
  rig.dev.epochAt = millis();
  r = rig.get("/api/state");
  CHECK(r.code == 200 && has(r.body, "\"bat\":null,") && has(r.body, "\"temp\":null,") && has(r.body, "\"epoch\":4102444799,"));
  rig.dev.batV = 0.0f;
  rig.dev.tempC = -12.34f;
  rig.dev.epoch = -1;
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"bat\":0.00,") && has(r.body, "\"temp\":-12.3,"));
  rig.dev.batV = 3.92f;
  rig.dev.tempC = 24.5f;
  CHECK(!has(r.head, "Access-Control-Allow"));
  // refused before any handler runs
  r = rig.get("/api/state", "Origin: http://evil.example\r\n");
  CHECK(r.code == 403 && !has(r.body, "token"));
  r = rig.raw("GET /api/state HTTP/1.1\r\nHost: attacker.example\r\n\r\n");
  CHECK(r.code == 403 && !has(r.body, "token"));
  r = rig.raw("OPTIONS /api/config HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://evil.example\r\nAccess-Control-Request-Method: POST\r\n\r\n");
  CHECK(r.code == 405 && !has(r.head, "Access-Control-Allow"));
  r = rig.get("/nothing");
  CHECK(r.code == 404);
  r = rig.raw("POST /api/restart HTTP/1.1\r\nHost: 10.73.80.1\r\nContent-Length: 0\r\n\r\n");
  CHECK(r.code == 403 && rig.dev.restarts == 0);
  // there is no shell, no bootloader, no format over HTTP
  for (const char *p : {"/api/cmd", "/api/bootloader", "/api/format", "/api/arm", "/api/tx"}) {
    r = rig.send("POST", p, "x=1");
    CHECK(r.code == 404);
  }

  // config: read, validate, save
  r = rig.get("/api/config");
  CHECK(r.code == 200 && has(r.body, "\"ok\":true") && has(r.body, "\"plan\":{") && has(r.body, "\"cfg\":{"));
  r = rig.get("/api/config.txt");
  CHECK(r.code == 200 && r.body == rig.dev.files["config.txt"] && has(r.head, "attachment"));

  std::string text = rig.dev.files["config.txt"];
  std::string badText = text;
  badText.replace(badText.find(is80 ? "3.580" : "145.450"), is80 ? 5 : 7, is80 ? "145.450" : "3.580");
  r = rig.send("POST", "/api/config/validate", badText, 100);
  CHECK(r.code == 200 && has(r.body, "\"ok\":false") && has(r.body, "\"key\":\"fmFreq\""));
  std::string before = rig.dev.files["config.txt"];
  r = rig.save(badText, 100);
  CHECK(r.code == 422 && has(r.body, "\"saved\":false"));
  CHECK(rig.dev.files["config.txt"] == before && !rig.dev.restartNeeded);

  std::string good = text;
  good.replace(good.find("txEnable: false"), 15, "txEnable: true");
  good.replace(good.find("cwWPM: 24"), 9, "cwWPM: 18");
  r = rig.save(good, 1); // one byte at a time
  CHECK(r.code == 200 && has(r.body, "\"saved\":true"));
  CHECK(has(rig.dev.files["config.txt"], "cwWPM: 18") && has(rig.dev.files["config.txt"], "txEnable: true"));
  CHECK(rig.dev.files["config.bak"] == rig.dev.files["config.txt"]);
  CHECK(rig.dev.restartNeeded);
  // the running fox is unchanged until the restart
  CHECK(rig.dev.cfg.cwWPM == 24 && !rig.dev.cfg.txEnable);
  r = rig.send("POST", "/api/restart", "");
  CHECK(r.code == 200 && rig.dev.restarts == 1 && rig.dev.cfg.cwWPM == 18 && rig.dev.cfg.txEnable);

  // garbage and oversize
  r = rig.save(std::string("fmFreq: \"145.450\"\npayload: |\n  cwmsg1\xff\n"), 50);
  CHECK(r.code == 422);
  r = rig.save(std::string(9000, 'a'), 500);
  CHECK(r.code == 413);
  rig.dev.failWrites = true;
  r = rig.save(good, 200);
  CHECK(r.code == 507);
  rig.dev.failWrites = false;

  // clock
  r = rig.send("POST", "/api/time", "epoch=1777000000");
  CHECK(r.code == 200 && rig.dev.epoch == 1777000000LL);
  for (const char *b : {"epoch=5", "epoch=99999999999", "epoch=17770000x0", "time=1777000000", ""}) {
    r = rig.send("POST", "/api/time", b);
    CHECK(r.code == 422);
  }
  CHECK(rig.dev.epoch == 1777000000LL);

  // tests never run with the transmitter armed
  r = rig.send("POST", "/api/test", "kind=cwmsg1&sec=20");
  CHECK(r.code == 200 && rig.dev.testKind == "cwmsg1" && rig.dev.testLeftMs == 20000);
  r = rig.send("POST", "/api/test", "kind=id");
  CHECK(r.code == 409);
  r = rig.send("POST", "/api/test/stop", "");
  CHECK(r.code == 200 && rig.dev.testKind.empty());
  for (const char *b : {"kind=tx", "kind=cw&text=CQ", "kind=payload&sec=9999", "kind=payload&sec=0", "sec=5"}) {
    r = rig.send("POST", "/api/test", b);
    CHECK(r.code == 422 && rig.dev.testKind.empty());
  }
  rig.dev.rf = RF_ARMED_BENCH;
  r = rig.send("POST", "/api/test", "kind=payload");
  CHECK(r.code == 409 && rig.dev.testKind.empty());
  rig.dev.rf = RF_HOLD_USB;

  // files
  std::string song = "Test:d=4,o=5,b=120:c,d,e,f";
  r = rig.send("PUT", "/api/files/test.rtttl", song, 3);
  if (is80) {
    CHECK(r.code == 409 && !rig.dev.files.count("test.rtttl"));
  } else {
    CHECK(r.code == 200 && rig.dev.files["test.rtttl"] == song);
    r = rig.get("/api/files");
    CHECK(r.code == 200 && has(r.body, "\"name\":\"test.rtttl\",\"size\":26,\"audio\":true") &&
          has(r.body, "\"name\":\"config.txt\"") && has(r.body, "\"audio\":false"));
    // replace
    std::string song2 = "Two:d=4,o=5,b=100:a,b";
    r = rig.send("PUT", "/api/files/test.rtttl", song2, 1000);
    CHECK(r.code == 200 && rig.dev.files["test.rtttl"] == song2);
    // download
    r = rig.get("/api/files/test.rtttl");
    CHECK(r.code == 200 && r.body == song2 && has(r.head, "attachment; filename=\"test.rtttl\""));
    // a big valid WAV, in odd pieces
    std::string w = wav(16, 1, 22050) + std::string(50000, '\x22');
    r = rig.send("PUT", "/api/files/big.wav", w, 1461);
    CHECK(r.code == 200 && rig.dev.files["big.wav"] == w);
    // wrong content for the name: nothing stored, the temp file dropped
    int abortsBefore = rig.dev.aborts;
    r = rig.send("PUT", "/api/files/fake.wav", std::string(5000, 'Z'), 700);
    CHECK(r.code == 422 && !rig.dev.files.count("fake.wav") && !rig.dev.upActive && rig.dev.aborts == abortsBefore + 1);
    r = rig.send("PUT", "/api/files/fake.mod", std::string(2000, 'Z'), 700);
    CHECK(r.code == 422 && !rig.dev.files.count("fake.mod") && !rig.dev.upActive);
    r = rig.send("PUT", "/api/files/stereo.wav", wav(16, 2, 44100), 700);
    CHECK(r.code == 422 && has(r.body, "16-bit mono"));
    // too large for its type, refused before a byte is stored
    r = rig.send("PUT", "/api/files/long.rtttl", std::string(5000, 'a'), 5000);
    CHECK(r.code == 413 && !rig.dev.upActive);
    // no room
    rig.dev.fsTotal = rig.dev.used() + 20000;
    r = rig.send("PUT", "/api/files/more.wav", wav(16, 1, 8000) + std::string(10000, '\0'), 4000);
    CHECK(r.code == 507 && !rig.dev.files.count("more.wav"));
    rig.dev.fsTotal = 1500000;
    // connection lost half way: cleaned up, the old copy untouched
    abortsBefore = rig.dev.aborts;
    std::string req = "PUT /api/files/test.rtttl HTTP/1.1\r\nHost: 10.73.80.1\r\nX-Fox-Token: synthetic-test-token\r\nContent-Length: 4000\r\n\r\n" +
                      std::string("Half:d=4,o=5,b=100:") + std::string(1500, 'c');
    r = rig.raw(req, 200, req.size());
    CHECK(r.code == 0 && !rig.dev.upActive && rig.dev.aborts == abortsBefore + 1 && !rig.api.uploading());
    CHECK(rig.dev.files["test.rtttl"] == song2);
    // more bytes than announced are never written
    r = rig.send("PUT", "/api/files/empty.rtttl", "");
    CHECK(r.code == 400);
    // the fox is playing: no changes
    rig.dev.busy = true;
    r = rig.send("PUT", "/api/files/busy.rtttl", song);
    CHECK(r.code == 409);
    r = rig.send("DELETE", "/api/files/test.rtttl", "");
    CHECK(r.code == 409 && rig.dev.files.count("test.rtttl"));
    rig.dev.busy = false;
    r = rig.send("DELETE", "/api/files/test.rtttl", "");
    CHECK(r.code == 200 && !rig.dev.files.count("test.rtttl"));
    r = rig.send("DELETE", "/api/files/test.rtttl", "");
    CHECK(r.code == 404);
  }
  // names: the fox's own files are out of reach
  for (const char *n : {"config.txt", "config.bak", "force80.flag", ".hidden.wav", "x.wav.old", "song.mp3", "firmware.uf2"}) {
    std::string keep = rig.dev.files["config.txt"];
    r = rig.send("PUT", std::string("/api/files/") + n, "RIFF");
    CHECK(r.code == 400);
    r = rig.send("DELETE", std::string("/api/files/") + n, "");
    CHECK(r.code == 400);
    r = rig.get(std::string("/api/files/") + n);
    CHECK(r.code == 400);
    CHECK(rig.dev.files["config.txt"] == keep);
  }
  r = rig.get("/api/files/nothere.wav");
  CHECK(r.code == 404);

  // the computer has the drive: the fox touches nothing
  r = rig.send("POST", "/api/usbdisk", "");
  CHECK(r.code == 200 && rig.dev.storage == "computer");
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"storage\":\"computer\""));
  std::string keep = rig.dev.files["config.txt"];
  r = rig.save(good, 300);
  CHECK(r.code == 409 && rig.dev.files["config.txt"] == keep);
  r = rig.send("PUT", "/api/files/x.rtttl", song);
  CHECK(r.code == 409);
  r = rig.get("/api/files");
  CHECK(r.code == 409);
  r = rig.get("/api/config.txt");
  CHECK(r.code == 409);
  r = rig.get("/api/config"); // shows the running configuration instead
  CHECK(r.code == 200 && has(r.body, "\"cfg\":{"));
}

// What an upload is refused for once all of it is there (2.0.0-rc.20): a MOD
// whose song never ends, or lasts longer than the fox plays. Its header says
// nothing of that.
static void testUploadSongWithoutEnd(const std::string &dataDir) {
  Rig rig(BAND_2M);
  const std::string ends = loopMod(1, 1), never = loopMod(1, 2), tooLong = loopMod(LOOPMOD_ORDERS_LONG, 0), within = loopMod(LOOPMOD_ORDERS_OK, 0);
  String why;
  for (const std::string &d : {ends, never, tooLong, within})
    CHECK(audioHeadOk(AUDIO_MOD, (const uint8_t *)d.data(), AUDIO_HEAD_BYTES, (uint32_t)d.size(), why));
  Reply r = rig.send("PUT", "/api/files/loop.mod", ends, 700);
  CHECK(r.code == 200 && rig.dev.files["loop.mod"] == ends);
  for (const std::string &d : {never, tooLong})
    for (size_t chunk : {(size_t)7, (size_t)1461, (size_t)100000}) {
      int aborts = rig.dev.aborts;
      r = rig.send("PUT", "/api/files/loop.mod", d, chunk);
      CHECK(r.code == 422 && has(r.body, "does not end within 15 minutes"));
      // nothing of it is kept, and the file that has the name stays
      CHECK(rig.dev.files["loop.mod"] == ends && rig.dev.aborts == aborts + 1 && !rig.dev.upActive && !rig.api.uploading());
      r = rig.send("PUT", "/api/files/new.mod", d, chunk);
      CHECK(r.code == 422 && !rig.dev.files.count("new.mod"));
    }
  r = rig.send("PUT", "/api/files/loop.mod", within, 700);
  CHECK(r.code == 200 && rig.dev.files["loop.mod"] == within);
  // the same bytes under another kind of name are not a song to count
  r = rig.send("PUT", "/api/files/loop.wav", never, 700);
  CHECK(r.code == 422 && has(r.body, "not a WAV file"));
  // the MODs the project ships go through
  rig.dev.fsTotal = 3000000;
  for (const char *f : {"aurora.mod", "delay.mod", "elysium.mod", "musiklinjen.mod", "stardstm.mod", "toytitle.mod"}) {
    std::string d = slurp(dataDir + "/" + f);
    r = rig.send("PUT", std::string("/api/files/") + f, d, 1461);
    CHECK(r.code == 200 && rig.dev.files[f] == d);
  }
}

// ------------------------------------------------- saved payloads (rc.4)
static void testPresetLogic() {
  String why;
  CHECK(presetIdOk("p01") && presetIdOk("p12") && !presetIdOk("p00") && !presetIdOk("p13") && !presetIdOk("p1") &&
        !presetIdOk("../x") && !presetIdOk("p1a") && !presetIdOk("P01") && !presetIdOk("p001"));
  CHECK(presetIdFor(1) == "p01" && presetIdFor(12) == "p12");
  CHECK(presetTitleOk("Hunt 3, short", why) && presetTitleOk(String(std::string(40, 'a').c_str()), why));
  CHECK(!presetTitleOk("", why) && !presetTitleOk(String(std::string(41, 'a').c_str()), why) && !presetTitleOk(" x", why) &&
        !presetTitleOk("x ", why) && !presetTitleOk("a\nb", why) && !presetTitleOk("caf\xc3\xa9", why) && !presetTitleOk("a\tb", why));
  CHECK(presetTextOk("id\nwait 5\n", why) && presetTextOk("# note\nid\n", why));
  CHECK(!presetTextOk("", why) && !presetTextOk("# only a note\n\n", why) && !presetTextOk("id\r\nwait 5\n", why) &&
        !presetTextOk("id\x01\n", why));
  CHECK(!presetTextOk(String(std::string(PAYLOAD_MAX_BYTES + 1, 'a').c_str()), why));
  std::string many;
  for (int i = 0; i < PAYLOAD_MAX_LINES + 1; i++)
    many += "id\n";
  CHECK(!presetTextOk(String(many.c_str()), why));
  CHECK(presetRunnable("# a\n  id  \n\n#b\nwait 5 # c\n") == "id\nwait 5 # c\n");
  // encode / decode keeps the text byte for byte, notes and odd lines too
  String text = "# keep me\nrepeat 2\n  cwmsg1\n  frobnicate 7\nend\n", t2, title;
  String raw = presetEncode("Nested: one", text);
  CHECK(presetDecode(raw, title, t2) && title == "Nested: one" && t2 == text);
  CHECK(!presetDecode("id\nwait 5\n", title, t2) && !presetDecode("", title, t2));
  CHECK(!presetDecode("# SmartFOX saved payload\n# title: \nid\n", title, t2));
  // samples: both bands have the starter, only 2 m the audio demo
  const BuiltinPreset *b;
  CHECK(presetBuiltins(BAND_2M, &b) == 2 && presetBuiltins(BAND_80M, &b) == 1);
  CHECK(presetBuiltin(BAND_2M, "audio-demo") && !presetBuiltin(BAND_80M, "audio-demo") && presetBuiltin(BAND_80M, "starter"));
  String demoText = presetBuiltin(BAND_2M, "audio-demo")->text;
  for (size_t i = 0; i < DEMO_FILE_COUNT; i++) {
    CHECK(demoText.indexOf(String("play ") + DEMO_FILES[i].name + "\n") >= 0);
    // each demo file passes the same check an upload gets
    String w;
    AudioKind k = audioKindOf(DEMO_FILES[i].name);
    size_t n = DEMO_FILES[i].size < AUDIO_HEAD_BYTES ? DEMO_FILES[i].size : AUDIO_HEAD_BYTES;
    CHECK(k != AUDIO_NONE && audioHeadOk(k, DEMO_FILES[i].data, n, (uint32_t)DEMO_FILES[i].size, w));
    CHECK(audioNameOk(DEMO_FILES[i].name, w));
  }
  CHECK(DEMO_FILE_COUNT == 3 && sizeof(DEMO_WAV) + sizeof(DEMO_RTTTL) + sizeof(DEMO_MOD) < 12000);
}

static void testFirstBoot() {
  // A new fox: default frequency per band, transmitting off, a starter
  // payload that is the same every time and needs no file.
  for (BandMode band : {BAND_2M, BAND_80M}) {
    bool is80 = band == BAND_80M;
    String def = configDefaultText(band);
    CHECK(def == configDefaultText(band));
    Config c;
    configDefaults(c, band, true);
    configParse(def.c_str(), c);
    CHECK(c.fmFreq == (is80 ? "3.580" : "145.450") && !c.txEnable && c.payload == configStarterPayload(band));
    CHECK(c.payload.indexOf("play") < 0 && c.payload.indexOf("random") < 0 && c.payload.indexOf("pwm") < 0);
    ConfigIssues is;
    configValidate(c, band, is);
    PayloadPlan plan;
    std::vector<String> none;
    payloadAnalyze(c, band, plan, is, &none); // an empty drive
    CHECK(!configHasErrors(is) && !hasIssue(is, ISSUE_WARN, "payload") && !plan.hasUnknown && plan.sendsId);
    CHECK(plan.totalMs > 20000 && plan.totalMs < 60000);
    if (is80)
      for (auto &st : plan.steps)
        CHECK(st.kind != "skip" && st.kind != "file" && st.kind != "audio");
  }
  // An existing configuration is not given the new defaults.
  Config old;
  configDefaults(old, BAND_2M, false);
  configParse("fmFreq: \"144.800\"\npayload: |\n  signal\n  random *.wav\n", old);
  CHECK(old.fmFreq == "144.800" && old.payload == "signal\nrandom *.wav\n" && old.cwMessage1.indexOf("NAGOYA") > 0);
}

static void testPresetApi(BandMode band) {
  Rig rig(band);
  bool is80 = band == BAND_80M;
  std::string cfgBefore = rig.dev.files["config.txt"];
  Config runBefore = rig.dev.cfg;

  Reply r = rig.get("/api/presets");
  CHECK(r.code == 200 && has(r.body, "\"stored\":true") && has(r.body, "\"max\":12"));
  CHECK(has(r.body, "{\"id\":\"starter\",\"title\":\"Starter: message and callsign\",\"builtin\":true}"));
  CHECK(has(r.body, "\"audio-demo\"") == !is80);
  CHECK(has(r.body, is80 ? "\"demo\":{\"supported\":false,\"known\":true,\"files\":[]}" : "{\"name\":\"demo.wav\",\"present\":false}"));

  // samples can be read; reading one changes nothing
  r = rig.get("/api/presets/starter");
  CHECK(r.code == 200 && has(r.body, "\"builtin\":true") && has(r.body, is80 ? "\"text\":\"cwmsg1\\nwait 5\\nid\\nwait 20\\n\"" : "\"text\":\"signal\\ncwmsg1\\nwait 1\\nid\\nnosignal\\nwait 20\\n\""));
  CHECK(has(r.body, "\"issues\":[]") && has(r.body, "\"plan\":{"));
  r = rig.get("/api/presets/audio-demo");
  CHECK(r.code == (is80 ? 404 : 200));
  if (!is80) {
    // honest about files that are not there
    CHECK(has(r.body, "demo.wav\\\" is not on the fox") && has(r.body, "demo.mod\\\" is not on the fox") && has(r.body, "demo.rtttl\\\" is not on the fox"));
    CHECK(!has(r.body, "\"level\":\"error\""));
  }
  CHECK(rig.dev.files["config.txt"] == cfgBefore && rig.dev.testKind.empty() && rig.dev.presets.empty());

  // demo files: only on request, only on 2 m, never over an existing file
  if (is80) {
    r = rig.send("POST", "/api/demo-files", "");
    CHECK(r.code == 409 && rig.dev.files.size() == 1);
  } else {
    rig.dev.files["demo.wav"] = "the user's own file of this name";
    r = rig.send("POST", "/api/demo-files", "");
    CHECK(r.code == 200 && has(r.body, "\"written\":[\"demo.rtttl\",\"demo.mod\"]") && has(r.body, "\"kept\":[\"demo.wav\"]"));
    CHECK(rig.dev.files["demo.wav"] == "the user's own file of this name");
    CHECK(rig.dev.files["demo.mod"] == std::string((const char *)DEMO_MOD, sizeof(DEMO_MOD)));
    CHECK(rig.dev.files["demo.rtttl"] == std::string((const char *)DEMO_RTTTL, sizeof(DEMO_RTTTL)));
    r = rig.send("POST", "/api/demo-files", "");
    CHECK(r.code == 200 && has(r.body, "\"written\":[]"));
    r = rig.get("/api/presets");
    CHECK(has(r.body, "{\"name\":\"demo.mod\",\"present\":true}") && has(r.body, "{\"name\":\"demo.wav\",\"present\":true}"));
    r = rig.get("/api/presets/audio-demo");
    CHECK(r.code == 200 && has(r.body, "\"issues\":[]"));
    rig.dev.busy = true;
    rig.dev.files.erase("demo.mod");
    r = rig.send("POST", "/api/demo-files", "");
    CHECK(r.code == 409 && !rig.dev.files.count("demo.mod"));
    rig.dev.busy = false;
    rig.dev.fsTotal = rig.dev.used() + 1000;
    r = rig.send("POST", "/api/demo-files", "");
    CHECK(r.code == 507 && !rig.dev.files.count("demo.mod"));
    rig.dev.fsTotal = 1500000;
  }

  // save under a title; notes, nesting and odd spacing are kept as typed
  std::string body = is80 ? "# hunt on 80\nrepeat 3\n  cwmsg1\n  repeat 2\n    wait 1\n  end\nend\nid\n"
                          : "# hunt on 2\nsignal\nrepeat 3\n  cwmsg1\n  repeat 2\n    tone 800 200\n  end\nend\nid\nnosignal\n";
  r = rig.send("POST", "/api/presets", "title: Hunt A\n" + body);
  CHECK(r.code == 200 && has(r.body, "\"id\":\"p01\"") && has(r.body, "\"replaced\":false"));
  CHECK(rig.dev.presets.size() == 1 && rig.dev.presets["p01"] == "# SmartFOX saved payload\n# title: Hunt A\n" + body);
  CHECK(rig.dev.files["config.txt"] == cfgBefore && rig.dev.cfg.payload == runBefore.payload && rig.dev.testKind.empty() &&
        !rig.dev.restartNeeded);
  r = rig.get("/api/presets/p01");
  Json j(r.body);
  CHECK(r.code == 200 && has(r.body, "\"title\":\"Hunt A\"") && has(r.body, "\"builtin\":false") && has(r.body, "# hunt on") &&
        has(r.body, "\\n    ") && has(r.body, "\"issues\":[]"));
  r = rig.get("/api/presets");
  CHECK(has(r.body, "{\"id\":\"p01\",\"title\":\"Hunt A\",\"builtin\":false}"));

  // the same title again: refused unless overwriting is asked for
  r = rig.send("POST", "/api/presets", "title: Hunt A\nid\nwait 9\n");
  CHECK(r.code == 409 && has(r.body, "\"exists\":\"p01\"") && rig.dev.presets["p01"].find("wait 9") == std::string::npos);
  r = rig.send("POST", "/api/presets?overwrite=1", "title: Hunt A\r\nid\r\nwait 9");
  CHECK(r.code == 200 && has(r.body, "\"id\":\"p01\"") && has(r.body, "\"replaced\":true"));
  CHECK(rig.dev.presets.size() == 1 && rig.dev.presets["p01"] == "# SmartFOX saved payload\n# title: Hunt A\nid\nwait 9\n");
  // another title takes the next place
  r = rig.send("POST", "/api/presets", "title: Hunt B\nid\nwait 3\n");
  CHECK(r.code == 200 && has(r.body, "\"id\":\"p02\""));

  // refused, with nothing written
  size_t n = rig.dev.presets.size();
  r = rig.send("POST", "/api/presets", "id\nwait 3\n");
  CHECK(r.code == 422);
  r = rig.send("POST", "/api/presets", "title: \nid\n");
  CHECK(r.code == 422);
  r = rig.send("POST", "/api/presets", "title: " + std::string(41, 'x') + "\nid\n");
  CHECK(r.code == 422);
  r = rig.send("POST", "/api/presets", "title: ../../config\nid\n"); // a title is only ever text
  CHECK(r.code == 200 && has(r.body, "\"id\":\"p03\"") && rig.dev.presets.count("p03") && rig.dev.files["config.txt"] == cfgBefore);
  n = rig.dev.presets.size();
  r = rig.send("POST", "/api/presets", "title: Bad one\nid\nfrobnicate 7\n");
  CHECK(r.code == 422 && has(r.body, "is not a payload command") && has(r.body, "payload:2"));
  r = rig.send("POST", "/api/presets", "title: Empty\n# nothing\n");
  CHECK(r.code == 422);
  r = rig.send("POST", "/api/presets", "title: Starter: message and callsign\nid\n");
  CHECK(r.code == 422 && has(r.body, "built-in"));
  r = rig.send("POST", "/api/presets", "title: Big\n" + std::string(PAYLOAD_MAX_BYTES + 10, 'a') + "\n");
  CHECK(r.code == 422);
  r = rig.raw("POST /api/presets HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://10.73.80.1\r\nContent-Length: 15\r\n\r\ntitle: T\nid\nid\n");
  CHECK(r.code == 403); // no token
  r = rig.raw("POST /api/presets HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://evil.example\r\nX-Fox-Token: synthetic-test-token\r\nContent-Length: 15\r\n\r\ntitle: T\nid\nid\n");
  CHECK(r.code == 403); // another site
  r = rig.raw("DELETE /api/presets/p01 HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://10.73.80.1\r\n\r\n");
  CHECK(r.code == 403);
  rig.dev.failWrites = true;
  r = rig.send("POST", "/api/presets", "title: Unlucky\nid\n");
  CHECK(r.code == 507);
  rig.dev.failWrites = false;
  rig.dev.busy = true;
  r = rig.send("POST", "/api/presets", "title: Busy\nid\n");
  CHECK(r.code == 409);
  r = rig.send("DELETE", "/api/presets/p01", "");
  CHECK(r.code == 409);
  rig.dev.busy = false;
  CHECK(rig.dev.presets.size() == n);

  // ids are never paths
  for (const char *bad : {"/api/presets/p00", "/api/presets/p13", "/api/presets/..", "/api/presets/config.txt", "/api/presets/p01.txt",
                          "/api/presets/p01/x", "/api/presets/"}) {
    r = rig.get(bad);
    CHECK(r.code == 404 || r.code == 400);
    r = rig.send("DELETE", bad, "");
    CHECK(r.code == 404 || r.code == 400);
  }
  r = rig.send("DELETE", "/api/presets/starter", "");
  CHECK(r.code == 400);
  r = rig.send("PUT", "/api/presets/p01", "x");
  CHECK(r.code == 405);
  CHECK(rig.dev.presets.size() == n);

  // a file in a preset place that is not a saved payload: not listed, not
  // overwritten, not deleted
  rig.dev.presets["p04"] = "something else the user put there\n";
  r = rig.get("/api/presets");
  CHECK(!has(r.body, "\"p04\""));
  r = rig.get("/api/presets/p04");
  CHECK(r.code == 404);
  r = rig.send("DELETE", "/api/presets/p04", "");
  CHECK(r.code == 404 && rig.dev.presets.count("p04"));
  r = rig.send("POST", "/api/presets", "title: Hunt C\nid\n");
  CHECK(r.code == 200 && has(r.body, "\"id\":\"p05\"") && rig.dev.presets["p04"] == "something else the user put there\n");

  // bounded: 12 places
  for (int i = 0; i < 20; i++)
    r = rig.send("POST", "/api/presets", "title: Fill " + std::to_string(i) + "\nid\n");
  CHECK(r.code == 507 && has(r.body, "12 places") && rig.dev.presets.size() == 12);
  r = rig.send("POST", "/api/presets?overwrite=1", "title: Hunt B\nid\nwait 4\n"); // replacing still works when full
  CHECK(r.code == 200 && has(r.body, "\"id\":\"p02\""));

  // delete
  r = rig.send("DELETE", "/api/presets/p02", "");
  CHECK(r.code == 200 && !rig.dev.presets.count("p02") && rig.dev.presets.size() == 11);
  r = rig.send("DELETE", "/api/presets/p02", "");
  CHECK(r.code == 404);
  r = rig.get("/api/presets/p02");
  CHECK(r.code == 404);

  // no room on the drive
  rig.dev.fsTotal = rig.dev.used() + 2000;
  r = rig.send("POST", "/api/presets", "title: No room\nid\n");
  CHECK(r.code == 507 && rig.dev.presets.size() == 11);
  rig.dev.fsTotal = 1500000;

  // trying the editor's payload: without RF, checked first, never saved
  r = rig.send("POST", "/api/test", "kind=text&sec=20&text=%23%20note%0Aid%0Await%202%0A");
  CHECK(r.code == 200 && rig.dev.testKind == "text" && rig.dev.testText == "id\nwait 2\n");
  rig.dev.stopTest();
  r = rig.send("POST", "/api/test", "kind=text&sec=20&text=frobnicate%0A");
  CHECK(r.code == 422 && rig.dev.testKind.empty());
  r = rig.send("POST", "/api/test", "kind=text&sec=20");
  CHECK(r.code == 422 && rig.dev.testKind.empty());
  rig.dev.rf = RF_ARMED_FIELD;
  r = rig.send("POST", "/api/test", "kind=text&sec=20&text=id%0A");
  CHECK(r.code == 409 && rig.dev.testKind.empty());
  rig.dev.rf = RF_HOLD_USB;

  // none of all this touched the configuration, the audio files or RF
  CHECK(rig.dev.files["config.txt"] == cfgBefore && rig.dev.cfg.payload == runBefore.payload && !rig.dev.restartNeeded);
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "\"txEnable\":false"));

  // applying one is an ordinary, separate save of the configuration
  r = rig.get("/api/presets/p01");
  std::string cfg = std::string(configSerialize(rig.dev.cfg, band).c_str());
  cfg = cfg.substr(0, cfg.find("payload: |")) + "payload: |\n  # a note\n  id\n  wait 9\n";
  r = rig.save(cfg, 300);
  CHECK(r.code == 200 && has(r.body, "\"saved\":true") && has(r.body, "notes: they stay in a saved payload"));
  CHECK(rig.dev.files["config.txt"].find("  id\n  wait 9\n") != std::string::npos && rig.dev.files["config.txt"].find("a note") == std::string::npos);
  CHECK(rig.dev.presets.size() == 11); // and saving the configuration leaves the saved payloads alone

  // the computer holds the drive: samples still readable, nothing stored
  rig.dev.storage = "computer";
  r = rig.get("/api/presets");
  CHECK(r.code == 200 && has(r.body, "\"stored\":false") && has(r.body, "\"starter\"") && !has(r.body, "\"p01\""));
  r = rig.get("/api/presets/starter");
  CHECK(r.code == 200);
  r = rig.get("/api/presets/p01");
  CHECK(r.code == 409);
  r = rig.send("POST", "/api/presets", "title: Later\nid\n");
  CHECK(r.code == 409);
  r = rig.send("DELETE", "/api/presets/p01", "");
  CHECK(r.code == 409 && rig.dev.presets.count("p01"));
  if (!is80) {
    r = rig.send("POST", "/api/demo-files", "");
    CHECK(r.code == 409);
  }
}

// --------------------------------------------- RF tests from the web page
// The number of the RF test the fox says is asked for or running (0: none).
static std::string rfRun(Rig &rig) {
  Reply r = rig.get("/api/state");
  size_t at = r.body.find("\"rfRun\":");
  return at == std::string::npos ? "" : std::to_string(atoi(r.body.c_str() + at + 8));
}
static std::string rfSeq(Rig &rig) {
  Reply r = rig.get("/api/state");
  size_t at = r.body.find("\"rfSeq\":");
  return at == std::string::npos ? "" : std::to_string(atoi(r.body.c_str() + at + 8));
}

// manual: the manual-RF bench firmware; otherwise the regular firmware, which
// has the same RF tests while a computer holds its own transmitting off.
static void testRfTestApi(BandMode band, bool manual) {
  const char *idle = manual ? "\"rf\":\"manual\"" : "\"rf\":\"usb\"";
  const RfState idleState = manual ? RF_HOLD_MANUAL : RF_HOLD_USB;
  auto rfStart = [manual](Rig &x) {
    if (manual)
      x.dev.rfBench();
    else
      x.dev.rfField();
  };
  // ---- a firmware without RF tests (hard-inhibit): there is no RF test
  {
    Rig rig(band);
    Reply r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfCap\":false") && !has(r.body, "rfSeq"));
    for (const char *body : {"kind=id&full=1&rf=1&ack=antenna-v1&seq=1", "kind=payload&src=active&full=1&rf=1&ack=antenna-v1&seq=2", "kind=id&rf=1"}) {
      r = rig.send("POST", "/api/test", body);
      CHECK(r.code == 403 && rig.dev.testKind.empty() && rig.dev.rfStarts == 0);
    }
    r = rig.send("POST", "/api/test", "kind=id&sec=10"); // tests without RF as before
    CHECK(r.code == 200 && rig.dev.testKind == "id" && !rig.dev.testWithRf);
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":false"));
  }

  // ---- a firmware with RF tests
  Rig rig(band);
  shimMillis = 1000000;
  rfStart(rig);
  rig.dev.cfg.txEnable = true; // a legacy configuration: makes no difference
  Reply r = rig.get("/api/state");
  CHECK(has(r.body, "\"rfCap\":true") && has(r.body, idle) && has(r.body, "\"rfOn\":false") && has(r.body, "\"rfSeq\":1,") &&
        has(r.body, manual ? "\"rfManual\":true" : "\"rfManual\":false") && has(r.body, band == BAND_80M ? "\"txFreq\":\"3.5800\"" : "\"txFreq\":\"145.4500\"") &&
        !has(r.body, "\"rfMax\"") && has(r.body, "\"testRf\":false") && has(r.body, "\"rfEnd\":\"\""));

  // Nothing but the one request starts RF: an hour of everything else.
  std::string cfg = std::string(configSerialize(rig.dev.cfg, band).c_str());
  for (int i = 0; i < 60; i++) {
    shimMillis += 60000;
    rig.get("/");
    rig.get("/api/state");
    rig.get("/api/config");
    rig.get("/api/presets");
    rig.get("/api/presets/starter");
    rig.get("/api/test/choices");
    rig.send("POST", "/api/time", "epoch=1777000000&auto=1");
    rig.send("POST", "/api/config/validate", cfg, 300);
    rig.save(cfg, 300);
    rig.send("POST", "/api/time", "epoch=1777000000");
    rig.send("POST", "/api/test/keep", "");
    rig.send("POST", "/api/test/stop", "");
    rig.send("POST", "/api/test", "kind=led&sec=5");
    rig.send("POST", "/api/test/stop", "");
    rig.send("POST", "/api/restart", "");
    r = rig.get("/api/state");
    CHECK(has(r.body, idle) && has(r.body, "\"rfOn\":false") && rig.dev.rfStarts == 0);
  }
  CHECK(rfSeq(rig) == "1" && rig.dev.clockSets == 120);

  // a test without RF stays the default
  r = rig.send("POST", "/api/test", "kind=id&sec=10");
  CHECK(r.code == 200 && !rig.dev.testWithRf && rig.dev.rfStarts == 0);
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "\"testRf\":false"));
  // ... and while it runs an RF test is refused
  r = rig.send("POST", "/api/test", "kind=id&full=1&rf=1&ack=antenna-v1&seq=1");
  CHECK(r.code == 409 && rig.dev.rfStarts == 0);
  rig.send("POST", "/api/test/stop", "");
  CHECK(rfSeq(rig) == "2"); // looked at: used up

  // not authenticated, or from another site: refused before anything is looked at
  r = rig.raw("POST /api/test HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://10.73.80.1\r\nContent-Length: 40\r\n\r\nkind=id&full=1&rf=1&ack=antenna-v1&seq=2");
  CHECK(r.code == 403);
  r = rig.raw("POST /api/test HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://10.73.80.1\r\nX-Fox-Token: forged\r\nContent-Length: 40\r\n\r\nkind=id&full=1&rf=1&ack=antenna-v1&seq=2");
  CHECK(r.code == 403);
  r = rig.raw("POST /api/test HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://evil.example\r\nX-Fox-Token: synthetic-test-token\r\nContent-Length: 40\r\n\r\nkind=id&full=1&rf=1&ack=antenna-v1&seq=2");
  CHECK(r.code == 403);
  r = rig.raw("POST /api/test/keep HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://10.73.80.1\r\nContent-Length: 0\r\n\r\n");
  CHECK(r.code == 403 && rig.dev.keepAlives == 0); // (the reports above named no test: none reached the fox)
  r = rig.raw("GET /api/test?kind=id&full=1&rf=1&ack=antenna-v1&seq=2 HTTP/1.1\r\nHost: 10.73.80.1\r\n\r\n");
  CHECK(r.code == 404 || r.code == 405);
  CHECK(rfSeq(rig) == "2" && rig.dev.rfStarts == 0);

  // every part of the request must be right; each try uses the number up
  struct Bad {
    const char *body;
    int code;
  };
  for (const Bad &b : {Bad{"kind=id&full=1&rf=1&seq=%s", 422},                       // the antenna warning not acknowledged
                       Bad{"kind=id&full=1&rf=1&ack=yes&seq=%s", 422},
                       Bad{"kind=id&full=1&rf=1&ack=dummy-load&seq=%s", 422},        // the request of 2.0.0-rc.6: refused, not run
                       Bad{"kind=id&full=1&rf=1&ack=antenna-v2&seq=%s", 422},
                       Bad{"kind=id&full=1&rf=1&ack=antenna-v1", 409},               // no number
                       Bad{"kind=id&full=1&rf=1&ack=antenna-v1&seq=0", 409},
                       Bad{"kind=id&sec=10&rf=true&ack=antenna-v1&seq=%s", 422},
                       Bad{"kind=id&sec=10&rf=0&ack=antenna-v1&seq=%s", 422},        // "rf" present means RF: never a silent dry run
                       Bad{"kind=led&full=1&rf=1&ack=antenna-v1&seq=%s", 422},
                       Bad{"kind=text&full=1&rf=1&ack=antenna-v1&seq=%s&text=id%%0A", 422}, // unsaved text: without RF only
                       Bad{"kind=bogus&full=1&rf=1&ack=antenna-v1&seq=%s", 422},
                       // a payload: only one that is named, and only its kind "payload"
                       Bad{"kind=payload&full=1&rf=1&ack=antenna-v1&seq=%s", 422},
                       Bad{"kind=payload&src=&full=1&rf=1&ack=antenna-v1&seq=%s", 422},
                       Bad{"kind=payload&src=editor&full=1&rf=1&ack=antenna-v1&seq=%s", 422},
                       Bad{"kind=payload&src=sample:nothing&full=1&rf=1&ack=antenna-v1&seq=%s", 404},
                       Bad{"kind=payload&src=saved:p09&full=1&rf=1&ack=antenna-v1&seq=%s", 404},
                       Bad{"kind=payload&src=saved:..%%2Fconfig&full=1&rf=1&ack=antenna-v1&seq=%s", 404},
                       Bad{"kind=payload&src=active&sec=61&rf=1&ack=antenna-v1&seq=%s", 422},
                       Bad{"kind=cwmsg&full=1&rf=1&ack=antenna-v1&seq=%s", 422},
                       Bad{"kind=cwmsg4&full=1&rf=1&ack=antenna-v1&seq=%s", 422},
                       Bad{"kind=ID&full=1&rf=1&ack=antenna-v1&seq=%s", 422},
                       Bad{"kind=id%%0Aplay%%20a.wav&full=1&rf=1&ack=antenna-v1&seq=%s", 422},
                       Bad{"kind=id&kind=payload&full=1&rf=1&ack=antenna-v1&seq=%s&text=play%%20demo.wav", 200},
                       Bad{"kind=id&rf=1&ack=antenna-v1&seq=%s", 422},               // not said in so many words: full=1
                       Bad{"kind=id&sec=61&rf=1&ack=antenna-v1&seq=%s", 422},
                       Bad{"kind=id&sec=0&rf=1&ack=antenna-v1&seq=%s", 422}}) {
    std::string seq = rfSeq(rig);
    char body[160];
    snprintf(body, sizeof(body), b.body, seq.c_str());
    r = rig.send("POST", "/api/test", body);
    if (b.code == 200) {
      // two "kind" values: the first one counts, and it is the one that runs
      CHECK(r.code == 200 && rig.dev.rfStarts == 1 && rig.dev.testKind == "id" && rig.dev.testText.empty() &&
            rig.dev.pol.rfTestKind() == RFK_ID);
      rig.send("POST", "/api/test/stop", "");
      rig.dev.rfStarts = 0;
      continue;
    }
    CHECK(r.code == b.code && rig.dev.rfStarts == 0 && rig.dev.testKind.empty());
    CHECK(rfSeq(rig) == std::to_string(atoi(seq.c_str()) + 1));
    // the corrected request with the old number: too late
    r = rig.send("POST", "/api/test", "kind=id&full=1&rf=1&ack=antenna-v1&seq=" + seq);
    CHECK(r.code == 409 && rig.dev.rfStarts == 0);
  }

  // interlocks at the moment of the request
  auto ask = [&](const char *kind, int sec) {
    (void)sec;
    return rig.send("POST", "/api/test", std::string("kind=") + kind + "&full=1&rf=1&ack=antenna-v1&seq=" + rfSeq(rig));
  };
  rig.dev.storage = "none"; // first start with a drive that cannot be read
  r = ask("id", 10);
  CHECK(r.code == 409 && rig.dev.rfStarts == 0);
  rig.dev.storage = "computer";
  r = ask("id", 10);
  CHECK(r.code == 409 && rig.dev.rfStarts == 0);
  rig.dev.storage = "fox";
  ConfigIssue bad;
  bad.level = ISSUE_ERROR;
  bad.key = "drive";
  bad.text = "synthetic start-up fault";
  rig.dev.issues.push_back(bad);
  r = ask("id", 10);
  CHECK(r.code == 409 && rig.dev.rfStarts == 0);
  rig.dev.issues.clear();
  rig.dev.simSane = false;
  r = ask("id", 10);
  CHECK(r.code == 409 && rig.dev.rfStarts == 0);
  rig.dev.simSane = true;
  rig.dev.simHost = false;
  r = ask("id", 10);
  CHECK(r.code == 409 && rig.dev.rfStarts == 0);
  rig.dev.simHost = true;
  rig.dev.simBattery = true;
  r = ask("id", 10);
  CHECK(r.code == 409 && rig.dev.rfStarts == 0);
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"rf\":\"battery\"") && has(r.body, "\"rfOn\":false"));

  // ---- the request that does start one
  Rig go(band);
  shimMillis = 0xFFFFFFFFUL - 4000; // the fox's clock wraps while the test runs
  rfStart(go);
  // The device behind the API refuses as well (here: the real policy and
  // the real payload compiler), if a request for something else ever got
  // past the API.
  for (const char *kind : {"text", "led", "", "cwmsg", "tone", "play demo.wav"}) {
    String err;
    CHECK(!go.dev.startTest(kind, 0, "", true, err) && go.dev.rfStarts == 0 && !go.dev.pol.rfTest() &&
          has(std::string(err.c_str()), "id, cwmsg1, cwmsg2, cwmsg3 or payload"));
    RfInputs in = go.dev.inputs();
    CHECK(go.dev.pol.startRfTest(in, 10000, rfTestKindOf(kind)) == RFR_KIND && go.dev.pol.state() == idleState);
  }
  for (const char *text : {"", "play demo.wav\n", "signal\nrandom *.mod\n", "cwmsg1\nfreq 145.500\n", "ring\n", "pwm\n", "bogus\n"}) {
    if (band == BAND_80M && (String(text) == "ring\n" || String(text) == "pwm\n" || String(text).startsWith("play")))
      continue; // skipped on 80 m: nothing left, refused all the same (below)
    String err;
    CHECK(!go.dev.startTest("payload", 0, text, true, err) && go.dev.rfStarts == 0 && !go.dev.pol.rfTest() && err.length() > 0);
  }
  CHECK(rfTestKindOf("id") == RFK_ID && rfTestKindOf("cwmsg1") == RFK_CWMSG1 && rfTestKindOf("cwmsg2") == RFK_CWMSG2 &&
        rfTestKindOf("cwmsg3") == RFK_CWMSG3 && rfTestKindOf(nullptr) == RFK_NONE && rfTestKindOf("payload") == RFK_PAYLOAD);
  // 12 wpm and texts of some length: each of these takes more than ten
  // seconds. And a fox on which the transmission does not end by itself
  // (a fault): what is left is the bound the fox worked out.
  go.dev.cfg.cwWPM = 12;
  go.dev.cfg.idCallsign = "ON0FOX";
  go.dev.cfg.cwMessage1 = "MOE MOE MOE";
  go.dev.cfg.cwMessage2 = "MOI MOI MOI";
  go.dev.cfg.cwMessage3 = "MOS MOS MOS";
  go.dev.slowPct = 100000;
  for (const char *kind : {"id", "cwmsg1", "cwmsg2", "cwmsg3"}) {
    RfBound bound;
    {
      String why;
      CHECK(rfTestBound(rfTestKindOf(kind), go.dev.cfg, nullptr, bound, why) && bound.seconds >= 15 && bound.seconds < 60);
    }
    std::string seq = rfSeq(go);
    std::string body = std::string("kind=") + kind + "&full=1&rf=1&ack=antenna-v1&seq=" + seq;
    unsigned long t0 = shimMillis;
    int starts = go.dev.rfStarts;
    r = go.send("POST", "/api/test", body);
    CHECK(r.code == 200 && go.dev.rfStarts == starts + 1 && go.dev.testWithRf);
    std::string run = rfRun(go);
    r = go.get("/api/state");
    CHECK(has(r.body, "\"rf\":\"rftest\"") && has(r.body, "\"rfOn\":true") && has(r.body, "\"testRf\":true") &&
          has(r.body, "\"testLeft\":" + std::to_string(bound.seconds) + ",") && go.dev.lastRfSeconds == bound.seconds &&
          has(r.body, "\"rfEnd\":\"running\"") && has(r.body, std::string("\"test\":\"") .append(kind).append("\"").c_str()));
    // the same request again (a retry, a double click, a replay): nothing
    r = go.send("POST", "/api/test", body);
    CHECK(r.code == 409 && go.dev.rfStarts == starts + 1);
    // a fresh, complete request while it runs: refused, and no more time
    shimMillis = (shimMillis + 3000) & 0xFFFFFFFFUL;
    go.keep(run);
    r = go.send("POST", "/api/test", std::string("kind=id&full=1&rf=1&ack=antenna-v1&seq=") + rfSeq(go));
    CHECK(r.code == 409 && go.dev.rfStarts == starts + 1);
    r = go.get("/api/state");
    CHECK(has(r.body, "\"testLeft\":" + std::to_string(bound.seconds - 3) + ",") && has(r.body, "\"rfOn\":true"));
    // a test without RF cannot be started on top of it either
    r = go.send("POST", "/api/test", "kind=led&sec=100");
    CHECK(r.code == 409);
    // While it runs the fox serves the page, the status, keep-alive and
    // Stop, and nothing else: no restart, no drive, no saving, no files.
    int restarts = go.dev.restarts;
    std::string cfgBefore = go.dev.files["config.txt"];
    r = go.send("POST", "/api/restart", "");
    CHECK(r.code == 409 && go.dev.restarts == restarts && has(r.body, "RF test is running"));
    {
      String err;
      CHECK(!go.dev.restart(err) && go.dev.restarts == restarts); // the device itself refuses too
    }
    r = go.send("POST", "/api/usbdisk", "");
    CHECK(r.code == 409 && go.dev.storage == "fox");
    r = go.save(std::string(configSerialize(go.dev.cfg, band).c_str()), 300);
    CHECK(r.code == 409 && go.dev.files["config.txt"] == cfgBefore);
    for (const char *path : {"/api/config", "/api/config.txt", "/api/presets", "/api/presets/starter", "/api/files", "/api/files/demo.wav", "/api/nothing"}) {
      r = go.get(path);
      CHECK(r.code == 409);
    }
    r = go.send("POST", "/api/time", "epoch=1777000000");
    CHECK(r.code == 409 && go.dev.clockSets == 0);
    r = go.send("POST", "/api/time", "epoch=1777000000&auto=1");
    CHECK(r.code == 409 && go.dev.clockSets == 0 && go.dev.epoch == -1);
    r = go.get("/api/test/choices");
    CHECK(r.code == 409);
    {
      String err;
      CHECK(!go.dev.setClock(1777000000LL, err) && go.dev.epoch == -1); // the device itself refuses too
    }
    r = go.send("POST", "/api/demo-files", "");
    CHECK(r.code == 409);
    r = go.send("DELETE", "/api/presets/p01", "");
    CHECK(r.code == 409);
    r = go.send("PUT", "/api/files/x.wav", "RIFF");
    CHECK(r.code == 409);
    r = go.get("/");
    CHECK(r.code == 200);
    r = go.get("/api/state");
    CHECK(r.code == 200 && has(r.body, "\"rfOn\":true") && has(r.body, "\"rfOff\":true"));
    // reporting in keeps it alive, but only to its end
    for (int i = 0; i < 6; i++) {
      shimMillis = (shimMillis + 1000) & 0xFFFFFFFFUL;
      go.keep(run);
      r = go.get("/api/state");
      CHECK(has(r.body, "\"rfOn\":true"));
    }
    for (uint32_t i = 0; i < 2 * bound.seconds; i++) {
      shimMillis = (shimMillis + 500) & 0xFFFFFFFFUL;
      go.keep(run);
    }
    r = go.get("/api/state");
    CHECK(has(r.body, idle) && has(r.body, "\"rfOn\":false") && has(r.body, "\"testRf\":false") && has(r.body, "\"test\":\"\"") &&
          has(r.body, "its time was up"));
    CHECK(((shimMillis - t0) & 0xFFFFFFFFUL) == 9000 + bound.seconds * 1000UL);
    CHECK(((go.dev.lastEndMs - go.dev.lastStartMs) & 0xFFFFFFFFUL) == bound.seconds * 1000UL);
  }
  go.dev.slowPct = 100;

  // the page goes silent
  r = go.send("POST", "/api/test", "kind=cwmsg2&full=1&rf=1&ack=antenna-v1&seq=" + rfSeq(go));
  CHECK(r.code == 200);
  std::string run = rfRun(go);
  shimMillis += 4900;
  r = go.get("/api/state"); // reading the status is not reporting in
  CHECK(has(r.body, "\"rfOn\":true"));
  shimMillis += 200;
  r = go.get("/api/state");
  CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "no longer reported in") && has(r.body, "\"test\":\"\""));
  r = go.keep(run); // too late, and told so
  CHECK(r.code == 409 && has(r.body, "this RF test is over"));
  r = go.get("/api/state");
  CHECK(has(r.body, "\"rfOn\":false") && has(r.body, idle));

  // Stop
  r = go.send("POST", "/api/test", "kind=id&full=1&rf=1&ack=antenna-v1&seq=" + rfSeq(go));
  CHECK(r.code == 200);
  shimMillis += 1000;
  r = go.send("POST", "/api/test/stop", "");
  CHECK(r.code == 200);
  r = go.get("/api/state");
  CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "\"rfEnd\":\"stopped\"") && has(r.body, "\"test\":\"\""));

  // the computer goes away
  r = go.send("POST", "/api/test", "kind=id&full=1&rf=1&ack=antenna-v1&seq=" + rfSeq(go));
  CHECK(r.code == 200);
  go.dev.simHost = false;
  shimMillis += 10;
  r = go.get("/api/state");
  CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "the computer went away"));
  go.dev.simHost = true;
  // after it: everything is served again, restart included
  r = go.get("/api/config");
  CHECK(r.code == 200);
  r = go.send("POST", "/api/restart", "");
  CHECK(r.code == 200);
  // the radio chip did not confirm "off": said in the status
  go.dev.rfOffOk = false;
  r = go.get("/api/state");
  CHECK(has(r.body, "\"rfOff\":false"));
  go.dev.rfOffOk = true;
  shimMillis += 100000;
  r = go.get("/api/state");
  CHECK(has(r.body, "\"rfOn\":false") && has(r.body, idle));
  shimMillis = 5000;
}


// What the status says about the RF test asked for last: started or not,
// and what the firmware did. (The figures come from the gate on a fox,
// src/rfgate.cpp, tested in cw_tests.cpp; here: how the API reports them.)
// Reporting in belongs to one test: the one the reporting page started.
// Texts that take half a minute and more to key: what the tests of the
// lease and of STOP need to still be on the air after some seconds.
static void longTexts(SimDevice &dev) {
  dev.cfg.cwWPM = 12;
  dev.cfg.idCallsign = "ON0FOX ON0FOX ON0FOX ON0FOX";
  dev.cfg.cwMessage1 = "MOE MOE MOE MOE MOE MOE MOE";
  dev.cfg.cwMessage2 = "MOI MOI MOI MOI MOI MOI MOI";
  dev.cfg.cwMessage3 = "MOS MOS MOS MOS MOS MOS MOS";
}
static void testKeepOwnership(BandMode band) {
  for (int manual = 0; manual < 2; manual++) {
    Rig rig(band);
    shimMillis = 6000000;
    if (manual)
      rig.dev.rfBench();
    else
      rig.dev.rfField();
    longTexts(rig.dev);
    Reply r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfRun\":0,"));
    // nothing was ever started: nothing to report in for
    int keeps = rig.dev.keepAlives;
    for (const char *b : {"", "run=0", "run=1", "run="}) {
      r = rig.send("POST", "/api/test/keep", b);
      CHECK(r.code == 409 && rig.dev.keepAlives == keeps);
    }
    std::string first = rfSeq(rig);
    r = rig.send("POST", "/api/test", "kind=cwmsg1&full=1&rf=1&ack=antenna-v1&seq=" + first);
    CHECK(r.code == 200);
    // the status names the test with the number it was started with, and is
    // past that number: sampled after the acceptance
    r = rig.get("/api/state");
    CHECK(has(r.body, ("\"rfRun\":" + first + ",").c_str()) && has(r.body, ("\"rfSeq\":" + std::to_string(atoi(first.c_str()) + 1) + ",").c_str()));
    // only that number reports in
    for (const char *b : {"", "run=0", "run=", "run=x", "seq=1"}) {
      r = rig.send("POST", "/api/test/keep", b);
      CHECK(r.code == 409 && rig.dev.keepAlives == keeps);
    }
    r = rig.keep(std::to_string(atoi(first.c_str()) + 1));
    CHECK(r.code == 409 && rig.dev.keepAlives == keeps);
    r = rig.keep(first);
    CHECK(r.code == 200 && rig.dev.keepAlives == keeps + 1);
    // The number is in the status, for every page. It takes the key as well,
    // which the fox told the page that started the test and nobody else.
    CHECK(rig.key.size() == 16 && rig.key.find_first_not_of("0123456789abcdef") == std::string::npos);
    std::string mine = rig.key, near = mine;
    near[15] = near[15] == '0' ? '1' : '0';
    for (const std::string &k : {std::string(), std::string("&key="), "&key=" + mine + "0", "&key=" + mine.substr(0, 15), "&key=" + near, "&key=" + std::string(16, '0'),
                                 "&key=" + first, std::string("&key=synthetic-test-token"), "&Key=" + mine, "&kez=" + mine}) {
      r = rig.send("POST", "/api/test/keep", "run=" + first + k);
      CHECK(r.code == 409 && has(r.body, "was not started from this page") && rig.dev.keepAlives == keeps + 1);
    }
    for (const char *path : {"/api/state", "/api/config", "/api/test/choices", "/api/files", "/"}) {
      r = rig.get(path);
      CHECK(!has(r.body, mine) && !has(r.head, mine));
    }
    // reports under a wrong number do not keep it: over after the same 5 s
    for (int i = 0; i < 4; i++) {
      shimMillis += 1000;
      rig.send("POST", "/api/test/keep", "run=0");
    }
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":true"));
    shimMillis += 1100;
    rig.send("POST", "/api/test/keep", "run=0");
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "no longer reported in") && has(r.body, "\"rfRun\":0,"));
    // a refused request uses a number up; it names no test
    shimMillis += 1000;
    r = rig.send("POST", "/api/test", "kind=cwmsg1&full=1&rf=1&ack=antenna-v1&seq=1");
    CHECK(r.code == 409);
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfRun\":0,") && has(r.body, "\"rfOn\":false"));
    // another test, started by another page: the first page's reports are
    // refused and do not keep it; its own number does
    std::string second = rfSeq(rig), firstKey = rig.key;
    CHECK(second != first);
    r = rig.send("POST", "/api/test", "kind=cwmsg3&full=1&rf=1&ack=antenna-v1&seq=" + second);
    CHECK(r.code == 200 && rig.key != firstKey);
    keeps = rig.dev.keepAlives;
    for (int i = 0; i < 4; i++) {
      shimMillis += 1000;
      // its own number and key, and its own key with the new number
      r = rig.send("POST", "/api/test/keep", "run=" + (i % 2 ? first : second) + "&key=" + firstKey);
      CHECK(r.code == 409 && has(r.body, "nothing is kept alive"));
    }
    CHECK(rig.dev.keepAlives == keeps);
    r = rig.keep(second);
    CHECK(r.code == 200 && rig.dev.keepAlives == keeps + 1);
    shimMillis += 4000;
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":true") && has(r.body, ("\"rfRun\":" + second + ",").c_str()));
    for (int i = 0; i < 2; i++) {
      shimMillis += 1000;
      rig.send("POST", "/api/test/keep", "run=" + first + "&key=" + firstKey);
    }
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "no longer reported in"));
    // reporting in with the right number after the end brings nothing back
    r = rig.keep(second);
    CHECK(r.code == 409 && has(r.body, "is over"));
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "\"testRf\":false"));
    // The five seconds are up and the fox has not looked since: a report that
    // comes now is too late as well, it does not start another five.
    shimMillis += 1000;
    std::string third = rfSeq(rig);
    r = rig.send("POST", "/api/test", "kind=cwmsg1&full=1&rf=1&ack=antenna-v1&seq=" + third);
    CHECK(r.code == 200);
    shimMillis += RF_TEST_KEEPALIVE_MS - 1;
    CHECK(rig.keep(third).code == 200); // one millisecond to go
    shimMillis += RF_TEST_KEEPALIVE_MS;
    keeps = rig.dev.keepAlives;
    r = rig.keep(third);
    CHECK(r.code == 409 && has(r.body, "is over") && rig.dev.keepAlives == keeps);
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "no longer reported in") && has(r.body, "\"keepRefused\":0"));
    shimMillis = 5000;
  }
}

// Audio files in an RF test (2 m): offered and started only with every file
// on the drive and fit to play; "random" decided before the test.
// The 2 m transmitter correction (txOffsetHz) in config.txt, and the two
// new ways to start an RF test: the frequency test and the saved payload.
static uint32_t fnv(const std::string &t) {
  uint32_t h = 2166136261UL;
  for (unsigned char c : t) {
    h ^= c;
    h *= 16777619UL;
  }
  return h;
}
static std::string sumOf(std::string t) {
  while (!t.empty() && isspace((unsigned char)t.back()))
    t.pop_back();
  while (!t.empty() && isspace((unsigned char)t.front()))
    t.erase(t.begin());
  char b[12];
  snprintf(b, sizeof(b), "%08lx", (unsigned long)fnv(t));
  return b;
}

static void testTxOffsetConfig() {
  // ---- defaults, and what a file without the key stands for
  Config c;
  configDefaults(c, BAND_2M, true);
  CHECK(c.txOffsetHz == "-520");
  configDefaults(c, BAND_2M, false);
  CHECK(c.txOffsetHz == "-520");
  configDefaults(c, BAND_80M, true);
  CHECK(c.txOffsetHz == "0");
  long hz = 1;
  // a config.txt from before this key (as saved on a fox today): the default
  const char *old = "txEnable: true\nfmFreq: \"145.450\"\nfmFreqList: \"\"\nfmOffset: \"30000\"\nfreqCycleSec: 0\ncwWPM: 24\n"
                    "idCallsign: \"ON0FOX\"\npayload: |\n  signal\n  cwmsg1\n  wait 5\n";
  configDefaults(c, BAND_2M, false);
  configParse(old, c);
  ConfigIssues is;
  CHECK(c.txOffsetHz == "-520" && configTxOffset(c, hz) && hz == -520 && configValidate(c, BAND_2M, is) && configRfSane(c, is));
  CHECK(c.fmFreq == "145.450" && c.fmOffset == "30000"); // the channel and the crystal setting are what they were
  // ---- the default file carries it on 2 m, and not at all on 80 m
  String def2 = configDefaultText(BAND_2M), def80 = configDefaultText(BAND_80M);
  CHECK(def2.indexOf("\ntxOffsetHz: -520\n") > 0 && def80.indexOf("txOffsetHz") < 0);
  // ---- round trip: explicit 0, plus, minus, the ends
  for (const char *v : {"0", "-520", "520", "+520", "5000", "-5000", "1", "-1"}) {
    Config x;
    configDefaults(x, BAND_2M, false);
    configParse((std::string("txOffsetHz: ") + v + "\n" + old).c_str(), x);
    ConfigIssues i1;
    CHECK(x.txOffsetHz == v && configValidate(x, BAND_2M, i1) && configRfSane(x, i1));
    long want = atol(v), got = 77;
    CHECK(configTxOffset(x, got) && got == want);
    String text = configSerialize(x, BAND_2M);
    Config y;
    configDefaults(y, BAND_2M, false);
    configParse(text.c_str(), y);
    long again = 77;
    CHECK(configTxOffset(y, again) && again == want && y.fmFreq == x.fmFreq && y.payload == x.payload);
    CHECK(configSerialize(y, BAND_2M) == text);
    String js;
    configToJson(x, js);
    CHECK(has(std::string(js.c_str()), std::string("\"txOffsetHz\":\"") + v + "\""));
  }
  // quoted, as the page writes text values; an empty value keeps the default
  {
    Config x;
    configDefaults(x, BAND_2M, false);
    configParse("txOffsetHz: \"-250\"\n", x);
    CHECK(configTxOffset(x, hz) && hz == -250);
    configDefaults(x, BAND_2M, false);
    configParse("txOffsetHz: \n", x);
    CHECK(configTxOffset(x, hz) && hz == -520);
    configParse("txOffsetHz: 0 # none\n", x);
    CHECK(configTxOffset(x, hz) && hz == 0);
  }
  // ---- not a usable number: an error when saving, and no transmitting at start
  for (const char *v : {"5001", "-5001", "52000", "abc", "5.5", "-520Hz", "1e3", "0x10", "--5", "99999999999999999999"}) {
    Config x;
    configDefaults(x, BAND_2M, false);
    configParse(old, x);
    x.txOffsetHz = v;
    ConfigIssues i1, i2;
    long keep = 4242;
    CHECK(!configValidate(x, BAND_2M, i1) && hasIssue(i1, ISSUE_ERROR, "txOffsetHz"));
    CHECK(!configRfSane(x, i2) && hasIssue(i2, ISSUE_ERROR, "txOffsetHz"));
    CHECK(!configTxOffset(x, keep) && keep == 4242);
  }
  // ---- a frequency the correction would push out of the band
  struct {
    const char *freq, *list, *payload, *off;
    bool ok;
  } edge[] = {
      {"144.000", "", "cwmsg1", "-520", false}, {"144.000", "", "cwmsg1", "0", true},  {"144.000", "", "cwmsg1", "520", true},
      {"144.001", "", "cwmsg1", "-520", true},  {"148.000", "", "cwmsg1", "1", false}, {"148.000", "", "cwmsg1", "-520", true},
      {"145.450", "145.450,144.000", "cwmsg1", "-520", false}, {"145.450", "145.450,144.100", "cwmsg1", "-520", true},
      {"145.450", "", "cwmsg1\nfreq 144.000\ncwmsg1", "-1", false}, {"145.450", "", "cwmsg1\nfreq 144.000\ncwmsg1", "0", true},
  };
  for (auto &e : edge) {
    Config x;
    configDefaults(x, BAND_2M, false);
    configParse(old, x);
    x.fmFreq = e.freq;
    x.fmFreqList = e.list;
    x.payload = e.payload;
    x.txOffsetHz = e.off;
    ConfigIssues i1, i2;
    bool v = configValidate(x, BAND_2M, i1), sane = configRfSane(x, i2);
    CHECK(!hasIssue(i1, ISSUE_ERROR, "fmFreq") && !hasIssue(i1, ISSUE_ERROR, "fmFreqList"));
    CHECK(hasIssue(i1, ISSUE_ERROR, "txOffsetHz") == !e.ok && sane == e.ok);
    (void)v;
  }
  // ---- 80 m: not written, not checked, never an obstacle
  for (const char *v : {"-520", "0", "abc", "99999"}) {
    Config x;
    configDefaults(x, BAND_80M, false);
    configParse(def80.c_str(), x);
    String before = configSerialize(x, BAND_80M);
    x.txOffsetHz = v;
    ConfigIssues i1, i2;
    CHECK(configValidate(x, BAND_80M, i1) && configRfSane(x, i2) && !hasIssue(i1, ISSUE_ERROR, "txOffsetHz"));
    CHECK(configSerialize(x, BAND_80M) == before && before.indexOf("txOffsetHz") < 0);
  }
  // a 2 m file on a fox forced to 80 m: its 2 m channel is refused as before, the key changes nothing
  {
    Config x;
    configDefaults(x, BAND_80M, false);
    configParse(def2.c_str(), x);
    ConfigIssues i1;
    CHECK(!configValidate(x, BAND_80M, i1) && hasIssue(i1, ISSUE_ERROR, "fmFreq") && !hasIssue(i1, ISSUE_ERROR, "txOffsetHz"));
  }
}

static void testTxOffsetApi() {
  // ---- the status: channel, correction in use, what the chip is asked for
  {
    Rig rig(BAND_2M);
    Reply r = rig.get("/api/state");
    CHECK(has(r.body, "\"tx\":{\"nominal\":\"145.450000\",\"offsetHz\":-520,\"setpoint\":\"145.449480\",\"applies\":true,\"ok\":true,\"maxHz\":5000}"));
    CHECK(has(r.body, "\"freq\":\"145.450\"")); // the channel is reported as before
    Rig r80(BAND_80M);
    r = r80.get("/api/state");
    CHECK(has(r.body, "\"tx\":{\"nominal\":\"3.580000\",\"offsetHz\":0,\"setpoint\":\"3.580000\",\"applies\":false,\"ok\":true"));
    r = r80.get("/api/config");
    CHECK(has(r.body, "\"txOffsetHz\":\"0\""));
  }
  // ---- saving: validated, stored, read back; in use only after a restart
  Rig rig(BAND_2M);
  rig.dev.rfBench();
  std::string text = rig.dev.files["config.txt"];
  CHECK(has(text, "\ntxOffsetHz: -520\n"));
  auto with = [&](const std::string &v) {
    std::string t = text;
    t.replace(t.find("txOffsetHz: -520"), 16, "txOffsetHz: " + v);
    return t;
  };
  for (const char *v : {"5001", "-5001", "abc", "1.5"}) {
    std::string before = rig.dev.files["config.txt"];
    Reply r = rig.send("POST", "/api/config/validate", with(v), 100);
    CHECK(r.code == 200 && has(r.body, "\"ok\":false") && has(r.body, "\"key\":\"txOffsetHz\""));
    r = rig.save(with(v), 100);
    CHECK(r.code == 422 && has(r.body, "\"saved\":false") && rig.dev.files["config.txt"] == before && !rig.dev.restartNeeded && rig.dev.rfStarts == 0);
  }
  for (const char *v : {"0", "250", "-5000", "5000"}) {
    Reply r = rig.save(with(v), 100);
    CHECK(r.code == 200 && has(r.body, "\"saved\":true") && has(r.body, std::string("\"txOffsetHz\":\"") + v + "\""));
    CHECK(has(rig.dev.files["config.txt"], std::string("\ntxOffsetHz: ") + v + "\n") && rig.dev.restartNeeded);
    r = rig.get("/api/config");
    CHECK(has(r.body, std::string("\"txOffsetHz\":\"") + v + "\""));
    // saving neither retunes nor transmits: the status still shows what the fox started with
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"offsetHz\":-520,\"setpoint\":\"145.449480\"") && has(r.body, "\"rfOn\":false") && has(r.body, "\"test\":\"\"") && rig.dev.rfStarts == 0);
  }
  // a file without the key is given it when it is next saved
  {
    std::string t = text;
    size_t at = t.find("txOffsetHz: -520\n");
    t.erase(at, 17);
    Reply r = rig.save(t, 100);
    CHECK(r.code == 200 && has(rig.dev.files["config.txt"], "\ntxOffsetHz: -520\n"));
  }
  // the band edge is refused when saving
  {
    std::string t = text;
    t.replace(t.find("145.450"), 7, "144.000");
    std::string before = rig.dev.files["config.txt"];
    Reply r = rig.save(t, 100);
    CHECK(r.code == 422 && has(r.body, "\"key\":\"txOffsetHz\"") && has(r.body, "outside the 2 m band") && rig.dev.files["config.txt"] == before);
  }
}

// 2.0.0-rc.16: what was removed is refused by name and starts nothing: an
// RF test with a time from the page, and the frequency test. An RF test is
// asked for with full=1 and is sent to its own end; tests without RF keep
// their "sec".
static void testRetiredRfApi(BandMode band, bool manual) {
  Rig rig(band);
  shimMillis = 9000000;
  if (manual)
    rig.dev.rfBench();
  else
    rig.dev.rfField();
  bool is80 = band == BAND_80M;
  auto post = [&](const std::string &body) { return rig.send("POST", "/api/test", body + "&rf=1&ack=antenna-v1&seq=" + rfSeq(rig)); };
  std::string cfgBefore = rig.dev.files["config.txt"];
  Reply r;
  // ---- every request the pages before 2.0.0-rc.16 could send
  for (const char *kind : {"id", "cwmsg1", "cwmsg2", "cwmsg3", "payload&src=active", "payload&src=sample:classic", "payload&src=stored&sum=00000000"}) {
    for (const char *sec : {"1", "10", "30", "60", "61", "0", "600", ""}) {
      std::string before = rfSeq(rig);
      r = post(std::string("kind=") + kind + "&sec=" + sec);
      CHECK(r.code == 422 && has(r.body, "were removed in firmware 2.0.0-rc.16") && has(r.body, "nothing was started"));
      CHECK(rig.dev.rfStarts == 0 && rig.dev.testKind.empty() && !rig.dev.pol.rfTest() && rfSeq(rig) != before);
    }
    // and with full=1 next to it: still an old request
    r = post(std::string("kind=") + kind + "&full=1&sec=30");
    CHECK(r.code == 422 && has(r.body, "were removed") && rig.dev.rfStarts == 0);
  }
  for (const char *more : {"", "&sec=30", "&sec=60", "&full=1", "&full=1&sec=30"}) {
    r = post(std::string("kind=freqtest") + more);
    CHECK(r.code == 422 && has(r.body, "the frequency test was removed in firmware 2.0.0-rc.16") && rig.dev.rfStarts == 0 && !rig.dev.pol.rfTest());
  }
  // the kind that was the full pass's inside the firmware is no kind
  r = post("kind=payloadfull&src=active&full=1");
  CHECK(r.code == 422 && rig.dev.rfStarts == 0);
  // ---- an RF test says full=1, and nothing else stands for it
  for (const char *kind : {"id", "cwmsg1", "payload&src=active"}) {
    for (const char *full : {"", "&full=", "&full=0", "&full=2", "&full=true", "&full=11", "&Full=1", "&full=1%20"}) {
      r = post(std::string("kind=") + kind + full);
      CHECK(r.code == 422 && rig.dev.rfStarts == 0 && !rig.dev.pol.rfTest());
    }
  }
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "\"test\":\"\"") && has(r.body, "\"rfEnd\":\"\""));
  // nothing in the status speaks of a time from the page any more
  CHECK(!has(r.body, "\"rfMax\"") && !has(r.body, "\"rfFullMax\"") && !has(r.body, "\"testS\""));
  // ---- the device itself takes no time for an RF test, and has no such kinds
  {
    String err;
    for (uint32_t sec : {1u, 30u, 60u, 600u, 4294967295u}) {
      CHECK(!rig.dev.startTest("id", sec, "", true, err) && has(err.c_str(), "no time from the page"));
      CHECK(!rig.dev.startTest("payload", sec, "id\n", true, err));
    }
    CHECK(!rig.dev.startTest("freqtest", 0, "", true, err) && !rig.dev.startTest("freqtest", 31, "", true, err));
    CHECK(!rig.dev.startTest("payloadfull", 0, "id\n", true, err) && !rig.dev.startTest("text", 0, "id\n", true, err));
    CHECK(rig.dev.rfStarts == 0 && !rig.dev.pol.rfTest());
  }
  // ---- without RF: as before, with its seconds, and never a frequency test
  r = rig.send("POST", "/api/test", "kind=freqtest&sec=30");
  CHECK(r.code == 422 && rig.dev.testKind.empty());
  r = rig.send("POST", "/api/test", "kind=id&sec=181");
  CHECK(r.code == 422 && rig.dev.testKind.empty());
  r = rig.send("POST", "/api/test", "kind=id&sec=20");
  CHECK(r.code == 200 && rig.dev.testKind == "id" && !rig.dev.testWithRf && rig.dev.testLeftMs == 20000 && rig.dev.rfStarts == 0);
  rig.send("POST", "/api/test/stop", "");
  r = rig.send("POST", "/api/test", "kind=led");
  CHECK(r.code == 200 && rig.dev.testLeftMs == 30000 && rig.dev.rfStarts == 0);
  rig.send("POST", "/api/test/stop", "");
  // ---- the callsign, to its end: the fox's own bound, nothing from the page
  {
    RfBound want;
    String why;
    CHECK(rfTestBound(RFK_ID, rig.dev.cfg, nullptr, want, why) && want.passMs > 1000 && want.seconds >= 3);
    r = post("kind=id&full=1");
    CHECK(r.code == 200 && rig.dev.rfStarts == 1 && rig.dev.testKind == "id" && rig.dev.lastRfSeconds == want.seconds);
    std::string run = std::to_string(atol(rfSeq(rig).c_str()) - 1);
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"test\":\"id\"") && has(r.body, "\"rfOn\":true") && has(r.body, "\"rfRun\":" + run));
    CHECK(has(r.body, "\"rfPass\":" + std::to_string((want.passMs + 999) / 1000)));
    // on until the callsign is through; then over, as "finished", by itself
    shimMillis += want.passMs - 100;
    rig.keep(run);
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":true"));
    shimMillis += 100;
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "\"test\":\"\"") && has(r.body, "\"rfEnd\":\"finished\""));
    // a fox on which it does not end (a fault): its bound ends it, and says so
    shimMillis += 10000;
    rig.dev.slowPct = 100000;
    r = post("kind=id&full=1");
    CHECK(r.code == 200 && rig.dev.rfStarts == 2);
    run = std::to_string(atol(rfSeq(rig).c_str()) - 1);
    for (uint32_t i = 0; i + 1 < want.seconds; i++) {
      shimMillis += 1000;
      rig.keep(run);
    }
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":true"));
    shimMillis += 1000;
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "its time was up (a fault"));
    rig.dev.slowPct = 100;
  }
  // ---- one pass of a payload of more than ten minutes: accepted, and through
  {
    shimMillis += 10000;
    Reply s = rig.send("POST", "/api/presets", is80 ? "title: Long\ncwmsg1\nwait 700\nid\n" : "title: Long\nsignal\ncwmsg1\nwait 700\nid\n");
    CHECK(s.code == 200);
    int starts = rig.dev.rfStarts;
    r = post("kind=payload&src=saved:p01&full=1");
    CHECK(r.code == 200 && rig.dev.rfStarts == starts + 1 && rig.dev.lastFullPassMs > 700000 && rig.dev.lastRfSeconds > 1050);
    std::string run = std::to_string(atol(rfSeq(rig).c_str()) - 1);
    for (int i = 0; i < 699; i++) {
      shimMillis += 1000;
      CHECK(rig.keep(run).code == 200);
    }
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":true") && has(r.body, "\"test\":\"payload\""));
    while (rig.dev.pol.rfTest() && shimMillis < 9000000 + 4000000) {
      shimMillis += 1000;
      rig.keep(run);
    }
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfEnd\":\"finished\"") && rig.dev.lastEndMs - rig.dev.lastStartMs >= 700000);
  }
  CHECK(rig.dev.files["config.txt"] == cfgBefore && !rig.dev.restartNeeded);
  // ---- firmware without RF tests: nothing of the new request either
  {
    Rig none(band);
    r = none.send("POST", "/api/test", "kind=id&full=1&rf=1&ack=antenna-v1&seq=0");
    CHECK(r.code == 403 && none.dev.rfStarts == 0);
  }
  shimMillis = 5000;
}

// "Transmit this payload" in the editor: the payload saved in config.txt,
// and only when it is the text the page shows.
static void testStoredPayloadApi(BandMode band) {
  Rig rig(band);
  shimMillis = 9500000;
  rig.dev.rfBench();
  if (band == BAND_2M) {
    rig.dev.files["nokia.rtttl"] = "n:d=4,o=5,b=120:c,e,g";
  }
  auto ask = [&](const std::string &sum, int sec = 0) {
    return rig.send("POST", "/api/test", "kind=payload&src=stored&" + (sec ? "sec=" + std::to_string(sec) : std::string("full=1")) + "&rf=1&ack=antenna-v1&seq=" + rfSeq(rig) + (sum.empty() ? "" : "&sum=" + sum));
  };
  std::string running = rig.dev.cfg.payload.c_str();
  // the saved payload, named by the page: started, and exactly that text
  Reply r = ask(sumOf(running));
  CHECK(r.code == 200 && rig.dev.rfStarts == 1 && rig.dev.testKind == "payload" && rig.dev.lastRfSeconds * 1000UL >= rig.dev.lastFullPassMs + rig.dev.lastFullPassMs / 2);
  rig.send("POST", "/api/test/stop", "");
  shimMillis += 10000;
  // save another payload: that one is what "stored" means now, before any restart
  std::string text = rig.dev.files["config.txt"];
  std::string next = text.substr(0, text.find("payload: |")) + "payload: |\n  signal\n  cwmsg2\n  wait 2\n  id\n";
  r = rig.save(next, 100);
  CHECK(r.code == 200 && has(r.body, "\"saved\":true"));
  std::string saved = "signal\ncwmsg2\nwait 2\nid\n";
  // the page still showing the old text: refused, nothing sent
  r = ask(sumOf(running));
  CHECK(r.code == 409 && has(r.body, "save it first") && rig.dev.rfStarts == 1);
  // no sum, a wrong one
  r = ask("");
  CHECK(r.code == 409 && rig.dev.rfStarts == 1);
  r = ask("00000000");
  CHECK(r.code == 409 && rig.dev.rfStarts == 1);
  r = ask(sumOf(saved));
  CHECK(r.code == 200 && rig.dev.rfStarts == 2 && has(std::string(rig.dev.rfSent.c_str()), "cwmsg2"));
  CHECK(!has(std::string(rig.dev.rfSent.c_str()), "cwmsg1") || has(saved, "cwmsg1"));
  rig.send("POST", "/api/test/stop", "");
  shimMillis += 10000;
  // with a time from the page: the request of an older page, refused
  r = ask(sumOf(saved), 61);
  CHECK(r.code == 422 && rig.dev.rfStarts == 2);
  r = ask(sumOf(saved), 30);
  CHECK(r.code == 422 && has(r.body, "were removed") && rig.dev.rfStarts == 2);
  // a saved payload an RF test cannot send: refused with the reason
  std::string bad = text.substr(0, text.find("payload: |")) + (band == BAND_2M ? "payload: |\n  signal\n  play gone.wav\n  id\n" : "payload: |\n  cwmsg1\n  freq 3.560\n");
  rig.dev.files["config.txt"] = bad; // (as if saved before the file went away)
  std::string badPay = band == BAND_2M ? "signal\nplay gone.wav\nid\n" : "cwmsg1\nfreq 3.560\n";
  r = ask(sumOf(badPay));
  CHECK(r.code == 422 && rig.dev.rfStarts == 2 && (has(r.body, "not on the fox's drive") || has(r.body, "does not change the frequency") || has(r.body, "errors")));
  if (band == BAND_2M) {
    // ... and one whose file is there: sent, with that file
    std::string tune = text.substr(0, text.find("payload: |")) + "payload: |\n  signal\n  play nokia.rtttl\n  id\n";
    r = rig.save(tune, 100);
    CHECK(r.code == 200);
    r = ask(sumOf("signal\nplay nokia.rtttl\nid\n"));
    CHECK(r.code == 200 && rig.dev.rfStarts == 3 && rig.dev.rfPlays.size() == 1 && rig.dev.rfPlays[0] == "/nokia.rtttl");
    rig.send("POST", "/api/test/stop", "");
    shimMillis += 10000;
  }
  // the computer holds the drive: the saved payload cannot be read: none
  rig.dev.storage = "computer";
  int starts = rig.dev.rfStarts;
  r = ask(sumOf(saved));
  CHECK(r.code == 409 && rig.dev.rfStarts == starts);
  rig.dev.storage = "fox";
  shimMillis = 5000;
}

// ---- 2.0.0-rc.15: the field payload chosen in Setup, and one full pass as an RF test
static std::string cfgWithout(const std::string &text) {
  // config.txt without its payload block and the note where it came from
  std::string t = text.substr(0, text.find("payload: |"));
  size_t at = t.find("payloadFrom:");
  if (at != std::string::npos)
    t.erase(at, t.find('\n', at) - at + 1);
  at = t.find("# Where the payload below was copied from");
  if (at != std::string::npos)
    t.erase(at, t.find('\n', at) - at + 1);
  return t;
}
static std::string payloadOfFile(const std::string &text, BandMode band) {
  // what src/main.cpp does with config.txt at start-up
  Config c;
  configDefaults(c, band, false);
  configParse(text.c_str(), c);
  return c.payload.c_str();
}
static std::string trimmed(std::string t) {
  while (!t.empty() && isspace((unsigned char)t.back()))
    t.pop_back();
  return t;
}

static void testFieldPayloadApi(BandMode band) {
  bool is80 = band == BAND_80M;
  Rig rig(band);
  shimMillis = 9700000;
  rig.dev.rfBench();
  Reply r = rig.send("POST", "/api/presets", "title: Hunt A\nrepeat 2\ncwmsg2\nwait 1\nend\nid\n");
  CHECK(r.code == 200);
  r = rig.send("POST", "/api/presets", is80 ? "title: Other band\ncwmsg1\nfreq 3.560\nid\n" : "title: Other band\nsignal\ncwmsg1\nfreq 145.500\nring\nid\n");
  CHECK(r.code == 200);
  std::string cfg0 = rig.dev.files["config.txt"], run0 = rig.dev.cfg.payload.c_str();
  auto apply = [&](const std::string &src, const std::string &base) {
    return rig.send("POST", "/api/config/payload", "src=" + src + (base.empty() ? "" : "&base=" + base));
  };
  // the status names the payload the fox is running; the settings name the saved one
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"payloadSum\":\"" + sumOf(run0) + "\""));
  r = rig.get("/api/config");
  CHECK(has(r.body, "\"payloadFrom\":\"\""));
  // ---- choosing a saved payload: an exact copy goes into config.txt
  r = apply("saved:p01", sumOf(run0));
  CHECK(r.code == 200 && has(r.body, "\"saved\":true"));
  std::string cfg1 = rig.dev.files["config.txt"];
  CHECK(payloadOfFile(cfg1, band) == "repeat 2\ncwmsg2\nwait 1\nend\nid\n");
  CHECK(cfgWithout(cfg1) == cfgWithout(cfg0)); // nothing else in the file changed
  CHECK(has(cfg1, "\npayloadFrom: \"" + sumOf("repeat 2\ncwmsg2\nwait 1\nend\nid") + " Hunt A\"\n"));
  r = rig.get("/api/config");
  CHECK(has(r.body, "\"payloadFrom\":\"" + sumOf("repeat 2\ncwmsg2\nwait 1\nend\nid") + " Hunt A\""));
  // saved is not running: the fox still runs what it started with, and says so
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"payloadSum\":\"" + sumOf(run0) + "\"") && has(r.body, "\"restartNeeded\":true") && has(r.body, "\"rfOn\":false") && has(r.body, "\"test\":\"\""));
  CHECK(rig.dev.rfStarts == 0 && std::string(rig.dev.cfg.payload.c_str()) == run0);
  // ---- the copy is the fox's own: the saved payload can go or change
  r = rig.send("DELETE", "/api/presets/p01", "");
  CHECK(r.code == 200 && rig.dev.files["config.txt"] == cfg1);
  // ---- what is not there, or not the page's state, is refused; the file stays
  std::string base1 = sumOf("repeat 2\ncwmsg2\nwait 1\nend\nid");
  r = apply("saved:p01", base1);
  CHECK(r.code == 404 && rig.dev.files["config.txt"] == cfg1);
  // a new saved payload under the old title (and number): the fox's copy is not touched
  r = rig.send("POST", "/api/presets", "title: Hunt A\ncwmsg3\nwait 9\n");
  CHECK(r.code == 200 && rig.dev.files["config.txt"] == cfg1 && payloadOfFile(rig.dev.files["config.txt"], band) == "repeat 2\ncwmsg2\nwait 1\nend\nid\n");
  r = apply("saved:p77", base1);
  CHECK(r.code == 404);
  r = apply("sample:nonesuch", base1);
  CHECK(r.code == 404);
  r = apply("active", base1);
  CHECK(r.code == 422);
  r = apply("", base1);
  CHECK(r.code == 422);
  r = apply("saved:p02", sumOf(run0)); // a page that still shows the payload of before
  CHECK(r.code == 409 && has(r.body, "another") && rig.dev.files["config.txt"] == cfg1);
  r = apply("saved:p02", "");
  CHECK(r.code == 409 && rig.dev.files["config.txt"] == cfg1);
  // ---- the fox's own script syntax, not the RF test's: freq, ring are fine here
  r = apply("saved:p02", base1);
  CHECK(r.code == 200 && has(payloadOfFile(rig.dev.files["config.txt"], band), is80 ? "freq 3.560" : "ring"));
  std::string base2 = sumOf(trimmed(payloadOfFile(rig.dev.files["config.txt"], band)));
  // ---- a sample of this band
  r = apply("sample:starter", base2);
  CHECK(r.code == 200 && has(rig.dev.files["config.txt"], " Starter: message and callsign\"\n"));
  CHECK(payloadOfFile(rig.dev.files["config.txt"], band) == std::string(configStarterPayload(band)));
  std::string base3 = sumOf(trimmed(configStarterPayload(band)));
  std::string cfg3 = rig.dev.files["config.txt"];
  if (!is80) {
    // audio the drive does not have: refused, with the file named
    r = apply("sample:audio-demo", base3);
    CHECK(r.code == 422 && has(r.body, "demo.rtttl") && has(r.body, "not on the fox") && rig.dev.files["config.txt"] == cfg3);
    rig.dev.files["demo.rtttl"] = "d:d=4,o=5,b=120:c,e,g";
    rig.dev.files["demo.wav"] = std::string(40000, 'w');
    rig.dev.files["demo.mod"] = std::string(30000, 'm');
    r = apply("sample:audio-demo", base3);
    CHECK(r.code == 200 && has(payloadOfFile(rig.dev.files["config.txt"], band), "play demo.mod"));
    base3 = sumOf(trimmed(payloadOfFile(rig.dev.files["config.txt"], band)));
    cfg3 = rig.dev.files["config.txt"];
  } else {
    r = apply("sample:audio-demo", base3);
    CHECK(r.code == 404);
  }
  // ---- the drive with the computer, a test running: nothing is written
  rig.dev.storage = "computer";
  r = apply("sample:starter", base3);
  CHECK(r.code == 409);
  rig.dev.storage = "fox";
  r = rig.send("POST", "/api/test", "kind=id&full=1&rf=1&ack=antenna-v1&seq=" + rfSeq(rig));
  CHECK(r.code == 200);
  r = apply("sample:starter", base3);
  CHECK(r.code == 409 && rig.dev.files["config.txt"] == cfg3);
  rig.send("POST", "/api/test/stop", "");
  CHECK(rig.dev.rfStarts == 1); // the callsign test above, and nothing else, ever
  // ---- an ordinary save with other payload text: no longer the named one
  std::string edited = cfg3.substr(0, cfg3.find("payload: |")) + "payload: |\n  cwmsg1\n  wait 7\n";
  r = rig.save(edited, 100);
  CHECK(r.code == 200 && !has(rig.dev.files["config.txt"], "payloadFrom"));
  r = rig.get("/api/config");
  CHECK(has(r.body, "\"payloadFrom\":\"\""));
  // ... and one that leaves the payload alone keeps the name
  r = apply("sample:starter", sumOf("cwmsg1\nwait 7"));
  CHECK(r.code == 200);
  std::string named = rig.dev.files["config.txt"];
  std::string other = named;
  other.replace(other.find("cwWPM: 24"), 9, "cwWPM: 20");
  r = rig.save(other, 100);
  CHECK(r.code == 200 && has(rig.dev.files["config.txt"], " Starter: message and callsign\"\n") && has(rig.dev.files["config.txt"], "cwWPM: 20"));
  // a hand-made payloadFrom that does not match its payload is not believed
  std::string forged = named;
  forged.replace(forged.find("payloadFrom: \""), 14 + 8, "payloadFrom: \"00000000");
  r = rig.save(forged, 100);
  CHECK(r.code == 200 && !has(rig.dev.files["config.txt"], "payloadFrom"));
  // ---- the start-up after it: the chosen payload is what the fox loads and runs
  r = apply("sample:starter", sumOf(trimmed(payloadOfFile(rig.dev.files["config.txt"], band))));
  CHECK(r.code == 200);
  {
    Config boot;
    configDefaults(boot, band, false);
    configParse(rig.dev.files["config.txt"].c_str(), boot);
    ConfigIssues is;
    CHECK(configRfSane(boot, is) && boot.payload == configStarterPayload(band));
    // a file from before this key reads as before, and is "custom"
    Config legacy;
    configDefaults(legacy, band, false);
    configParse("payload: |\n  cwmsg1\n  wait 3\n", legacy);
    CHECK(legacy.payloadFrom == "" && legacy.payload == "cwmsg1\nwait 3\n");
    CHECK(configSerialize(legacy, band).indexOf("payloadFrom") < 0);
  }
  shimMillis = 5000;
}

// A save writes every setting, also those its page never touched. So it names
// the settings it was made from, and is refused when others are stored by now.
static void testSaveRevision(BandMode band) {
  Rig rig(band);
  auto with = [](std::string t, const char *from, const char *to) {
    size_t at = t.find(from);
    CHECK(at != std::string::npos);
    return at == std::string::npos ? t : t.replace(at, strlen(from), to);
  };
  std::string &stored = rig.dev.files["config.txt"];
  auto save = [&](const std::string &rev, const std::string &text) { return rig.send("POST", "/api/config?rev=" + rev, text, 100); };
  // two pages show a fox that transmits by itself
  stored = with(stored, "txEnable: false", "txEnable: true");
  const std::string shown = stored;
  Reply r = rig.get("/api/config");
  const std::string both = rig.rev;
  CHECK(r.code == 200 && both.size() == 8);
  CHECK(rig.get("/api/config").code == 200 && rig.rev == both); // the same settings, the same revision
  // one of them switches it off
  r = save(both, with(shown, "txEnable: true", "txEnable: false"));
  CHECK(r.code == 200 && has(r.body, "\"saved\":true") && has(stored, "txEnable: false"));
  const std::string off = rig.rev; // (from the answer to its save)
  CHECK(off.size() == 8 && off != both);
  // the other changes a message in its old form: refused, nothing written, and
  // the answer does not hand it the revision that would make it pass
  const std::string after = stored, bak = rig.dev.files["config.bak"], stale = with(shown, "cwMessage1: \"MOE\"", "cwMessage1: \"MOI\"");
  rig.rev = "none seen";
  r = save(both, stale);
  CHECK(r.code == 409 && has(r.body, "changed after this page read them") && has(r.body, "Discard changes"));
  CHECK(stored == after && rig.dev.files["config.bak"] == bak && rig.rev == "none seen" && !has(r.body, off));
  // it may check the same text as often as it likes
  CHECK(rig.send("POST", "/api/config/validate", stale, 100).code == 200 && rig.rev == "none seen");
  // no revision, an empty one, a wrong one, the word for "no file": refused
  for (const std::string &q : {std::string(), std::string("?rev="), std::string("?rev=00000000"), std::string("?rev=none"), "?rev=" + off + "0", "?Rev=" + off, "?x=" + off}) {
    r = rig.send("POST", "/api/config" + q, stale, 100);
    CHECK(r.code == 409 && stored == after);
  }
  // it reads the settings again, makes its change in them, and saves: both hold
  CHECK(rig.get("/api/config").code == 200 && rig.rev == off);
  r = save(rig.rev, with(stored, "cwMessage1: \"MOE\"", "cwMessage1: \"MOI\""));
  CHECK(r.code == 200 && has(stored, "txEnable: false") && has(stored, "cwMessage1: \"MOI\""));
  // a second save without reading in between: the first one's answer names
  // what is stored now
  r = save(rig.rev, with(stored, "cwWPM: 24", "cwWPM: 18"));
  CHECK(r.code == 200 && has(stored, "cwWPM: 18"));
  // the revision is the text's own: a restart of the fox does not change it
  std::string rev = rig.rev;
  CHECK(rig.send("POST", "/api/restart", "").code == 200);
  CHECK(rig.get("/api/config").code == 200 && rig.rev == rev);
  // "txenable" on the serial port, or an edit on the drive, makes another one
  stored = with(stored, "cwWPM: 18", "cwWPM: 12");
  CHECK(save(rev, stale).code == 409 && has(stored, "cwWPM: 12"));
  // choosing a payload in Setup is a save of its own: a form from before it is
  // stale, and its answer names the new revision
  CHECK(rig.send("POST", "/api/presets", "title: Hunt A\ncwmsg2\nwait 9\n").code == 200);
  CHECK(rig.get("/api/config").code == 200);
  rev = rig.rev;
  r = rig.send("POST", "/api/config/payload", "src=saved:p01&base=" + sumOf(trimmed(payloadOfFile(stored, band))));
  CHECK(r.code == 200 && has(r.body, "\"saved\":true") && has(stored, "Hunt A") && rig.rev != rev);
  CHECK(save(rev, stale).code == 409 && has(stored, "Hunt A"));
  CHECK(save(rig.rev, with(stored, "cwWPM: 12", "cwWPM: 15")).code == 200 && has(stored, "Hunt A") && has(stored, "cwWPM: 15"));
  // refused for its content: nothing is stored, and the answer names nothing
  rev = rig.rev;
  rig.rev = "none seen";
  r = save(rev, with(stored, band == BAND_80M ? "3.580" : "145.450", "433.500"));
  CHECK(r.code == 422 && has(r.body, "\"saved\":false") && rig.rev == "none seen");
  // no config.txt on the drive: "none", and that is what a first save names
  rig.dev.files.erase("config.txt");
  CHECK(rig.get("/api/config").code == 200 && rig.rev == "none");
  CHECK(save(rev, stale).code == 409 && !rig.dev.files.count("config.txt"));
  CHECK(save("none", stale).code == 200 && rig.dev.files.count("config.txt"));
}

// One pass of a payload as an RF test: as long as the payload takes, under
// the bound the fox works out itself; ten minutes are no limit any more.
static void testFullPassApi(BandMode band) {
  bool is80 = band == BAND_80M;
  Rig rig(band);
  shimMillis = 9800000;
  rig.dev.rfBench();
  // 12 wpm for round numbers is not needed: the bound is asked of the fox
  Reply r = rig.send("POST", "/api/presets", "title: Long\nsignal\ncwmsg1\nwait 40\nid\nwait 35\ncwmsg1\n");
  CHECK(r.code == 200);
  r = rig.send("POST", "/api/presets", "title: Endless enough\nrepeat 30\nwait 30\nend\nid\n");
  CHECK(r.code == 200);
  r = rig.send("POST", "/api/presets", "title: Short\nsignal\ncwmsg1\nwait 2\nid\n");
  CHECK(r.code == 200);
  auto full = [&](const std::string &src, const std::string &more = "") {
    return rig.send("POST", "/api/test", "kind=payload&src=" + src + "&full=1&rf=1&ack=antenna-v1&seq=" + rfSeq(rig) + more);
  };
  r = rig.get("/api/state");
  CHECK(!has(r.body, "\"rfMax\"") && !has(r.body, "\"rfFullMax\""));
  // ---- a pass of more than a minute: started without a time from the page
  r = full("saved:p01");
  CHECK(r.code == 200 && rig.dev.rfStarts == 1 && rig.dev.testKind == "payload");
  uint32_t limit = rig.dev.lastRfSeconds, pass = rig.dev.lastFullPassMs;
  CHECK(pass > 75000 && pass < 120000 && limit * 1000UL >= pass + pass / 2);
  std::string run = std::to_string(atol(rfSeq(rig).c_str()) - 1);
  // well past the 60 s of a timed test: still running, kept alive by its number
  for (int i = 0; i < 70; i++) {
    shimMillis += 1000;
    r = rig.keep(run);
    CHECK(r.code == 200);
  }
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"test\":\"payload\"") && has(r.body, "\"rfOn\":true"));
  // it ends when the payload is through: "finished", not "time was up", and once
  unsigned long left = pass - 70000 + 50;
  while (left > 0) {
    unsigned long step = left > 1000 ? 1000 : left;
    shimMillis += step;
    left -= step;
    rig.keep(run);
  }
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"test\":\"\"") && has(r.body, "\"rfOn\":false") && has(r.body, "\"rfEnd\":\"finished\"") && rig.dev.rfStarts == 1);
  shimMillis += 120000;
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"rfOn\":false") && rig.dev.rfStarts == 1); // no second pass by itself
  // ---- the page's lease, STOP: as for every RF test
  r = full("saved:p01");
  CHECK(r.code == 200 && rig.dev.rfStarts == 2);
  shimMillis += RF_TEST_KEEPALIVE_MS + 10;
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "no longer reported in"));
  shimMillis += 10000;
  r = full("saved:p01");
  CHECK(r.code == 200 && rig.dev.rfStarts == 3);
  shimMillis += 3000;
  rig.send("POST", "/api/test/stop", "");
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "stopped"));
  shimMillis += 10000;
  // ---- fifteen minutes in one pass (2.0.0-rc.15 refused more than ten): started
  r = full("saved:p02");
  CHECK(r.code == 200 && rig.dev.rfStarts == 4 && rig.dev.lastFullPassMs > 900000 && rig.dev.lastRfSeconds > 1350);
  rig.send("POST", "/api/test/stop", "");
  shimMillis += 10000;
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "\"test\":\"\""));
  // ---- every rule of an RF test still applies
  r = rig.send("POST", "/api/test", "kind=payload&src=saved:p03&full=1&rf=1&seq=" + rfSeq(rig));
  CHECK(r.code == 422 && rig.dev.rfStarts == 4);
  r = rig.send("POST", "/api/test", "kind=payload&src=saved:p03&full=1&rf=1&ack=antenna-v1&seq=4242");
  CHECK(r.code == 409 && rig.dev.rfStarts == 4);
  r = rig.send("POST", "/api/test", "kind=payload&src=saved:p03&full=2&rf=1&ack=antenna-v1&seq=" + rfSeq(rig));
  CHECK(r.code == 422 && rig.dev.rfStarts == 4);
  r = rig.send("POST", "/api/test", "kind=payload&src=saved:p03&full=1&sec=30&rf=1&ack=antenna-v1&seq=" + rfSeq(rig));
  CHECK(r.code == 422 && rig.dev.rfStarts == 4);
  // the callsign and the CW messages are asked for the same way; nothing else is an RF test
  for (const char *kind : {"id", "cwmsg1", "cwmsg2", "cwmsg3", "freqtest", "led", "text"}) {
    int before = rig.dev.rfStarts;
    r = rig.send("POST", "/api/test", std::string("kind=") + kind + "&full=1&rf=1&ack=antenna-v1&seq=" + rfSeq(rig));
    bool cw = kind[0] == 'i' || kind[0] == 'c';
    CHECK(r.code == (cw ? 200 : 422) && rig.dev.rfStarts == before + (cw ? 1 : 0));
    rig.send("POST", "/api/test/stop", "");
    shimMillis += 10000;
  }
  // a time from the page: no such test any more
  r = rig.send("POST", "/api/test", "kind=payload&src=saved:p01&sec=61&rf=1&ack=antenna-v1&seq=" + rfSeq(rig));
  CHECK(r.code == 422 && has(r.body, "were removed"));
  int starts = rig.dev.rfStarts;
  // the saved payload of the editor, in full
  {
    std::string stored = trimmed(payloadOfFile(rig.dev.files["config.txt"], band));
    r = rig.send("POST", "/api/test", "kind=payload&src=stored&sum=" + sumOf(stored) + "&full=1&rf=1&ack=antenna-v1&seq=" + rfSeq(rig));
    CHECK(r.code == 200 && rig.dev.testKind == "payload");
    rig.send("POST", "/api/test/stop", "");
    shimMillis += 10000;
  }
  if (!is80) {
    // audio: the file's own length counts (here: what the simulated drive says)
    rig.dev.files["long.wav"] = std::string(50000, 'w');
    rig.dev.playMs["long.wav"] = 70000;
    rig.dev.files["huge.wav"] = std::string(50000, 'w');
    rig.dev.playMs["huge.wav"] = 700000;
    r = rig.send("POST", "/api/presets", "title: A long file\nsignal\nplay long.wav\nid\n");
    CHECK(r.code == 200);
    r = rig.send("POST", "/api/presets", "title: Too long a file\nsignal\nplay huge.wav\nid\n");
    CHECK(r.code == 200);
    r = full("saved:p04");
    CHECK(r.code == 200 && rig.dev.lastFullPassMs > 70000 && rig.dev.lastRfSeconds > 70);
    rig.send("POST", "/api/test/stop", "");
    shimMillis += 10000;
    starts = rig.dev.rfStarts;
    r = full("saved:p05");
    CHECK(r.code == 200 && rig.dev.rfStarts == starts + 1 && rig.dev.lastFullPassMs > 700000);
    rig.send("POST", "/api/test/stop", "");
    shimMillis += 10000;
    // a file whose length the fox's clock cannot time: refused, with the reason
    rig.dev.playMs["huge.wav"] = 0xFFFFFFFFUL;
    r = full("saved:p05");
    CHECK((r.code == 409 || r.code == 422) && has(r.body, "longer than the fox can time") && rig.dev.rfStarts == starts + 1);
  }
  shimMillis = 5000;
}

// ---- how long an audio file plays (src/audiodur.h): what a full pass is timed with
static void testAudioDurations(const std::string &dataDir) {
  // WAV: samples at the file's rate, plus the sink's last buffers
  CHECK(wavDurationMs(8000, 16000) == 1000 + 250 && wavDurationMs(22050, 44100) == 1000 + 250 && wavDurationMs(4000, 1200000) == 150000 + 250);
  CHECK(wavDurationMs(48000, 2) == 1 + 250 && wavDurationMs(0, 1000) == 0 && wavDurationMs(4000, 0xFFFFFFFFu) > 500000);
  CHECK(modDurationMs(22050 * 90, 22050) == 90000 + 250 && modDurationMs(0, 22050) == 0 && modDurationMs(-5, 22050) == 0);
  CHECK(modDurationMs(2147483647L, 22050) > 97000000ULL); // no overflow
  // RTTTL: the sum of the notes, as the player's own reader gives them
  uint64_t ms = 0;
  CHECK(rtttlDurationMs("d:d=4,o=5,b=120:c,e,g", ms) && ms == 1500);
  CHECK(rtttlDurationMs("d:d=4,o=5,b=120:8c,8p,2e.,16g#6,c.5", ms) && ms == 250 + 250 + 1500 + 125 + 750);
  CHECK(rtttlDurationMs("  D:D=8,O=6,B=60:C,P\n", ms) && ms == 1000);           // case, spaces
  CHECK(rtttlDurationMs("d::c,c", ms) && ms == 2 * (60000L * 4 / 63 / 4));       // defaults: d=4, b=63
  CHECK(rtttlDurationMs("d:b=0,d=0:c", ms) && ms == 60000L * 4 / 63 / 4);
  CHECK(rtttlDurationMs("d:d=4,b=120:", ms) && ms == 0);
  CHECK(!rtttlDurationMs("no tune", ms) && !rtttlDurationMs("", ms) && !rtttlDurationMs("a:b", ms));
  // numbers that used to overflow: capped, the time stays finite
  CHECK(rtttlDurationMs("d:d=4,b=120:99999999999999999999c,c", ms) && ms <= 500 + 1);
  CHECK(rtttlDurationMs("d:d=1,b=99999999999:c", ms) && ms < 100);
  {
    // the longest a 4096-byte tune can be: whole notes, dotted, at b=1
    std::string t = "d:d=1,b=1:";
    while (t.size() + 3 <= 4096)
      t += "c.,";
    CHECK(rtttlDurationMs(t.c_str(), ms) && ms == (uint64_t)((4096 - 10) / 3) * 360000ULL);
  }
  // the reader walks a tune exactly as the player did before it was shared:
  // every note of every tune the project ships, against the old arithmetic
  // (2.0.0-rc.18: doom-map.rtttl holds two tunes, one a line; each is read
  // as a tune of its own, and the file lasts as long as the two together.
  // Until rc.17 the second line's name and settings were read as notes.)
  std::vector<std::string> texts;
  for (const char *name : {"nokia.rtttl", "mario.rtttl", "pacman.rtttl", "doom.rtttl"})
    texts.push_back(slurp(dataDir + "/" + name));
  {
    std::string both = slurp(dataDir + "/doom-map.rtttl");
    size_t nl = both.find('\n');
    CHECK(nl != std::string::npos && nl + 10 < both.size());
    texts.push_back(both.substr(0, nl));
    texts.push_back(both.substr(nl + 1));
    uint64_t a = 0, b = 0, all = 0;
    CHECK(rtttlDurationMs(texts[4].c_str(), a) && rtttlDurationMs(texts[5].c_str(), b) && rtttlDurationMs(both.c_str(), all) && all == a + b && a > 2000 && b > 2000);
    String whole = both.c_str(), one;
    int at = 0, n = 0;
    while (rtttlNextTune(whole, at, one))
      n++;
    CHECK(n == 2);
  }
  for (const std::string &text : texts) {
    CHECK(!text.empty());
    String s = text.c_str();
    s.trim();
    s.toLowerCase();
    int c1 = s.indexOf(':'), c2 = s.indexOf(':', c1 + 1);
    String defaults = s.substring(c1 + 1, c2), notes = s.substring(c2 + 1);
    int defDur = 4, bpm = 63, pos = 0;
    while (pos < (int)defaults.length()) {
      int eq = defaults.indexOf('=', pos), end = defaults.indexOf(',', pos);
      if (end < 0)
        end = defaults.length();
      if (eq > pos && eq < end) {
        int val = defaults.substring(eq + 1, end).toInt();
        if (val > 0 && defaults.charAt(pos) == 'd')
          defDur = val;
        else if (val > 0 && defaults.charAt(pos) == 'b')
          bpm = val;
      }
      pos = end + 1;
    }
    long whole = 60000L * 4L / bpm;
    uint64_t want = 0;
    int count = 0;
    const char *p = notes.c_str();
    for (;;) { // src/rtttl.cpp as it was in 2.0.0-rc.14
      while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        p++;
      if (!*p)
        break;
      int dur = defDur;
      if (isdigit((unsigned char)*p)) {
        dur = 0;
        while (isdigit((unsigned char)*p))
          dur = dur * 10 + (*p++ - '0');
        if (dur <= 0)
          dur = defDur;
      }
      while (*p == ' ')
        p++;
      if (!*p)
        break;
      p++;
      if (*p == '#')
        p++;
      bool dotted = false;
      if (*p == '.') {
        dotted = true;
        p++;
      }
      if (isdigit((unsigned char)*p))
        p++;
      if (*p == '.') {
        dotted = true;
        p++;
      }
      while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        p++;
      if (*p == ',')
        p++;
      long noteMs = whole / dur;
      if (dotted)
        noteMs = noteMs * 3 / 2;
      want += (uint64_t)noteMs;
      count++;
    }
    CHECK(rtttlDurationMs(text.c_str(), ms) && ms == want && count > 5 && ms > 2000 && ms < 300000);
    RtttlTune tune;
    CHECK(rtttlOpen(text.c_str(), tune));
    int got = 0, hz = 0, tones = 0;
    long noteMs = 0;
    const char *q = tune.notes.c_str();
    while (rtttlNext(q, tune, noteMs, hz)) {
      got++;
      tones += hz > 0;
      CHECK(hz == 0 || (hz >= 60 && hz <= 8000));
    }
    CHECK(got == count && tones > 5);
  }
  CHECK(rtttlNoteFreq('a', false, 4) == 440 && rtttlNoteFreq('a', false, 5) == 880 && rtttlNoteFreq('c', true, 3) == 138 && rtttlNoteFreq('h', false, 4) == 0);
}

static void testAudioRfApi() {
  for (int manual = 0; manual < 2; manual++) {
    Rig rig(BAND_2M);
    shimMillis = 7000000;
    if (manual)
      rig.dev.rfBench();
    else
      rig.dev.rfField();
    auto ask = [&](const std::string &src) {
      return rig.send("POST", "/api/test", "kind=payload&src=" + src + "&full=1&rf=1&ack=antenna-v1&seq=" + rfSeq(rig));
    };
    Reply r = rig.get("/api/test/choices");
    CHECK(has(r.body, "\"src\":\"sample:audio-demo\"") && has(r.body, "that file is not on the fox's drive"));
    r = ask("sample:audio-demo");
    CHECK(r.code == 422 && rig.dev.rfStarts == 0);
    // the demo files arrive
    rig.dev.files["demo.rtttl"] = "d:d=4,o=5,b=120:c,e,g";
    rig.dev.files["demo.wav"] = std::string(40000, 'w');
    rig.dev.files["demo.mod"] = std::string(30000, 'm');
    r = rig.get("/api/test/choices");
    CHECK(has(r.body, "{\"src\":\"sample:audio-demo\",\"title\":\"Audio demo: RTTTL, WAV and MOD\",\"group\":\"sample\",\"rf\":true,\"why\":\"\"}"));
    r = ask("sample:audio-demo");
    CHECK(r.code == 200 && rig.dev.rfStarts == 1 && rig.dev.testWithRf);
    CHECK(rig.dev.rfPlays.size() == 3 && rig.dev.rfPlays[0] == "/demo.rtttl" && rig.dev.rfPlays[1] == "/demo.wav" && rig.dev.rfPlays[2] == "/demo.mod");
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":true") && has(r.body, "\"test\":\"payload\""));
    rig.send("POST", "/api/test/stop", "");
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":false"));
    // one of them too large: the whole payload is refused, nothing starts
    rig.dev.files["demo.mod"] = std::string(200001, 'm');
    r = ask("sample:audio-demo");
    CHECK(r.code == 422 && has(r.body, "more than 200000 bytes") && rig.dev.rfStarts == 1);
    rig.dev.files["demo.mod"] = std::string(30000, 'm');
    // a saved payload with "random": the file is decided before the test
    r = rig.send("POST", "/api/presets", "title: Any tune\nsignal\nrandom *.rtttl\nid\n");
    CHECK(r.code == 200);
    rig.dev.files["other.rtttl"] = "o:d=4,o=5,b=120:c";
    for (uint32_t pick = 0; pick < 2; pick++) {
      shimMillis += 10000;
      rig.dev.rfPick = pick;
      r = ask("saved:p01");
      CHECK(r.code == 200 && rig.dev.rfPlays.size() == 1 && rig.dev.rfPlays[0] == (pick ? "/other.rtttl" : "/demo.rtttl"));
      rig.send("POST", "/api/test/stop", "");
    }
    // the computer holds the drive: no RF test at all, as before
    rig.dev.storage = "computer";
    shimMillis += 10000;
    r = ask("sample:audio-demo");
    CHECK(r.code == 409 || r.code == 422);
    rig.dev.storage = "fox";
    shimMillis = 5000;
  }
}

static void testRfLastApi(BandMode band) {
  for (int manual = 0; manual < 2; manual++) {
    Rig rig(band);
    shimMillis = 4000000;
    if (manual)
      rig.dev.rfBench();
    else
      rig.dev.rfField();
    Reply r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfLast\":null"));
    // a test that runs
    r = rig.send("POST", "/api/test", "kind=cwmsg2&full=1&rf=1&ack=antenna-v1&seq=" + rfSeq(rig));
    CHECK(r.code == 200);
    shimMillis += 1500;
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfLast\":{\"kind\":\"cwmsg2\",\"started\":true,\"why\":\"\",\"carrierMs\":1500,\"carrierOns\":1,\"keyed\":15,") &&
          has(r.body, band == BAND_80M ? "\"chip\":\"keyed\",\"stat\":-1,\"keeps\":" : "\"chip\":\"on\",\"stat\":17,\"keeps\":") &&
          has(r.body, "\"keepRefused\":0,\"keepDenied\":0,\"step\":") && has(r.body, "\"heapMin\":") &&
          has(r.body, "\"rfOn\":true"));
    rig.send("POST", "/api/test/stop", "");
    shimMillis += 5000;
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfLast\":{\"kind\":\"cwmsg2\",\"started\":true,\"why\":\"\",\"carrierMs\":1500,") && has(r.body, "\"rfOn\":false"));
    // the fox accepts a test and then does not start it: never silent
    rig.dev.refuseAtStart = "the radio chip did not confirm that its output is off";
    int starts = rig.dev.rfStarts;
    r = rig.send("POST", "/api/test", "kind=cwmsg1&full=1&rf=1&ack=antenna-v1&seq=" + rfSeq(rig));
    CHECK(r.code == 200 && rig.dev.rfStarts == starts);
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfLast\":{\"kind\":\"cwmsg1\",\"started\":false,\"why\":\"the radio chip did not confirm that its output is off\",\"carrierMs\":0,\"carrierOns\":0,\"keyed\":0,\"chip\":\"\",\"stat\":-1,\"keeps\":0,") &&
          has(r.body, "\"rfOn\":false") && has(r.body, "\"testRf\":false") && has(r.body, "\"test\":\"\""));
    shimMillis = 5000;
  }
  // a firmware without RF tests has none of it
  Rig rig(band);
  Reply r = rig.get("/api/state");
  CHECK(!has(r.body, "rfLast"));
}

// ------------------------------------------- the Test page: payload tests
static void testPayloadTestApi(BandMode band, bool manual) {
  bool is80 = band == BAND_80M;
  Rig rig(band);
  shimMillis = 2000000;
  if (manual)
    rig.dev.rfBench();
  else
    rig.dev.rfField();
  // two saved payloads: one an RF test can send, one it cannot (on 2 m)
  Reply r = rig.send("POST", "/api/presets", "title: CW loop\nrepeat 2\ncwmsg2\nwait 1\nend\nid\n");
  CHECK(r.code == 200);
  r = rig.send("POST", "/api/presets", "title: With a file\nsignal\nplay demo.wav\nid\n");
  CHECK(r.code == 200);
  r = rig.send("POST", "/api/presets", "title: Other frequency\ncwmsg1\nfreq 3.560\nfreq 145.500\n");
  CHECK(r.code == 422); // (never saved: one of the two is outside this fox's band)
  r = rig.send("POST", "/api/presets", is80 ? "title: Retune\ncwmsg1\nfreq 3.560\n" : "title: Retune\ncwmsg1\nfreq 145.500\n");
  CHECK(r.code == 200);
  std::string cfgFile = rig.dev.files["config.txt"];
  std::string running = configSerialize(rig.dev.cfg, band).c_str();
  auto presets = rig.dev.presets;
  auto unchanged = [&] {
    return rig.dev.files["config.txt"] == cfgFile && std::string(configSerialize(rig.dev.cfg, band).c_str()) == running && rig.dev.presets == presets &&
           !rig.dev.restartNeeded;
  };

  // ---- what the page is offered
  r = rig.get("/api/test/choices");
  CHECK(r.code == 200 && has(r.body, "\"call\":\"ON6URE\"") && has(r.body, "\"msgs\":[\"MOE\",\"VVV VVV TEST\",\"MOE MOI MOS MOH MO5\"]"));
  CHECK(has(r.body, "{\"src\":\"active\",\"title\":\"The payload this fox runs\",\"group\":\"active\",\"rf\":true,\"why\":\"\"}"));
  CHECK(has(r.body, "{\"src\":\"sample:starter\",\"title\":\"Starter: message and callsign\",\"group\":\"sample\",\"rf\":true,\"why\":\"\"}"));
  CHECK(has(r.body, "{\"src\":\"saved:p01\",\"title\":\"CW loop\",\"group\":\"saved\",\"rf\":true,\"why\":\"\"}"));
  CHECK(has(r.body, "\"src\":\"saved:p03\",\"title\":\"Retune\",\"group\":\"saved\",\"rf\":false,\"why\":\"step 2 (\\\"freq "));
  if (is80) {
    // 80 m has no audio sample, and skips "play" like the fox does
    CHECK(!has(r.body, "audio-demo") && has(r.body, "{\"src\":\"saved:p02\",\"title\":\"With a file\",\"group\":\"saved\",\"rf\":true,\"why\":\"\"}"));
  } else {
    CHECK(has(r.body, "\"src\":\"sample:audio-demo\",\"title\":\"Audio demo: RTTTL, WAV and MOD\",\"group\":\"sample\",\"rf\":false,\"why\":\"step 2 (\\\"play demo.rtttl\\\"): that file is not on the fox's drive"));
    CHECK(has(r.body, "\"src\":\"saved:p02\",\"title\":\"With a file\",\"group\":\"saved\",\"rf\":false,\"why\":\"step 2 (\\\"play demo.wav\\\"): that file is not on the fox's drive"));
  }
  CHECK(unchanged() && rig.dev.rfStarts == 0);
  // the drive with the computer: the saved ones cannot be read, the rest stays
  rig.dev.storage = "computer";
  r = rig.get("/api/test/choices");
  CHECK(r.code == 200 && has(r.body, "\"stored\":false") && has(r.body, "sample:starter") && !has(r.body, "saved:"));
  rig.dev.storage = "fox";

  auto ask = [&](const std::string &src) {
    return rig.send("POST", "/api/test", "kind=payload&src=" + src + "&full=1&rf=1&ack=antenna-v1&seq=" + rfSeq(rig));
  };
  // ---- refused before anything is asked of the device, with the reason
  r = ask("saved:p03");
  CHECK(r.code == 422 && has(r.body, "not sent, step 2") && has(r.body, "does not change the frequency") && rig.dev.rfStarts == 0 && rig.dev.testKind.empty());
  if (!is80) {
    r = ask("saved:p02");
    CHECK(r.code == 422 && has(r.body, "that file is not on the fox's drive") && rig.dev.rfStarts == 0);
    r = ask("sample:audio-demo");
    CHECK(r.code == 422 && has(r.body, "play demo.rtttl") && rig.dev.rfStarts == 0);
  } else {
    r = ask("sample:audio-demo");
    CHECK(r.code == 404 && rig.dev.rfStarts == 0);
  }
  rig.dev.storage = "computer";
  r = ask("sample:starter");
  CHECK(r.code == 409 && rig.dev.rfStarts == 0); // no drive: no RF test at all
  rig.dev.storage = "fox";
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"rfOn\":false") && unchanged());

  // ---- the ones that are sent: exactly the text of the choice, compiled
  struct Good {
    const char *src;
    std::string text;
    size_t steps;
  };
  std::string starter = configStarterPayload(band);
  for (const Good &g : {Good{"active", starter, is80 ? 4u : 6u}, Good{"sample:starter", starter, is80 ? 4u : 6u},
                        Good{"saved:p01", "repeat 2\ncwmsg2\nwait 1\nend\nid\n", 5u}}) {
    int starts = rig.dev.rfStarts;
    r = ask(g.src);
    CHECK(r.code == 200 && rig.dev.rfStarts == starts + 1 && rig.dev.testWithRf && rig.dev.testKind == "payload");
    CHECK(rig.dev.rfSent == g.text && rig.dev.rfSteps == g.steps && rig.dev.pol.rfTestKind() == RFK_PAYLOAD);
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rf\":\"rftest\"") && has(r.body, "\"rfOn\":true") && has(r.body, "\"test\":\"payload\"") &&
          has(r.body, "\"testLeft\":" + std::to_string(rig.dev.lastRfSeconds) + ","));
    // a second one on top: refused
    r = ask("sample:starter");
    CHECK(r.code == 409 && rig.dev.rfStarts == starts + 1);
    shimMillis += 1000;
    rig.send("POST", "/api/test/stop", "");
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "\"rfEnd\":\"stopped\"") && unchanged());
  }
  if (is80) {
    // "play" is skipped on 80 m: the rest is sent
    r = ask("saved:p02");
    CHECK(r.code == 200 && rig.dev.rfSteps == 1 && rig.dev.rfSent == "signal\nplay demo.wav\nid\n");
    rig.send("POST", "/api/test/stop", "");
  }
  // the running payload is what "active" sends, not what config.txt says now
  std::string edited = running;
  size_t at = edited.find("payload:");
  CHECK(at != std::string::npos);
  edited = edited.substr(0, at) + (is80 ? "payload: |\n  cwmsg3\n  wait 2\n" : "payload: |\n  signal\n  cwmsg3\n  wait 2\n");
  r = rig.save(edited, 300);
  CHECK(r.code == 200 && rig.dev.restartNeeded);
  r = ask("active");
  CHECK(r.code == 200 && rig.dev.rfSent == starter);
  rig.send("POST", "/api/test/stop", "");
  // a running payload that an RF test cannot send: said in the choices, refused when asked for
  rig.dev.cfg.payload = is80 ? "cwmsg1\nfreq 3.560\n" : "signal\nplay demo.wav\n";
  r = rig.get("/api/test/choices");
  CHECK(has(r.body, "{\"src\":\"active\",\"title\":\"The payload this fox runs\",\"group\":\"active\",\"rf\":false,\"why\":\"step 2"));
  int starts = rig.dev.rfStarts;
  r = ask("active");
  CHECK(r.code == 422 && rig.dev.rfStarts == starts);
  rig.dev.cfg.payload = "";
  r = rig.get("/api/test/choices");
  CHECK(!has(r.body, "\"src\":\"active\""));
  r = ask("active");
  CHECK(r.code == 409 && rig.dev.rfStarts == starts && has(r.body, "runs no payload"));
  // without "rf" a payload test is the test without RF it always was
  rig.dev.cfg.payload = starter.c_str();
  r = rig.send("POST", "/api/test", "kind=payload&sec=10&src=saved:p01");
  CHECK(r.code == 200 && !rig.dev.testWithRf && rig.dev.rfStarts == starts && rig.dev.testKind == "payload");
  r = rig.get("/api/state");
  CHECK(has(r.body, "\"rfOn\":false") && has(r.body, "\"testRf\":false"));
  rig.send("POST", "/api/test/stop", "");
  shimMillis = 5000;
}

// ------------------------------------------------- the clock, set by itself
static void testClockApi(BandMode band) {
  for (int manual = 0; manual < 2; manual++) {
    Rig rig(band);
    shimMillis = 3000000;
    if (manual)
      rig.dev.rfBench();
    else
      rig.dev.rfField();
    rig.dev.cfg.txEnable = true;
    Reply r = rig.get("/api/state");
    CHECK(has(r.body, "\"epoch\":-1"));
    // set by the page when it opens
    r = rig.send("POST", "/api/time", "epoch=1777000000&auto=1");
    CHECK(r.code == 200 && rig.dev.epoch == 1777000000LL && rig.dev.clockSets == 1);
    // it starts nothing and arms nothing: same state, no test, no RF, for an hour after
    for (int i = 0; i < 60; i++) {
      shimMillis += 60000;
      r = rig.get("/api/state");
      CHECK(has(r.body, manual ? "\"rf\":\"manual\"" : "\"rf\":\"usb\"") && has(r.body, "\"rfOn\":false") && has(r.body, "\"test\":\"\"") &&
            rig.dev.rfStarts == 0 && rig.dev.testKind.empty());
    }
    // unusable times are refused, with or without "auto"
    for (const char *b : {"epoch=5&auto=1", "epoch=99999999999&auto=1", "epoch=1703980800&auto=1", "epoch=4102444801&auto=1", "epoch=-1777000000&auto=1",
                          "epoch=1777000000.5&auto=1", "auto=1", "epoch=1777000000&auto=0", "epoch=1777000000&auto=yes"}) {
      r = rig.send("POST", "/api/time", b);
      CHECK(r.code == 422 && rig.dev.epoch == 1777000000LL && rig.dev.clockSets == 1);
    }
    // not without the session token, not from another site, not by GET
    r = rig.raw("POST /api/time HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://10.73.80.1\r\nContent-Length: 23\r\n\r\nepoch=1777009999&auto=1");
    CHECK(r.code == 403);
    r = rig.raw("POST /api/time HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://10.73.80.1\r\nX-Fox-Token: forged\r\nContent-Length: 23\r\n\r\nepoch=1777009999&auto=1");
    CHECK(r.code == 403);
    r = rig.raw("POST /api/time HTTP/1.1\r\nHost: 10.73.80.1\r\nOrigin: http://evil.example\r\nX-Fox-Token: synthetic-test-token\r\nContent-Length: 23\r\n\r\nepoch=1777009999&auto=1");
    CHECK(r.code == 403);
    r = rig.raw("POST /api/time HTTP/1.1\r\nHost: evil.example\r\nOrigin: http://evil.example\r\nX-Fox-Token: synthetic-test-token\r\nContent-Length: 23\r\n\r\nepoch=1777009999&auto=1");
    CHECK(r.code == 403 || r.code == 421 || r.code == 400);
    r = rig.raw("GET /api/time?epoch=1777009999&auto=1 HTTP/1.1\r\nHost: 10.73.80.1\r\n\r\n");
    CHECK(r.code == 404 || r.code == 405);
    CHECK(rig.dev.epoch == 1777000000LL && rig.dev.clockSets == 1);
    // not during a test without RF: neither by itself nor from the button
    r = rig.send("POST", "/api/test", "kind=led&sec=30");
    CHECK(r.code == 200);
    r = rig.send("POST", "/api/time", "epoch=1777001111&auto=1");
    CHECK(r.code == 409);
    r = rig.send("POST", "/api/time", "epoch=1777001111");
    CHECK(r.code == 409 && rig.dev.epoch == 1777000000LL);
    rig.send("POST", "/api/test/stop", "");
    // not during an RF test (the fox then serves its status and Stop only)
    longTexts(rig.dev);
    r = rig.send("POST", "/api/test", "kind=id&full=1&rf=1&ack=antenna-v1&seq=" + rfSeq(rig));
    CHECK(r.code == 200 && rig.dev.testWithRf);
    r = rig.send("POST", "/api/time", "epoch=1777001111&auto=1");
    CHECK(r.code == 409);
    r = rig.send("POST", "/api/time", "epoch=1777001111");
    CHECK(r.code == 409 && rig.dev.epoch == 1777000000LL && rig.dev.clockSets == 1);
    // ... and a clock request does not keep that test alive or lengthen it
    int keeps = rig.dev.keepAlives;
    for (int i = 0; i < 4; i++) {
      shimMillis += (RF_TEST_KEEPALIVE_MS - 200) / 4;
      r = rig.send("POST", "/api/time", "epoch=1777001111&auto=1");
      CHECK(r.code == 409);
    }
    r = rig.get("/api/state");
    CHECK(has(r.body, "\"rfOn\":true") && rig.dev.keepAlives == keeps);
    shimMillis += 300;
    r = rig.get("/api/state");
    CHECK(rig.dev.keepAlives == keeps && has(r.body, "\"rfOn\":false") && has(r.body, "no longer reported in") && rig.dev.clockSets == 1);
    // afterwards the button works again
    r = rig.send("POST", "/api/time", "epoch=1777002222");
    CHECK(r.code == 200 && rig.dev.epoch == 1777002222LL && rig.dev.clockSets == 2 && rig.dev.rfStarts == 1);
    shimMillis = 5000;
  }
  // The regular firmware in a state with the transmitter on (static
  // simulated states): never set by itself; the button as before 2.0.0-rc.7.
  for (RfState st : {RF_ARMED_BENCH, RF_ARMED_FIELD}) {
    Rig rig(band);
    rig.dev.rf = st;
    Reply r = rig.send("POST", "/api/time", "epoch=1777000000&auto=1");
    CHECK(r.code == 409 && rig.dev.epoch == -1);
    r = rig.send("POST", "/api/time", "epoch=1777000000");
    CHECK(r.code == 200 && rig.dev.epoch == 1777000000LL);
  }
}

// What a new fox gets as messages 2 and 3, and what an existing one keeps.
static void testMessageDefaults(const std::string &srcDir) {
  for (BandMode band : {BAND_2M, BAND_80M}) {
    Config fresh;
    configDefaults(fresh, band, true);
    CHECK(fresh.cwMessage2 == "VVV VVV TEST" && fresh.cwMessage3 == "MOE MOI MOS MOH MO5" && fresh.cwMessage1 == "MOE" && !fresh.txEnable);
    String text = configDefaultText(band);
    CHECK(std::string(text.c_str()).find("cwMessage2: \"VVV VVV TEST\"") != std::string::npos);
    // a new fox's file is valid, and no step of its payload sends 2 or 3
    Config c;
    configDefaults(c, band, false);
    configParse(text.c_str(), c);
    ConfigIssues is;
    CHECK(configValidate(c, band, is) && c.cwMessage2 == "VVV VVV TEST" && c.cwMessage3 == "MOE MOI MOS MOH MO5");
    CHECK(c.payload.indexOf("cwmsg2") < 0 && c.payload.indexOf("cwmsg3") < 0);
    for (const char *m : {CONFIG_TEST_MESSAGE2, CONFIG_TEST_MESSAGE3})
      for (const char *p = m; *p; p++)
        CHECK(*p == ' ' || payloadMorseKnown(*p));
    // an existing file: a missing key stays empty, an empty one stays empty,
    // a text stays the text
    Config old;
    configDefaults(old, band, false);
    configParse("fmFreq: \"145.450\"\ncwMessage1: \"MOE\"\npayload: |\n  cwmsg1\n  cwmsg2\n  cwmsg3\n", old);
    CHECK(old.cwMessage2 == "" && old.cwMessage3 == "");
    configDefaults(old, band, false);
    configParse("cwMessage2: \"\"\ncwMessage3: \"\"\npayload: |\n  cwmsg2\n", old);
    CHECK(old.cwMessage2 == "" && old.cwMessage3 == "");
    configDefaults(old, band, false);
    configParse("cwMessage2: \"MY OWN\"\ncwMessage3: \"73\"\npayload: |\n  cwmsg2\n", old);
    CHECK(old.cwMessage2 == "MY OWN" && old.cwMessage3 == "73");
    // and saving such a file through the page's API keeps them that way
    Rig rig(band);
    std::string cfg = configSerialize(rig.dev.cfg, band).c_str();
    size_t a2 = cfg.find("cwMessage2: \"VVV VVV TEST\""), a3 = cfg.find("cwMessage3: \"MOE MOI MOS MOH MO5\"");
    CHECK(a2 != std::string::npos && a3 != std::string::npos);
    cfg.replace(a3, strlen("cwMessage3: \"MOE MOI MOS MOH MO5\""), "cwMessage3: \"\"");
    cfg.replace(a2, strlen("cwMessage2: \"VVV VVV TEST\"\n"), "");
    Reply r = rig.save(cfg, 300);
    CHECK(r.code == 200 && has(r.body, "\"cwMessage2\":\"\"") && has(r.body, "\"cwMessage3\":\"\""));
    CHECK(rig.dev.files["config.txt"].find("VVV VVV") == std::string::npos && rig.dev.files["config.txt"].find("MOE MOI") == std::string::npos);
  }
  // the page offers the same two texts as the firmware gives a new fox
  std::ifstream js(srcDir + "/../web/app.js");
  std::string page((std::istreambuf_iterator<char>(js)), std::istreambuf_iterator<char>());
  CHECK(page.find("cwMessage2: '" CONFIG_TEST_MESSAGE2 "'") != std::string::npos && page.find("cwMessage3: '" CONFIG_TEST_MESSAGE3 "'") != std::string::npos);
  std::ifstream html(srcDir + "/../web/index.html");
  std::string doc((std::istreambuf_iterator<char>(html)), std::istreambuf_iterator<char>());
  CHECK(doc.find("<b>" CONFIG_TEST_MESSAGE2 "</b>") != std::string::npos && doc.find("<b>" CONFIG_TEST_MESSAGE3 "</b>") != std::string::npos);
  // the page has no test without RF any more, and no tick box that arms
  CHECK(doc.find("data-test=") == std::string::npos && doc.find("without RF") == std::string::npos && doc.find("rfAck") == std::string::npos &&
        page.find("kind=text") == std::string::npos && page.find("tryRun") == std::string::npos);
}

// Every command that the payload editor lists (web/app.js) is one that the fox takes in a
// payload on that band (2.0.0-rc.20). "pots" was listed for 2 m, a command of the serial
// port only: in a payload it is "ring", "busy" and "congestion".
static void testListedCommands(const std::string &srcDir) {
  const std::string page = slurp(srcDir + "/../web/app.js"), key = "'Commands: ";
  size_t p = page.find("$('cmdHelp').textContent = is80 ? '");
  for (BandMode band : {BAND_80M, BAND_2M}) { // in this order on the page
    Config c;
    configDefaults(c, band, true);
    std::vector<String> files = {"beep.wav"};
    auto taken = [&](const std::string &payload) {
      PayloadPlan plan;
      ConfigIssues is;
      c.payload = payload.c_str();
      payloadAnalyze(c, band, plan, is, &files);
      return !configHasErrors(is) && !plan.steps.empty();
    };
    p = page.find(key, p);
    CHECK(p != std::string::npos);
    if (p == std::string::npos)
      return;
    p += key.size();
    std::stringstream list(page.substr(p, page.find(".'", p) - p));
    std::vector<std::string> names;
    for (std::string one; std::getline(list, one, ',');) {
      one = one.substr(one.find_first_not_of(' '));
      names.push_back(one.substr(0, one.find(' ')));
      const char *const example[][2] = {{"<seconds>", "5"}, {"<Hz>", "800"}, {"<ms>", "500"}, {"<file>", "beep.wav"}, {"<*.wav>", "*.wav"},
                                        {"<MHz>", band == BAND_80M ? "3.550" : "144.700"}, {"<n>", "2"}, {" \u2026 ", "\nwait 1\n"}};
      for (auto &e : example)
        if (one.find(e[0]) != std::string::npos)
          one.replace(one.find(e[0]), strlen(e[0]), e[1]);
      if (one.find('<') != std::string::npos || !taken(one + "\n"))
        std::cerr << "  listed on the page, refused by the fox: " << one << "\n";
      CHECK(one.find('<') == std::string::npos && taken(one + "\n"));
    }
    auto listed = [&](const char *name) { return std::count(names.begin(), names.end(), name) == 1; };
    CHECK(listed("id") && listed("wait") && listed("repeat"));
    for (const char *phone : {"ring", "busy", "congestion"})
      CHECK(listed(phone) == (band == BAND_2M));
    CHECK(!listed("pots") && !taken("pots\n") && !taken("pots ring\n"));
  }
}

// What the fox is served under is its address (2.0.0-rc.20). Any machine on the
// network can answer for a ".local" name: with a page of its own first, and then with
// the fox's address, and that page read the session token and started an RF test.
static void testHostNames() {
  // The name follows the band the fox runs as.
  CHECK(String(httpBandName(false)) == "smartfox-2m" && String(httpBandName(true)) == "smartfox-80m");
  CHECK(std::string(HTTP_ADDRESS_URL) == "http://10.73.80.1/" && std::string(httpStatusText(302)) == "Found");
  const char *const asks[] = {"GET /", "GET /index.html", "HEAD /", "GET /favicon.ico", "GET /api/state", "GET /api/config", "GET /api/files/a.wav",
                              "GET /no/such/thing", "POST /api/time", "POST /api/test", "PUT /api/files/a.wav", "DELETE /api/files/a.wav"};
  for (int is80 = 0; is80 < 2; is80++) {
    HttpPolicy p;
    p.hosts.push_back("left-over.example");
    p.name = "left-over.local";
    httpPolicyHosts(p, is80);
    p.port = 80;
    p.token = "synthetic-test-token";
    CHECK(p.hosts.size() == 1 && p.hosts[0] == "10.73.80.1");
    const std::string mine = is80 ? "smartfox-80m.local" : "smartfox-2m.local", other = is80 ? "smartfox-2m.local" : "smartfox-80m.local";
    auto code = [&](const std::string &ask, const std::string &host, const std::string &origin, bool token = true) {
      std::string raw = ask + " HTTP/1.1\r\nHost: " + host + "\r\n";
      if (origin.size())
        raw += "Origin: " + origin + "\r\n";
      if (token)
        raw += "X-Fox-Token: synthetic-test-token\r\n";
      if (ask[0] == 'P')
        raw += "Content-Length: 0\r\n";
      raw += "\r\n";
      HttpRequest req;
      size_t n = 0;
      String why;
      CHECK(httpParseHead(raw.data(), raw.size(), req, n) == HTTP_OK);
      return httpCheck(req, p, why);
    };
    const std::string Mine = is80 ? "SmartFOX-80M.local" : "SmartFOX-2M.Local";
    const std::vector<std::string> refused = {
        "smartfox.local", "SmartFOX.local", "smartfox.local:80", other, other + ":80", "smartfox-40m.local", "left-over.example", "left-over.local",
        "smartfox", "smartfox-2m", "smartfox-80m", mine + ".evil.example", "x" + mine, mine + ":8080", mine + ".", mine + "host", "evil.example", "localhost",
        "127.0.0.1", "10.73.80.2", "10.73.80.1.", "10.73.80.1:8080", "10.73.80.1.evil.example", "[::1]", ""};
    for (const std::string ask : asks) {
      // under the address: served, and to a page of the address only
      for (const std::string h : {"10.73.80.1", "10.73.80.1:80"}) {
        CHECK(code(ask, h, "") == 0 && code(ask, h, "http://" + h) == 0);
        CHECK(code(ask, h, "http://" + mine) == 403 && code(ask, h, "http://" + Mine + ":80") == 403);
        CHECK(code(ask, h, "https://10.73.80.1") == 403 && code(ask, h, "null") == 403);
        for (const std::string &o : refused)
          CHECK(code(ask, h, "http://" + o) == 403);
      }
      // under its own name: to the address, whoever asks and whatever it knows
      for (const std::string &h : {mine, Mine, mine + ":80", Mine + ":80"})
        for (const std::string &o : {std::string(), "http://" + h, std::string("http://10.73.80.1"), std::string("http://evil.example"), std::string("null")})
          CHECK(code(ask, h, o) == 302 && code(ask, h, o, false) == 302);
      // under any other: refused
      for (const std::string &h : refused)
        CHECK(code(ask, h, "") == 403 && code(ask, h, "http://" + h) == 403 && code(ask, h, "http://10.73.80.1") == 403);
    }
    CHECK(code("OPTIONS /api/test", mine, "http://evil.example") == 405 && code("TRACE /", mine, "") == 405);
    // under the address a change still needs the token
    CHECK(code("POST /api/time", "10.73.80.1", "http://10.73.80.1", false) == 403);
  }

  // Through the whole server, on both bands: the same requests under the address, and
  // under each name with the right token in them.
  for (BandMode band : {BAND_2M, BAND_80M}) {
    const std::string mine = band == BAND_80M ? "smartfox-80m.local" : "smartfox-2m.local", other = band == BAND_80M ? "smartfox-2m.local" : "smartfox-80m.local";
    const struct {
      const char *ask;
      std::string body;
    } requests[] = {{"GET /", ""}, {"HEAD /", ""}, {"GET /favicon.ico", ""}, {"GET /api/state", ""}, {"GET /api/config", ""}, {"GET /api/config.txt", ""},
                    {"POST /api/time", "epoch=1777000000"}, {"POST /api/test", "kind=id&full=1&rf=1&ack=antenna-v1&seq=1"}, {"POST /api/test/stop", ""},
                    {"POST /api/restart", ""}, {"DELETE /api/files/a.wav", ""}, {"GET /api/files/b.wav", ""}};
    for (const std::string &host : {std::string("smartfox.local"), mine, mine + ":80", other, std::string("10.73.80.1")}) {
      Rig rig(band);
      httpPolicyHosts(rig.policy, band == BAND_80M);
      rig.dev.rfField(); // regular firmware: an RF test is possible
      rig.dev.files["a.wav"] = rig.dev.files["b.wav"] = "RIFF";
      rig.dev.epoch = -1;
      const auto filesBefore = rig.dev.files;
      const bool address = host == "10.73.80.1";
      for (auto &q : requests)
        for (const std::string &origin : {"http://" + host, std::string()}) {
          const bool get = q.ask[0] == 'G' || q.ask[0] == 'H';
          std::string raw = std::string(q.ask) + " HTTP/1.1\r\nHost: " + host + "\r\n" + (origin.size() ? "Origin: " + origin + "\r\n" : "");
          if (!get)
            raw += "X-Fox-Token: synthetic-test-token\r\nContent-Length: " + std::to_string(q.body.size()) + "\r\n";
          Reply r = rig.raw(raw + "\r\n" + q.body);
          CHECK(!has(r.head, "Access-Control-Allow"));
          if (address) {
            // (each is sent twice: the file is gone then, and the test's number used up)
            CHECK(r.code == 200 || (r.code == 404 && std::string(q.ask) == "DELETE /api/files/a.wav") || (r.code == 409 && std::string(q.ask) == "POST /api/test"));
            continue;
          }
          CHECK(!has(r.head + r.body, "synthetic-test-token") && !has(r.body, "\"token\"") && !has(r.body, "page") && !has(r.body, "RIFF"));
          if (host.compare(0, mine.size(), mine) == 0) {
            CHECK(r.head == "HTTP/1.1 302 Found\r\nContent-Length: 0\r\nLocation: http://10.73.80.1/\r\nCache-Control: no-store\r\n"
                            "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\n"
                            "Cross-Origin-Resource-Policy: same-origin\r\nConnection: close" &&
                  r.body.empty());
          } else {
            CHECK(r.code == 403 && !has(r.head, "Location:"));
          }
        }
      // what the requests did: all of it under the address, nothing under a name
      CHECK(address ? rig.dev.epoch == 1777000000LL && !rig.dev.files.count("a.wav") : rig.dev.epoch == -1 && rig.dev.files == filesBefore && rig.dev.testKind.empty());
      CHECK(rig.dev.rfStarts == (address ? 1 : 0) && rig.dev.restarts == (address ? 2 : 0));
      Reply r = rig.get("/api/files/b.wav"); // (one transfer at a time: none was left open)
      CHECK(r.code == 200 && r.body == "RIFF");
      r = rig.get("/api/state");
      CHECK(r.code == 200 && has(r.body, "\"token\":\"synthetic-test-token\"") && has(r.body, "\"name\":\"" + mine + "\""));
      CHECK(has(r.body, address ? "\"rfSeq\":3," : "\"rfSeq\":1,")); // both of them were looked at, or none
    }
  }
}

int main(int argc, char **argv) {
  std::string dataDir = argc > 1 ? argv[1] : "data";
  std::string srcDir = argc > 2 ? argv[2] : "src";
  testJsonChecker();
  testNumFmt(srcDir);
  testMorse();
  testConfig();
  testConfigTxOff();
  testPayload();
  testRfPolicy();
  testStorageBoot();
#ifdef HAVE_SPIFTL
  testStorageProbe();
#else
  std::cout << "NOTE: storage probe test skipped (arduino-pico SPIFTL sources not found)\n";
#endif
  testBatWatch();
  testScheduler();
  testFileCheck(dataDir);
  testHttpCore();
  testApi(BAND_2M);
  testApi(BAND_80M);
  testUploadSongWithoutEnd(dataDir);
  testPresetLogic();
  testFirstBoot();
  testPresetApi(BAND_2M);
  testPresetApi(BAND_80M);
  for (BandMode band : {BAND_2M, BAND_80M}) {
    testLegacyConfigApi(band, srcDir);
    for (int manual = 0; manual < 2; manual++) {
      testRfTestApi(band, manual);
      testPayloadTestApi(band, manual);
    }
    testClockApi(band);
    testRfLastApi(band);
  testKeepOwnership(band);
  if (band == BAND_2M) {
    testAudioRfApi();
    testAudioDurations(dataDir);
    // payloadFrom is a note: read and written by config.cpp, set by the API,
    // and known to nothing that runs or transmits.
    for (const char *f : {"main.cpp", "payload.cpp", "device.cpp", "scheduler.cpp", "radiocw.cpp", "rfgate.cpp", "rfpolicy.cpp", "rfprogram.cpp", "cli.cpp", "storage.cpp", "cw.cpp"}) {
      std::string src = slurp(srcDir + "/" + f);
      CHECK(!src.empty() && src.find("payloadFrom") == std::string::npos);
    }
    CHECK(slurp(srcDir + "/main.cpp").find("runPayload(config.payload.c_str());") != std::string::npos);
  }
  testStoredPayloadApi(band);
  testFieldPayloadApi(band);
  testFullPassApi(band);
  if (band == BAND_2M) {
    testTxOffsetConfig();
    testTxOffsetApi();
    for (BandMode b : {BAND_2M, BAND_80M})
      for (int m = 0; m < 2; m++)
        testRetiredRfApi(b, m);
  }
  }
  testSaveRevision(BAND_2M);
  testSaveRevision(BAND_80M);
  testMessageDefaults(srcDir);
  testListedCommands(srcDir);
  testHostNames();
  CHECK(jsonReplies > 100);
  std::cout << jsonReplies << " JSON replies parsed strictly\n";
  std::cout << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

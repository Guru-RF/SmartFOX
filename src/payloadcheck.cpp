#include "payloadcheck.h"
#include "cwkey.h"
#include "morse.h"

bool payloadMorseKnown(char c) { return morseFor(c) != nullptr; }

static void issue(ConfigIssues &is, IssueLevel l, int line, const String &text) {
  ConfigIssue i;
  i.level = l;
  i.key = String("payload:") + String((long)line);
  i.text = text;
  is.push_back(i);
}

// A text at this point of the payload, with the pause after a key-down (cwkey.h).
static long cwMs(const String &text, int wpm, const CwKeyState &key) {
  if (wpm <= 0)
    wpm = 24;
  const long dit = 1200 / wpm;
  return morseUnits(text.c_str()) * dit + (morseSends(text.c_str()) ? (long)key.pauseMs((uint32_t)dit) : 0);
}

static bool hasFile(const std::vector<String> *files, const String &name) {
  if (!files)
    return true;
  String want = name;
  if (want.startsWith("/"))
    want = want.substring(1);
  want.toLowerCase();
  for (size_t i = 0; i < files->size(); i++) {
    String f = (*files)[i];
    f.toLowerCase();
    if (f == want)
      return true;
  }
  return false;
}

static bool hasSuffix(const std::vector<String> *files, const String &suffix) {
  if (!files)
    return true;
  for (size_t i = 0; i < files->size(); i++) {
    String f = (*files)[i];
    f.toLowerCase();
    if (f.endsWith(suffix))
      return true;
  }
  return false;
}

static bool wholeNumber(const String &s, long &v) { return parseInteger(s, v) && v >= 0; }

// Loops inside each other multiply: up to 1000 to the 8th. The fox's long
// has 32 bits, so the product and the sums are capped (2.0.0-rc.15; before,
// they overflowed). PLAN_MS_CAP is about 23 days: "very long" on the page.
static const long PLAN_FACTOR_CAP = 1000000L;
static const long PLAN_MS_CAP = 2000000000L;
static long loopFactor(const std::vector<long> &mult) {
  long f = 1;
  for (size_t i = 0; i < mult.size(); i++) {
    long long v = (long long)f * mult[i];
    f = v > PLAN_FACTOR_CAP ? PLAN_FACTOR_CAP : (long)v;
  }
  return f;
}
static long addCapped(long sum, long ms, long factor) {
  long long v = (long long)sum + (long long)ms * factor;
  return v > PLAN_MS_CAP ? PLAN_MS_CAP : (long)v;
}

void payloadAnalyze(const Config &c, BandMode band, PayloadPlan &plan, ConfigIssues &is,
                    const std::vector<String> *files) {
  bool is80 = (band == BAND_80M);
  plan.steps.clear();
  plan.totalMs = 0;
  plan.cwMs = 0;
  plan.hasUnknown = false;
  plan.sendsId = false;
  plan.missing = "";

  if (c.payload.length() > PAYLOAD_MAX_BYTES) {
    issue(is, ISSUE_ERROR, 0, String("the payload is longer than ") + String((long)PAYLOAD_MAX_BYTES) + " bytes");
    return;
  }

  // Lines as the firmware tokenizes them: comments cut, blanks dropped.
  std::vector<String> lines;
  std::vector<int> lineNo;
  {
    const char *p = c.payload.c_str();
    int n = 0;
    while (*p) {
      String line;
      while (*p && *p != '\n')
        line += *p++;
      if (*p == '\n')
        p++;
      n++;
      int hash = line.indexOf('#');
      if (hash >= 0)
        line = line.substring(0, hash);
      line.trim();
      if (line.length() == 0)
        continue;
      lines.push_back(line);
      lineNo.push_back(n);
    }
  }
  if (lines.empty()) {
    issue(is, ISSUE_ERROR, 0, "the payload is empty: the fox has nothing to send");
    return;
  }
  if ((int)lines.size() > PAYLOAD_MAX_LINES) {
    issue(is, ISSUE_ERROR, 0, String("more than ") + String((long)PAYLOAD_MAX_LINES) + " payload lines");
    return;
  }

  // Loop multipliers: a stack of repeat counts, as the interpreter nests them.
  std::vector<long> mult;
  std::vector<int> openLine;
  long factor = 1;
  // The carrier, and the key that "cw1" holds, at the start of the first pass
  // (2 m: the carrier is on). A loop is looked at once: as in its first round.
  CwKeyState key(is80, c.cwVolume, c.cwFreq.toInt());
  bool anyCw = false;

  for (size_t i = 0; i < lines.size(); i++) {
    const String &cmd = lines[i];
    PayloadStep st;
    st.line = lineNo[i];
    st.text = cmd;
    st.ms = 0;
    st.rf = false;
    st.kind = "radio";

    bool audioCmd = cmd.startsWith("play ") || cmd.startsWith("random ") || cmd.startsWith("tone ") ||
                    cmd.startsWith("homing ") || cmd == "pwm" || cmd == "ring" || cmd == "busy" ||
                    cmd == "congestion" || cmd == "signal" || cmd == "nosignal";
    if (is80 && audioCmd) {
      st.kind = "skip";
      issue(is, ISSUE_WARN, st.line, "\"" + cmd + "\" is skipped on 80 m (no audio, the carrier is keyed by the CW itself)");
      plan.steps.push_back(st);
      continue;
    }

    long n = 0;
    if (cmd.startsWith("wait ")) {
      String a = cmd.substring(5);
      a.trim();
      st.kind = "wait";
      if (!wholeNumber(a, n) || n > 3600) {
        st.kind = "error";
        issue(is, ISSUE_ERROR, st.line, "wait: 0 to 3600 seconds");
      } else {
        st.ms = n * 1000;
        st.rf = key.carrier;
        key.time((uint64_t)st.ms);
      }
    } else if (cmd.startsWith("play ")) {
      String f = cmd.substring(5);
      f.trim();
      String low = f;
      low.toLowerCase();
      st.kind = "file";
      st.ms = -1;
      st.rf = key.carrier;
      if (!(low.endsWith(".wav") || low.endsWith(".rtttl") || low.endsWith(".rtx") || low.endsWith(".mod"))) {
        st.kind = "error";
        issue(is, ISSUE_ERROR, st.line, "play: the file must be .wav, .rtttl, .rtx or .mod");
      } else if (!hasFile(files, f)) {
        issue(is, ISSUE_WARN, st.line, "\"" + f + "\" is not on the fox: this step plays nothing");
        if (plan.missing.length() == 0)
          plan.missing = String("step ") + String(st.line) + " (\"" + cmd + "\"): \"" + f + "\" is not on the fox's drive";
      } else {
        key.file();
      }
      if (!key.carrier)
        issue(is, ISSUE_WARN, st.line, "the carrier is off here: add \"signal\" before it");
    } else if (cmd.startsWith("random ")) {
      String pat = cmd.substring(7);
      pat.trim();
      pat.toLowerCase();
      int dot = pat.lastIndexOf('.');
      st.kind = "file";
      st.ms = -1;
      st.rf = key.carrier;
      String suffix = dot < 0 ? String() : pat.substring(dot);
      if (suffix != ".wav" && suffix != ".rtttl" && suffix != ".rtx" && suffix != ".mod") {
        st.kind = "error";
        issue(is, ISSUE_ERROR, st.line, "random: write *.wav, *.rtttl or *.mod");
      } else if (!hasSuffix(files, suffix)) {
        issue(is, ISSUE_WARN, st.line, "no " + suffix + " file is on the fox: this step plays nothing");
        if (plan.missing.length() == 0)
          plan.missing = String("step ") + String(st.line) + " (\"" + cmd + "\"): no " + suffix + " file is on the fox's drive";
      } else {
        key.file();
      }
      if (!key.carrier)
        issue(is, ISSUE_WARN, st.line, "the carrier is off here: add \"signal\" before it");
    } else if (cmd.startsWith("tone ")) {
      String rest = cmd.substring(5);
      rest.trim();
      int sp = rest.indexOf(' ');
      String hzS = sp < 0 ? rest : rest.substring(0, sp);
      String msS = sp < 0 ? String("200") : rest.substring(sp + 1);
      msS.trim();
      long hz = 0, ms = 0;
      st.kind = "audio";
      if (!wholeNumber(hzS, hz) || hz < 50 || hz > 5000 || !wholeNumber(msS, ms) || ms > 60000) {
        st.kind = "error";
        issue(is, ISSUE_ERROR, st.line, "tone: <50 to 5000 Hz> <0 to 60000 ms>");
      } else {
        st.ms = ms;
        st.rf = key.carrier;
        key.sound((uint64_t)ms);
      }
    } else if (cmd.startsWith("homing ")) {
      String a = cmd.substring(7);
      a.trim();
      st.kind = "audio";
      if (!wholeNumber(a, n) || n > 600) {
        st.kind = "error";
        issue(is, ISSUE_ERROR, st.line, "homing: 0 to 600 seconds");
      } else {
        st.ms = n * 1000;
        st.rf = key.carrier;
        key.sound((uint64_t)st.ms);
      }
    } else if (cmd.startsWith("freq ")) {
      String v = cmd.substring(5);
      v.trim();
      double mhz;
      if (!parseDecimal(v, mhz) || !freqInBand(mhz, band)) {
        st.kind = "error";
        issue(is, ISSUE_ERROR, st.line, "freq: " + v + " MHz is outside the band of this fox");
      }
    } else if (cmd.startsWith("repeat ")) {
      String a = cmd.substring(7);
      a.trim();
      st.kind = "loop";
      if (!wholeNumber(a, n) || n < 1 || n > 1000) {
        st.kind = "error";
        issue(is, ISSUE_ERROR, st.line, "repeat: 1 to 1000 times");
        n = 1;
      }
      // Every "repeat" opens a loop, "repeat 1" too, here as in the players
      // (payload.cpp, radiocw.cpp): its "end" is its own.
      if (mult.size() >= 8) {
        st.kind = "error";
        issue(is, ISSUE_ERROR, st.line, "repeat: more than 8 loops inside each other");
      } else {
        mult.push_back(n);
        openLine.push_back(st.line);
        factor = loopFactor(mult);
      }
    } else if (cmd == "end") {
      st.kind = "loop";
      if (mult.empty()) {
        issue(is, ISSUE_WARN, st.line, "\"end\" without a \"repeat\" before it: ignored");
      } else {
        mult.pop_back();
        factor = loopFactor(mult);
        openLine.pop_back();
      }
    } else if (cmd == "temp" || cmd == "bat") {
      st.kind = "cw";
      st.ms = cwMs(cmd == "temp" ? "T 25 C" : "B 3.7 V", c.cwWPM, key);
      st.rf = true;
      anyCw = true;
      key.text(false, true, true, (uint64_t)st.ms);
    } else if (cmd == "pwm") {
      st.kind = "file";
      st.ms = -1;
      st.rf = key.carrier;
      if (!hasFile(files, "sample.wav")) {
        issue(is, ISSUE_WARN, st.line, "pwm plays sample.wav, which is not on the fox");
        if (plan.missing.length() == 0)
          plan.missing = String("step ") + String(st.line) + " (\"" + cmd + "\"): sample.wav is not on the fox's drive";
      } else {
        key.file();
      }
    } else if (cmd == "ring" || cmd == "busy" || cmd == "congestion") {
      st.kind = "audio";
      st.ms = 5 * (cmd == "ring" ? 4000 : cmd == "busy" ? 1000 : 334);
      st.rf = key.carrier;
      key.audio();
      key.time((uint64_t)st.ms);
    } else if (cmd == "cw0" || cmd == "cw1") {
      // On 2 m these switch the carrier on (with or without tone); on 80 m
      // cw1 is key down until the next CW step.
      st.kind = "radio";
      if (cmd == "cw1")
        key.cw1();
      else
        key.cw0();
      st.rf = key.carrier;
    } else if (cmd == "cwmsg" || cmd == "cwmsg1" || cmd == "cwmsg2" || cmd == "cwmsg3") {
      const String &m = cmd == "cwmsg2" ? c.cwMessage2 : (cmd == "cwmsg3" ? c.cwMessage3 : c.cwMessage1);
      st.kind = "cw";
      st.ms = cwMs(m, c.cwWPM, key);
      st.rf = true;
      anyCw = true;
      if (m.length() == 0)
        issue(is, ISSUE_WARN, st.line, "\"" + cmd + "\" sends nothing: that message is empty");
      key.text(m.length() == 0, morseSends(m.c_str()), false, (uint64_t)st.ms);
    } else if (cmd == "signal") {
      key.signal();
      st.rf = true;
    } else if (cmd == "nosignal") {
      key.noSignal();
    } else if (cmd == "id") {
      st.kind = "cw";
      st.ms = cwMs(c.idCallsign, c.cwWPM, key);
      st.rf = true;
      anyCw = true;
      plan.sendsId = true;
      if (c.idCallsign.length() == 0)
        issue(is, ISSUE_WARN, st.line, "\"id\" sends nothing: no callsign is set");
      key.text(c.idCallsign.length() == 0, morseSends(c.idCallsign.c_str()), true, (uint64_t)st.ms);
    } else {
      st.kind = "error";
      issue(is, ISSUE_ERROR, st.line, "\"" + cmd + "\" is not a payload command");
    }

    if (st.ms > 0) {
      plan.totalMs = addCapped(plan.totalMs, st.ms, factor);
      if (st.kind == "cw")
        plan.cwMs = addCapped(plan.cwMs, st.ms, factor);
    } else if (st.ms < 0) {
      plan.hasUnknown = true;
    }
    plan.steps.push_back(st);
  }

  for (size_t i = 0; i < openLine.size(); i++)
    issue(is, ISSUE_WARN, openLine[i], "\"repeat\" without an \"end\": the lines after it run once");

  if (!plan.hasUnknown && plan.totalMs < 1000)
    issue(is, ISSUE_WARN, 0, "one pass takes under a second: add a \"wait\" so the fox does not transmit without pause");
  if (!anyCw)
    issue(is, ISSUE_INFO, 0, "the payload sends no CW");
  if (!plan.sendsId && c.idIntervalMin == 0)
    issue(is, ISSUE_WARN, 0, "nothing sends the callsign: add \"id\" to the payload or set idIntervalMin");
  if (c.ardfSlot > 0 && !plan.hasUnknown && plan.totalMs > 60000)
    issue(is, ISSUE_INFO, 0, "one pass is longer than the 60 s ARDF slot: it is cut off when the slot ends and starts over in the next one");
}

void payloadPlanToJson(const PayloadPlan &plan, String &o) {
  o += "{\"totalMs\":";
  o += String(plan.totalMs);
  o += ",\"cwMs\":";
  o += String(plan.cwMs);
  o += ",\"hasUnknown\":";
  o += plan.hasUnknown ? "true" : "false";
  o += ",\"sendsId\":";
  o += plan.sendsId ? "true" : "false";
  o += ",\"steps\":[";
  for (size_t i = 0; i < plan.steps.size(); i++) {
    const PayloadStep &s = plan.steps[i];
    if (i)
      o += ',';
    o += "{\"line\":";
    o += String((long)s.line);
    o += ",\"text\":";
    jsonEscape(o, s.text);
    o += ",\"kind\":";
    jsonEscape(o, s.kind);
    o += ",\"ms\":";
    o += String(s.ms);
    o += ",\"rf\":";
    o += s.rf ? "true" : "false";
    o += '}';
  }
  o += "]}";
}

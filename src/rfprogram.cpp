#include "rfprogram.h"
#include "rfpolicy.h"
#include "cwkey.h"
#include "morse.h"
#include "numfmt.h"
#include "payloadcheck.h"
#include <stdio.h>

static const char *const WHY_FILE =
    "audio files are not sent in an RF test: the time to switch the transmitter off while a file is read and decoded is not proven";
static const char *const WHY_FREQ = "an RF test does not change the frequency";
static const char *const WHY_PHONE = "telephone tones are not part of an RF test";

static bool refuse(String &why, int line, const String &cmd, const char *reason) {
  why = "step ";
  why += String((long)line);
  why += " (\"";
  why += cmd;
  why += "\"): ";
  why += reason;
  return false;
}

// 0: not an audio file. 1 wav, 2 rtttl, 3 mod.
static int audioKind(const String &nameLower) {
  if (nameLower.endsWith(".wav"))
    return 1;
  if (nameLower.endsWith(".rtttl") || nameLower.endsWith(".rtx"))
    return 2;
  if (nameLower.endsWith(".mod"))
    return 3;
  return 0;
}

// Empty: the file may be played in an RF test. Otherwise why not.
static String audioUnfit(const RfFile &f) {
  String low = f.name;
  low.toLowerCase();
  int k = audioKind(low);
  if (k == 0)
    return "not a .wav, .rtttl, .rtx or .mod file";
  if (f.size == 0)
    return "the file is empty";
  if (k == 1 && f.size < 44)
    return "too small to be a WAV file";
  if (k == 2 && f.size > RF_PLAY_RTTTL_MAX)
    return "an RTTTL tune of more than 4096 bytes is not played in an RF test";
  if (k == 3 && f.size < 1084)
    return "too small to be a MOD file";
  if (k == 3 && f.size > RF_PLAY_MOD_MAX)
    return "a MOD of more than 200000 bytes is not played in an RF test";
  return String();
}

bool rfProgramForFile(const String &name, BandMode band, const std::vector<RfFile> &files, RfProgram &out, String &why) {
  out = RfProgram();
  if (band == BAND_80M) {
    why = "an 80 m fox transmits no audio files";
    return false;
  }
  if (name.length() == 0 || name.length() > 64 || name.indexOf('/') >= 0 || name.indexOf('\\') >= 0 || name.charAt(0) == '.') {
    why = "not the name of a file on the fox's drive";
    return false;
  }
  const RfFile *use = nullptr;
  for (size_t k = 0; k < files.size() && !use; k++)
    if (files[k].name == name) // exactly: the drive's own spelling
      use = &files[k];
  if (!use) {
    why = "that file is not on the fox's drive";
    return false;
  }
  String unfit = audioUnfit(*use);
  if (unfit.length()) {
    why = unfit;
    return false;
  }
  out.vhf = true; // the carrier, as for a payload on 2 m
  RfStep st;
  st.op = RPO_PLAY;
  st.a = 0;
  st.b = 0;
  out.steps.push_back(st);
  out.files.push_back(String("/") + use->name);
  return true;
}

bool rfProgramCompile(const String &payload, const Config &running, BandMode band, float tempC, float batV,
                      RfProgram &out, String &why, const std::vector<RfFile> *files, uint32_t pick) {
  out = RfProgram();
  bool is80 = (band == BAND_80M);
  out.vhf = !is80;

  // The same check a saved configuration gets. Any error: nothing is sent.
  Config c = running;
  c.payload = payload;
  PayloadPlan plan;
  ConfigIssues is;
  payloadAnalyze(c, band, plan, is);
  for (size_t i = 0; i < is.size(); i++)
    if (is[i].level == ISSUE_ERROR) {
      why = "the payload has an error: ";
      why += is[i].text;
      return false;
    }

  // What "temp" and "bat" send, worded as in the fox's own payload
  // (numfmt.h). No usable reading: that step cannot be sent.
  char buf[24];
  bool tempOk = fmtTempCw(buf, sizeof(buf), tempC);
  out.text[0] = buf;
  bool batOk = fmtBatCw(buf, sizeof(buf), batV);
  out.text[1] = buf;

  // The steps of the analysis are the lines the interpreter would run, in
  // order, each with its 1-based line in the text.
  int depth = 0;
  for (size_t i = 0; i < plan.steps.size(); i++) {
    const PayloadStep &ps = plan.steps[i];
    const String &cmd = ps.text;
    RfStep st;
    st.op = RPO_WAIT;
    st.a = 0;
    st.b = 0;

    bool audioCmd = cmd.startsWith("play ") || cmd.startsWith("random ") || cmd.startsWith("tone ") ||
                    cmd.startsWith("homing ") || cmd == "pwm" || cmd == "ring" || cmd == "busy" ||
                    cmd == "congestion" || cmd == "signal" || cmd == "nosignal";
    if (is80 && audioCmd)
      continue; // skipped on 80 m, as by the fox itself

    if (cmd.startsWith("wait ")) {
      st.op = RPO_WAIT;
      st.b = (uint32_t)ps.ms;
    } else if (cmd.startsWith("play ") || cmd.startsWith("random ") || cmd == "pwm") {
      if (!files)
        return refuse(why, ps.line, cmd, WHY_FILE);
      const RfFile *use = nullptr;
      String reason;
      if (cmd.startsWith("random ")) {
        // Decided now, among the files that may be played.
        String pat = cmd.substring(7);
        pat.trim();
        pat.toLowerCase();
        int dot = pat.lastIndexOf('.');
        if (dot < 0)
          return refuse(why, ps.line, cmd, "random needs a pattern such as *.wav");
        String suffix = pat.substring(dot);
        std::vector<const RfFile *> fit;
        for (size_t k = 0; k < files->size(); k++) {
          String low = (*files)[k].name;
          low.toLowerCase();
          if (low.endsWith(suffix) && audioUnfit((*files)[k]).length() == 0)
            fit.push_back(&(*files)[k]);
        }
        if (fit.empty())
          return refuse(why, ps.line, cmd, "no file on the fox's drive matches that an RF test can play");
        use = fit[pick % fit.size()];
      } else {
        String name = cmd == "pwm" ? String("sample.wav") : cmd.substring(5);
        name.trim();
        while (name.startsWith("/"))
          name = name.substring(1);
        String low = name;
        low.toLowerCase();
        for (size_t k = 0; k < files->size() && !use; k++) {
          String have = (*files)[k].name;
          have.toLowerCase();
          if (have == low)
            use = &(*files)[k];
        }
        if (!use)
          return refuse(why, ps.line, cmd, "that file is not on the fox's drive");
        reason = audioUnfit(*use);
        if (reason.length())
          return refuse(why, ps.line, cmd, reason.c_str());
      }
      if (out.files.size() >= RF_PLAY_MAX_FILES)
        return refuse(why, ps.line, cmd, "more than 16 audio files in one RF test");
      st.op = RPO_PLAY;
      st.a = (uint16_t)out.files.size();
      out.files.push_back(String("/") + use->name);
    } else if (cmd == "ring" || cmd == "busy" || cmd == "congestion") {
      return refuse(why, ps.line, cmd, WHY_PHONE);
    } else if (cmd.startsWith("freq ")) {
      return refuse(why, ps.line, cmd, WHY_FREQ);
    } else if (cmd.startsWith("tone ")) {
      String rest = cmd.substring(5);
      rest.trim();
      int sp = rest.indexOf(' ');
      st.op = RPO_TONE;
      st.a = (uint16_t)rest.substring(0, sp < 0 ? rest.length() : (unsigned)sp).toInt();
      st.b = (uint32_t)ps.ms;
    } else if (cmd.startsWith("homing ")) {
      st.op = RPO_HOMING;
      st.b = (uint32_t)ps.ms;
    } else if (cmd.startsWith("repeat ")) {
      String a = cmd.substring(7);
      a.trim();
      st.op = RPO_REPEAT;
      st.b = (uint32_t)a.toInt();
      // The player keeps this many loops inside each other (radiocw.cpp).
      if (depth >= RF_PROGRAM_MAX_NEST)
        return refuse(why, ps.line, cmd, "too many loops inside each other for an RF test (at most 8)");
      depth++;
    } else if (cmd == "end") {
      st.op = RPO_END;
      if (depth > 0)
        depth--;
    } else if (cmd == "temp" || cmd == "bat") {
      st.op = RPO_TEXT;
      st.a = cmd == "temp" ? 0 : 1;
      if (!(st.a == 0 ? tempOk : batOk))
        return refuse(why, ps.line, cmd, "the fox has no valid reading to send");
    } else if (cmd == "cw0") {
      st.op = RPO_CW0;
    } else if (cmd == "cw1") {
      st.op = RPO_CW1;
    } else if (cmd == "cwmsg" || cmd == "cwmsg1") {
      st.op = RPO_CWMSG;
      st.a = 1;
    } else if (cmd == "cwmsg2") {
      st.op = RPO_CWMSG;
      st.a = 2;
    } else if (cmd == "cwmsg3") {
      st.op = RPO_CWMSG;
      st.a = 3;
    } else if (cmd == "signal") {
      st.op = RPO_SIGNAL;
    } else if (cmd == "nosignal") {
      st.op = RPO_NOSIGNAL;
    } else if (cmd == "id") {
      st.op = RPO_ID;
    } else {
      // The analysis reports these as errors; never reached.
      return refuse(why, ps.line, cmd, "not a payload command");
    }
    out.steps.push_back(st);
  }
  if (out.steps.empty()) {
    why = "the payload has no step that an RF test can send";
    return false;
  }
  return true;
}

// ------------------------------------------------ the bound of an RF test
static bool cwTextMs(const String &text, uint32_t ditMs, uint64_t &ms, const char *what, String &why, uint32_t pauseMs = 0) {
  ms = 0;
  if (text.length() == 0)
    return true; // nothing is sent
  if (text.length() > 255) {
    why = String(what) + " is longer than 255 characters: not sent in an RF test";
    return false;
  }
  long units = morseUnits(text.c_str());
  ms = (uint64_t)(units > 0 ? units : 0) * ditMs;
  if (morseSends(text.c_str()))
    ms += pauseMs;
  return true;
}

static uint32_t ditOf(const Config &running) {
  int wpm = running.cwWPM > 0 ? running.cwWPM : 24; // radioCwDitMs()
  return (uint32_t)(1200 / wpm);
}

// What a step sends in Morse, or nullptr.
static const String *stepText(const RfProgram &p, const Config &running, const RfStep &st) {
  switch (st.op) {
  case RPO_ID: return &running.idCallsign;
  case RPO_CWMSG: return st.a == 2 ? &running.cwMessage2 : st.a == 3 ? &running.cwMessage3 : &running.cwMessage1;
  case RPO_TEXT: return &p.text[st.a ? 1 : 0];
  }
  return nullptr;
}

bool rfStepMs(const RfProgram &p, const Config &running, const RfStep &st, uint64_t &ms, String &why, uint32_t pauseMs) {
  ms = 0;
  uint32_t dit = ditOf(running);
  switch (st.op) {
  case RPO_WAIT:
  case RPO_TONE:
    ms = st.b;
    return true;
  case RPO_HOMING:
    ms = (uint64_t)st.b + 180; // its last 180 ms step may start just before the end
    return true;
  case RPO_ID:
  case RPO_CWMSG:
  case RPO_TEXT:
    return cwTextMs(*stepText(p, running, st), dit, ms, st.op == RPO_ID ? "the callsign" : st.op == RPO_CWMSG ? "a CW message" : "a reading", why, pauseMs);
  case RPO_PLAY:
    if (st.a >= p.fileMs.size() || p.fileMs[st.a] == 0) {
      why = "the length of an audio file of this payload is not known";
      return false;
    }
    ms = p.fileMs[st.a];
    return true;
  default:
    return true; // signal, nosignal, cw0, cw1, repeat, end: no time of their own
  }
}

// The key after a step that took ms, as the player (radiocw.cpp) leaves it.
static void keyAfter(CwKeyState &key, const RfProgram &p, const Config &running, const RfStep &st, uint64_t ms) {
  const String *text = stepText(p, running, st);
  if (text) {
    key.text(text->length() == 0, morseSends(text->c_str()), st.op != RPO_CWMSG, ms);
    return;
  }
  switch (st.op) {
  case RPO_CW0: key.cw0(); break;
  case RPO_CW1: key.cw1(); break;
  case RPO_SIGNAL: key.signal(); break;
  case RPO_NOSIGNAL: key.noSignal(); break;
  case RPO_TONE:
  case RPO_HOMING: key.sound(st.b); return; // (its own time: ms may have a last step on top)
  case RPO_PLAY: key.sound(ms); return;
  }
  key.time(ms);
}

uint32_t rfStepBoundMs(uint64_t naturalMs, bool audioFile) {
  if (naturalMs > RF_BOUND_MAX_MS)
    return RF_BOUND_MAX_MS; // (and nothing below can overflow)
  uint64_t b = audioFile ? naturalMs * 2 + RF_FILE_SLACK_MS : naturalMs + naturalMs / 2 + RF_STEP_SLACK_MS;
  return b > RF_BOUND_MAX_MS ? RF_BOUND_MAX_MS : (uint32_t)b;
}

static bool tooLong(String &why) {
  char b[160];
  snprintf(b, sizeof(b), "this transmission would take longer than the fox can time (its bound would be more than %lu days): nothing is sent",
           (unsigned long)(RF_BOUND_MAX_MS / 86400000UL));
  why = b;
  return false;
}

bool rfProgramBound(const RfProgram &p, const Config &running, RfBound &b, String &why) {
  b = RfBound();
  if (p.fileMs.size() != p.files.size()) {
    why = "the length of an audio file of this payload is not known";
    return false;
  }
  uint64_t natural = 0, bound = 0;
  struct Frame {
    size_t returnPc;
    uint32_t remaining;
  };
  Frame stack[RF_PROGRAM_MAX_NEST];
  int depth = 0;
  size_t pc = 0;
  CwKeyState key(!p.vhf, running.cwVolume, running.cwFreq.toInt());
  const std::vector<RfStep> &steps = p.steps;
  // The loop of the player (radiocw.cpp, playStaged), with times in place
  // of sending. Every step that runs adds at least RF_STEP_SLACK_MS to the
  // bound, so this ends for loops around nothing too.
  while (pc < steps.size() && bound <= RF_BOUND_MAX_MS) {
    const RfStep &st = steps[pc];
    uint64_t ms = 0;
    if (!rfStepMs(p, running, st, ms, why, key.pauseMs(ditOf(running))))
      return false;
    if (ms > RF_BOUND_MAX_MS)
      return tooLong(why);
    keyAfter(key, p, running, st, ms);
    switch (st.op) {
    case RPO_REPEAT:
      if (depth < RF_PROGRAM_MAX_NEST) {
        stack[depth].returnPc = pc;
        stack[depth].remaining = st.b > 1 ? st.b - 1 : 0;
        depth++;
      }
      break;
    case RPO_END:
      if (depth > 0) {
        if (stack[depth - 1].remaining > 0) {
          stack[depth - 1].remaining--;
          pc = stack[depth - 1].returnPc;
        } else {
          depth--;
        }
      }
      break;
    default:
      break;
    }
    natural += ms + RF_STEP_ALLOW_MS;
    bound += rfStepBoundMs(ms, st.op == RPO_PLAY);
    pc++;
  }
  if (bound > RF_BOUND_MAX_MS)
    return tooLong(why);
  b.passMs = (uint32_t)natural; // natural <= bound
  b.seconds = (uint32_t)((bound + 999) / 1000);
  return true;
}

bool rfTestBound(RfTestKind kind, const Config &running, const RfProgram *prog, RfBound &b, String &why) {
  b = RfBound();
  const String *text = nullptr;
  switch (kind) {
  case RFK_ID: text = &running.idCallsign; break;
  case RFK_CWMSG1: text = &running.cwMessage1; break;
  case RFK_CWMSG2: text = &running.cwMessage2; break;
  case RFK_CWMSG3: text = &running.cwMessage3; break;
  case RFK_PAYLOAD:
    if (!prog) {
      why = "no payload was compiled for this test";
      return false;
    }
    return rfProgramBound(*prog, running, b, why);
  default:
    why = rfTestRefusalText(RFR_KIND);
    return false;
  }
  uint64_t ms = 0;
  if (!cwTextMs(*text, ditOf(running), ms, kind == RFK_ID ? "the callsign" : "the CW message", why))
    return false;
  uint64_t bound = rfStepBoundMs(ms, false);
  b.passMs = (uint32_t)ms;
  b.seconds = (uint32_t)((bound + 999) / 1000);
  return true;
}

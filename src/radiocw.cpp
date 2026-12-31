#include "radiocw.h"
#include "config.h"
#include "cw.h"
#include "cwkey.h"
#include "leds.h"
#include "morse.h"
#include "pwm.h"
#include "rfgate.h"
#include "rfprogram.h"
#include "scheduler.h"
#include "txfreq.h"

// Carrier on/off through the gate, the keyed-CW senders (callsign and the
// configured CW messages), and the player of a payload compiled for an RF
// test (rfprogram.h). Everything an RF test runs is in this file and in
// cw.cpp; neither touches the drive, audio files, the frequency, the
// sensors or the schedule, and neither writes to the serial port while an
// RF test runs.

// The key is held down: the carrier on 80 m, a tone on it on 2 m.
static bool keyDown() { return rfCarrierWanted() && (cwKeying() == CW_KEY_OUTPUT || audioToneNow().hz > 0); }

// When a key that was held went up last, for the text that comes next (cwkey.h).
// Said by whatever lets it up, just before. The elements of a text do not count:
// each has its own pause after it.
static bool wasHeld = false;
static uint32_t upSince = 0;
static void noteKeyUp() {
  if (!keyDown())
    return;
  wasHeld = true;
  upSince = millis();
}

// How long a text with something in it waits now, before its first element.
static uint32_t textPauseMs() {
  return cwPauseMs(keyDown(), wasHeld ? (uint32_t)(millis() - upSince) : CW_NOT_HELD, (uint32_t)radioCwDitMs());
}

// 2 m: the carrier went off for a file that was refused, and is due again for what
// is sent next (radiocw.h). Whatever switches the carrier on or off settles it.
static bool held = false;

void radioSignal() {
  held = false;
  rfCarrier(true);
  ledSetState(LED_TX);
}

void radioNoSignal() {
  held = false;
  noteKeyUp();
  rfCarrier(false);
  ledSetState(LED_IDLE);
}

bool radioCarrierDue() { return held || rfCarrierWanted(); }

void radioHold() {
  radioNoSignal();
  held = true;
}

void radioResume() {
  if (held)
    radioSignal();
}

void radioTone(int hz) {
  noteKeyUp();
  audioTone(hz);
}

void radioFileOver(uint32_t quietMs) {
  if (!rfCarrierWanted() || quietMs >= CW_PAUSE_DITS * (uint32_t)radioCwDitMs())
    return;
  wasHeld = true;
  upSince = millis();
}

int radioCwDitMs() {
  int wpm = config.cwWPM > 0 ? config.cwWPM : 24;
  return 1200 / wpm;
}

// 80 m: the carrier is the key, and a text switches it on with its first Morse
// element. The spaces and the characters without a code before that are silent,
// as they are further on in the text. "cw1" is key down until the next text, so a
// text begins with the key up, also one with nothing in it. (Before 2.0.0-rc.20
// "! E" began with 600 ms of carrier, and the pause after "cw1" and an empty
// message was one long carrier.)
// 2 m: the carrier goes on with the text and stays on through a pause; a text
// with nothing in it changes nothing.
// Both: a key that is down when a text begins, or went up only just before, is up
// for a word space first (cwkey.h). Without that the first element was lost in the
// key-down, and ON0FOX went out as MN0FOX. The same after the sound of a "tone" or
// a "homing" (radioTone), and of an audio file (radioFileOver).
void radioText(const String &text) {
  const bool carrierIsKey = cwKeying() == CW_KEY_OUTPUT;
  const bool sends = morseSends(text.c_str());
  const uint32_t pause = sends ? textPauseMs() : 0;
  if (carrierIsKey || (sends && audioToneNow().hz > 0)) {
    noteKeyUp();
    cw(false, config.cwFreq.toInt());
  }
  if (carrierIsKey)
    ledSetState(LED_IDLE);
  if (text.length() == 0)
    return;
  cwSetVolume(config.cwVolume);
  if (carrierIsKey)
    ledSetState(LED_TX);
  else
    radioSignal();
  if (pause)
    cwWait(pause);
  if (sends)
    wasHeld = false;
  const uint32_t before = cwKeyed();
  cw_string_proc(text.c_str(), config.cwFreq.toInt(), radioCwDitMs());
  // Not one element in it ("+" and "!" have no Morse code): nothing was sent.
  if (carrierIsKey && cwKeyed() == before)
    radioNoSignal();
}

// After a text: the carrier as it was before it. On, off, or held (2 m).
static void carrierBack(bool wasOn, bool wasHeld) {
  if (wasOn)
    return;
  radioNoSignal();
  held = wasHeld;
}

void radioSpeak(const String &text) {
  const bool wasOn = rfCarrierWanted(), wasHeld = held;
  radioText(text);
  carrierBack(wasOn, wasHeld);
}

void radioCwMsg(int slot) {
  switch (slot) {
  case 1: radioText(config.cwMessage1); break;
  case 2: radioText(config.cwMessage2); break;
  case 3: radioText(config.cwMessage3); break;
  default: radioText(config.cwMessage1.length() ? config.cwMessage1 : config.cwMessage);
  }
}

void radioCw0() {
  noteKeyUp();
  cwSetVolume(config.cwVolume);
  radioSignal();
  cw(false, config.cwFreq.toInt());
}

void radioCw1() {
  cwSetVolume(config.cwVolume);
  radioSignal();
  cw(true, config.cwFreq.toInt());
}

void radioCwId() {
  if (config.idCallsign.length() == 0) {
    radioText(""); // 80 m: ends a carrier that "cw1" left on, as every text does
    return;
  }
  if (!rfTestQuiet()) {
    Serial.print("CW-ID: ");
    Serial.println(config.idCallsign);
  }
  const bool wasOn = rfCarrierWanted(), wasHeld = held;
  radioText(config.idCallsign);
  // Only an ID that went on the air counts for the ID timer, to its last
  // character: one that the end of the slot cut short is sent again.
  bool sent = !foxAbort() && rfOnAir();
  carrierBack(wasOn, wasHeld);
  if (sent)
    schedulerNoteIDSent();
}


// ------------------------------------------------ a payload in an RF test
static RfProgram staged;

// Where the player is, for the status (2.0.0-rc.17): which step of how
// many, and its kind. Read by the status; it decides nothing.
static RfProgress progress;
static void (*stepFn)() = nullptr;
RfProgress rfTestProgress() { return progress; }
void rfTestStepHook(void (*fn)()) { stepFn = fn; }

static const char *opName(uint8_t op) {
  switch (op) {
  case RPO_WAIT: return "wait";
  case RPO_ID: return "id";
  case RPO_CWMSG: return "cwmsg";
  case RPO_TEXT: return "text";
  case RPO_CW0: return "cw0";
  case RPO_CW1: return "cw1";
  case RPO_SIGNAL: return "signal";
  case RPO_NOSIGNAL: return "nosignal";
  case RPO_TONE: return "tone";
  case RPO_HOMING: return "homing";
  case RPO_REPEAT: return "repeat";
  case RPO_END: return "end";
  case RPO_PLAY: return "play";
  }
  return "";
}

void rfTestStage(const RfProgram &p) {
  staged = p;
  progress = RfProgress();
  progress.steps = (uint16_t)(p.steps.size() > 0xFFFF ? 0xFFFF : p.steps.size());
}
void rfTestUnstage() { staged = RfProgram(); }

// A pause that ends with the test. foxDelay() looks at the gate every few
// milliseconds and serves the web page (Stop, the page reporting in).
static void progWait(uint32_t ms) {
  uint32_t start = millis();
  while (!foxAbort()) {
    uint32_t gone = millis() - start;
    if (gone >= ms)
      return;
    uint32_t left = ms - gone;
    foxDelay(left > 20 ? 20 : left);
  }
}

static void playStaged() {
  const std::vector<RfStep> &steps = staged.steps;
  struct Frame {
    size_t returnPc;
    uint32_t remaining;
  };
  Frame stack[RF_PROGRAM_MAX_NEST];
  int depth = 0;
  // 2 m: the carrier is on when the payload starts, as in the field, and
  // without the tone that a "cw1" of the field payload may have left on the pin:
  // the test's bound and the plan on the page know nothing of that.
  if (staged.vhf) {
    audioIdle();
    radioSignal();
  }
  size_t pc = 0;
  while (pc < steps.size()) {
    // Every step: the gate (Stop, the computer, the bounds), and the web page.
    foxService();
    if (foxAbort())
      break;
    const RfStep &st = steps[pc];
    progress.step = (uint16_t)(pc + 1 > 0xFFFF ? 0xFFFF : pc + 1);
    progress.op = opName(st.op);
    progress.file = (st.op == RPO_PLAY && st.a < staged.files.size()) ? (int)st.a : -1;
    if (stepFn)
      stepFn();
    // The step is named to the gate with its own bound (rfprogram.h): not
    // through by then, and the test is over. A step whose time cannot be
    // told was refused before the test; should one get here, it gets no
    // time at all.
    {
      uint64_t natural = 0;
      String why;
      bool known = rfStepMs(staged, config, st, natural, why, textPauseMs());
      rfTestStep(known ? rfStepBoundMs(natural, st.op == RPO_PLAY) : 1);
      if (foxAbort())
        break;
    }
    switch (st.op) {
    case RPO_WAIT:
      progWait(st.b);
      break;
    case RPO_ID:
      radioCwId();
      break;
    case RPO_CWMSG:
      radioCwMsg(st.a);
      break;
    case RPO_TEXT:
      radioSpeak(staged.text[st.a ? 1 : 0]);
      break;
    case RPO_CW0:
      radioCw0();
      break;
    case RPO_CW1:
      radioCw1();
      break;
    case RPO_SIGNAL:
      radioSignal();
      break;
    case RPO_NOSIGNAL:
      radioNoSignal();
      break;
    case RPO_TONE:
      if (st.b)
        radioTone(st.a);
      progWait(st.b);
      radioTone(0);
      break;
    case RPO_HOMING: {
      uint32_t start = millis();
      bool hi = false;
      while (!foxAbort() && (uint32_t)(millis() - start) < st.b) {
        radioTone(hi ? 1100 : 700);
        foxDelay(180);
        hi = !hi;
      }
      radioTone(0);
      break;
    }
    case RPO_PLAY:
      if (st.a < staged.files.size()) {
        radioPlayFile(staged.files[st.a]);
        // A file that did not play to its end by itself (the sink took
        // nothing, the drive gave less than the file) is a fault, and the
        // test ends as one. Before 2.0.0-rc.16 the pass went on with the
        // next step and ended as "finished".
        AudioEnd how = audioLastEnd();
        if (how != PLAYED_EOF && how != PLAYED_ABORTED && rfPolicy().rfTest())
          rfTestStop(RFT_AUDIO);
      }
      audioIdle();
      break;
    case RPO_REPEAT:
      // Every "repeat" opens a loop, as in payload.cpp: "repeat 1" has an
      // "end" of its own. (Never deeper than this: rfProgramCompile.)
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
    pc++;
  }
  audioIdle();
}

void rfTestPlay() {
  // What the policy granted, and nothing else: no audio file, no retuning
  // and no drive access can be reached from here.
  switch (rfPolicy().rfTestKind()) {
  case RFK_ID:
    radioCwId();
    break;
  case RFK_CWMSG1:
    radioCwMsg(1);
    break;
  case RFK_CWMSG2:
    radioCwMsg(2);
    break;
  case RFK_CWMSG3:
    radioCwMsg(3);
    break;
  case RFK_PAYLOAD:
    playStaged();
    break;
  default:
    break;
  }
  radioNoSignal();
}

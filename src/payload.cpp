#include "txfreq.h"
#include "payload.h"
#include "band.h"
#include "config.h"
#include "cw.h"
#include "rfgate.h"
#include "storage.h"
#include "leds.h"
#include "mod.h"
#include "numfmt.h"
#include "pots.h"
#include "pwm.h"
#include "radiocw.h"
#include "rtttl.h"
#include "scheduler.h"
#include "sensors.h"
#include "si5351.h"
#include <FatFS.h>
#include <vector>

extern Si5351 si5351;

static bool ignoreSchedule = false;

void payloadIgnoreSchedule(bool on) { ignoreSchedule = on; }

// The payload goes on while its slot and window last; a test, and a command
// typed on the serial port, run regardless of the schedule, until they are
// stopped or out of time.
// foxAbort(): the test or the run (rfgate.h) is over. The players, the keyer
// and the telephone tones ask that too, so a long command ends with the slot
// as well, not at the next line of the payload.
static bool keepGoing() {
  if (foxAbort())
    return false;
  return ignoreSchedule || schedulerShouldTx();
}

// The fox's own callsign, when it is due: between two steps, and inside a "wait"
// and a "tone". What it interrupts goes on after it (2.0.0-rc.20): the key that
// "cw1" holds down, and the tone. Before, the rest of the step was silent.
static void idWhenDue() {
  if (!schedulerIDDue() || !rfOnAir())
    return;
  const bool keyDown = cwKeying() == CW_KEY_OUTPUT && rfCarrierWanted(); // 80 m
  const AudioTone tone = audioToneNow();                                 // 2 m, "cw1" and "tone" alike
  radioCwId();
  if (!keepGoing())
    return;
  if (keyDown)
    radioCw1();
  else if (tone.hz > 0)
    audioTone(tone.hz, tone.duty1024);
}

void payloadWaitMs(unsigned long ms) {
  unsigned long target = millis() + ms;
  while ((long)(target - millis()) > 0) {
    foxDelay(20);
    schedulerTick();
    ledTick();
    foxService();
    idWhenDue();
    if (!keepGoing())
      break;
  }
}

static void doTone(int hz, int ms) {
  if (ms > 0)
    radioTone(hz);
  payloadWaitMs(ms);
  radioTone(0);
}

static void doHoming(int sec) {
  unsigned long end = millis() + (unsigned long)sec * 1000UL;
  bool hi = false;
  while ((long)(end - millis()) > 0 && keepGoing()) {
    radioTone(hi ? 1100 : 700);
    foxDelay(180);
    hi = !hi;
    schedulerTick();
    ledTick();
    foxService();
  }
  radioTone(0);
}

static void doTemp() {
  char buf[24];
  if (!fmtTempCw(buf, sizeof(buf), readTemp())) {
    Serial.println("Temp: no usable reading, nothing sent");
    radioText(""); // 80 m: "cw1" ends here all the same
    return;
  }
  Serial.print("Temp: ");
  Serial.println(buf);
  radioSpeak(String(buf));
}

static void doBat() {
  char buf[24];
  if (!fmtBatCw(buf, sizeof(buf), readBattery())) {
    Serial.println("Bat: no usable reading, nothing sent");
    radioText("");
    return;
  }
  Serial.print("Bat: ");
  Serial.println(buf);
  radioSpeak(String(buf));
}

static String pickRandomMatching(const String &suffixLower) {
  if (!storageMine())
    return String();
  int count = 0;
  Dir d = FatFS.openDir("/");
  while (d.next()) {
    String n = d.fileName();
    String low = n;
    low.toLowerCase();
    if (low.endsWith(suffixLower))
      count++;
  }
  if (count == 0)
    return String();
  long pick = random(count);
  int i = 0;
  Dir d2 = FatFS.openDir("/");
  while (d2.next()) {
    String n = d2.fileName();
    String low = n;
    low.toLowerCase();
    if (low.endsWith(suffixLower)) {
      if (i == pick)
        return n;
      i++;
    }
  }
  return String();
}

static void doPlay(const String &nameRaw) {
  String name = nameRaw;
  name.trim();
  String path = name.startsWith("/") ? name : "/" + name;
  String low = path;
  low.toLowerCase();
  Serial.print("Play: ");
  Serial.println(path);
  if (!storageMine()) {
    Serial.println("the computer holds the SMARTFOX drive - nothing played");
    return;
  }
  if (low.endsWith(".wav"))
    playWAV(path.c_str());
  else if (low.endsWith(".rtttl") || low.endsWith(".rtx"))
    playRTTTL(path.c_str());
  else if (low.endsWith(".mod")) {
    const bool carrier = radioCarrierDue();
    playMOD(path.c_str());
    // Refused, and the carrier is off (mod.cpp): what is sent next has it back.
    if (carrier && !rfCarrierWanted())
      radioHold();
  } else
    Serial.println("Unknown file extension (use .wav, .rtttl, or .mod)");
}

static void doRandom(const String &patternRaw) {
  String pat = patternRaw;
  pat.trim();
  pat.toLowerCase();
  String suffix;
  int dot = pat.lastIndexOf('.');
  if (dot < 0) {
    Serial.println("random: need pattern like *.wav or *.rtttl");
    return;
  }
  suffix = pat.substring(dot);
  String picked = pickRandomMatching(suffix);
  if (picked.length() == 0) {
    Serial.print("random: no matches for ");
    Serial.println(suffix);
    return;
  }
  Serial.print("random -> ");
  Serial.println(picked);
  doPlay(picked);
}

static void doFreq(const String &mhzStr) {
  double mhz = mhzStr.toFloat();
  if (mhz <= 0)
    return;
  if (!freqInAnyBand(mhz)) {
    Serial.print("freq: outside the amateur bands, ignored: ");
    Serial.println(mhzStr);
    return;
  }
  // The frequency outlives the code that sets it. What runs without RF may be
  // a text from the web page that nobody has saved: the fox would go out on
  // its frequency afterwards.
  if (rfWithoutRf()) {
    Serial.print("Freq (running without RF, not tuned): ");
    Serial.print(mhz, 4);
    Serial.println(" MHz");
    return;
  }
  if (!rfHwTune(mhzTextToCentiHz(mhzStr))) {
    Serial.print("freq: with the correction this would be asked for outside the band, ignored: ");
    Serial.println(mhzStr);
    return;
  }
  Serial.print("Freq -> ");
  Serial.print(mhz, 4);
  Serial.println(" MHz");
}

static std::vector<String> tokenize(const char *payload) {
  std::vector<String> out;
  String cur;
  while (*payload) {
    if (*payload == '\n') {
      out.push_back(cur);
      cur = "";
    } else {
      cur += *payload;
    }
    payload++;
  }
  if (cur.length() > 0)
    out.push_back(cur);

  std::vector<String> clean;
  for (auto &line : out) {
    int hash = line.indexOf('#');
    if (hash >= 0)
      line = line.substring(0, hash);
    line.trim();
    if (line.length() > 0)
      clean.push_back(line);
  }
  return clean;
}

void runPayload(const char *payload) {
  if (!payload || !*payload)
    return;
  std::vector<String> lines = tokenize(payload);
  if (lines.empty())
    return;

  struct Frame {
    int returnPc;
    int remaining;
  };
  std::vector<Frame> stack;

  int pc = 0;
  while (pc < (int)lines.size()) {
    schedulerTick();
    ledTick();
    foxService();
    if (!keepGoing()) {
      radioNoSignal();
      return;
    }
    idWhenDue();

    String &cmd = lines[pc];

    // Skip audio-playback and signal-gating commands on 80M (HF CW): no PWM
    // audio chain, and cw() already keys the carrier directly.
    bool is80 = (bandDetected() == BAND_80M);
    bool audioCmd = cmd.startsWith("play ") || cmd.startsWith("random ") ||
                    cmd.startsWith("tone ") || cmd.startsWith("homing ") ||
                    cmd == "pwm" || cmd == "ring" || cmd == "busy" ||
                    cmd == "congestion" || cmd == "signal" || cmd == "nosignal";
    if (is80 && audioCmd) {
      Serial.print("[80M] skipping audio/signal cmd: ");
      Serial.println(cmd);
      pc++;
      continue;
    }

    // A MOD that was refused has switched the carrier off (doPlay). The step after
    // it has it back, as it was before that file. A file has it back when it plays
    // (pwm.cpp) and not before: a payload of nothing but refused files does not hold
    // a carrier.
    const bool file = cmd.startsWith("play ") || cmd.startsWith("random ") || cmd == "pwm";
    const bool sendsNothing = cmd.startsWith("freq ") || cmd.startsWith("repeat ") || cmd == "end" || cmd == "nosignal";
    if (!file && !sendsNothing)
      radioResume();

    if (cmd.startsWith("wait ")) {
      payloadWaitMs((unsigned long)cmd.substring(5).toInt() * 1000UL);
    } else if (cmd.startsWith("play ")) {
      doPlay(cmd.substring(5));
    } else if (cmd.startsWith("random ")) {
      doRandom(cmd.substring(7));
    } else if (cmd.startsWith("tone ")) {
      String rest = cmd.substring(5);
      rest.trim();
      int sp = rest.indexOf(' ');
      int hz = rest.substring(0, sp < 0 ? rest.length() : sp).toInt();
      int ms = sp < 0 ? 200 : rest.substring(sp + 1).toInt();
      doTone(hz, ms);
    } else if (cmd.startsWith("homing ")) {
      doHoming(cmd.substring(7).toInt());
    } else if (cmd.startsWith("freq ")) {
      doFreq(cmd.substring(5));
    } else if (cmd.startsWith("repeat ")) {
      // Every "repeat" opens a loop, "repeat 1" too: its "end" is its own
      // and not the one of the loop around it.
      int n = cmd.substring(7).toInt();
      stack.push_back({pc, n > 1 ? n - 1 : 0});
    } else if (cmd == "end") {
      if (!stack.empty()) {
        Frame &top = stack.back();
        if (top.remaining > 0) {
          top.remaining--;
          pc = top.returnPc;
        } else {
          stack.pop_back();
        }
      }
    } else if (cmd == "temp") {
      doTemp();
    } else if (cmd == "bat") {
      doBat();
    } else if (cmd == "pwm") {
      playPWM();
    } else if (cmd == "ring") {
      ring(5);
      audioIdle();
    } else if (cmd == "busy") {
      busy(5);
      audioIdle();
    } else if (cmd == "congestion") {
      congestion(5);
      audioIdle();
    } else if (cmd == "cw0") {
      radioCw0();
    } else if (cmd == "cw1") {
      radioCw1();
    } else if (cmd == "cwmsg" || cmd == "cwmsg1") {
      radioCwMsg(1);
    } else if (cmd == "cwmsg2") {
      radioCwMsg(2);
    } else if (cmd == "cwmsg3") {
      radioCwMsg(3);
    } else if (cmd == "signal") {
      radioSignal();
    } else if (cmd == "nosignal") {
      radioNoSignal();
    } else if (cmd == "id") {
      radioCwId();
    } else {
      Serial.print("Unknown command: ");
      Serial.println(cmd);
    }

    pc++;
  }
}

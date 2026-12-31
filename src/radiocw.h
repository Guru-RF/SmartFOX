#pragma once
#include <Arduino.h>

void radioSignal();
void radioNoSignal();
// 2 m: a MOD that is refused switches the carrier off (mod.cpp): nothing is sent for
// it. What the payload sends next, in this pass or a later one, has the carrier as it
// was before that file. (2.0.0-rc.20)
//   radioHold()        off, and due again for what is sent next
//   radioResume()      something is sent now: on again, if it was held
//   radioCarrierDue()  on, or held
// radioSignal() and radioNoSignal() settle it. Every run ends with radioNoSignal(), so
// nothing that was held outlives a run.
void radioHold();
void radioResume();
bool radioCarrierDue();
// The sound of "tone" and "homing" (2 m), on the carrier as it is. 0: it is over, and
// a tone that "cw1" left on with it. Morse right after it begins with a pause, as
// after a key-down (cwkey.h).
void radioTone(int hz);
// The same for an audio file that was heard (2 m): it is over now (pwm.cpp says so for
// every player). quietMs: the silence at its end. When that is a word space by itself,
// Morse after it stands alone and begins at once.
void radioFileOver(uint32_t quietMs);
// A text in Morse, with the carrier it needs, for every payload step and serial
// command that sends one, and for the fox's own words. An empty text on 80 m still
// ends a carrier that "cw1" left on; on 2 m it does nothing. After a key-down the
// text begins with a pause (cwkey.h).
void radioText(const String &text);
// The same for a reading ("temp", "bat"), in the field and in an RF test: a carrier
// that was off before it is off again after it.
void radioSpeak(const String &text);
void radioCwMsg(int slot);
void radioCw0();
void radioCw1();
void radioCwId();
int radioCwDitMs();
#include "rfprogram.h"
// The payload an RF test of kind "payload" will send: compiled before the
// test is asked for (rfprogram.h), played by rfTestPlay(). Cleared when
// the test is over.
void rfTestStage(const RfProgram &p);
void rfTestUnstage();
// Plays the RF test the policy has granted (rfPolicy().rfTestKind()):
// callsign, one of the three CW messages, or the staged payload. Nothing
// when none is granted.
void rfTestPlay();
// One audio file of a staged payload ("/name"; checked before the test).
// In the firmware: src/audiofile.cpp. Returns when the file is over or the
// test is.
void radioPlayFile(const String &path);

// Where the player of an RF test's payload is (2.0.0-rc.17): the step it
// started last (1..steps; 0: none yet, or not a payload), that step's kind
// and, for "play", which of the staged files (-1: none). After the test:
// where it was when it ended. For the status only.
struct RfProgress {
  uint16_t step = 0, steps = 0;
  const char *op = "";
  int file = -1;
};
RfProgress rfTestProgress();
// Called at the start of every step (the fox: notes the free memory).
void rfTestStepHook(void (*fn)());

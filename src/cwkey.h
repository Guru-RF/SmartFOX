#pragma once
#include <stdint.h>

// The pause before a text in Morse (2.0.0-rc.20). Pure logic, no hardware.
//
// "cw1" holds the key down: the carrier on 80 m, a tone on it on 2 m. The sound of
// "tone", "homing" and an audio file (2 m) is the same, and ends by itself. A text
// that began while the key was down, or the moment it went up, lost its first element
// in that key-down: ON0FOX was heard as MN0FOX. Such a text now begins after a word
// space with the key up. A text that follows anything else begins at once, as it
// always did: after another text, a "wait", a sound with the carrier off, a file that
// ends in silence (radiocw.h, radioFileOver).

static const uint32_t CW_PAUSE_DITS = 7; // (between two words of one text the keyer leaves 9)
static const uint64_t CW_NOT_HELD = ~(uint64_t)0;

// down: the key is held now. upMs: how long ago a held key went up; CW_NOT_HELD:
// none did. After one dit of silence an element stands by itself, and the text is
// left alone ("cw0" and "wait 1" before it).
inline uint32_t cwPauseMs(bool down, uint64_t upMs, uint32_t ditMs) {
  const uint32_t pause = CW_PAUSE_DITS * ditMs;
  if (down)
    return pause;
  return upMs < ditMs ? pause - (uint32_t)upMs : 0;
}

// The key as the steps of a payload leave it, followed without sending them: for
// what works out how long a payload takes (rfprogram.cpp: the bound of an RF test,
// payloadcheck.cpp: the plan on the page). The senders do not use this: radiocw.cpp
// looks at the carrier and the tone as they are.
struct CwKeyState {
  bool is80;
  bool sounds;                 // 2 m: "cw1" makes a tone (not with cwVolume 0)
  bool carrier;                // 2 m: on when a pass starts
  bool tone = false;           // 2 m: "cw1" has its tone on, with a carrier or without
  uint64_t upMs = CW_NOT_HELD; // since a held key went up

  CwKeyState(bool on80, int volume, long hz) : is80(on80), sounds(volume > 0 && hz > 0), carrier(!on80) {}

  bool down() const { return carrier && (is80 || tone); }
  uint32_t pauseMs(uint32_t ditMs) const { return cwPauseMs(down(), upMs, ditMs); }
  void time(uint64_t ms) {
    if (upMs != CW_NOT_HELD)
      upMs += ms;
  }

  void cw1() {
    carrier = true;
    tone = sounds;
  }
  void cw0() {
    letUp();
    carrier = !is80;
    tone = false;
  }
  void signal() { carrier = true; }
  void noSignal() {
    letUp();
    carrier = false;
  }
  // "tone", "homing": a sound of ms in the place of the tone. Its end is a key that
  // goes up. With the carrier off it was silence, and so is one of no length.
  void sound(uint64_t ms) {
    letUp();
    tone = false;
    time(ms);
    if (carrier && ms > 0)
      upMs = 0;
  }
  // The telephone tones: the same, but there is a silence after every beep, and a text
  // after the last one begins at once.
  void audio() { tone = false; }
  // A file of which only this is known: it plays, for longer than a dit. (Whether it
  // ends in silence is not known here: the pause after it is counted.)
  void file() {
    tone = false;
    upMs = carrier ? 0 : CW_NOT_HELD;
  }
  // sends: there is at least one Morse element in it (morseSends).
  // back: a carrier that was off before the text is off again after it (2 m).
  // ms: how long it takes. With nothing but spaces in it that counts: on 80 m the
  // key goes up as it begins, on 2 m a tone goes on to its end.
  void text(bool empty, bool sends, bool back, uint64_t ms) {
    const bool was = carrier;
    if (is80) {
      letUp();
      carrier = false;
    } else if (!empty) {
      carrier = true;
      if (sends)
        tone = false;
    }
    time(ms);
    if (!is80 && back && !was)
      noSignal();
    if (sends)
      upMs = CW_NOT_HELD;
  }

private:
  void letUp() {
    if (down())
      upMs = 0;
  }
};

#pragma once
#include <Arduino.h>
#include <ctype.h>

// How long an audio file plays (2.0.0-rc.15). Pure arithmetic and the RTTTL
// reader itself: the fox's RTTTL player (rtttl.cpp) plays from these same
// functions, so the time worked out before an RF test is the time of the
// notes the player will send. Built on the host as well.

// A WAV: 16-bit mono samples at the file's own rate, plus the sink's last
// buffers. dataBytes: what the player will read (never more than the file
// holds). rate: 4000..48000 (wavCheck).
static inline uint64_t wavDurationMs(uint32_t rate, uint32_t dataBytes) {
  if (rate == 0)
    return 0;
  uint64_t samples = dataBytes / 2;
  return (samples * 1000 + rate - 1) / rate + 250;
}

// A MOD: the player's own count of samples for the song, at its rate.
static inline uint64_t modDurationMs(long samples, uint32_t rate) {
  if (samples <= 0 || rate == 0)
    return 0;
  return ((uint64_t)samples * 1000 + rate - 1) / rate + 250;
}

// ---- RTTTL
// Octave-4 frequencies (Hz), indexed C, C#, D, D#, E, F, F#, G, G#, A, A#, B.
static const uint16_t RTTTL_OCT4[12] = {262, 277, 294, 311, 330, 349, 370, 392, 415, 440, 466, 494};

static inline int rtttlNoteFreq(char base, bool sharp, int octave) {
  int idx;
  switch (base) {
    case 'c': idx = sharp ? 1 : 0; break;
    case 'd': idx = sharp ? 3 : 2; break;
    case 'e': idx = 4; break;
    case 'f': idx = sharp ? 6 : 5; break;
    case 'g': idx = sharp ? 8 : 7; break;
    case 'a': idx = sharp ? 10 : 9; break;
    case 'b': idx = 11; break;
    default: return 0;
  }
  int f = RTTTL_OCT4[idx];
  int shift = octave - 4;
  if (shift >= 0) f <<= shift;
  else            f >>= -shift;
  return f;
}

static inline void rtttlSkipWS(const char *&p) {
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
    p++;
}

struct RtttlTune {
  String notes;      // the note list, lower case
  int defDur = 4, defOct = 6, bpm = 63;
  long wholeMs = 0;  // a whole note
};

// The text of a tune file (name:settings:notes). False: no header.
// Numbers are capped at 9999 (a longer run of digits used to overflow).
static inline bool rtttlOpen(String s, RtttlTune &t) {
  t = RtttlTune();
  s.trim();
  if (s.length() == 0)
    return false;
  s.toLowerCase();
  int c1 = s.indexOf(':');
  int c2 = s.indexOf(':', c1 + 1);
  if (c1 < 0 || c2 < 0)
    return false;
  String defaults = s.substring(c1 + 1, c2);
  t.notes = s.substring(c2 + 1);
  int pos = 0;
  while (pos < (int)defaults.length()) {
    int eq = defaults.indexOf('=', pos);
    int end = defaults.indexOf(',', pos);
    if (end < 0) end = defaults.length();
    if (eq > pos && eq < end) {
      char key = defaults.charAt(pos);
      long val = defaults.substring(eq + 1, end).toInt();
      if (val > 9999) val = 9999;
      if (val > 0) {
        if (key == 'd') t.defDur = (int)val;
        else if (key == 'o') t.defOct = (int)val;
        else if (key == 'b') t.bpm = (int)val;
      }
    }
    pos = end + 1;
  }
  t.wholeMs = 60000L * 4L / (t.bpm > 0 ? t.bpm : 63);
  return true;
}

// A file with more than one tune (2.0.0-rc.18): each line that has a header
// of its own (name:settings:notes) is a tune, played after the one before
// it with its own settings. Lines without one belong to the tune above
// them, as before. Until rc.17 everything after the first header was read
// as notes: the next tune's name and settings as notes and pauses, and its
// notes at the first tune's tempo (data/doom-map.rtttl is such a file).
// 'pos' starts at 0. False: no tune left.
static inline bool rtttlNextTune(const String &text, int &pos, String &tune) {
  tune = "";
  int colons = 0, len = (int)text.length();
  while (pos < len) {
    int end = text.indexOf('\n', pos);
    if (end < 0)
      end = len;
    int lineColons = 0;
    for (int i = pos; i < end; i++)
      if (text.charAt(i) == ':')
        lineColons++;
    if (colons >= 2 && lineColons >= 2)
      break; // the next tune's own line
    tune += text.substring(pos, end);
    tune += '\n';
    colons += lineColons;
    pos = end + 1;
  }
  tune.trim();
  return tune.length() > 0;
}

// The next note at p. False: the list is at its end. hz 0: a pause.
static inline bool rtttlNext(const char *&p, const RtttlTune &t, long &noteMs, int &hz) {
  rtttlSkipWS(p);
  if (!*p) return false;

  int dur = t.defDur;
  if (isdigit((unsigned char)*p)) {
    dur = 0;
    while (isdigit((unsigned char)*p)) {
      if (dur < 10000)
        dur = dur * 10 + (*p - '0');
      p++;
    }
    if (dur <= 0) dur = t.defDur;
  }

  rtttlSkipWS(p);
  char base = *p;
  if (!base) return false;
  p++;

  bool sharp = false;
  if (*p == '#') { sharp = true; p++; }

  bool dotted = false;
  if (*p == '.') { dotted = true; p++; }

  int oct = t.defOct;
  if (isdigit((unsigned char)*p)) {
    oct = *p - '0';
    p++;
  }

  // A few RTTTLs put the dot after the octave.
  if (*p == '.') { dotted = true; p++; }

  rtttlSkipWS(p);
  if (*p == ',') p++;

  noteMs = t.wholeMs / dur;
  if (dotted) noteMs = noteMs * 3 / 2;

  hz = (base == 'p') ? 0 : rtttlNoteFreq(base, sharp, oct);
  return true;
}

// ---- RTTTL as sound (2.0.0-rc.18)
// A note is a sine wave written to the audio sink, sample by sample, like a
// WAV or a MOD: it fades in and out over 4 ms and never exceeds 0.9 of full
// scale. Until rc.17 a note was the pin's PWM switched to the note's
// frequency at half duty: a 3.3 V square wave, switched on and off hard,
// with a fundamental 2.1 dB above anything a full-scale sine can be and a
// third harmonic 9.5 dB under it. The browser preview makes the same
// samples from the same integers (web/preview.js; test/host/preview_check.js
// compares them one by one).
static const uint32_t RTTTL_RATE = 32000; // samples a second: 32 a millisecond
static const int RTTTL_PEAK = 29491;      // 0.9 of full scale
static const int RTTTL_FADE = 128;        // samples of fade at each end: 4 ms
// A quarter of a sine wave: round(32767 * sin(pi/2 * i/256)).
static const int16_t RTTTL_QSINE[257] = {
    0, 201, 402, 603, 804, 1005, 1206, 1407, 1608, 1809, 2009, 2210, 2410, 2611, 2811, 3012,
    3212, 3412, 3612, 3811, 4011, 4210, 4410, 4609, 4808, 5007, 5205, 5404, 5602, 5800, 5998, 6195,
    6393, 6590, 6786, 6983, 7179, 7375, 7571, 7767, 7962, 8157, 8351, 8545, 8739, 8933, 9126, 9319,
    9512, 9704, 9896, 10087, 10278, 10469, 10659, 10849, 11039, 11228, 11417, 11605, 11793, 11980, 12167, 12353,
    12539, 12725, 12910, 13094, 13279, 13462, 13645, 13828, 14010, 14191, 14372, 14553, 14732, 14912, 15090, 15269,
    15446, 15623, 15800, 15976, 16151, 16325, 16499, 16673, 16846, 17018, 17189, 17360, 17530, 17700, 17869, 18037,
    18204, 18371, 18537, 18703, 18868, 19032, 19195, 19357, 19519, 19680, 19841, 20000, 20159, 20317, 20475, 20631,
    20787, 20942, 21096, 21250, 21403, 21554, 21705, 21856, 22005, 22154, 22301, 22448, 22594, 22739, 22884, 23027,
    23170, 23311, 23452, 23592, 23731, 23870, 24007, 24143, 24279, 24413, 24547, 24680, 24811, 24942, 25072, 25201,
    25329, 25456, 25582, 25708, 25832, 25955, 26077, 26198, 26319, 26438, 26556, 26674, 26790, 26905, 27019, 27133,
    27245, 27356, 27466, 27575, 27683, 27790, 27896, 28001, 28105, 28208, 28310, 28411, 28510, 28609, 28706, 28803,
    28898, 28992, 29085, 29177, 29268, 29358, 29447, 29534, 29621, 29706, 29791, 29874, 29956, 30037, 30117, 30195,
    30273, 30349, 30424, 30498, 30571, 30643, 30714, 30783, 30852, 30919, 30985, 31050, 31113, 31176, 31237, 31297,
    31356, 31414, 31470, 31526, 31580, 31633, 31685, 31736, 31785, 31833, 31880, 31926, 31971, 32014, 32057, 32098,
    32137, 32176, 32213, 32250, 32285, 32318, 32351, 32382, 32412, 32441, 32469, 32495, 32521, 32545, 32567, 32589,
    32609, 32628, 32646, 32663, 32678, 32692, 32705, 32717, 32728, 32737, 32745, 32752, 32757, 32761, 32765, 32766,
    32767,
};
// A sine of 1024 steps a cycle, -32767..32767.
static inline int rtttlSine(uint32_t i) {
  i &= 1023;
  int q = (int)(i & 255);
  switch (i >> 8) {
    case 0: return RTTTL_QSINE[q];
    case 1: return RTTTL_QSINE[256 - q];
    case 2: return -RTTTL_QSINE[q];
    default: return -RTTTL_QSINE[256 - q];
  }
}

struct RtttlVoice {
  uint32_t phase = 0, inc = 0;
  long n = 0, at = 0; // samples of tone, and how many were made
  long fade = 0;
};
// A note of 'hz' sounding for 'samples' samples, from its zero crossing.
static inline void rtttlVoiceStart(RtttlVoice &v, int hz, long samples) {
  v.phase = 0;
  v.inc = (uint32_t)((((uint64_t)(hz > 0 ? hz : 0) << 32) + RTTTL_RATE / 2) / RTTTL_RATE);
  v.n = samples > 0 ? samples : 0;
  v.at = 0;
  v.fade = v.n / 2 < RTTTL_FADE ? v.n / 2 : RTTTL_FADE;
}
// The next sample of the note; 0 once it is through.
static inline int16_t rtttlVoiceNext(RtttlVoice &v) {
  if (v.at >= v.n)
    return 0;
  uint32_t idx = v.phase >> 22, frac = (v.phase >> 10) & 0xFFF;
  int s0 = rtttlSine(idx), s1 = rtttlSine(idx + 1);
  int s = s0 + (((s1 - s0) * (int)frac) >> 12);
  // raised cosine at both ends: 0 at the first and after the last sample
  long k = v.at < v.fade ? v.at : (v.n - v.at <= v.fade ? v.n - v.at : -1);
  int amp = RTTTL_PEAK;
  if (k >= 0 && v.fade > 0) {
    int e = (32767 - rtttlSine(256 + (uint32_t)(k * 512 / v.fade))) >> 1; // 0..32767
    amp = (RTTTL_PEAK * e) >> 15;
  }
  v.phase += v.inc;
  v.at++;
  return (int16_t)((s * amp) >> 15);
}
// What a note of 'noteMs' is made of: sounding samples, then silent ones
// (15/16 and 1/16, as before; a pause is all silent).
static inline void rtttlNoteSamples(long noteMs, int hz, long &tone, long &all) {
  if (noteMs < 0)
    noteMs = 0;
  all = noteMs * (long)(RTTTL_RATE / 1000);
  tone = hz > 0 ? (noteMs - (noteMs >> 4)) * (long)(RTTTL_RATE / 1000) : 0;
}

// All notes of a file's tunes, one after the other. False: not a tune.
static inline bool rtttlDurationMs(const String &text, uint64_t &ms) {
  ms = 0;
  int pos = 0, tunes = 0;
  String one;
  while (rtttlNextTune(text, pos, one)) {
    RtttlTune t;
    if (!rtttlOpen(one, t))
      return false;
    tunes++;
    const char *p = t.notes.c_str();
    long noteMs = 0;
    int hz = 0;
    while (rtttlNext(p, t, noteMs, hz))
      ms += (uint64_t)(noteMs > 0 ? noteMs : 0);
  }
  return tunes > 0;
}

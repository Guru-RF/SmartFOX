#pragma once
#include "config.h"
#include "rfpolicy.h"
#include <vector>

// A payload as an RF test may send it. Pure logic, no hardware.
//
// The payload interpreter (payload.cpp) reads files, decodes audio and
// retunes the radio chip: steps whose time to switch the transmitter off has
// not been proven. An RF test therefore never runs the interpreter. The
// payload text is compiled here, before any RF, into a list of steps of
// these kinds only, and src/radiocw.cpp plays that list:
//
//   id, cwmsg, cwmsg1..3   keyed CW (callsign, the CW messages)
//   temp, bat              keyed CW; the reading is taken before the test
//   cw0, cw1               carrier with tone off / on
//   signal, nosignal       carrier on / off (2 m)
//   tone, homing           a tone on the carrier (2 m)
//   wait                   a pause
//   repeat ... end         loops
//
//   play, random, pwm      an audio file on the fox's drive (2 m; since
//                          2.0.0-rc.12, with the drive's file list given)
//
// Anything else in the text - freq (retuning), ring, busy, congestion, an
// audio file that is missing or unfit - makes the whole payload "not for an
// RF test", with the step and the reason; nothing of it is sent. On 80 m
// the audio and carrier commands are left out, exactly as the fox itself
// skips them there.

enum RfOp : uint8_t {
  RPO_WAIT,     // b: milliseconds
  RPO_ID,
  RPO_CWMSG,    // a: 1..3
  RPO_TEXT,     // a: 0 = temp, 1 = bat (RfProgram::text)
  RPO_CW0,
  RPO_CW1,
  RPO_SIGNAL,
  RPO_NOSIGNAL,
  RPO_TONE,     // a: Hz, b: milliseconds
  RPO_HOMING,   // b: milliseconds
  RPO_REPEAT,   // b: times
  RPO_END,
  RPO_PLAY,     // a: index into RfProgram::files (2 m)
};

#define RF_PROGRAM_MAX_NEST 8 // "repeat" inside "repeat"; more is refused

struct RfStep {
  uint8_t op;
  uint16_t a;
  uint32_t b;
};

struct RfProgram {
  std::vector<RfStep> steps;
  String text[2];   // what "temp" and "bat" send
  bool vhf = false; // 2 m: the pass starts with the carrier on, as in the field
  std::vector<String> files; // audio files the pass plays ("/name"), each checked before the test
  // For a full pass (rfProgramPassMs): how long each of 'files' plays, in ms,
  // as the fox read it from the file itself. Empty for a timed test.
  std::vector<uint64_t> fileMs;
};

// A file on the fox's drive, as the compiler needs it.
struct RfFile {
  String name;
  uint32_t size;
};
// Limits for an audio file in an RF test.
static const uint32_t RF_PLAY_MOD_MAX = 200000;  // a MOD is held in memory whole
static const uint32_t RF_PLAY_RTTTL_MAX = 4096;  // an RTTTL tune is read whole
static const uint32_t RF_PLAY_MAX_FILES = 16;    // play/random steps in one payload

// False: 'why' says which step cannot be sent in an RF test and why (or what
// is wrong with the payload). Steps are counted as the page counts them:
// the lines of 'payload', which has no comment and no empty lines. tempC / batV: the readings "temp" and "bat"
// will send.
//
// files: what is on the fox's drive (2.0.0-rc.12). With it "play", "random"
// and "pwm" compile on 2 m: the file must be there, be a .wav, .rtttl/.rtx or
// .mod, and be within the limits above; "random" is decided here (pick
// chooses among the matches), so the test plays exactly what was checked.
// Without it (nullptr) those steps are refused, as before.
bool rfProgramCompile(const String &payload, const Config &running, BandMode band, float tempC, float batV,
                      RfProgram &out, String &why, const std::vector<RfFile> *files = nullptr, uint32_t pick = 0);

// One audio file of the fox's drive as an RF test (2.0.0-rc.17, "Transmit"
// on the Audio files page): the carrier, that one file, once, and nothing
// else. 2 m only. 'name' must be, character for character, the name of a
// file in 'files' (the drive's own list): no path, no pattern, no other
// spelling; and that file must be one an RF test may play (as for "play"
// in a payload). No payload text is involved and none is read or written.
// False: 'why'; out is empty.
bool rfProgramForFile(const String &name, BandMode band, const std::vector<RfFile> &files, RfProgram &out, String &why);

// ---- the bound of an RF test (2.0.0-rc.16)
// An RF test is one finite transmission, sent to its own end. What ends it
// when something goes wrong is not a length somebody chose: it is worked
// out here, before anything is sent, from what will be sent.
//
// Every step has a natural time: Morse at the running speed, the pause or
// tone as written, an audio file's length as the fox read it from the file
// itself (RfProgram::fileMs). The step's bound is that time and a margin:
//
//   keyed CW, pauses, tones   half as long again, and RF_STEP_SLACK_MS
//   an audio file             twice as long, and RF_FILE_SLACK_MS
//
// The margins are for what was not measured on a fox: the web page being
// served between Morse elements, a decoder that falls behind its sample
// rate. A step that is not through within its bound ends the test
// (RFT_STALLED); the player names each step to the gate as it starts it.
// The bound of the whole test is the sum of the bounds of the steps one
// pass runs, loops included: a pass that makes progress step by step cannot
// reach it. More than RF_BOUND_MAX_MS: refused, nothing is cut to fit.
static const uint32_t RF_STEP_ALLOW_MS = 5;    // a step that sends nothing still takes a moment
static const uint32_t RF_STEP_SLACK_MS = 3000;
static const uint32_t RF_FILE_SLACK_MS = 5000;

// The natural time of one step. False, with the reason, when it has none:
// a text of more than 255 characters (config.txt allows 200), an audio file
// without a length. pauseMs: what a text with something in it waits for at this
// point, before its first element (cwkey.h).
bool rfStepMs(const RfProgram &p, const Config &running, const RfStep &st, uint64_t &ms, String &why, uint32_t pauseMs = 0);
// The bound for a step of that natural time; never more than RF_BOUND_MAX_MS.
uint32_t rfStepBoundMs(uint64_t naturalMs, bool audioFile);

struct RfBound {
  uint32_t passMs = 0;  // the natural time of the whole transmission
  uint32_t seconds = 0; // its bound, in whole seconds (rounded up)
};
// One pass of the compiled program. False: 'why' (no bound can be given,
// or it would be more than RF_BOUND_MAX_MS).
bool rfProgramBound(const RfProgram &p, const Config &running, RfBound &b, String &why);
// The bound of any RF test: the callsign, a CW message, or (prog) one pass
// of a compiled payload. The firmware (device.cpp) and the simulator both
// start a test with what this gives, and with nothing else.
bool rfTestBound(RfTestKind kind, const Config &running, const RfProgram *prog, RfBound &b, String &why);

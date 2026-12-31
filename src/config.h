#pragma once
#include "band.h"
#include <Arduino.h>
#include <vector>

// Every setting of config.txt. One definition, shared by the firmware, the
// web API and the host tests.
struct Config {
  String fmFreq;
  String fmFreqList;
  String fmOffset;
  // 2.0.0-rc.14. Whole Hz added to the frequency asked of the radio chip on
  // 2 m (txfreq.h). Text, so that a value that is no number is seen as such.
  String txOffsetHz;
  // 2.0.0-rc.15. Where the payload was copied from in Setup: "<sum> <title>".
  // A note for the page; nothing runs from it.
  String payloadFrom;
  int cwWPM;
  String cwFreq;
  int cwVolume;
  int modVolume;
  String cwMessage;
  String cwMessage1;
  String cwMessage2;
  String cwMessage3;
  String idCallsign;
  String payload;
  int ardfSlot;
  int ardfCycleMin;
  int idIntervalMin;
  int freqCycleSec;
  String runWindow;
  String currentTime;
  float batLowVolts;
  float batCutoffVolts;
  bool sleepBetweenSlots;
  // Added in 2.0. A config.txt written by older firmware has neither key.
  bool txEnable;  // false: the fox never transmits by itself
  String usbDisk; // auto | on | off: when the USB drive is offered to the computer
  // Not stored: whether the file carried a txEnable key at all.
  bool txEnableSeen;
};

extern Config config;

// A config.txt from firmware before 2.0 has no txEnable key. Such a fox was
// transmitting before the update and keeps doing so after it. Set this to
// false to make every updated fox wait for an explicit "enable" instead.
#ifndef SMARTFOX_LEGACY_TX_ENABLE
#define SMARTFOX_LEGACY_TX_ENABLE true
#endif

static const size_t CONFIG_MAX_BYTES = 8192;
static const size_t PAYLOAD_MAX_BYTES = 4096;
static const int PAYLOAD_MAX_LINES = 200;
static const int FREQ_LIST_MAX = 8;

enum IssueLevel { ISSUE_INFO, ISSUE_WARN, ISSUE_ERROR };

struct ConfigIssue {
  IssueLevel level;
  String key; // setting name, or "payload:<line>"
  String text;
};

typedef std::vector<ConfigIssue> ConfigIssues;

// What a new fox gets as CW messages 2 and 3. No payload uses them unless
// the owner adds "cwmsg2" / "cwmsg3"; they are there for the Test page.
//   2: the classic test call: all dits, then all dahs, then mixed letters
//   3: the five ARDF fox identifiers, MO followed by one to five dits
#define CONFIG_TEST_MESSAGE2 "VVV VVV TEST"
#define CONFIG_TEST_MESSAGE3 "MOE MOI MOS MOH MO5"

// Factory values for a band. fresh = true gives what is written to a new
// config.txt (transmitting disabled); fresh = false gives the values an old
// file without the 2.0 keys stands for.
void configDefaults(Config &c, BandMode band, bool fresh);

// Reads config.txt text on top of the values already in cfg. Unknown keys
// and comments are skipped, as before 2.0.
void configParse(const char *text, Config &cfg);

// A config.txt text with transmitting off, and nothing else in it changed: its
// "txEnable" line says false, or there is one more line.
String configTextTxOff(const String &text);

// The complete default config.txt for a band, comments included.
// The payload of a new fox: short, deterministic, needs no files.
const char *configStarterPayload(BandMode band);
String configDefaultText(BandMode band);

// config.txt text for cfg, in the layout of the default file.
String configSerialize(const Config &c, BandMode band);

// Appends cfg as a JSON object to out.
void configToJson(const Config &c, String &out);

// Checks every setting for a band. Returns true when there is no error.
// files: names on the drive, for "play <file>" checks; may be null.
bool configValidate(const Config &c, BandMode band, ConfigIssues &issues,
                    const std::vector<String> *files = nullptr);

// The check applied at every start, to a file that may come from older
// firmware: only values that would put the transmitter on a frequency
// outside both amateur bands count. Returns true when transmitting is safe.
bool configRfSane(const Config &c, ConfigIssues &issues);

bool configHasErrors(const ConfigIssues &issues);

// The 2 m transmitter correction of cfg as a number. False: the text is not
// a whole number from -5000 to 5000.
bool configTxOffset(const Config &c, long &hz);

// FNV-1a over the bytes of a text: how a payload text is named (the page,
// the note in payloadFrom).
uint32_t configTextSum(const String &t);
// Eight hex digits of the sum of the payload as config.txt holds it (trimmed).
String configPayloadSum(const Config &c);
// The note where the payload was copied from, when it still belongs to this
// payload: "<sum> <title>" with <sum> the payload's own. Otherwise "": a
// payload that was edited since, or a note made by hand, is "custom".
String configPayloadFrom(const Config &c);

// Frequency limits, MHz.
bool freqInBand(double mhz, BandMode band);
bool freqInAnyBand(double mhz);

// Strict parsers: the whole text must be a number.
bool parseDecimal(const String &s, double &out);
bool parseInteger(const String &s, long &out);
bool parseRunWindow(const String &s, int &startMin, int &endMin);
bool parseClockText(const String &s);

void jsonEscape(String &out, const String &s);

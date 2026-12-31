#pragma once
#include <stdint.h>

// Decides whether the transmitter output may be switched on. Pure logic, no
// hardware: src/rfgate.cpp feeds it and applies the answer to the Si5351.
//
// The output is off unless a rule below says otherwise ("fail closed"):
//
//   RF_HOLD_INHIBIT   bench firmware: this build cannot switch the output on
//   RF_HOLD_BOOT      the first seconds after power-on
//   RF_HOLD_BATTERY   battery below the cutoff voltage (until power-off)
//   RF_HOLD_CONFIG    config.txt asks for a frequency outside the bands
//   RF_HOLD_DRYRUN    a test from the web page or the CLI is running
//   RF_ARMED_BENCH    "arm <seconds>" on the serial port, until it runs out
//   RF_HOLD_USB       a computer is talking to the fox over USB
//   RF_HOLD_DISABLED  txEnable is false
//   RF_ARMED_FIELD    none of the above: the fox runs its payload
//
// An RF test from the web page (RfInputs.rfTests: the firmwares with the
// web page, except the hard-inhibit one) adds one state:
//
//   RF_ARMED_TEST     a transmission the operator started on the web page
//                     is running: one finite thing (the callsign, a CW
//                     message, one pass of a payload), over for good the
//                     moment it is through, the computer goes away, the
//                     page stops reporting in, the battery or the
//                     configuration fails, it is stopped, or it stops
//                     making progress: the step it is in does not finish
//                     within that step's own bound, or the whole is not
//                     through within the bound the fox worked out for it
//                     before it started. Nothing ever adds to a bound.
//
// It starts from RF_HOLD_USB only: a computer is there and the fox's own
// transmitting is held. Not from RF_ARMED_BENCH, not without a computer. When
// it ends the fox is back in RF_HOLD_USB; nothing about the field states
// changes.
//
// The manual-RF bench firmware (SMARTFOX_RF_MANUAL, RfInputs.manualOnly) has
// a different last part: it never reaches RF_ARMED_FIELD or RF_ARMED_BENCH,
// whatever config.txt says and whether or not a computer is there. Its
// idle state is RF_HOLD_MANUAL, and an RF test is its only way to transmit.
//
// A computer counts as present from its first USB request until the bus has
// been idle for RF_USB_RELEASE_MS. A charger or power bank never sends a
// request, so a fox on one of those is in the field.

enum RfState : uint8_t {
  RF_HOLD_BOOT,
  RF_HOLD_BATTERY,
  RF_HOLD_CONFIG,
  RF_HOLD_DRYRUN,
  RF_ARMED_BENCH,
  RF_HOLD_USB,
  RF_HOLD_DISABLED,
  RF_ARMED_FIELD,
  RF_HOLD_INHIBIT,
  RF_HOLD_MANUAL,
  RF_ARMED_TEST,
};

// Why the last RF test ended.
enum RfTestEnd : uint8_t {
  RFT_NONE,      // no RF test since power-on
  RFT_RUNNING,
  RFT_DONE,      // the test played to its end
  RFT_STOPPED,   // Stop
  RFT_TIMEOUT,   // its time was up
  RFT_HOST_LOST, // the computer went away (unplugged, asleep)
  RFT_SILENT,    // the web page stopped reporting in
  RFT_BATTERY,
  RFT_CONFIG,
  RFT_INHIBIT,
  RFT_EXIT,      // the fox was told to restart or to enter update mode
  RFT_FAULT,     // the radio chip did not confirm a command
  // 2.0.0-rc.16
  RFT_STALLED,   // the step it was in did not finish within that step's bound
  RFT_AUDIO,     // an audio file did not play to its end (sink or drive)
};

// What an RF test may send. Nothing else exists: the policy grants a test
// for one of these and the fox plays exactly the one that was granted.
// Keyed CW only (2 m: Morse tone on the carrier; 80 m: the carrier keyed).
enum RfTestKind : uint8_t {
  RFK_NONE,
  RFK_ID,     // the callsign
  RFK_CWMSG1, // cwMessage1..3 of the running configuration
  RFK_CWMSG2,
  RFK_CWMSG3,
  // One pass of a payload compiled to steps (rfprogram.h), from its first
  // step to its last.
  RFK_PAYLOAD,
};
// 2.0.0-rc.16: there is no RF test with a time from the page any more, and
// no frequency test (a carrier keyed by the clock). Every kind above is
// sent to its own end; the bound it runs under is the fox's (rfprogram.h).
// What the radio chip said when an RF test switched its output on (rfgate.h).
enum { RFC_NONE = -1, RFC_OFF = 0, RFC_ON = 1, RFC_UNREAD = 2, RFC_KEYED = 3 };

// "id", "cwmsg1".."cwmsg3", "payload"; everything else (text, led, freqtest, ...) is RFK_NONE.
RfTestKind rfTestKindOf(const char *name);
const char *rfTestKindName(RfTestKind k);

// Why an RF test may not start.
enum RfTestRefusal : uint8_t {
  RFR_OK,
  RFR_NOT_BENCH,  // this firmware has no RF tests
  RFR_INHIBIT,
  RFR_BOOT,
  RFR_BATTERY,
  RFR_CONFIG,
  RFR_BUSY,       // a test (with or without RF) is running
  RFR_NO_HOST,
  RFR_BAD_TIME,
  RFR_KIND,       // not one of the RF tests there are
  RFR_HW,         // the radio chip did not confirm that it is off
  RFR_ARMED,      // armed from the serial port ("arm"): disarm first
};

static const uint32_t RF_BOOT_HOLD_MS = 15000;
static const uint32_t RF_USB_RELEASE_MS = 10000;
static const uint32_t RF_BENCH_MAX_MS = 600000;
static const uint32_t RF_DRYRUN_MAX_MS = 180000;
// The bound of an RF test (2.0.0-rc.16) is not a length somebody chose
// (it was 60 s, and 600 s for one pass of a payload): it is worked out by
// the fox from what will be sent, step by step (rfprogram.h), and it is
// there to end a transmission that has stopped making progress. The one
// number left is what the fox's millisecond clock can time without
// ambiguity: half its range (24.8 days), in whole seconds. A transmission
// whose bound would be longer is refused before anything is sent.
static const uint32_t RF_BOUND_MAX_MS = 2147483000UL;
static const uint32_t RF_TEST_KEEPALIVE_MS = 5000; // page silent this long: RF test over

struct RfInputs {
  uint32_t nowMs;
  bool usbHostActive; // the host has addressed the fox and the bus is not suspended
  bool txEnable;
  bool configSane;
  bool batteryCutoff;
  bool inhibit; // bench firmware (SMARTFOX_RF_INHIBIT): nothing overrides it
  bool manualOnly = false; // manual-RF bench firmware (SMARTFOX_RF_MANUAL)
  bool rfTests = false;    // this firmware has RF tests from the web page (manualOnly implies it)
};

class RfPolicy {
public:
  void begin(uint32_t nowMs);
  RfState update(const RfInputs &in);
  RfState state() const { return _state; }
  bool outputAllowed() const { return _state == RF_ARMED_FIELD || _state == RF_ARMED_BENCH || _state == RF_ARMED_TEST; }
  // The fox runs its payload by itself only in the field.
  bool autonomous() const { return _state == RF_ARMED_FIELD; }

  // Explicit, time-limited arming with a computer attached. Returns the
  // granted time; 0 when refused. That a computer is there is not checked
  // here: whoever calls this asks rfUsbHostActive() first (src/cli.cpp).
  uint32_t armBench(uint32_t nowMs, uint32_t ms);
  void disarm();
  uint32_t benchLeftMs(uint32_t nowMs) const;

  // A dry run forces the output off, whatever else holds.
  uint32_t startDryRun(uint32_t nowMs, uint32_t ms);
  void stopDryRun();
  bool dryRun() const { return _dry; }
  uint32_t dryRunLeftMs(uint32_t nowMs) const;

  bool hostSeen() const { return _hostHold; }

  // An RF test from the web page. checkRfTest/startRfTest bring the state
  // up to date with 'in' first. ms: the bound of the whole transmission,
  // 1..RF_BOUND_MAX_MS; nothing ever adds to it once it runs.
  RfTestRefusal checkRfTest(const RfInputs &in, uint32_t ms, RfTestKind kind);
  RfTestRefusal startRfTest(const RfInputs &in, uint32_t ms, RfTestKind kind);
  // The test that is running: RFK_NONE when none is.
  RfTestKind rfTestKind() const { return _rfTest ? _rfKind : RFK_NONE; }
  // The page reports in. Keeps a running test from ending as RFT_SILENT;
  // does not move its end. False: no test runs, or this report came when the
  // page had already been silent for RF_TEST_KEEPALIVE_MS. The test is then
  // over, as it would have been at a look at the clock a moment earlier: a
  // late report never brings back a lease that has run out.
  bool rfTestKeepAlive(uint32_t nowMs);
  // What the fox saw of the page's reports for the test that runs or ran
  // last (2.0.0-rc.17), to tell "nothing arrived" from "they stopped":
  // how many were accepted, the longest time between two (the start counts
  // as the first), and how long ago the last one was (after the test: at
  // its end). Counters only; they decide nothing.
  uint32_t rfKeeps() const { return _rfKeeps; }
  uint32_t rfKeepGapMs() const { return _rfKeepGap; }
  uint32_t rfKeepAgeMs(uint32_t nowMs) const { return _rfTest ? nowMs - _rfKeep : _rfKeepAge; }
  // The player starts a step: it must be through within ms from now, or
  // the test ends as RFT_STALLED. Until the first call the step's bound is
  // the whole test's. It never moves the bound of the whole test.
  void rfTestStep(uint32_t nowMs, uint32_t ms);
  uint32_t rfTestStepLeftMs(uint32_t nowMs) const;
  void stopRfTest(RfTestEnd why);
  bool rfTest() const { return _rfTest; }
  uint32_t rfTestLeftMs(uint32_t nowMs) const;
  RfTestEnd rfTestEnd() const { return _rfEnd; }

private:
  RfState _state = RF_HOLD_BOOT;
  uint32_t _bootMs = 0;
  bool _hostHold = false;
  uint32_t _hostLastMs = 0;
  bool _bench = false;
  uint32_t _benchStart = 0, _benchMs = 0;
  bool _dry = false;
  uint32_t _dryStart = 0, _dryMs = 0;
  bool _battery = false;
  bool _manual = false;
  bool _rfTest = false;
  uint32_t _rfStart = 0, _rfMs = 0, _rfKeep = 0;
  uint32_t _rfKeeps = 0, _rfKeepGap = 0, _rfKeepAge = 0, _rfNow = 0;
  uint32_t _rfStepStart = 0, _rfStepMs = 0;
  RfTestEnd _rfEnd = RFT_NONE;
  RfTestKind _rfKind = RFK_NONE;
};

const char *rfTestEndText(RfTestEnd e);
const char *rfTestRefusalText(RfTestRefusal r);

const char *rfStateName(RfState s);
const char *rfStateText(RfState s);

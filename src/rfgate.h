#pragma once
#include "rfpolicy.h"
#include <Arduino.h>

// Which firmware this is, as far as RF goes.
//   SMARTFOX_RF_INHIBIT  hard-inhibit bench firmware: never any RF
//   SMARTFOX_RF_MANUAL   manual-RF bench firmware: RF only during an RF test
//   SMARTFOX_RF_TESTS    this firmware has RF tests from the web page: every
//                        firmware with the web page except the hard-inhibit one
#ifndef SMARTFOX_RF_INHIBIT
#define SMARTFOX_RF_INHIBIT 0
#endif
#ifndef SMARTFOX_RF_MANUAL
#define SMARTFOX_RF_MANUAL 0
#endif
#ifndef SMARTFOX_NET
#define SMARTFOX_NET 1 // host tests; every firmware build sets it
#endif
#if SMARTFOX_RF_INHIBIT && SMARTFOX_RF_MANUAL
#error "SMARTFOX_RF_INHIBIT and SMARTFOX_RF_MANUAL are two different bench firmwares"
#endif
#define SMARTFOX_RF_TESTS (!SMARTFOX_RF_INHIBIT && (SMARTFOX_RF_MANUAL || SMARTFOX_NET))

// The one place where the transmitter output (Si5351 CLK0) is switched.
// Everything that wants RF calls rfCarrier(true); whether it really comes on
// is decided by RfPolicy (src/rfpolicy.h). Hardware-specific code of the RF
// path lives in rfgate.cpp only.

void rfGateBegin();
void rfGateSetConfig(bool txEnable, bool configSane);
void rfGateBatteryCutoff();

// Re-evaluates the policy and switches the output off the moment it is no
// longer allowed. Cheap; called from every loop that can run for a while.
RfState rfGateTick();

// Ask for the carrier on or off.
void rfCarrier(bool on);
bool rfCarrierOn();     // what the Si5351 was last told
bool rfCarrierWanted(); // what was asked for last, whether or not it may come on
// (2.0.0-rc.19) True when the transmitter output is on or the policy would
// let it come on now (armed: field, bench, RF test). Read only; nothing is
// switched or re-evaluated.
bool rfMayRadiate();

// The 2 m transmitter correction in whole Hz (txfreq.h), for every tuning
// from now on. Set once at start-up, before rfHwPrepare(); it retunes
// nothing by itself. Out of range: refused, and 0 is used.
bool rfHwSetTxOffsetHz(long hz);
long rfHwTxOffsetHz();
// Tunes CLK0 without letting the output come on by itself. Nominal
// frequency; the chip is asked for the setpoint (nominal + correction on
// 2 m). A setpoint that cannot be used: the nominal itself is tuned, and
// rfHwTuneOk() says no (start-up only; the configuration check holds RF).
void rfHwPrepare(uint64_t nominalCentiHz);
// Every later change of frequency (rotation, "freq" in a payload or on the
// serial port) goes through here: the one place the chip's frequency is
// set. False: nothing was changed (the setpoint would leave the band).
// It never switches the output on or off.
bool rfHwTune(uint64_t nominalCentiHz);
uint64_t rfHwTunedCentiHz();    // nominal: what the fox reports, what band checks use
uint64_t rfHwSetpointCentiHz(); // what the chip was asked for (not a measurement)
bool rfHwTuneOk();
// Battery cutoff: power the output stage down.
void rfHwPowerDown();

RfPolicy &rfPolicy();
bool rfUsbHostActive();

// A test without RF (from the web page or "dryrun" on the CLI).
bool rfDryRunStart(uint32_t seconds);
void rfDryRunStop();
// The code of a test (with or without RF) has returned. Until then the code
// of a test without RF gets no output, also when its time is up, its computer
// is gone and the fox is free to transmit again.
void rfTestRunEnded();

// ---- code that keys the transmitter and is not a test (2.0.0-rc.20) ----
// One pass of the fox's own payload, or one command typed on the serial port,
// between rfRunBegin() and rfRunEnd(). Whether RF was allowed is looked at
// once, at the beginning:
//  - allowed: the run is over for good the moment that permission is gone
//    (the time of "arm" is up, a computer was plugged in, the battery), when
//    the firmware is to be left, or when goOn() says no (the field payload:
//    its slot or window has closed). Over means: carrier off at the next look
//    at the gate, within milliseconds, whatever the code is in the middle of,
//    and foxAbort() tells that code to return.
//  - held: the run goes on without RF to its end, or until goOn() says no. It
//    stays without RF even if the hold ends meanwhile.
// goOn may be null. It is asked at every look at the gate.
// In the field (RF_ARMED_FIELD) the output comes on inside a run only: a run
// starts with the carrier off, whatever was asked for before it, and it is off
// when the run has ended. Elsewhere rfRunEnd() leaves the carrier as the code
// left it ("signal", "cw1" on the serial port), unless the run is over.
void rfRunBegin(bool (*goOn)() = nullptr);
void rfRunEnd();
// True while code runs that gets no output whatever the policy says by now: a
// test without RF, or a command that began while RF was held off.
bool rfWithoutRf();
// True when a carrier that is asked for now does come on: the policy allows it
// and the code that runs may have it. (As of the last look at the gate.)
bool rfOnAir();
// Called at every look at the gate, also from inside the players and the
// keyer: main.cpp takes the battery's samples there. It must not wait, write
// to the serial port, or call the gate.
void rfTickHook(void (*fn)());

// True when the running code should end now: a test that was stopped or is out
// of time, or a run (above) that is over.
bool foxAbort();

// ---- RF tests from the web page (SMARTFOX_RF_TESTS); refused elsewhere ----
// In the manual-RF bench firmware it is the one way the fox transmits.
// seconds: the bound of the whole transmission, worked out by the fox
// before it (rfTestBound, rfprogram.h); never a time from the page.
RfTestRefusal rfTestStart(RfTestKind kind, uint32_t seconds);
void rfTestStop(RfTestEnd why);
bool rfTestKeepAlive(); // false: not taken, no test is running (any more)
// The player of an RF test starts a step that must be through within ms
// (rfprogram.h, rfStepBoundMs). Not through by then: the test is over
// (RFT_STALLED), carrier off. Does nothing when no RF test runs.
void rfTestStep(uint32_t ms);
bool rfTestCapable();
bool rfManualOnly(); // manual-RF bench firmware
// First thing at start-up: silence the Si5351, which survives a restart of
// the processor. Manual-RF bench firmware: always. Other firmwares with RF
// tests: after a restart by the watchdog (the fallback of an RF test) or by
// the firmware itself; a fox that was switched on starts as it always did.
// True when the chip was read back as off, or nothing was done.
bool rfHwSilenceEarly();

static const uint32_t RF_GATE_SLICE_MS = 5;      // foxDelay looks at the gate this often
static const uint32_t RF_TEST_SERVICE_MS = 200;  // and serves the web page this often
static const uint32_t RF_TEST_WATCHDOG_MS = 2000; // hardware watchdog during an RF test

// True while an RF test runs: the playback code then writes nothing to the
// serial port (a write can wait up to a second for a computer that does not
// read). Always false in the firmwares without RF tests.
bool rfTestQuiet();
// False once the radio chip failed to confirm, by read-back, that its
// output is disabled (and, manual-RF bench firmware, powered down). No RF
// test is started after that until the fox has been restarted.
bool rfOffConfirmed();

// What the gate did during the RF test that runs or ran last: kept for the
// status, so that "the page says transmitting" can be told apart from "the
// carrier was switched on" and from "the radio chip says its output is on".
// The radio chip's CLK0 control register (16) without its power-down bit:
// which PLL and divider feed the output, and its drive. Set once at start.
// An output with other settings is not on the fox's frequency, whatever
// "enabled" and "powered" read.
struct RfChipInfo {
  int16_t ctlSet = -1;   // as set up at start (-1: not read)
  int16_t ctlNow = -1;   // as read before the last RF test was started
  uint16_t offAgain = 0; // times "off" had to be said again, register by register
};
RfChipInfo rfChipInfo();

struct RfTestReport {
  uint32_t carrierMs = 0;  // time the gate had the output switched on
  uint16_t carrierOns = 0; // times it switched it on
  // Read back from the chip right after the first switch-on of the test:
  // RFC_ON output enabled and its stage powered; RFC_OFF the chip says
  // otherwise; RFC_UNREAD the chip did not answer; RFC_NONE never switched on.
  int8_t chip = -1;
  int16_t stat = -1; // the chip's status register 0 at that moment, -1: not read
};
RfTestReport rfTestReport();

// ---- leaving the firmware: restart, or UF2 update mode (BOOTSEL) ----
// The Si5351 keeps doing what it was last told while the processor
// restarts, and for as long as the processor sits in its ROM. So every exit
// the firmware itself takes goes through rfExitPrepare(), and the last thing
// the chip is told is "output off", in every firmware (2.0.0-rc.20; before,
// an exit with the carrier on and no RF test left it on).
// Where the exit is "guarded" (rfExitGuarded) a running RF test is ended, the
// output is disabled and powered down, both are read back from the chip, and
// the watchdog is disarmed. False: the chip did not confirm; do not leave.
// Not guarded: "off" is said once more, and the answer is always true: a fox
// whose radio chip does not answer can still be given new firmware.
bool rfExitPrepare();
// Guarded: always in the manual-RF bench firmware; in every firmware while
// the output is on or is being switched on ("arm" and "signal" on the serial
// port, the fox's own payload); in the firmwares with RF tests also from the
// moment an RF test is asked of the gate until its code has returned and the
// output was read back as off. For good, in every firmware, once a read-back
// failed: every later exit then asks the chip again, until the fox is
// switched off. Safe to call from USB callbacks.
bool rfExitGuarded();
// From USB callbacks (interrupt context: no I2C there): ask the main loop
// to leave. Whatever transmits ends at the next look at the gate, and nothing
// comes on after that.
enum FoxExitKind : uint8_t { FOX_EXIT_NONE, FOX_EXIT_RESTART, FOX_EXIT_BOOTSEL };
void rfExitRequest(FoxExitKind kind);
FoxExitKind rfExitWanted();
void rfExitClear();

// delay() for the playback code. While the carrier is on or asked for, during
// an RF test, and always in the manual-RF bench firmware, it waits in slices,
// so that the end of the permission takes the carrier off within milliseconds;
// otherwise there is nothing to take off and it is delay() itself. It always
// waits the whole time.
void foxDelay(unsigned long ms);
// Audio sample loops: rfGateTick(), and in the manual-RF bench firmware the
// web page as well.
void foxAudioTick();

// Called from long waits. Keeps the web page alive during a dry run and
// the gate current always. Never called between CW elements while armed.
void foxService();
void foxServiceHook(void (*fn)());

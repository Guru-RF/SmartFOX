#include "rfgate.h"
#include "txfreq.h"
#include "si5351.h"
#include <tusb.h>

extern Si5351 si5351;

static RfPolicy policy;
static bool cfgTxEnable = false;
static bool cfgSane = false;
static bool batCut = false;
// (volatile: rfExitGuarded() reads them from USB callbacks)
static volatile bool wanted = false;
static volatile bool applied = false;
static bool hwReady = false;
static bool testActive = false; // the code of a test (with or without RF) has not returned yet
static bool exiting = false;    // rfExitPrepare() said "leave": off until the restart
// A run (rfgate.h): a pass of the fox's own payload, a command of the CLI.
static bool runActive = false;
static bool runOnAir = false; // RF was allowed when it began
static bool runOver = false;  // for good: carrier off, its code is told to return
static RfState runState = RF_HOLD_BOOT; // the permission it began under
static bool (*runGoOn)() = nullptr;
static void (*tickFn)() = nullptr;
static void (*serviceFn)() = nullptr;
// See rfExitGuarded(). Set from the moment an RF test is asked of the gate,
// and once an exit was refused because the chip did not confirm "off".
static volatile bool guard = false;
static uint32_t lastService = 0; // when the web page was last served from inside a test

static uint64_t tunedCentiHz = 0;    // nominal
static uint64_t setpointCentiHz = 0; // asked of the chip
static long txOffsetHz = 0;
static bool tuneOk = false;
static const bool MANUAL = SMARTFOX_RF_MANUAL;

#if defined(ARDUINO_ARCH_RP2040)
#include <Wire.h>
// Straight to the chip, with the bus errors the library does not report.
static bool regWrite(uint8_t reg, uint8_t v) {
  Wire1.beginTransmission(SI5351_BUS_BASE_ADDR);
  Wire1.write(reg);
  Wire1.write(v);
  return Wire1.endTransmission() == 0;
}
static bool regRead(uint8_t reg, uint8_t &v) {
  Wire1.beginTransmission(SI5351_BUS_BASE_ADDR);
  Wire1.write(reg);
  if (Wire1.endTransmission() != 0)
    return false;
  if (Wire1.requestFrom((uint8_t)SI5351_BUS_BASE_ADDR, (uint8_t)1) != 1)
    return false;
  int r = Wire1.read();
  if (r < 0)
    return false;
  v = (uint8_t)r;
  return true;
}
// The bus to the chip before setup() has got to it. Same pins and bus as
// that later set-up (src/main.cpp).
static void busBegin() {
  pinMode(3, OUTPUT);
  digitalWrite(3, HIGH);
  Wire1.setSDA(26);
  Wire1.setSCL(27);
  delay(10);
  Wire1.begin();
  // A bus that does not answer costs 25 ms per transfer, not a second.
  Wire1.setTimeout(25);
}
#else
// Host tests (test/host).
static bool regWrite(uint8_t reg, uint8_t v) { return si5351.shimRegWrite(reg, v); }
static bool regRead(uint8_t reg, uint8_t &v) { return si5351.shimRegRead(reg, v); }
static void busBegin() {}
#endif
// Si5351 register 3 bit 0: CLK0 output disabled. Register 16 bit 7: CLK0
// output stage powered down.
static bool chipReadsOff(bool wantPoweredDown) {
  uint8_t oe = 0, c0 = 0;
  if (!regRead(3, oe) || !regRead(16, c0))
    return false;
  return (oe & 0x01) && (!wantPoweredDown || (c0 & 0x80));
}

#if SMARTFOX_RF_TESTS
// Firmware with RF tests. On top of the policy:
//  - a hardware watchdog runs for the length of an RF test, so that firmware
//    which hangs with the carrier on is restarted (and start-up silences
//    the Si5351 first thing, rfHwSilenceEarly);
//  - when a test is over the chip is read back: output disabled;
//  - manual-RF bench firmware: the output stage of CLK0 is powered only
//    while an RF test runs, and nothing but an RF test switches it on.
static bool stagePowered = false; // an RF test has the output stage (manual: powered for it)
static bool wdtRunning = false;
static bool chipFault = false; // a read-back did not confirm "off"
#if defined(ARDUINO_ARCH_RP2040)
#include <hardware/structs/watchdog.h>
#include <hardware/watchdog.h>
static void wdtStart() { watchdog_enable(RF_TEST_WATCHDOG_MS, true); }
static void wdtFeed() { watchdog_update(); }
static void wdtStop() { hw_clear_bits(&watchdog_hw->ctrl, WATCHDOG_CTRL_ENABLE_BITS); }
#else
// Host tests (test/host/gate_tests.cpp) count the calls.
int shimWdtStarts = 0, shimWdtFeeds = 0, shimWdtStops = 0;
static void wdtStart() { shimWdtStarts++; }
static void wdtFeed() { shimWdtFeeds++; }
static void wdtStop() { shimWdtStops++; }
#endif
static RfTestReport rep;
static bool repLive = false;
static uint32_t repSince = 0;
// The carrier of an RF test, as the gate switched it. On 2 m, where the
// carrier stays on for the whole transmission, the first switch-on of a
// test is read back from the chip: three short reads, once per test. A
// read that fails is the last one, so a bus that does not answer costs one
// read's time limit (two transfers of Wire1's 25 ms) before the gate is
// looked at again. On 80 m the carrier is the keying: a read there would
// sit inside the first Morse element and lengthen it, so nothing is read.
// What is read is the chip's registers, not RF.
static void noteCarrier(bool on) {
  if (on && !repLive) {
    repLive = true;
    repSince = millis();
    if (rep.carrierOns < 0xFFFF)
      rep.carrierOns++;
    if (rep.chip == RFC_NONE && tunedCentiHz < 3000000000ULL) {
      rep.chip = RFC_KEYED; // below 30 MHz: keyed carrier, not read
    } else if (rep.chip == RFC_NONE) {
      uint8_t oe = 0, c0 = 0, st = 0;
      if (!regRead(3, oe) || !regRead(16, c0)) {
        rep.chip = RFC_UNREAD;
      } else {
        rep.chip = (!(oe & 0x01) && !(c0 & 0x80)) ? RFC_ON : RFC_OFF;
        rep.stat = regRead(0, st) ? st : -1;
      }
    }
  } else if (!on && repLive) {
    repLive = false;
    rep.carrierMs += (uint32_t)(millis() - repSince);
  }
}
static RfChipInfo chipInfo;
#endif

static volatile uint8_t exitWanted = FOX_EXIT_NONE;
void rfExitRequest(FoxExitKind kind) {
  if (exitWanted == FOX_EXIT_NONE || kind == FOX_EXIT_BOOTSEL)
    exitWanted = kind;
}
FoxExitKind rfExitWanted() { return (FoxExitKind)exitWanted; }
void rfExitClear() { exitWanted = FOX_EXIT_NONE; }

RfPolicy &rfPolicy() { return policy; }

bool rfUsbHostActive() {
  // tud_connected(): the host has sent its first request. A charger never
  // does. Suspended: the cable is out, or the computer sleeps.
  return (tud_connected() || tud_mounted()) && !tud_suspended();
}

void rfGateBegin() {
  // Power-on state: nothing asked for, nothing allowed, radio chip not set up.
  cfgTxEnable = false;
  cfgSane = false;
  batCut = false;
  wanted = false;
  applied = false;
  hwReady = false;
  testActive = false;
  exiting = false;
  runActive = runOnAir = runOver = false;
  runState = RF_HOLD_BOOT;
  runGoOn = nullptr;
  guard = false;
#if SMARTFOX_RF_TESTS
  stagePowered = false;
  wdtRunning = false;
  chipFault = false;
#endif
  tunedCentiHz = 0;
  setpointCentiHz = 0;
  txOffsetHz = 0;
  tuneOk = false;
  exitWanted = FOX_EXIT_NONE;
  policy.begin(millis());
}

void rfGateSetConfig(bool txEnable, bool configSane) {
  cfgTxEnable = txEnable;
  cfgSane = configSane;
}

void rfGateBatteryCutoff() { batCut = true; }

// Does what is asked for now reach the output? The policy says yes, and none
// of the gate's own locks says no.
static bool onAir() {
#if SMARTFOX_RF_INHIBIT
  return false; // independent of the policy
#endif
  if (!policy.outputAllowed())
    return false;
  // Being left, or asked to be: nothing comes on any more.
  if (exiting || exitWanted != FOX_EXIT_NONE)
    return false;
  // The code of a test runs and the test is not (or no longer) one with RF.
  // Its time may be up, or its computer gone for long enough that the fox is
  // free to transmit, while that code is still inside a character: on 80 m
  // its next element would then have been keyed on the air.
  if (testActive && !policy.rfTest())
    return false;
  // A run that is over, or that began while RF was held off.
  if (runActive && (runOver || !runOnAir))
    return false;
  // By itself the fox transmits inside a run only (rfgate.h), and main.cpp
  // begins one only while the schedule is open: entering field mode, or a
  // request left over from before, switches nothing on.
  if (policy.state() == RF_ARMED_FIELD && !runActive)
    return false;
  return true;
}

static void apply() {
  bool on = wanted && onAir();
#if SMARTFOX_RF_TESTS
  if (exiting && policy.rfTest())
    policy.stopRfTest(RFT_EXIT);
  bool test = policy.state() == RF_ARMED_TEST && policy.rfTest() && !exiting;
  // Second lock. Manual-RF bench firmware: nothing but a running RF test.
  // The others: nothing once the firmware is leaving, and "RF test" only
  // for a test that really runs.
  if (MANUAL ? !test : (exiting || (policy.state() == RF_ARMED_TEST && !test)))
    on = false;
  if (wdtRunning) {
    if (test) {
      wdtFeed();
    } else {
      wdtStop();
      wdtRunning = false;
    }
  }
#endif
  if (!hwReady) {
    applied = false;
    return;
  }
#if SMARTFOX_RF_TESTS
  if (!test && stagePowered) {
    // Test over: output off. As the fox has always switched its carrier:
    // with the output-enable register only. The output stage stays powered
    // and its control register (16) is not written between transmissions.
    // (2.0.0-rc.6 to rc.10, manual-RF bench firmware: the stage was powered
    // down after every test and up for the next, and "off" was said again
    // by writing the whole of register 16. On a fox the first test after a
    // start was on the air and every later one was keyed, "enabled" and
    // "powered" by every register, with no carrier.)
    si5351.output_enable(SI5351_CLK0, 0);
    applied = false;
    noteCarrier(false);
    stagePowered = false;
    // Read back from the chip. Not confirmed: said again, straight to the
    // register; still not: no RF test any more until the fox has restarted.
    if (!chipReadsOff(false)) {
      if (chipInfo.offAgain < 0xFFFF)
        chipInfo.offAgain++;
      regWrite(3, 0xFF);
      if (!chipReadsOff(false))
        chipFault = true;
    }
  } else if (test && !stagePowered) {
    si5351.output_enable(SI5351_CLK0, 0);
    applied = false;
    stagePowered = true;
  }
#endif
  if (on != applied) {
    si5351.output_enable(SI5351_CLK0, on ? 1 : 0);
    applied = on;
#if SMARTFOX_RF_TESTS
    if (test || !on)
      noteCarrier(on);
#endif
  }
}

// The end of a run (rfgate.h), once and for good.
static void lookAtRun() {
  if (!runActive || runOver)
    return;
  if (exiting || exitWanted != FOX_EXIT_NONE)
    runOver = true;
  else if ((runOnAir && policy.state() != runState) || (runGoOn && !runGoOn()))
    runOver = true;
}

RfState rfGateTick() {
  if (tickFn)
    tickFn();
  RfInputs in;
  in.nowMs = millis();
  in.usbHostActive = rfUsbHostActive();
  in.txEnable = cfgTxEnable;
  in.configSane = cfgSane;
  in.batteryCutoff = batCut;
  in.inhibit = SMARTFOX_RF_INHIBIT;
  in.manualOnly = SMARTFOX_RF_MANUAL;
  in.rfTests = SMARTFOX_RF_TESTS;
  RfState before = policy.state();
#if SMARTFOX_RF_TESTS
  // Asked to restart or to enter update mode (USB callbacks): the RF test
  // is over now; the main loop leaves when its code has returned.
  if (exitWanted != FOX_EXIT_NONE && policy.rfTest())
    policy.stopRfTest(RFT_EXIT);
#endif
  RfState s = policy.update(in);
  // Newly allowed, or allowed for another reason than a moment ago ("arm"
  // that ends in the field): start with the carrier off, whatever was asked
  // for before. Whoever wants RF asks again.
  if (policy.outputAllowed() && s != before)
    wanted = false;
  lookAtRun();
  apply();
  return s;
}

void rfTickHook(void (*fn)()) { tickFn = fn; }

void rfRunBegin(bool (*goOn)()) {
  rfGateTick();
  runOnAir = policy.outputAllowed();
  runState = policy.state();
  runGoOn = goOn;
  runOver = false;
  runActive = true;
  // The fox's own run starts with the carrier off: a request made before it,
  // outside the slot, is not one of this run.
  if (runState == RF_ARMED_FIELD)
    wanted = false;
  lookAtRun();
  apply();
}

void rfRunEnd() {
  if (!runActive)
    return;
  // What a run asked for and did not get, or lost, does not outlive it, and
  // the fox's own run leaves no carrier behind in any case.
  if (runOver || !runOnAir || runState == RF_ARMED_FIELD)
    wanted = false;
  runActive = false;
  runGoOn = nullptr;
  rfGateTick();
}

bool rfWithoutRf() { return (testActive && !policy.rfTest()) || (runActive && !runOnAir); }
bool rfOnAir() { return onAir(); }

void rfCarrier(bool on) {
  rfGateTick();
  wanted = on;
  apply();
}

bool rfCarrierOn() { return applied; }
bool rfCarrierWanted() { return wanted; }
bool rfMayRadiate() {
  RfState s = policy.state();
  return applied || s == RF_ARMED_FIELD || s == RF_ARMED_BENCH || s == RF_ARMED_TEST;
}

void rfHwPrepare(uint64_t freqCentiHz) {
  // The library switches an output on the first time its frequency is set.
  // With the output stage powered down meanwhile, nothing leaves the chip.
  uint64_t set = freqCentiHz;
  tuneOk = txSetpoint(freqCentiHz, txOffsetHz, set) == TXS_OK;
  if (!tuneOk)
    set = freqCentiHz;
  si5351.set_clock_pwr(SI5351_CLK0, 0);
  si5351.set_freq(set, SI5351_CLK0);
  si5351.output_enable(SI5351_CLK0, 0);
#if !SMARTFOX_RF_INHIBIT
  // Powered from here on, in the manual-RF bench firmware too (2.0.0-rc.11):
  // the carrier is switched with the output-enable register alone.
  si5351.set_clock_pwr(SI5351_CLK0, 1);
#endif // hard-inhibit bench firmware: the output stage stays powered down as well
#if SMARTFOX_RF_MANUAL
  stagePowered = policy.state() == RF_ARMED_TEST && policy.rfTest();
#endif
  applied = false;
  wanted = false;
  hwReady = true;
  tunedCentiHz = freqCentiHz;
  setpointCentiHz = set;
#if SMARTFOX_RF_TESTS
  // The chip must say so itself; otherwise there are no RF tests.
  if (!chipReadsOff(false))
    chipFault = true;
  // The output's set-up as it is now: every RF test starts from this.
  {
    uint8_t c = 0;
    chipInfo.ctlSet = regRead(16, c) ? (int16_t)(c & 0x7F) : -1;
    chipInfo.ctlNow = chipInfo.ctlSet;
  }
#endif
}

bool rfHwSetTxOffsetHz(long hz) {
  bool ok = hz >= -TX_OFFSET_MAX_HZ && hz <= TX_OFFSET_MAX_HZ;
  txOffsetHz = ok ? hz : 0;
  return ok;
}
long rfHwTxOffsetHz() { return txOffsetHz; }

bool rfHwTune(uint64_t nominalCentiHz) {
  uint64_t set;
  if (nominalCentiHz == 0 || txSetpoint(nominalCentiHz, txOffsetHz, set) != TXS_OK)
    return false;
  si5351.set_freq(set, SI5351_CLK0);
  tunedCentiHz = nominalCentiHz;
  setpointCentiHz = set;
  tuneOk = true;
  return true;
}
uint64_t rfHwTunedCentiHz() { return tunedCentiHz; }
uint64_t rfHwSetpointCentiHz() { return setpointCentiHz; }
bool rfHwTuneOk() { return tuneOk; }

void rfHwPowerDown() {
#if SMARTFOX_RF_TESTS
  stagePowered = false;
#endif
  wanted = false;
  if (hwReady) {
    si5351.output_enable(SI5351_CLK0, 0);
    si5351.set_clock_pwr(SI5351_CLK0, 0);
  }
  applied = false;
}

bool rfDryRunStart(uint32_t seconds) {
  if (policy.startDryRun(millis(), seconds * 1000UL) == 0)
    return false;
  wanted = false; // nothing asked for before counts for the test's code
  testActive = true;
  rfGateTick();
  return true;
}

// Ends the dry run. The test's code is still running at this point when
// this is Stop from the web page: testActive stays set, so that its next
// foxAbort() says "stop now". rfTestRunEnded() clears it when that code has
// returned.
void rfDryRunStop() {
  policy.stopDryRun();
  rfGateTick();
}

void rfTestRunEnded() {
  wanted = false;
  testActive = false;
  rfGateTick();
#if SMARTFOX_RF_TESTS
  // The output was read back as off in apply(): the firmware's own exits
  // are as they were again. Not after a failed read-back, and not while an
  // exit asked for during the test is still to be taken.
  if (!policy.rfTest())
    guard = chipFault || exitWanted != FOX_EXIT_NONE;
#endif
}

RfTestRefusal rfTestStart(RfTestKind kind, uint32_t seconds) {
#if SMARTFOX_RF_TESTS
  // Before the seconds become milliseconds: nothing the clock cannot time
  // (and no number whose milliseconds would wrap).
  if (seconds > RF_BOUND_MAX_MS / 1000)
    return RFR_BAD_TIME;
  if (exiting || exitWanted != FOX_EXIT_NONE)
    return RFR_BUSY;
  if (chipFault)
    return RFR_HW;
  // The output's set-up must be what it was at start (read with the carrier
  // off): otherwise the test would be keyed, and not on the frequency.
  if (hwReady) {
    uint8_t c = 0;
    chipInfo.ctlNow = regRead(16, c) ? (int16_t)(c & 0x7F) : -1;
    if (chipInfo.ctlNow < 0 || chipInfo.ctlNow != chipInfo.ctlSet) {
      chipFault = true;
      return RFR_HW;
    }
  }
  // From here every exit of the firmware goes through rfExitPrepare(),
  // also one that a USB callback asks for this very moment.
  guard = true;
  if (exitWanted != FOX_EXIT_NONE)
    return RFR_BUSY; // asked for in between; the guard stays, the main loop leaves
  RfInputs in;
  in.nowMs = millis();
  in.usbHostActive = rfUsbHostActive();
  in.txEnable = cfgTxEnable;
  in.configSane = cfgSane;
  in.batteryCutoff = batCut;
  in.inhibit = SMARTFOX_RF_INHIBIT;
  in.manualOnly = SMARTFOX_RF_MANUAL;
  in.rfTests = true;
  RfTestRefusal r = hwReady ? policy.startRfTest(in, seconds * 1000UL, kind) : RFR_CONFIG; // not set up: no test
  if (r != RFR_OK) {
    guard = chipFault;
    return r;
  }
#if defined(ARDUINO_ARCH_RP2040)
  // A bus that does not answer costs 25 ms per transfer (the core's own
  // figure; said again here because the test's stop bound rests on it).
  Wire1.setTimeout(25);
#endif
  wanted = false; // the test asks for the carrier itself
  rep = RfTestReport();
  repLive = false;
  testActive = true;
  wdtStart();
  wdtRunning = true;
  apply();
  return RFR_OK;
#else
  (void)seconds;
  (void)kind;
  return SMARTFOX_RF_INHIBIT ? RFR_INHIBIT : RFR_NOT_BENCH;
#endif
}

void rfTestStop(RfTestEnd why) {
  policy.stopRfTest(why);
  wanted = false; // off now; testActive as for rfDryRunStop()
  rfGateTick();
}

bool rfTestKeepAlive() {
  bool running = policy.rfTest();
  if (policy.rfTestKeepAlive(millis()))
    return true;
  if (running) {
    // It came too late: the test is over, and the carrier goes off now, not
    // at the next look at the gate.
    wanted = false;
    rfGateTick();
  }
  return false;
}

void rfTestStep(uint32_t ms) {
  policy.rfTestStep(millis(), ms);
  rfGateTick();
}

bool rfTestCapable() { return SMARTFOX_RF_TESTS; }
bool rfManualOnly() { return SMARTFOX_RF_MANUAL; }

bool rfExitGuarded() {
  // On, or being switched on at this moment (USB callbacks ask this too).
  return MANUAL || guard || applied || (wanted && policy.outputAllowed());
}

bool rfTestQuiet() {
#if SMARTFOX_RF_TESTS
  return testActive && policy.rfTest();
#else
  return false;
#endif
}

bool rfOffConfirmed() {
#if SMARTFOX_RF_TESTS
  return !chipFault;
#else
  return true;
#endif
}

RfChipInfo rfChipInfo() {
#if SMARTFOX_RF_TESTS
  return chipInfo;
#else
  return RfChipInfo();
#endif
}

RfTestReport rfTestReport() {
#if SMARTFOX_RF_TESTS
  RfTestReport r = rep;
  if (repLive)
    r.carrierMs += (uint32_t)(millis() - repSince);
  return r;
#else
  return RfTestReport();
#endif
}

bool rfExitPrepare() {
  // (exitWanted: asked for from a USB callback while the output was on; it
  // has been switched off since.)
  const bool confirm = rfExitGuarded() || policy.rfTest() || exitWanted != FOX_EXIT_NONE;
  // Main loop only (I2C). Whatever transmits is over from here on, and
  // nothing comes on again.
  if (policy.rfTest())
    policy.stopRfTest(RFT_EXIT);
  wanted = false;
  exiting = true;
  apply(); // output off (library calls), an RF test's watchdog disarmed
  if (!confirm) {
    // The output was not on. "Off" is said once more all the same, so that
    // it is the last thing the chip hears; the answer changes nothing. Before
    // setup() has got to the chip (firmwareupdate.txt at start-up) it may
    // still be doing what it did when the processor was reset.
    if (hwReady) {
      si5351.output_enable(SI5351_CLK0, 0);
    } else {
      busBegin();
      regWrite(3, 0xFF);
    }
    return true;
  }
  bool ok = false;
  for (int i = 0; i < 3 && !ok; i++) {
    if (hwReady) {
      si5351.output_enable(SI5351_CLK0, 0);
      si5351.set_clock_pwr(SI5351_CLK0, 0);
    } else if (i == 0) {
      busBegin();
    }
    if (!hwReady || i > 0) {
      regWrite(3, 0xFF);  // all outputs disabled
      regWrite(16, 0x80); // CLK0 powered down
    }
    applied = false;
#if SMARTFOX_RF_TESTS
    noteCarrier(false);
    stagePowered = false;
#endif
    ok = chipReadsOff(true);
  }
#if SMARTFOX_RF_TESTS
  if (wdtRunning) {
    wdtStop();
    wdtRunning = false;
  }
#endif
  if (!ok) {
    // Not confirmed: stay in the firmware, which has the output off as far
    // as it can tell and can be told again; the next exit asks the chip
    // again. No RF test after this.
#if SMARTFOX_RF_TESTS
    chipFault = true;
#endif
    guard = true;
    exiting = false;
  }
  return ok;
}

bool rfHwSilenceEarly() {
#if SMARTFOX_RF_TESTS && defined(ARDUINO_ARCH_RP2040)
  // Switched on, or the reset button: only the manual-RF bench firmware
  // does this then. After a restart by the watchdog or by the firmware
  // itself (both leave their mark in the watchdog) every firmware with RF
  // tests does.
  if (!MANUAL && !watchdog_caused_reboot())
    return true;
  // The Si5351 keeps doing what it was told through a restart of the
  // processor. Before anything else: all outputs disabled (register 3) and
  // CLK0 powered down (register 16), without the library, which is set up
  // much later.
  busBegin();
  for (int i = 0; i < 3; i++) {
    regWrite(3, 0xFF);
    regWrite(16, 0x80);
    if (chipReadsOff(true))
      return true;
    delay(5);
  }
  return false;
#else
  return true;
#endif
}

bool foxAbort() {
  if (!testActive && !runActive)
    return false;
  rfGateTick();
  if (testActive)
    return !(policy.dryRun() || policy.rfTest());
  return runOver;
}

// Does the gate have to be looked at while the playback code waits?
static bool delayInSlices() {
  if (MANUAL)
    return true;
  if (testActive)
    return guard; // an RF test; a test without RF has no output to lose
  return wanted; // the carrier is on, or would come on: nothing else can ask for it meanwhile
}

void foxDelay(unsigned long ms) {
  if (!delayInSlices()) {
    delay(ms);
    return;
  }
  // The same wait, in slices: the gate is looked at every few milliseconds
  // and, in an RF test, the web page (Stop, the page reporting in) a few
  // times a second.
  // (The page's turn is counted across waits: Morse elements are shorter
  // than RF_TEST_SERVICE_MS, and Stop must not wait for a character's end.)
  uint32_t start = millis();
  for (;;) {
    rfGateTick();
    uint32_t now = millis(), gone = now - start;
    if (gone >= ms)
      return;
    if (testActive && serviceFn && (uint32_t)(now - lastService) >= RF_TEST_SERVICE_MS) {
      lastService = now;
      serviceFn();
      continue;
    }
    uint32_t left = ms - gone;
    delay(left > RF_GATE_SLICE_MS ? RF_GATE_SLICE_MS : left);
  }
}

// The gate, and during an RF test the web page too (Stop, the page reporting
// in), in every firmware: outside a test foxService() is the gate only.
void foxAudioTick() { foxService(); }

void foxServiceHook(void (*fn)()) { serviceFn = fn; }

void foxService() {
  rfGateTick();
  if (!testActive || !serviceFn)
    return;
  uint32_t now = millis();
  if ((uint32_t)(now - lastService) < 25)
    return;
  lastService = now;
  serviceFn();
}

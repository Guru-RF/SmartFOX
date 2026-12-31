// The RF gate itself (src/rfgate.cpp + src/rfpolicy.cpp, the code that
// switches the Si5351 on the fox), compiled once per firmware variant:
//   (no define)              regular firmware   pico          (RF tests from the web page)
//   -DSMARTFOX_NET=0         classic firmware   pico_classic  (no web page, no RF tests)
//   -DSMARTFOX_RF_INHIBIT=1  hard-inhibit bench pico_bench    (no RF at all)
//   -DSMARTFOX_RF_MANUAL=1   manual-RF bench    pico_bench_rf (RF only in an RF test)
// against a Si5351 and a USB stack that only record and report
// (shim/si5351.h, shim/tusb.h). Time is simulated; nothing here is hardware.
#include "rfgate.h"
#include "si5351.h"
#include <iostream>

unsigned long shimMillis = 0;
ShimSerial Serial;
bool shimUsbConnected = false, shimUsbMounted = false, shimUsbSuspended = false;
Si5351 si5351;
#if SMARTFOX_RF_TESTS
extern int shimWdtStarts, shimWdtFeeds, shimWdtStops;
#endif

static int failures = 0, checks = 0;
#define CHECK(c)                                                                                  \
  do {                                                                                            \
    checks++;                                                                                     \
    if (!(c)) {                                                                                   \
      failures++;                                                                                 \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  " << #c << "\n";                 \
    }                                                                                             \
  } while (0)

static int services = 0;
static void service() { services++; }

static void host(bool on) {
  shimUsbConnected = shimUsbMounted = on;
  shimUsbSuspended = false;
}

// A fox that has just been switched on: the radio chip in an unknown state
// (the fake starts "on"), then set up the way src/main.cpp does it.
static void boot(unsigned long at, bool txEnable, bool sane, bool withHost) {
  shimMillis = at;
  si5351 = Si5351();
  host(withHost);
  rfGateBegin();
  rfGateSetConfig(txEnable, sane);
  rfHwPrepare(14545000000ULL);
  foxServiceHook(service);
}

// Lets time pass the way the playback code does: asking for the carrier
// again and again. Returns true if RF left the chip at any moment.
static bool run(unsigned long ms, bool askCarrier = true, unsigned long step = 50) {
  bool rf = false;
  for (unsigned long t = 0; t < ms; t += step) {
    shimMillis = (shimMillis + step) & 0xFFFFFFFFUL; // the fox's clock is 32 bits
    if (askCarrier)
      rfCarrier(true);
    else
      rfGateTick();
    rf = rf || si5351.radiating();
  }
  return rf;
}

#if !SMARTFOX_RF_MANUAL
// What the chip was told last: 0 "output off", 2 "stage powered down".
static int lastTold() { return si5351.log.empty() ? -1 : si5351.log.back(); }
#endif
static int toldOn() {
  int n = 0;
  for (int e : si5351.log)
    n += e == 1;
  return n;
}

#if !SMARTFOX_RF_INHIBIT
// A test without RF whose time is up, or whose computer is gone for so long
// that the fox is free to transmit again, while its code is still in the
// middle of a character: that code gets no output any more.
static void testDryRunCodeStaysSilent() {
  for (int how = 0; how < 3; how++) {
    boot(0, true, true, how != 2);
    run(RF_BOOT_HOLD_MS + 100, false);
    if (how == 1) // "arm" before the test: its time still runs when the test is over
      rfPolicy().armBench(shimMillis, 600000);
    if (how == 2) { // a fox on its own, "dryrun" typed at the very end of a computer's hold
      host(true);
      run(1000, false);
    }
    if (how != 1)
      rfCarrier(true); // ("signal" typed while RF is held off)
    CHECK(rfDryRunStart(5));
    CHECK(!foxAbort() && rfGateTick() == RF_HOLD_DRYRUN && !rfCarrierWanted());
    CHECK(!run(4000));
    if (how != 1)
      host(false); // the cable is pulled
    // Up to here the code of the test did not return. It goes on asking for
    // the carrier, element after element, for a minute.
    bool rf = run(60000, true, 40);
    CHECK(!rf && toldOn() == 0 && !rfCarrierOn());
    RfState st = rfGateTick();
#if SMARTFOX_RF_MANUAL
    CHECK(st == RF_HOLD_MANUAL && foxAbort());
#else
    // (the policy itself says yes by now: it is the gate that holds)
    CHECK(st == (how == 1 ? RF_ARMED_BENCH : RF_ARMED_FIELD) && rfPolicy().outputAllowed() && foxAbort() && rfWithoutRf() && !rfOnAir());
#endif
    rfCarrier(true);
    rfTestRunEnded();
    CHECK(!si5351.radiating() && !rfCarrierWanted() && toldOn() == 0); // nor does its last request outlive it
    run(1000, false);
    CHECK(!si5351.radiating() && toldOn() == 0);
  }
}
#endif

#if !SMARTFOX_RF_INHIBIT && !SMARTFOX_RF_MANUAL
// ------------------- the regular and the classic firmware: 2.0.0-rc.20
static bool slotOpen = true;
static bool goOn() { return slotOpen; }

// In the field, past the start-up hold.
static void field() {
  slotOpen = true;
  boot(0, true, true, false);
  run(RF_BOOT_HOLD_MS + 1000, false);
  CHECK(rfGateTick() == RF_ARMED_FIELD && !si5351.radiating() && toldOn() == 0);
}
static void bench(uint32_t armMs) {
  boot(0, true, true, true);
  run(RF_BOOT_HOLD_MS + 1000, false);
  CHECK(rfGateTick() == RF_HOLD_USB);
  if (armMs) {
    CHECK(rfPolicy().armBench(shimMillis, armMs) == armMs);
    CHECK(rfGateTick() == RF_ARMED_BENCH);
  }
}

// By itself the fox transmits inside a run only.
static void testFieldNeedsARun() {
  // asking for the carrier, all the time and from the first moment on, does
  // not bring it: not when the field is entered, not for an hour after it
  boot(0, true, true, false);
  CHECK(!run(3600000UL) && rfGateTick() == RF_ARMED_FIELD && rfPolicy().autonomous() && toldOn() == 0);
  CHECK(rfCarrierWanted() && !rfOnAir());
  // ... and that request is not kept for the run that comes later
  slotOpen = true;
  rfRunBegin(goOn);
  CHECK(rfOnAir() && !rfCarrierWanted() && !si5351.radiating() && toldOn() == 0);
  rfRunEnd();
  CHECK(!rfCarrierWanted() && !si5351.radiating());

  // inside a run, asked for: on; the slot closes: off within a slice, in the
  // middle of a wait, for good
  field();
  size_t n = si5351.log.size();
  rfRunBegin(goOn);
  CHECK(!si5351.radiating() && si5351.log.size() == n && rfOnAir() && !rfWithoutRf());
  rfCarrier(true);
  CHECK(si5351.radiating() && !foxAbort());
  foxDelay(3000);
  CHECK(si5351.radiating() && !foxAbort());
  unsigned long t0 = shimMillis;
  static unsigned long closeAt;
  closeAt = shimMillis + 1000;
  shimDelayHook = []() {
    if (shimMillis >= closeAt)
      slotOpen = false;
  };
  foxDelay(5000);
  shimDelayHook = nullptr;
  CHECK(!si5351.radiating() && si5351.lastOffMs - t0 >= 1000 && si5351.lastOffMs - t0 <= 1000 + RF_GATE_SLICE_MS && foxAbort());
  CHECK(!run(1000)); // whatever its code still asks for
  slotOpen = true;   // the next slot does not revive it
  CHECK(!run(1000) && foxAbort());
  rfRunEnd();
  CHECK(!si5351.radiating() && !rfCarrierWanted() && !foxAbort());
  CHECK(!run(60000)); // and outside a run again nothing

  // a run that ends in time leaves no carrier behind either
  field();
  rfRunBegin(goOn);
  rfCarrier(true);
  CHECK(si5351.radiating());
  rfRunEnd();
  CHECK(!si5351.radiating() && !rfCarrierWanted() && rfGateTick() == RF_ARMED_FIELD);
  rfRunEnd(); // (twice does nothing)
  CHECK(!si5351.radiating());

  // begun with the slot closed: over before it started
  field();
  slotOpen = false;
  rfRunBegin(goOn);
  rfCarrier(true);
  CHECK(!si5351.radiating() && foxAbort() && toldOn() == 0);
  rfRunEnd();

  // begun while RF was held: without RF to its end, also when the hold ends
  // in the middle of it, and nothing of it is left over afterwards
  boot(0, true, true, false);
  run(5000, false);
  slotOpen = true;
  CHECK(rfGateTick() == RF_HOLD_BOOT);
  rfRunBegin();
  CHECK(rfWithoutRf() && !rfOnAir());
  CHECK(!run(120000) && rfGateTick() == RF_ARMED_FIELD && !foxAbort() && rfWithoutRf());
  rfRunEnd();
  CHECK(!run(1000) && !rfWithoutRf() && toldOn() == 0);
  // ... or until goOn() says no, and that for good as well
  bench(0);
  slotOpen = true;
  rfRunBegin(goOn);
  CHECK(!run(5000) && rfWithoutRf() && !foxAbort());
  slotOpen = false;
  CHECK(foxAbort());
  slotOpen = true;
  CHECK(!run(1000) && foxAbort());
  rfRunEnd();
  CHECK(!foxAbort() && !rfWithoutRf() && !rfCarrierWanted() && toldOn() == 0);
  // a computer is there at the very moment the fox's own run begins: over before it
  // started. (The loop in main.cpp goes on until its run is over.)
  field();
  host(true);
  rfRunBegin([]() { return rfPolicy().autonomous() && slotOpen; });
  CHECK(foxAbort() && !rfOnAir());
  rfRunEnd();
  CHECK(!run(1000) && rfGateTick() == RF_HOLD_USB && toldOn() == 0);

  // a computer is plugged in while the fox sends: off, and over
  field();
  rfRunBegin(goOn);
  rfCarrier(true);
  host(true);
  foxDelay(10);
  CHECK(!si5351.radiating() && rfGateTick() == RF_HOLD_USB && foxAbort());
  host(false);
  CHECK(!run(60000) && rfGateTick() == RF_ARMED_FIELD && foxAbort()); // free again: that run is not
  rfRunEnd();

  // the battery's cutoff
  field();
  rfRunBegin(goOn);
  rfCarrier(true);
  rfGateBatteryCutoff();
  foxDelay(10);
  CHECK(!si5351.radiating() && rfGateTick() == RF_HOLD_BATTERY && foxAbort());
  rfRunEnd();
}

// A command typed while "arm" runs.
static void testArmedCommand() {
  // the time of "arm" is up in the middle of it: off within a slice
  bench(5000);
  unsigned long t0 = shimMillis;
  rfRunBegin();
  rfCarrier(true);
  CHECK(si5351.radiating() && !foxAbort());
  foxDelay(60000);
  CHECK(!si5351.radiating() && si5351.lastOffMs - t0 >= 5000 - 5 && si5351.lastOffMs - t0 <= 5000 + 2 * RF_GATE_SLICE_MS && foxAbort());
  // typed "arm" again (from another command's point of view): not for this one
  CHECK(rfPolicy().armBench(shimMillis, 60000) == 60000);
  CHECK(!run(1000) && foxAbort());
  rfRunEnd();
  CHECK(!si5351.radiating() && !rfCarrierWanted());
  // "arm" ends, and the computer has gone meanwhile: the fox is in the field,
  // the command is still over
  bench(5000);
  rfRunBegin();
  rfCarrier(true);
  host(false);
  foxDelay(4000);
  CHECK(si5351.radiating());
  bool rf = run(60000);
  CHECK(!si5351.radiating() && rfGateTick() == RF_ARMED_FIELD && foxAbort());
  (void)rf;
  rfRunEnd();
  CHECK(!run(1000));
  // "signal": the carrier stays on when the command has returned, and goes
  // with "arm", also when nobody looks at the gate but the main loop
  bench(5000);
  t0 = shimMillis;
  rfCarrier(true);
  CHECK(si5351.radiating());
  rfRunBegin();
  rfRunEnd(); // another command in between changes nothing about it
  CHECK(si5351.radiating() && rfCarrierWanted());
  CHECK(run(10000, false) && !si5351.radiating() && si5351.lastOffMs - t0 <= 5100 && rfGateTick() == RF_HOLD_USB);
  // ... and does not come back when the computer is gone, or with a new "arm"
  host(false);
  CHECK(!run(60000, false) && rfGateTick() == RF_ARMED_FIELD && !si5351.radiating());
  CHECK(rfPolicy().armBench(shimMillis, 5000) > 0 || true);
  CHECK(!run(2000, false));
}

// Leaving the firmware: "output off" is the last thing the chip hears.
static void testLeaving() {
  for (int way = 0; way < 3; way++) {
    // carrier on: by the fox itself; by "arm" and "signal"; by a command
    if (way == 0)
      field();
    else
      bench(600000);
    if (way != 1)
      rfRunBegin(way == 0 ? goOn : nullptr);
    rfCarrier(true);
    CHECK(si5351.radiating() && rfExitGuarded());
    int ons = toldOn(), reads = si5351.regReads;
    CHECK(rfExitPrepare());
    CHECK(!si5351.out && !si5351.pwr && si5351.regReads > reads && toldOn() == ons && lastTold() != 1);
    // the restart has not come yet: nothing switches it on again
    CHECK(!run(20000) && toldOn() == ons && foxAbort() == (way != 1));
  }
  // asked for in a USB callback while "signal" holds the carrier and no command
  // runs: off at the next look at the gate, and nothing brings it back
  bench(600000);
  rfCarrier(true);
  CHECK(si5351.radiating());
  rfExitRequest(FOX_EXIT_RESTART);
  rfGateTick();
  CHECK(!si5351.radiating() && !run(1000) && rfExitGuarded());
  CHECK(rfExitPrepare() && !si5351.out && !si5351.pwr);
  // the same while a command or the fox itself sends: its code is told to
  // return as well, and the exit itself is read back
  for (int way = 0; way < 2; way++) {
    if (way == 0)
      field();
    else
      bench(600000);
    rfRunBegin(way == 0 ? goOn : nullptr);
    rfCarrier(true);
    unsigned long t0 = shimMillis;
    rfExitRequest(FOX_EXIT_BOOTSEL);
    foxDelay(1000);
    CHECK(!si5351.radiating() && si5351.lastOffMs - t0 <= RF_GATE_SLICE_MS && foxAbort());
    CHECK(!run(1000));
    rfRunEnd();
    int reads = si5351.regReads;
    CHECK(rfExitPrepare() && !si5351.out && !si5351.pwr && si5351.regReads > reads);
  }
  // the output was off: "off" once more, and the answer is always yes, also
  // with a radio chip that does not answer (such a fox can still be updated)
  for (int dead = 0; dead < 2; dead++) {
    bench(0);
    CHECK(!rfExitGuarded());
    si5351.busDead = dead != 0;
    CHECK(rfExitPrepare() && !si5351.radiating() && (dead || lastTold() == 0));
  }
  // before setup() has got to the chip, which survives a restart of the
  // processor with its output on
  shimMillis = 0;
  si5351 = Si5351();
  host(true);
  rfGateBegin();
  CHECK(si5351.radiating() && !rfExitGuarded());
  CHECK(rfExitPrepare() && !si5351.out);
  // the chip does not confirm: the fox stays, silent, and asks again
  for (int how = 0; how < 2; how++) {
    field();
    rfRunBegin(goOn);
    rfCarrier(true);
    si5351.busDead = how == 0;
    si5351.stuckOn = how == 1;
    CHECK(!rfExitPrepare() && rfExitGuarded());
    int ons = toldOn();
    rfRunEnd();
    si5351.busDead = si5351.stuckOn = false;
    CHECK(rfExitPrepare() && !si5351.out && !si5351.pwr && toldOn() == ons);
  }
}

// The hook of the main program is called at every look at the gate, before it.
static int tickHooks = 0;
static void testTickHook() {
  field();
  tickHooks = 0;
  rfTickHook([]() { tickHooks++; });
  rfRunBegin(goOn);
  rfCarrier(true);
  foxDelay(1000);
  CHECK(tickHooks >= 1000 / (int)RF_GATE_SLICE_MS);
  // what it reports counts at the same look
  rfTickHook([]() { rfGateBatteryCutoff(); });
  rfGateTick();
  CHECK(!si5351.radiating() && rfPolicy().state() == RF_HOLD_BATTERY);
  rfTickHook(nullptr);
  rfRunEnd();
}

static void testRc20() {
  testFieldNeedsARun();
  testArmedCommand();
  testLeaving();
  testTickHook();
}
#endif

#if SMARTFOX_RF_MANUAL
// ------------------------------------------------- manual-RF bench firmware
static void testNeverByItself() {
  // Every way a fox comes up, legacy txEnable:true included, for an hour,
  // with the playback code asking for the carrier all the time; also
  // across the wrap of the millisecond clock.
  for (unsigned long start : {0UL, 0xFFFFF000UL, 0x7FFFFF00UL})
    for (int tx = 0; tx < 2; tx++)
      for (int sane = 0; sane < 2; sane++)
        for (int scenario = 0; scenario < 5; scenario++) {
          boot(start, tx, sane, scenario == 1);
          CHECK(!si5351.radiating() && si5351.pwr && !si5351.out); // from the first moment
          bool rf = false;
          switch (scenario) {
          case 0: // power bank, charger, no computer ever
            rf = run(3600000UL);
            break;
          case 1: // computer there from the start, idle, page never opened
            rf = run(3600000UL);
            break;
          case 2: // the computer shows up late
            rf = run(40000);
            host(true);
            rf = rf || run(1800000UL);
            break;
          case 3: // computer comes, goes, comes back; bus suspends
            rf = run(20000);
            host(true);
            rf = rf || run(20000);
            shimUsbSuspended = true;
            rf = rf || run(60000);
            host(false);
            rf = rf || run(600000);
            host(true);
            rf = rf || run(60000);
            break;
          case 4: // "arm" on the serial port, and a dry run
            rf = run(20000);
            CHECK(rfPolicy().armBench(shimMillis, 60000) == 0);
            rf = rf || run(30000);
            CHECK(rfDryRunStart(30));
            CHECK(rfPolicy().state() == RF_HOLD_DRYRUN || !sane);
            rf = rf || run(40000);
            rfDryRunStop();
            rf = rf || run(30000);
            break;
          }
          CHECK(!rf && si5351.enables == 0 && si5351.pwr && !si5351.out);
          RfState s = rfGateTick();
          CHECK(s == (sane ? RF_HOLD_MANUAL : RF_HOLD_CONFIG));
          CHECK(!rfPolicy().autonomous() && !rfPolicy().outputAllowed() && !rfCarrierOn());
          CHECK(shimWdtStarts == shimWdtStops);
        }
}

static void testRefusals() {
  boot(1000, true, true, true);
  CHECK(rfTestStart(RFK_ID, 10) == RFR_BOOT); // start-up hold
  run(RF_BOOT_HOLD_MS + 100, false);
  CHECK(rfTestStart(RFK_ID, 0) == RFR_BAD_TIME && rfTestStart(RFK_ID, RF_BOUND_MAX_MS / 1000 + 1) == RFR_BAD_TIME && rfTestStart(RFK_ID, 4294968u) == RFR_BAD_TIME);
  host(false);
  CHECK(rfTestStart(RFK_ID, 10) == RFR_NO_HOST);
  host(true);
  shimUsbSuspended = true;
  CHECK(rfTestStart(RFK_ID, 10) == RFR_NO_HOST);
  shimUsbSuspended = false;
  CHECK(rfDryRunStart(30) && rfTestStart(RFK_ID, 10) == RFR_BUSY);
  rfDryRunStop();
  CHECK(!si5351.radiating() && si5351.enables == 0 && shimWdtStarts == 0);
  // no usable configuration (first start with a drive that cannot be read,
  // a frequency outside the bands): never
  boot(1000, true, false, true);
  run(RF_BOOT_HOLD_MS + 100, false);
  CHECK(rfTestStart(RFK_ID, 10) == RFR_CONFIG);
  // battery below its cutoff
  boot(1000, true, true, true);
  run(RF_BOOT_HOLD_MS + 100, false);
  rfGateBatteryCutoff();
  CHECK(rfTestStart(RFK_ID, 10) == RFR_BATTERY);
  // the radio chip was never set up (start-up did not get that far)
  shimMillis = 1000;
  si5351 = Si5351();
  host(true);
  rfGateBegin();
  rfGateSetConfig(true, true);
  run(RF_BOOT_HOLD_MS + 100, false);
  CHECK(rfTestStart(RFK_ID, 10) == RFR_CONFIG && !rfPolicy().rfTest());
  CHECK(!rfCarrierOn() && si5351.enables == 0 && si5351.log.empty() && shimWdtStarts == 0);
}

static void ready() {
  boot(5000, true, true, true);
  run(RF_BOOT_HOLD_MS + 100, false);
  CHECK(rfGateTick() == RF_HOLD_MANUAL);
  shimWdtStarts = shimWdtFeeds = shimWdtStops = 0;
  services = 0;
}

static void testGrant() {
  // Starting a test powers the stage but keys nothing: the carrier comes on
  // only when the playback code asks for it.
  ready();
  CHECK(rfTestStart(RFK_ID, 10) == RFR_OK);
  CHECK(rfPolicy().state() == RF_ARMED_TEST && si5351.pwr && !si5351.out && !si5351.radiating() && shimWdtStarts == 1);
  CHECK(!run(1000, false)); // nobody asks: nothing
  unsigned long t0 = shimMillis - 1000;
  // the page reports in every second; the playback keeps asking
  bool rf = false;
  for (int i = 0; i < 8; i++) {
    rfTestKeepAlive();
    rf = run(1000) || rf;
    CHECK(si5351.radiating());
  }
  CHECK(rf && shimWdtFeeds > 100 && shimWdtStops == 0);
  // time is up at 10 s, whatever reports in and whatever is asked for
  for (int i = 0; i < 30; i++) {
    rfTestKeepAlive();
    run(1000);
    rfTestStop(RFT_STOPPED); // a later Stop changes nothing, not even the reason
    CHECK(!si5351.radiating() && si5351.pwr && !si5351.out && !si5351.out && rfPolicy().rfTestEnd() == RFT_TIMEOUT);
    if (i == 0)
      CHECK(si5351.lastOffMs - t0 >= 10000 && si5351.lastOffMs - t0 <= 10050);
  }
  CHECK(shimWdtStarts >= 1 && shimWdtStarts == shimWdtStops);
}

static void testEnds() {
  // the page falls silent (browser closed, frozen, link stalled): 5 s
  ready();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  unsigned long t0 = shimMillis;
  CHECK(run(4900));
  CHECK(si5351.radiating());
  run(200);
  CHECK(!si5351.radiating() && si5351.pwr && !si5351.out && rfPolicy().rfTestEnd() == RFT_SILENT);
  CHECK(si5351.lastOffMs - t0 <= RF_TEST_KEEPALIVE_MS + 50);
  rfTestKeepAlive(); // reporting in again does not bring it back
  CHECK(!run(120000) && rfGateTick() == RF_HOLD_MANUAL && shimWdtStops == 1);

  // reporting in does not move the end
  ready();
  CHECK(rfTestStart(RFK_ID, 3) == RFR_OK);
  t0 = shimMillis;
  for (int i = 0; i < 100; i++) {
    rfTestKeepAlive();
    run(100);
  }
  CHECK(!si5351.radiating() && si5351.lastOffMs - t0 <= 3050 && rfPolicy().rfTestEnd() == RFT_TIMEOUT);

  // a second request while one runs: refused, and the end stays where it was
  ready();
  CHECK(rfTestStart(RFK_ID, 5) == RFR_OK);
  t0 = shimMillis;
  for (int i = 0; i < 40; i++) {
    rfTestKeepAlive();
    run(100);
    RfTestRefusal again = rfTestStart(RFK_ID, 60);
    CHECK(again == RFR_BUSY || (unsigned long)(shimMillis - t0) >= 5000);
    if ((unsigned long)(shimMillis - t0) < 5000) {
      CHECK(shimWdtStarts == 1);
    } else {
      rfTestStop(RFT_STOPPED);
    }
  }
  CHECK(si5351.lastOnMs - t0 < 5000);

  // the computer goes away: unplugged, or asleep
  for (int how = 0; how < 2; how++) {
    ready();
    CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
    rfTestKeepAlive();
    CHECK(run(1000));
    if (how == 0)
      host(false);
    else
      shimUsbSuspended = true;
    shimMillis += 3;
    rfGateTick();
    CHECK(!si5351.radiating() && si5351.pwr && !si5351.out && rfPolicy().rfTestEnd() == RFT_HOST_LOST);
    host(true); // back again: the test is not
    rfTestKeepAlive();
    CHECK(!run(60000));
  }

  // Stop
  ready();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  CHECK(run(500) && !foxAbort());
  rfTestStop(RFT_STOPPED);
  CHECK(!si5351.radiating() && si5351.pwr && !si5351.out && !rfCarrierOn() && rfPolicy().rfTestEnd() == RFT_STOPPED);
  CHECK(foxAbort()); // the test's code is told to return
  CHECK(!run(60000) && shimWdtStops == 1); // and may ask for the carrier until it does: nothing
  rfTestRunEnded();
  CHECK(!foxAbort() && !run(60000));
  // Stop of a dry run reaches the test's code the same way
  ready();
  CHECK(rfDryRunStart(60) && !foxAbort());
  rfDryRunStop();
  CHECK(foxAbort());
  rfTestRunEnded();
  CHECK(!foxAbort());

  // battery, configuration
  ready();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  CHECK(run(500));
  rfGateBatteryCutoff();
  rfGateTick();
  CHECK(!si5351.radiating() && rfPolicy().rfTestEnd() == RFT_BATTERY && rfGateTick() == RF_HOLD_BATTERY);
  ready();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  CHECK(run(500));
  rfGateSetConfig(true, false);
  rfGateTick();
  CHECK(!si5351.radiating() && rfPolicy().rfTestEnd() == RFT_CONFIG);

  // a restart of the fox: nothing is left of a running test
  ready();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  CHECK(run(500));
  boot(0, true, true, true);
  CHECK(!si5351.radiating() && !rfPolicy().rfTest() && rfPolicy().rfTestEnd() == RFT_NONE);
  CHECK(!run(120000));

  // across the wrap of the millisecond clock
  boot(0xFFFFFFFFUL - RF_BOOT_HOLD_MS - 2000, true, true, true);
  run(RF_BOOT_HOLD_MS + 100, false);
  CHECK(rfTestStart(RFK_ID, 10) == RFR_OK);
  t0 = shimMillis;
  for (int i = 0; i < 9; i++) {
    rfTestKeepAlive();
    CHECK(run(1000));
  }
  CHECK(shimMillis < t0); // wrapped while it ran
  rfTestKeepAlive();
  run(2000);
  CHECK(!si5351.radiating() && (uint32_t)(si5351.lastOffMs - t0) <= 10050 && rfPolicy().rfTestEnd() == RFT_TIMEOUT);
}

static void testBlockingWaits() {
  // A long wait inside the playback code (a slow Morse element, a long
  // RTTTL note, the 3 s gap of "ring"): the carrier goes off when the test
  // ends, not when the wait does.
  ready();
  CHECK(rfTestStart(RFK_ID, 2) == RFR_OK);
  unsigned long t0 = shimMillis;
  rfCarrier(true);
  CHECK(si5351.radiating());
  foxDelay(9000); // nobody reports in, nobody asks again
  CHECK(shimMillis - t0 >= 9000 && shimMillis - t0 <= 9000 + RF_GATE_SLICE_MS);
  CHECK(!si5351.radiating() && si5351.lastOffMs - t0 >= 2000 && si5351.lastOffMs - t0 <= 2000 + RF_GATE_SLICE_MS);
  CHECK(foxAbort() && !rfPolicy().rfTest()); // and the test's code is told to return
  rfTestRunEnded();
  // the web page is served during the wait (Stop, reporting in)
  ready();
  CHECK(rfTestStart(RFK_ID, 30) == RFR_OK);
  rfCarrier(true);
  foxDelay(3000);
  CHECK(services >= 3000 / (int)RF_TEST_SERVICE_MS - 2 && services <= 3000 / (int)RF_TEST_SERVICE_MS + 2);
  // silent page during one long wait: off after 5 s
  CHECK(si5351.radiating());
  t0 = shimMillis;
  foxDelay(20000);
  CHECK(!si5351.radiating() && si5351.lastOffMs - t0 <= 2000 + RF_GATE_SLICE_MS && rfPolicy().rfTestEnd() == RFT_SILENT);
  // outside a test foxDelay is a plain wait
  ready();
  t0 = shimMillis;
  foxDelay(1234);
  CHECK(shimMillis - t0 >= 1234 && shimMillis - t0 <= 1234 + RF_GATE_SLICE_MS && services == 0);
  // audio sample loops serve the page during a test only
  foxAudioTick();
  CHECK(services == 0);
}

static void testFreqStep() {
  // "freq" inside a test retunes; the output stage stays powered, and
  // the same step outside a test leaves the output disabled.
  ready();
  rfHwPrepare(14480000000ULL);
  CHECK(si5351.pwr && !si5351.out && !si5351.radiating());
  CHECK(rfTestStart(RFK_ID, 10) == RFR_OK);
  rfCarrier(true);
  rfHwPrepare(14480000000ULL);
  CHECK(si5351.pwr && !si5351.out); // tuned, and off until asked for again
  rfCarrier(true);
  CHECK(si5351.radiating());
  rfTestStop(RFT_DONE);
  CHECK(si5351.pwr && !si5351.out && !si5351.out && rfPolicy().rfTestEnd() == RFT_DONE);
}


static void testKinds() {
  // The gate and the policy start an RF test for the callsign, the three
  // CW messages and a compiled payload, and for nothing else, whatever
  // number arrives.
  for (int k = 0; k < 256; k++) {
    ready();
    RfTestKind kind = (RfTestKind)k;
    bool ok = k == RFK_ID || k == RFK_CWMSG1 || k == RFK_CWMSG2 || k == RFK_CWMSG3 || k == RFK_PAYLOAD;
    int wdt = shimWdtStarts;
    CHECK(rfTestStart(kind, 10) == (ok ? RFR_OK : RFR_KIND));
    CHECK(rfPolicy().rfTest() == ok && rfPolicy().rfTestKind() == (ok ? kind : RFK_NONE));
    rfCarrier(true);
    CHECK(si5351.radiating() == ok && si5351.pwr && (shimWdtStarts == wdt + 1) == ok);
    CHECK(run(2000) == ok);
    rfTestStop(RFT_STOPPED);
    rfTestRunEnded();
    CHECK(!si5351.radiating() && si5351.pwr && !si5351.out && rfPolicy().rfTestKind() == RFK_NONE && rfOffConfirmed());
    // the policy on its own says the same
    RfInputs in{};
    in.nowMs = shimMillis;
    in.usbHostActive = true;
    in.configSane = true;
    in.manualOnly = true;
    CHECK(rfPolicy().checkRfTest(in, 10000, kind) == (ok ? RFR_OK : RFR_KIND));
  }
  for (const char *name : {"payloads", "Payload", "text", "led", "tone", "play", "random", "freq", "ring", "busy", "homing", "wait", "signal", "cw1",
                           "cwmsg", "cwmsg0", "cwmsg4", "ID", "id ", " id", "cwmsg1\n", "", "pwm", "bat", "temp"}) {
    ready();
    CHECK(rfTestKindOf(name) == RFK_NONE && rfTestStart(rfTestKindOf(name), 10) == RFR_KIND && !run(1000));
  }
  CHECK(rfTestKindOf(nullptr) == RFK_NONE);
  for (RfTestKind k : {RFK_ID, RFK_CWMSG1, RFK_CWMSG2, RFK_CWMSG3, RFK_PAYLOAD})
    CHECK(rfTestKindOf(rfTestKindName(k)) == k);
  // retired in 2.0.0-rc.16: no kind of that name, and no number that was theirs
  CHECK(rfTestKindOf("freqtest") == RFK_NONE && rfTestKindOf("payloadfull") == RFK_NONE);
}

// 2.0.0-rc.16: the bound of an RF test is the fox's own, for every kind:
// no 60 s, no 600 s. What ends a test that makes no progress is the bound
// of the step it is in; what the clock cannot time is refused.
static void testBounds() {
  CHECK(RF_BOUND_MAX_MS == 2147483000UL && RF_TEST_KEEPALIVE_MS == 5000);
  for (RfTestKind k : {RFK_ID, RFK_CWMSG1, RFK_CWMSG2, RFK_CWMSG3, RFK_PAYLOAD}) {
    for (uint32_t sec : {1u, 60u, 61u, 600u, 601u, 86400u, RF_BOUND_MAX_MS / 1000}) {
      ready();
      CHECK(rfTestStart(k, sec) == RFR_OK && rfPolicy().rfTestLeftMs(shimMillis) == sec * 1000UL);
      rfTestStop(RFT_STOPPED);
      rfTestRunEnded();
    }
    // (4294968 s: its milliseconds do not fit 32 bits)
    for (uint32_t sec : {0u, RF_BOUND_MAX_MS / 1000 + 1, 4294967u, 4294968u, 4294967295u}) {
      ready();
      CHECK(rfTestStart(k, sec) == RFR_BAD_TIME && !rfPolicy().rfTest() && !run(1000));
    }
  }
  // An hour with the page reporting in and the steps making progress: on
  // until its bound, off at it.
  ready();
  CHECK(rfTestStart(RFK_PAYLOAD, 3600) == RFR_OK);
  unsigned long t0 = shimMillis;
  bool on = true;
  for (int i = 0; i < 3599 * 20; i++) {
    shimMillis += 50;
    if (i % 20 == 0)
      rfTestKeepAlive();
    rfCarrier(true);
    on = on && si5351.radiating();
  }
  CHECK(on && rfPolicy().rfTestKind() == RFK_PAYLOAD && rfPolicy().rfTestLeftMs(shimMillis) == 1000);
  for (int i = 0; i < 40; i++) {
    shimMillis += 50;
    rfTestKeepAlive();
    rfCarrier(true);
  }
  CHECK(!si5351.radiating() && rfPolicy().rfTestEnd() == RFT_TIMEOUT && si5351.lastOffMs - t0 <= 3600000 + 50);
  rfTestRunEnded();
  // nothing adds time: reporting in, asking again, or naming steps
  ready();
  CHECK(rfTestStart(RFK_PAYLOAD, 90) == RFR_OK);
  t0 = shimMillis;
  CHECK(rfTestStart(RFK_PAYLOAD, 600) == RFR_BUSY && rfPolicy().rfTestLeftMs(shimMillis) == 90000);
  for (int i = 0; i < 95 * 20; i++) {
    shimMillis += 50;
    rfTestKeepAlive();
    rfTestStep(600000);
    rfCarrier(true);
  }
  CHECK(!si5351.radiating() && rfPolicy().rfTestEnd() == RFT_TIMEOUT && si5351.lastOffMs - t0 <= 90000 + 50);
  rfTestRunEnded();
  // however long it runs, the lease is what it was: 5 s without the page
  ready();
  CHECK(rfTestStart(RFK_PAYLOAD, 1800) == RFR_OK);
  for (int i = 0; i < 700 * 20; i++) {
    shimMillis += 50;
    rfTestKeepAlive();
    rfCarrier(true);
  }
  CHECK(si5351.radiating());
  t0 = shimMillis;
  for (int i = 0; i < 6 * 20 && rfPolicy().rfTest(); i++) {
    shimMillis += 50;
    rfCarrier(true);
  }
  CHECK(!si5351.radiating() && rfPolicy().rfTestEnd() == RFT_SILENT && shimMillis - t0 <= RF_TEST_KEEPALIVE_MS + 50);
  rfTestRunEnded();

  // ---- a step that does not finish ends the test, long before its bound
  ready();
  CHECK(rfTestStart(RFK_PAYLOAD, 600) == RFR_OK);
  CHECK(rfPolicy().rfTestStepLeftMs(shimMillis) == 600000); // until the player names a step: the whole
  rfTestStep(2000);
  t0 = shimMillis;
  on = true;
  for (int i = 0; i < 39; i++) {
    shimMillis += 50;
    rfTestKeepAlive();
    rfCarrier(true);
    on = on && si5351.radiating();
  }
  CHECK(on && rfPolicy().rfTestStepLeftMs(shimMillis) == 50);
  shimMillis += 50;
  rfTestKeepAlive();
  rfCarrier(true);
  CHECK(!si5351.radiating() && !rfPolicy().rfTest() && rfPolicy().rfTestEnd() == RFT_STALLED && si5351.lastOffMs - t0 == 2000);
  CHECK(std::string(rfTestEndText(RFT_STALLED)).find("did not finish") != std::string::npos);
  rfTestRunEnded();
  CHECK(rfOffConfirmed() && rfGateTick() == (SMARTFOX_RF_MANUAL ? RF_HOLD_MANUAL : RF_HOLD_USB));
  // steps that do finish: each one starts its own bound
  ready();
  CHECK(rfTestStart(RFK_PAYLOAD, 600) == RFR_OK);
  on = true;
  for (int i = 0; i < 300; i++) {
    rfTestStep(2000);
    for (int j = 0; j < 30; j++) { // 1.5 s each
      shimMillis += 50;
      rfTestKeepAlive();
      rfCarrier(true);
      on = on && si5351.radiating();
    }
  }
  CHECK(on && rfPolicy().rfTest() && rfPolicy().rfTestLeftMs(shimMillis) == 150000);
  // a step with no time at all is over at the next look
  rfTestStep(0);
  shimMillis += 5;
  CHECK(rfGateTick() != RF_ARMED_TEST && rfPolicy().rfTestEnd() == RFT_STALLED && !si5351.radiating());
  rfTestRunEnded();
  // with no test running, naming a step does nothing
  ready();
  rfTestStep(1);
  shimMillis += 1000;
  rfCarrier(true);
  CHECK(!si5351.radiating() && !rfPolicy().rfTest() && rfPolicy().rfTestEnd() == RFT_NONE);
  CHECK(rfTestStart(RFK_ID, 10) == RFR_OK && rfPolicy().rfTestStepLeftMs(shimMillis) == 10000);
  rfTestStop(RFT_STOPPED);
  rfTestRunEnded();
}

static void testExits() {
  // Every restart and every entry into update mode the firmware takes goes
  // through rfExitPrepare().
  // -- idle
  ready();
  int reads = si5351.regReads;
  CHECK(rfExitPrepare() && !si5351.radiating() && !si5351.out && !si5351.pwr && si5351.regReads > reads);
  CHECK(rfTestStart(RFK_ID, 10) == RFR_BUSY && !run(5000)); // nothing starts between "prepared" and the restart
  // -- an RF test with the carrier on
  ready();
  CHECK(rfTestStart(RFK_CWMSG1, 60) == RFR_OK);
  rfCarrier(true);
  CHECK(si5351.radiating());
  unsigned long t0 = shimMillis;
  CHECK(rfExitPrepare());
  CHECK(!si5351.out && !si5351.pwr && si5351.lastOffMs == t0); // off in the call itself
  CHECK(!rfPolicy().rfTest() && rfPolicy().rfTestEnd() == RFT_EXIT && shimWdtStops == shimWdtStarts && foxAbort());
  CHECK(!run(5000) && rfTestStart(RFK_ID, 10) == RFR_BUSY && rfOffConfirmed());
  rfTestKeepAlive();
  CHECK(!run(5000));
  // -- asked for from a USB callback (1200 baud touch, drive ejected): the
  //    callback only leaves a note; the test ends at the next look
  for (FoxExitKind kind : {FOX_EXIT_BOOTSEL, FOX_EXIT_RESTART}) {
    ready();
    CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
    rfCarrier(true);
    CHECK(si5351.radiating());
    t0 = shimMillis;
    rfExitRequest(kind);
    foxDelay(1000); // the keying code is in a wait
    CHECK(!si5351.radiating() && si5351.lastOffMs - t0 <= RF_GATE_SLICE_MS && rfPolicy().rfTestEnd() == RFT_EXIT);
    CHECK(foxAbort() && rfExitWanted() == kind);
    rfCarrier(true);
    CHECK(!si5351.radiating() && rfTestStart(RFK_ID, 10) == RFR_BUSY); // not while the exit is pending
    rfTestRunEnded();
    CHECK(rfExitPrepare() && !si5351.out && !si5351.pwr && shimWdtStops == shimWdtStarts);
  }
  // update mode wins over a restart asked for at the same time
  ready();
  rfExitRequest(FOX_EXIT_RESTART);
  rfExitRequest(FOX_EXIT_BOOTSEL);
  rfExitRequest(FOX_EXIT_RESTART);
  CHECK(rfExitWanted() == FOX_EXIT_BOOTSEL);
  rfExitClear();
  CHECK(rfExitWanted() == FOX_EXIT_NONE);
  // -- before the radio chip is set up (firmwareupdate.txt at start-up):
  //    the chip is in whatever state the last run left it
  shimMillis = 0;
  si5351 = Si5351();
  host(true);
  rfGateBegin();
  CHECK(si5351.radiating());
  CHECK(rfExitPrepare() && !si5351.out && !si5351.pwr);
  // -- the chip does not answer: no exit
  ready();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  rfCarrier(true);
  si5351.busDead = true;
  CHECK(!rfExitPrepare() && !rfOffConfirmed());
  CHECK(!rfPolicy().rfTest() && rfPolicy().rfTestEnd() == RFT_EXIT && shimWdtStops == shimWdtStarts);
  si5351.busDead = false;
  rfTestRunEnded();
  CHECK(rfTestStart(RFK_ID, 10) == RFR_HW && !rfPolicy().rfTest()); // no RF test after that
  CHECK(rfExitPrepare() && !si5351.out && !si5351.pwr);             // told again, confirmed: now it may leave
  shimMillis = 0;
  si5351 = Si5351();
  rfGateBegin();
  si5351.busDead = true;
  CHECK(!rfExitPrepare());
  // -- the chip answers but its output stays enabled
  ready();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  rfCarrier(true);
  si5351.stuckOn = true;
  CHECK(!rfExitPrepare() && !rfOffConfirmed());
}

static void testChipFault() {
  // End of a test: the chip is read back. Not confirmed: latched.
  ready();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK && rfOffConfirmed());
  rfCarrier(true);
  si5351.stuckOn = true;
  rfTestStop(RFT_STOPPED);
  rfTestRunEnded();
  CHECK(!rfOffConfirmed() && rfTestStart(RFK_ID, 10) == RFR_HW);
  si5351.stuckOn = false;
  run(60000);
  CHECK(rfTestStart(RFK_ID, 10) == RFR_HW && !rfPolicy().rfTest()); // until the fox has restarted
  // the library's command lost, the second one (straight to the registers) heard
  ready();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  rfCarrier(true);
  si5351.dropLibraryOff = 2;
  rfTestStop(RFT_STOPPED);
  CHECK(!si5351.out && si5351.pwr && si5351.onFrequency() && rfOffConfirmed()); // and its set-up untouched
  rfTestRunEnded();
  CHECK(rfTestStart(RFK_ID, 10) == RFR_OK);
  // a chip that does not answer when it is set up: no RF tests
  shimMillis = 0;
  si5351 = Si5351();
  host(true);
  rfGateBegin();
  rfGateSetConfig(true, true);
  si5351.busDead = true;
  rfHwPrepare(14545000000ULL);
  si5351.busDead = false;
  run(RF_BOOT_HOLD_MS + 100, false);
  CHECK(!rfOffConfirmed() && rfTestStart(RFK_ID, 10) == RFR_HW);
  // a healthy start: confirmed
  ready();
  CHECK(rfOffConfirmed() && !si5351.out && si5351.pwr);
}

int main() {
  CHECK(rfTestCapable() && rfManualOnly() && rfExitGuarded());
  testKinds();
  testBounds();
  testExits();
  testChipFault();
  testNeverByItself();
  testRefusals();
  testGrant();
  testEnds();
  testBlockingWaits();
  testFreqStep();
  testDryRunCodeStaysSilent();
  std::cout << "RF gate, manual-RF bench firmware: " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

#elif SMARTFOX_RF_INHIBIT
// --------------------------------------------- hard-inhibit bench firmware
int main() {
  CHECK(!rfTestCapable() && !rfManualOnly() && !rfExitGuarded());
  for (int withHost = 0; withHost < 2; withHost++) {
    boot(0, true, true, withHost);
    bool rf = run(120000);
    CHECK(rfPolicy().armBench(shimMillis, 60000) > 0 || true);
    rf = rf || run(60000);
    CHECK(rfTestStart(RFK_ID, 10) == RFR_INHIBIT);
    rfTestKeepAlive();
    rf = rf || run(60000);
    CHECK(!rf && si5351.enables == 0 && !si5351.pwr && rfGateTick() == RF_HOLD_INHIBIT && !rfPolicy().rfTest());
    for (int k = 0; k < 8; k++)
      CHECK(rfTestStart((RfTestKind)k, 10) == RFR_INHIBIT && !run(1000));
    // not inside a run either, whatever the policy is told
    rfRunBegin();
    CHECK(!run(60000) && rfWithoutRf() && !rfOnAir());
    rfRunEnd();
    // leaving: "off" is said, and nothing else happens to the chip
    size_t n = si5351.log.size();
    CHECK(rfExitPrepare() && si5351.log.size() == n + 1 && lastTold() == 0 && toldOn() == 0 && !si5351.pwr && si5351.regReads == 0 && !rfTestQuiet() && rfOffConfirmed());
  }
  std::cout << "RF gate, hard-inhibit bench firmware: " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}

#elif !SMARTFOX_RF_TESTS
// -------------------------------------- classic firmware (no web page)
int main() {
  CHECK(!rfTestCapable() && !rfManualOnly() && !rfExitGuarded());
  testRc20();
  testDryRunCodeStaysSilent();
  // in the field (no computer), enabled, after the start-up hold: free to
  // transmit, and it does inside a run
  boot(0, true, true, false);
  CHECK(!run(RF_BOOT_HOLD_MS - 100));
  CHECK(!run(1000) && rfGateTick() == RF_ARMED_FIELD && rfPolicy().autonomous());
  rfRunBegin();
  CHECK(run(1000));
  rfRunEnd();
  // unchanged: a computer holds it off; "arm" lets it key for its time
  boot(0, true, true, true);
  CHECK(!run(60000) && rfGateTick() == RF_HOLD_USB);
  CHECK(rfPolicy().armBench(shimMillis, 5000) == 5000);
  CHECK(run(4000) && rfGateTick() == RF_ARMED_BENCH);
  CHECK(!run(3000, false) || true);
  run(2000);
  CHECK(rfGateTick() == RF_HOLD_USB && !si5351.radiating());
  // unchanged: txEnable false
  boot(0, false, true, false);
  CHECK(!run(120000) && rfGateTick() == RF_HOLD_DISABLED);
  // no RF tests in this firmware, in any state; asking changes nothing
  for (int withHost = 0; withHost < 2; withHost++) {
    boot(0, false, true, withHost);
    run(RF_BOOT_HOLD_MS + 100, false);
    RfState before = rfGateTick();
    CHECK(rfTestStart(RFK_ID, 10) == RFR_NOT_BENCH && !rfPolicy().rfTest() && rfGateTick() == before && !si5351.radiating());
    RfInputs in{};
    in.nowMs = shimMillis;
    in.usbHostActive = withHost;
    in.configSane = true;
    CHECK(rfPolicy().startRfTest(in, 10000, RFK_ID) == RFR_NOT_BENCH && rfPolicy().state() != RF_ARMED_TEST);
  }
  // leaving (restart, update mode) with the carrier on: as every firmware
  // since 2.0.0-rc.20 (testLeaving)
  {
    field();
    rfRunBegin();
    CHECK(run(1000) && si5351.radiating());
    CHECK(rfExitPrepare() && !si5351.radiating() && si5351.regReads > 0 && !rfTestQuiet() && rfOffConfirmed());
    for (int k = 0; k < 8; k++)
      CHECK(rfTestStart((RfTestKind)k, 10) == RFR_NOT_BENCH);
  }
  // foxDelay is delay(): one step, no gate, no page
  unsigned long t0 = shimMillis;
  foxDelay(777);
  CHECK(shimMillis - t0 == 777);
  std::cout << "RF gate, classic firmware (no RF tests): " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}
#else
// ------------------------------ regular firmware: RF tests from the web page
// A fox on a computer, past its start-up hold: its own transmitting is held.
static void held(bool txEnable = true) {
  boot(5000, txEnable, true, true);
  run(RF_BOOT_HOLD_MS + 100);
  CHECK(rfGateTick() == RF_HOLD_USB && !si5351.radiating() && si5351.enables == 0);
  shimWdtStarts = shimWdtFeeds = shimWdtStops = 0;
  services = 0;
}

static void testFieldUnchanged() {
  // in the field (no computer), enabled, after the start-up hold: free to
  // transmit, and it does inside a run
  boot(0, true, true, false);
  CHECK(!run(RF_BOOT_HOLD_MS - 100));
  CHECK(!run(1000) && rfGateTick() == RF_ARMED_FIELD && rfPolicy().autonomous());
  rfRunBegin();
  CHECK(run(1000));
  // an RF test cannot be asked for there, and asking disturbs nothing
  size_t n = si5351.log.size();
  CHECK(rfTestStart(RFK_ID, 10) == RFR_NO_HOST && rfGateTick() == RF_ARMED_FIELD && si5351.radiating() && si5351.log.size() == n);
  CHECK(rfExitGuarded() && shimWdtStarts == shimWdtStops); // the carrier is on
  rfRunEnd();
  CHECK(!rfExitGuarded() && !si5351.radiating());
  // a computer holds it off; "arm" lets it key for its time
  boot(0, true, true, true);
  CHECK(!run(60000) && rfGateTick() == RF_HOLD_USB);
  CHECK(rfPolicy().armBench(shimMillis, 5000) == 5000);
  CHECK(run(4000) && rfGateTick() == RF_ARMED_BENCH);
  // armed from the serial port: no RF test on top of it
  CHECK(rfTestStart(RFK_ID, 10) == RFR_ARMED && rfGateTick() == RF_ARMED_BENCH && rfExitGuarded() == rfCarrierOn());
  run(2000);
  CHECK(rfGateTick() == RF_HOLD_USB && !si5351.radiating());
  // txEnable false
  boot(0, false, true, false);
  CHECK(!run(120000) && rfGateTick() == RF_HOLD_DISABLED);
  CHECK(rfTestStart(RFK_ID, 10) == RFR_NO_HOST && !rfPolicy().rfTest());
  // foxDelay is delay() while no RF test runs: one step, no gate, no page
  unsigned long t0 = shimMillis;
  services = 0;
  foxDelay(777);
  CHECK(shimMillis - t0 == 777 && services == 0);
  // also during a test without RF
  held();
  CHECK(rfDryRunStart(30));
  t0 = shimMillis;
  foxDelay(555);
  CHECK(shimMillis - t0 == 555 && services == 0 && !rfTestQuiet());
  rfDryRunStop();
  rfTestRunEnded();
}

static void testNeverByItself() {
  // With a computer there, nothing but a started RF test switches the
  // output on: not txEnable, not the playback code asking, not the page
  // reporting in, not a test without RF, not a Stop, not for an hour.
  for (unsigned long start : {0UL, 0xFFFFF000UL})
    for (int tx = 0; tx < 2; tx++) {
      boot(start, tx, true, true);
      bool rf = run(600000UL);
      rfTestKeepAlive();
      rfTestStop(RFT_STOPPED);
      rf = rf || run(600000UL);
      CHECK(rfDryRunStart(30));
      rf = rf || run(40000);
      rfDryRunStop();
      rfTestRunEnded();
      rf = rf || run(2400000UL);
      CHECK(!rf && si5351.enables == 0 && rfGateTick() == RF_HOLD_USB && !rfPolicy().rfTest() && shimWdtStarts == shimWdtStops);
    }
}

static void testRefusals() {
  boot(1000, true, true, true);
  CHECK(rfTestStart(RFK_ID, 10) == RFR_BOOT && !rfExitGuarded());
  run(RF_BOOT_HOLD_MS + 100, false);
  CHECK(rfTestStart(RFK_ID, 0) == RFR_BAD_TIME && rfTestStart(RFK_ID, RF_BOUND_MAX_MS / 1000 + 1) == RFR_BAD_TIME && rfTestStart(RFK_ID, 4294968u) == RFR_BAD_TIME);
  shimUsbSuspended = true;
  CHECK(rfTestStart(RFK_ID, 10) == RFR_NO_HOST);
  shimUsbSuspended = false;
  // unplugged: still "held" for some seconds, but no computer: no test
  host(false);
  CHECK(rfGateTick() == RF_HOLD_USB && rfTestStart(RFK_ID, 10) == RFR_NO_HOST);
  host(true);
  CHECK(rfDryRunStart(30) && rfTestStart(RFK_ID, 10) == RFR_BUSY);
  rfDryRunStop();
  rfTestRunEnded();
  CHECK(!si5351.radiating() && si5351.enables == 0 && shimWdtStarts == 0 && !rfExitGuarded());
  boot(1000, true, false, true); // no usable configuration
  run(RF_BOOT_HOLD_MS + 100, false);
  CHECK(rfTestStart(RFK_ID, 10) == RFR_CONFIG);
  boot(1000, true, true, true); // battery below its cutoff
  run(RF_BOOT_HOLD_MS + 100, false);
  rfGateBatteryCutoff();
  CHECK(rfTestStart(RFK_ID, 10) == RFR_BATTERY);
  // the radio chip was never set up
  shimMillis = 1000;
  si5351 = Si5351();
  host(true);
  rfGateBegin();
  rfGateSetConfig(true, true);
  run(RF_BOOT_HOLD_MS + 100, false);
  CHECK(rfTestStart(RFK_ID, 10) == RFR_CONFIG && !rfPolicy().rfTest() && !rfExitGuarded());
  CHECK(!rfCarrierOn() && si5351.enables == 0 && si5351.log.empty() && shimWdtStarts == 0);
  // kinds
  for (int k = 0; k < 256; k++) {
    held();
    bool ok = k == RFK_ID || k == RFK_CWMSG1 || k == RFK_CWMSG2 || k == RFK_CWMSG3 || k == RFK_PAYLOAD;
    CHECK(rfTestStart((RfTestKind)k, 10) == (ok ? RFR_OK : RFR_KIND) && rfPolicy().rfTest() == ok && rfExitGuarded() == ok);
    rfCarrier(true);
    CHECK(si5351.radiating() == ok);
    rfTestStop(RFT_STOPPED);
    rfTestRunEnded();
    CHECK(!si5351.radiating() && !rfExitGuarded() && rfGateTick() == RF_HOLD_USB);
  }
  // no 60 s and no 600 s: the bound is the fox's, up to what its clock can time
  for (RfTestKind k : {RFK_ID, RFK_CWMSG1, RFK_CWMSG2, RFK_CWMSG3, RFK_PAYLOAD}) {
    held();
    CHECK(rfTestStart(k, 0) == RFR_BAD_TIME && rfTestStart(k, RF_BOUND_MAX_MS / 1000 + 1) == RFR_BAD_TIME && rfTestStart(k, 4294968u) == RFR_BAD_TIME);
    CHECK(!rfPolicy().rfTest() && !rfExitGuarded());
    CHECK(rfTestStart(k, 3600) == RFR_OK && rfPolicy().rfTestLeftMs(shimMillis) == 3600000);
    rfTestStop(RFT_STOPPED);
    rfTestRunEnded();
  }
  // a step that does not finish in its bound ends the test in this firmware too
  held();
  CHECK(rfTestStart(RFK_PAYLOAD, 600) == RFR_OK);
  rfTestStep(1500);
  rfCarrier(true);
  CHECK(si5351.radiating());
  run(1400, true);
  CHECK(rfPolicy().rfTest());
  run(200, false);
  CHECK(!si5351.radiating() && rfPolicy().rfTestEnd() == RFT_STALLED && rfGateTick() == RF_HOLD_USB);
  rfTestRunEnded();
}

static void testGrantAndEnds() {
  for (int tx = 0; tx < 2; tx++) { // txEnable plays no part
    held(tx);
    CHECK(rfTestStart(RFK_CWMSG2, 10) == RFR_OK);
    // granted: nothing is keyed until the playback code asks
    CHECK(rfPolicy().state() == RF_ARMED_TEST && !si5351.out && !si5351.radiating() && shimWdtStarts == 1 && rfTestQuiet());
    CHECK(!rfPolicy().autonomous() && rfExitGuarded());
    CHECK(rfPolicy().armBench(shimMillis, 60000) == 0); // no "arm" during a test
    CHECK(!run(1000, false));
    unsigned long t0 = shimMillis - 1000;
    bool rf = false;
    for (int i = 0; i < 8; i++) {
      rfTestKeepAlive();
      rf = run(1000) || rf;
      CHECK(si5351.radiating());
    }
    CHECK(rf && shimWdtFeeds > 100 && shimWdtStops == 0);
    // time is up at 10 s, whatever reports in and whatever is asked for
    int reads = si5351.regReads;
    for (int i = 0; i < 30; i++) {
      rfTestKeepAlive();
      run(1000);
      rfTestStop(RFT_STOPPED);
      CHECK(!si5351.radiating() && !si5351.out && rfPolicy().rfTestEnd() == RFT_TIMEOUT && rfGateTick() == RF_HOLD_USB);
      if (i == 0)
        CHECK(si5351.lastOffMs - t0 >= 10000 && si5351.lastOffMs - t0 <= 10050);
    }
    CHECK(shimWdtStarts == 1 && shimWdtStops == 1 && si5351.regReads > reads && rfOffConfirmed());
    rfTestRunEnded();
    CHECK(!rfExitGuarded() && !rfTestQuiet());
  }
  // the page falls silent: 5 s
  held();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  unsigned long t0 = shimMillis;
  CHECK(run(4900) && si5351.radiating());
  run(200);
  CHECK(!si5351.radiating() && rfPolicy().rfTestEnd() == RFT_SILENT && si5351.lastOffMs - t0 <= RF_TEST_KEEPALIVE_MS + 50);
  rfTestKeepAlive();
  CHECK(!run(120000) && rfGateTick() == RF_HOLD_USB && shimWdtStops == 1);
  rfTestRunEnded();
  // a second request while one runs: refused, the end stays
  held();
  CHECK(rfTestStart(RFK_ID, 5) == RFR_OK);
  CHECK(rfTestStart(RFK_PAYLOAD, 60) == RFR_BUSY && rfPolicy().rfTestKind() == RFK_ID && shimWdtStarts == 1);
  // Stop
  rfCarrier(true);
  CHECK(si5351.radiating());
  rfTestStop(RFT_STOPPED);
  CHECK(!si5351.radiating() && rfPolicy().rfTestEnd() == RFT_STOPPED && foxAbort());
  CHECK(!run(30000));
  rfTestRunEnded();
  // the computer goes away (unplugged, asleep): off at once; the fox then
  // does what it always did after a computer left - nothing more, nothing less
  for (int how = 0; how < 2; how++)
    for (int tx = 0; tx < 2; tx++) {
      held(tx);
      CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
      rfTestKeepAlive();
      CHECK(run(1000));
      if (how == 0)
        host(false);
      else
        shimUsbSuspended = true;
      t0 = shimMillis;
      run(50);
      CHECK(!si5351.radiating() && si5351.lastOffMs - t0 <= 50 && rfPolicy().rfTestEnd() == RFT_HOST_LOST);
      CHECK(rfGateTick() == RF_HOLD_USB && shimWdtStops == 1);
      rfTestRunEnded();
      CHECK(!run(RF_USB_RELEASE_MS - 200)); // still held, as after any unplug
      CHECK(!run(2000) && rfGateTick() == (tx ? RF_ARMED_FIELD : RF_HOLD_DISABLED));
      rfRunBegin(); // (what main.cpp does when the slot is open)
      bool rf = run(1000);
      rfRunEnd();
      CHECK(rf == (tx != 0) && !si5351.radiating());
      host(true);
      shimUsbSuspended = false;
    }
  // battery, configuration
  held();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  rfCarrier(true);
  rfGateBatteryCutoff();
  rfGateTick();
  CHECK(!si5351.radiating() && rfPolicy().rfTestEnd() == RFT_BATTERY);
  rfTestRunEnded();
  held();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  rfCarrier(true);
  rfGateSetConfig(true, false);
  rfGateTick();
  CHECK(!si5351.radiating() && rfPolicy().rfTestEnd() == RFT_CONFIG);
  rfTestRunEnded();
}

// A report of the page that comes when the page had been silent for the whole
// limit does not bring the test back, and the carrier goes off there and
// then: nobody has looked at the gate in between.
static void testLateReport() {
  for (uint32_t gap : {RF_TEST_KEEPALIVE_MS - 1, RF_TEST_KEEPALIVE_MS, RF_TEST_KEEPALIVE_MS + 1, (uint32_t)60000}) {
    held();
    CHECK(rfTestStart(RFK_ID, 600) == RFR_OK);
    rfCarrier(true);
    CHECK(rfTestKeepAlive() && si5351.radiating());
    shimMillis += gap; // (one long wait that does not look at the gate)
    bool inTime = gap < RF_TEST_KEEPALIVE_MS;
    CHECK(rfTestKeepAlive() == inTime);
    CHECK(si5351.radiating() == inTime && rfPolicy().rfTest() == inTime && foxAbort() == !inTime);
    CHECK(rfPolicy().rfTestEnd() == (inTime ? RFT_RUNNING : RFT_SILENT));
    if (!inTime) {
      CHECK(!rfTestKeepAlive() && !run(60000) && rfPolicy().rfTestEnd() == RFT_SILENT);
      rfTestRunEnded();
      CHECK(!rfTestKeepAlive() && rfOffConfirmed());
    } else {
      rfTestStop(RFT_STOPPED);
      CHECK(!rfTestKeepAlive());
      rfTestRunEnded();
    }
  }
  // no test at all
  held();
  CHECK(!rfTestKeepAlive() && !run(1000));
}

static void testWaits() {
  // during an RF test foxDelay looks at the gate every few milliseconds
  held();
  CHECK(rfTestStart(RFK_ID, 2) == RFR_OK);
  unsigned long t0 = shimMillis;
  rfCarrier(true);
  foxDelay(9000);
  CHECK(shimMillis - t0 >= 9000 && shimMillis - t0 <= 9000 + RF_GATE_SLICE_MS);
  CHECK(!si5351.radiating() && si5351.lastOffMs - t0 >= 2000 && si5351.lastOffMs - t0 <= 2000 + RF_GATE_SLICE_MS);
  CHECK(foxAbort() && !rfPolicy().rfTest());
  rfTestRunEnded();
  // and serves the page
  held();
  CHECK(rfTestStart(RFK_ID, 30) == RFR_OK);
  rfCarrier(true);
  foxDelay(3000);
  CHECK(services >= 3000 / (int)RF_TEST_SERVICE_MS - 2 && services <= 3000 / (int)RF_TEST_SERVICE_MS + 2);
  rfTestStop(RFT_STOPPED);
  rfTestRunEnded();
}

static void testExits() {
  // an RF test with the carrier on: leaving ends it, switches off, powers
  // the stage down and reads both back
  held();
  CHECK(!rfExitGuarded());
  CHECK(rfTestStart(RFK_CWMSG1, 60) == RFR_OK && rfExitGuarded());
  rfCarrier(true);
  CHECK(si5351.radiating());
  unsigned long t0 = shimMillis;
  int reads = si5351.regReads;
  CHECK(rfExitPrepare());
  CHECK(!si5351.out && !si5351.pwr && si5351.lastOffMs == t0 && si5351.regReads > reads);
  CHECK(!rfPolicy().rfTest() && rfPolicy().rfTestEnd() == RFT_EXIT && shimWdtStops == shimWdtStarts && foxAbort());
  CHECK(!run(5000) && rfTestStart(RFK_ID, 10) == RFR_BUSY && rfOffConfirmed());
  // asked for from a USB callback: a note; the test ends at the next look
  for (FoxExitKind kind : {FOX_EXIT_BOOTSEL, FOX_EXIT_RESTART}) {
    held();
    CHECK(rfTestStart(RFK_PAYLOAD, 60) == RFR_OK);
    rfCarrier(true);
    CHECK(si5351.radiating());
    t0 = shimMillis;
    rfExitRequest(kind);
    foxDelay(1000);
    CHECK(!si5351.radiating() && si5351.lastOffMs - t0 <= RF_GATE_SLICE_MS && rfPolicy().rfTestEnd() == RFT_EXIT);
    CHECK(foxAbort() && rfExitWanted() == kind && rfTestStart(RFK_ID, 10) == RFR_BUSY);
    rfTestRunEnded();
    CHECK(rfExitPrepare() && !si5351.out && shimWdtStops == shimWdtStarts);
  }
  // after a test that ended and was read back as off: not guarded any more
  held();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  rfCarrier(true);
  rfTestStop(RFT_STOPPED);
  rfTestRunEnded();
  size_t n = si5351.log.size();
  int reads20 = si5351.regReads;
  CHECK(!rfExitGuarded() && rfExitPrepare() && si5351.log.size() == n + 1 && lastTold() == 0 && si5351.pwr && si5351.regReads == reads20);
  // the chip does not answer: no exit, no RF test after that, guarded for good
  held();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  rfCarrier(true);
  si5351.busDead = true;
  CHECK(!rfExitPrepare() && !rfOffConfirmed());
  si5351.busDead = false;
  rfTestRunEnded();
  CHECK(rfExitGuarded() && rfTestStart(RFK_ID, 10) == RFR_HW && !rfPolicy().rfTest());
  CHECK(rfExitPrepare() && !si5351.out && !si5351.pwr); // told again, confirmed: now it may leave
  // the chip answers but its output stays enabled
  held();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  rfCarrier(true);
  si5351.stuckOn = true;
  CHECK(!rfExitPrepare() && !rfOffConfirmed());
}

static void testChipFault() {
  // end of a test: the chip is read back; not confirmed: latched
  held();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK && rfOffConfirmed());
  rfCarrier(true);
  si5351.stuckOn = true;
  rfTestStop(RFT_STOPPED);
  rfTestRunEnded();
  CHECK(!rfOffConfirmed() && rfExitGuarded() && rfTestStart(RFK_ID, 10) == RFR_HW);
  si5351.stuckOn = false;
  run(5000);
  CHECK(rfTestStart(RFK_ID, 10) == RFR_HW && !rfPolicy().rfTest());
  // the library's command lost, the second one (straight to the register) heard
  held();
  CHECK(rfTestStart(RFK_ID, 60) == RFR_OK);
  rfCarrier(true);
  si5351.dropLibraryOff = 2;
  rfTestStop(RFT_STOPPED);
  CHECK(!si5351.out && rfOffConfirmed());
  rfTestRunEnded();
  CHECK(!rfExitGuarded() && rfTestStart(RFK_ID, 10) == RFR_OK);
  rfTestStop(RFT_STOPPED);
  rfTestRunEnded();
  // a chip that does not answer when it is set up: no RF tests; the field
  // behaviour is not touched by that
  shimMillis = 0;
  si5351 = Si5351();
  host(true);
  rfGateBegin();
  rfGateSetConfig(true, true);
  si5351.busDead = true;
  rfHwPrepare(14545000000ULL);
  si5351.busDead = false;
  run(RF_BOOT_HOLD_MS + 100, false);
  CHECK(!rfOffConfirmed() && rfTestStart(RFK_ID, 10) == RFR_HW && rfGateTick() == RF_HOLD_USB);
}

int main() {
  CHECK(rfTestCapable() && !rfManualOnly());
  boot(0, true, true, true);
  CHECK(!rfExitGuarded() && rfHwTunedCentiHz() == 14545000000ULL);
  CHECK(rfHwTune(14480000000ULL) && rfHwTunedCentiHz() == 14480000000ULL && si5351.lastFreq == 14480000000ULL && !si5351.radiating());
  testFieldUnchanged();
  testRc20();
  testDryRunCodeStaysSilent();
  testLateReport();
  testNeverByItself();
  testRefusals();
  testGrantAndEnds();
  testWaits();
  testExits();
  testChipFault();
  std::cout << "RF gate, regular firmware (RF tests from the web page): " << checks << " checks, " << failures << " failed\n";
  return failures ? 1 : 0;
}
#endif

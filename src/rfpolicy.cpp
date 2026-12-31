#include "rfpolicy.h"
#include <string.h>

void RfPolicy::begin(uint32_t nowMs) {
  _state = RF_HOLD_BOOT;
  _bootMs = nowMs;
  _hostHold = false;
  _bench = false;
  _dry = false;
  _battery = false;
  _manual = false;
  _rfTest = false;
  _rfEnd = RFT_NONE;
}

RfState RfPolicy::update(const RfInputs &in) {
  uint32_t now = in.nowMs;

  if (in.usbHostActive) {
    _hostHold = true;
    _hostLastMs = now;
  } else if (_hostHold && (uint32_t)(now - _hostLastMs) >= RF_USB_RELEASE_MS) {
    _hostHold = false;
    // Unplugging ends a bench session: the next computer starts held.
    _bench = false;
  }
  if (_bench && (uint32_t)(now - _benchStart) >= _benchMs)
    _bench = false;
  if (_dry && (uint32_t)(now - _dryStart) >= _dryMs)
    _dry = false;
  if (in.batteryCutoff)
    _battery = true; // until power-off
  _manual = in.manualOnly;
  if (_manual)
    _bench = false; // "arm" does not exist in the manual-RF bench firmware

  // A running RF test ends, for good, on the first of these. The order
  // only decides which reason is reported.
  if (_rfTest) {
    _rfNow = now;
    RfTestEnd why = RFT_RUNNING;
    if (in.inhibit || !(in.manualOnly || in.rfTests))
      why = RFT_INHIBIT;
    else if (_battery)
      why = RFT_BATTERY;
    else if (!in.configSane)
      why = RFT_CONFIG;
    else if (!in.usbHostActive)
      why = RFT_HOST_LOST;
    else if ((uint32_t)(now - _rfStart) >= _rfMs)
      why = RFT_TIMEOUT;
    else if ((uint32_t)(now - _rfStepStart) >= _rfStepMs)
      why = RFT_STALLED;
    else if ((uint32_t)(now - _rfKeep) >= RF_TEST_KEEPALIVE_MS)
      why = RFT_SILENT;
    if (why != RFT_RUNNING)
      stopRfTest(why);
  }

  if (in.inhibit)
    _state = RF_HOLD_INHIBIT;
  else if ((uint32_t)(now - _bootMs) < RF_BOOT_HOLD_MS)
    _state = RF_HOLD_BOOT;
  else if (_battery)
    _state = RF_HOLD_BATTERY;
  else if (!in.configSane)
    _state = RF_HOLD_CONFIG;
  else if (_dry)
    _state = RF_HOLD_DRYRUN;
  else if (in.manualOnly)
    _state = _rfTest ? RF_ARMED_TEST : RF_HOLD_MANUAL;
  else if (_bench)
    _state = RF_ARMED_BENCH;
  else if (_rfTest)
    _state = RF_ARMED_TEST; // a computer is there (checked above): its own transmitting stays held
  else if (_hostHold)
    _state = RF_HOLD_USB;
  else if (!in.txEnable)
    _state = RF_HOLD_DISABLED;
  else
    _state = RF_ARMED_FIELD;
  return _state;
}

uint32_t RfPolicy::armBench(uint32_t nowMs, uint32_t ms) {
  if (ms == 0 || _manual || _rfTest)
    return 0;
  if (ms > RF_BENCH_MAX_MS)
    ms = RF_BENCH_MAX_MS;
  _bench = true;
  _benchStart = nowMs;
  _benchMs = ms;
  return ms;
}

void RfPolicy::disarm() { _bench = false; }

uint32_t RfPolicy::benchLeftMs(uint32_t nowMs) const {
  if (!_bench)
    return 0;
  uint32_t gone = nowMs - _benchStart;
  return gone >= _benchMs ? 0 : _benchMs - gone;
}

uint32_t RfPolicy::startDryRun(uint32_t nowMs, uint32_t ms) {
  if (ms == 0 || _rfTest)
    return 0;
  if (ms > RF_DRYRUN_MAX_MS)
    ms = RF_DRYRUN_MAX_MS;
  _dry = true;
  _dryStart = nowMs;
  _dryMs = ms;
  return ms;
}

void RfPolicy::stopDryRun() { _dry = false; }

uint32_t RfPolicy::dryRunLeftMs(uint32_t nowMs) const {
  if (!_dry)
    return 0;
  uint32_t gone = nowMs - _dryStart;
  return gone >= _dryMs ? 0 : _dryMs - gone;
}

RfTestKind rfTestKindOf(const char *name) {
  if (!name)
    return RFK_NONE;
  if (!strcmp(name, "id"))
    return RFK_ID;
  if (!strcmp(name, "cwmsg1"))
    return RFK_CWMSG1;
  if (!strcmp(name, "cwmsg2"))
    return RFK_CWMSG2;
  if (!strcmp(name, "cwmsg3"))
    return RFK_CWMSG3;
  if (!strcmp(name, "payload"))
    return RFK_PAYLOAD;
  return RFK_NONE;
}

const char *rfTestKindName(RfTestKind k) {
  switch (k) {
  case RFK_ID: return "id";
  case RFK_CWMSG1: return "cwmsg1";
  case RFK_CWMSG2: return "cwmsg2";
  case RFK_CWMSG3: return "cwmsg3";
  case RFK_PAYLOAD: return "payload";
  default: return "";
  }
}

RfTestRefusal RfPolicy::checkRfTest(const RfInputs &in, uint32_t ms, RfTestKind kind) {
  update(in);
  if (in.inhibit)
    return RFR_INHIBIT;
  if (!(in.manualOnly || in.rfTests))
    return RFR_NOT_BENCH;
  if (kind != RFK_ID && kind != RFK_CWMSG1 && kind != RFK_CWMSG2 && kind != RFK_CWMSG3 && kind != RFK_PAYLOAD)
    return RFR_KIND;
  // No bound, or one the clock cannot time: nothing starts.
  if (ms == 0 || ms > RF_BOUND_MAX_MS)
    return RFR_BAD_TIME;
  switch (_state) {
  case RF_HOLD_MANUAL: // manual-RF bench firmware, idle
  case RF_HOLD_USB:    // a computer holds the fox's own transmitting off
    break;
  case RF_ARMED_BENCH:
    return RFR_ARMED;
  case RF_HOLD_BOOT:
    return RFR_BOOT;
  case RF_HOLD_BATTERY:
    return RFR_BATTERY;
  case RF_HOLD_CONFIG:
    return RFR_CONFIG;
  case RF_HOLD_DRYRUN:
  case RF_ARMED_TEST:
    return RFR_BUSY;
  default: // in the field, or disabled: no computer
    return RFR_NO_HOST;
  }
  if (!in.usbHostActive)
    return RFR_NO_HOST;
  return RFR_OK;
}

RfTestRefusal RfPolicy::startRfTest(const RfInputs &in, uint32_t ms, RfTestKind kind) {
  RfTestRefusal r = checkRfTest(in, ms, kind);
  if (r != RFR_OK)
    return r;
  _rfTest = true;
  _rfKind = kind;
  _rfStart = in.nowMs;
  _rfMs = ms;
  _rfKeep = in.nowMs;
  _rfNow = in.nowMs;
  _rfKeeps = 0;
  _rfKeepGap = 0;
  _rfKeepAge = 0;
  _rfStepStart = in.nowMs;
  _rfStepMs = ms; // until the player names its steps
  _rfEnd = RFT_RUNNING;
  update(in);
  return RFR_OK;
}

bool RfPolicy::rfTestKeepAlive(uint32_t nowMs) {
  if (!_rfTest)
    return false;
  uint32_t gap = nowMs - _rfKeep;
  _rfNow = nowMs;
  if (gap >= RF_TEST_KEEPALIVE_MS) {
    stopRfTest(RFT_SILENT);
    return false;
  }
  if (gap > _rfKeepGap)
    _rfKeepGap = gap;
  if (_rfKeeps < 0xFFFFFFFFUL)
    _rfKeeps++;
  _rfKeep = nowMs;
  return true;
}

void RfPolicy::rfTestStep(uint32_t nowMs, uint32_t ms) {
  if (!_rfTest)
    return;
  _rfStepStart = nowMs;
  _rfStepMs = ms ? ms : 1; // a step with no time at all: over at the next look
}

uint32_t RfPolicy::rfTestStepLeftMs(uint32_t nowMs) const {
  if (!_rfTest)
    return 0;
  uint32_t gone = nowMs - _rfStepStart;
  return gone >= _rfStepMs ? 0 : _rfStepMs - gone;
}

void RfPolicy::stopRfTest(RfTestEnd why) {
  if (!_rfTest)
    return;
  _rfTest = false;
  _rfEnd = why;
  // (as of the last look at the clock: the gate looks every few milliseconds)
  _rfKeepAge = _rfNow - _rfKeep;
  if (_rfKeepAge > _rfKeepGap)
    _rfKeepGap = _rfKeepAge;
  if (_state == RF_ARMED_TEST)
    _state = _manual ? RF_HOLD_MANUAL : RF_HOLD_USB; // off at once, also before the next update()
}

uint32_t RfPolicy::rfTestLeftMs(uint32_t nowMs) const {
  if (!_rfTest)
    return 0;
  uint32_t gone = nowMs - _rfStart;
  return gone >= _rfMs ? 0 : _rfMs - gone;
}

const char *rfTestEndText(RfTestEnd e) {
  switch (e) {
  case RFT_NONE: return "";
  case RFT_RUNNING: return "running";
  case RFT_DONE: return "finished";
  case RFT_STOPPED: return "stopped";
  case RFT_TIMEOUT: return "stopped: its time was up (a fault: it was not through within the bound the fox had worked out)";
  case RFT_HOST_LOST: return "stopped: the computer went away";
  case RFT_SILENT: return "stopped: the web page no longer reported in";
  case RFT_BATTERY: return "stopped: battery below the cutoff voltage";
  case RFT_CONFIG: return "stopped: no usable configuration";
  case RFT_INHIBIT: return "stopped: this firmware cannot transmit";
  case RFT_EXIT: return "stopped: the fox was told to restart or to enter update mode";
  case RFT_FAULT: return "stopped: the radio chip did not confirm a command";
  case RFT_STALLED: return "stopped: a step did not finish in its time (a fault)";
  case RFT_AUDIO: return "stopped: an audio file did not play to its end (a fault)";
  }
  return "?";
}

const char *rfTestRefusalText(RfTestRefusal r) {
  switch (r) {
  case RFR_OK: return "";
  case RFR_NOT_BENCH: return "this firmware has no RF tests from the web page";
  case RFR_INHIBIT: return "this firmware cannot transmit";
  case RFR_BOOT: return "the fox is still starting up: wait a few seconds";
  case RFR_BATTERY: return "the battery is below its cutoff voltage";
  case RFR_CONFIG: return "no usable configuration, or a frequency outside the bands";
  case RFR_BUSY: return "a test is running already";
  case RFR_NO_HOST: return "no computer is connected over USB";
  case RFR_BAD_TIME: return "no bound can be given for this transmission (nothing to send, or longer than the fox can time)";
  case RFR_KIND: return "RF tests: id, cwmsg1, cwmsg2, cwmsg3 or payload";
  case RFR_HW: return "the radio chip did not confirm that its output is off: no RF tests until the fox has been restarted";
  case RFR_ARMED: return "the transmitter is armed from the serial port: disarm it first";
  }
  return "?";
}

const char *rfStateName(RfState s) {
  switch (s) {
  case RF_HOLD_MANUAL: return "manual";
  case RF_ARMED_TEST: return "rftest";
  case RF_HOLD_INHIBIT: return "inhibit";
  case RF_HOLD_BOOT: return "boot";
  case RF_HOLD_BATTERY: return "battery";
  case RF_HOLD_CONFIG: return "config";
  case RF_HOLD_DRYRUN: return "dryrun";
  case RF_ARMED_BENCH: return "bench";
  case RF_HOLD_USB: return "usb";
  case RF_HOLD_DISABLED: return "disabled";
  case RF_ARMED_FIELD: return "field";
  }
  return "?";
}

const char *rfStateText(RfState s) {
  switch (s) {
  case RF_HOLD_MANUAL: return "RF off: bench firmware, it transmits only during an RF test you start on the Test page";
  case RF_ARMED_TEST: return "RF TEST: TRANSMITTING, started on the web page";
  case RF_HOLD_INHIBIT: return "RF off: bench firmware, this build cannot transmit";
  case RF_HOLD_BOOT: return "RF off: starting up";
  case RF_HOLD_BATTERY: return "RF off: battery below the cutoff voltage";
  case RF_HOLD_CONFIG: return "RF off: no usable configuration, or a frequency outside the bands";
  case RF_HOLD_DRYRUN: return "RF off: test running without transmitting";
  case RF_ARMED_BENCH: return "RF ARMED from the serial port, time-limited";
  case RF_HOLD_USB: return "RF off: a computer is connected over USB";
  case RF_HOLD_DISABLED: return "RF off: transmitting is not enabled (txEnable)";
  case RF_ARMED_FIELD: return "RF armed: the fox runs its payload";
  }
  return "?";
}

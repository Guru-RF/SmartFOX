#pragma once
#include <stdint.h>

// The battery watch (2.0.0-rc.20). Pure logic, no Arduino: it is fed one raw
// sample of the ADC at a time and never waits, so it goes on wherever the RF
// gate is looked at, also in the middle of a long payload or RF test. Before,
// the battery was read between two passes of the payload only: with one long
// pass, or a long RF test, the cutoff could not be reached.
//
// Every BAT_PERIOD_MS one reading: a few samples thrown away (the ADC may
// have been on another input), then the mean of BAT_SAMPLES. A reading below
// the cutoff three times in a row is the cutoff, until power-off.

static const uint32_t BAT_PERIOD_MS = 30000;
static const int BAT_SETTLE = 3;
static const int BAT_SAMPLES = 16;
static const int BAT_CUTOFF_READINGS = 3;

// VSYS through a 100k/100k divider into the 12-bit ADC with a 3.3 V reference.
float batVolts(float rawMean);

class BatWatch {
public:
  // Volts; 0 or less switches that limit off. Both off: nothing is read.
  void begin(float lowVolts, float cutoffVolts);

  // True when a sample is wanted now: a reading is due or under way.
  bool wants(uint32_t nowMs) const;
  // One sample. At most one per millisecond is taken; the others are ignored.
  void sample(uint32_t nowMs, int raw);

  // A reading was finished since this was asked last.
  bool news();
  float volts() const { return _volts; }
  // Outside 1.0 to 6.0 V: a floating pin or a wrong divider. It counts for
  // nothing, neither for the cutoff nor against it.
  bool plausible() const { return _plausible; }
  int streak() const { return _streak; }  // readings below the cutoff in a row
  bool cutoff() const { return _cutoff; } // for good
  bool low() const { return _low; }       // the last plausible reading was low (and not below the cutoff)

  // "LOBAT" is said once per low battery, and again only after a reading that
  // was not low. It stays due until it was really sent (sent()).
  bool announceDue() const { return _low && !_announced && !_cutoff; }
  void sent() { _announced = true; }

private:
  void judge();
  float _lowV = 0, _cutV = 0;
  bool _started = false;  // a first reading was begun
  bool _busy = false;     // samples of a reading are being collected
  uint32_t _since = 0;    // when the last reading was begun
  uint32_t _lastMs = 0;   // the last sample
  int _n = 0;
  uint32_t _sum = 0;
  float _volts = 0;
  bool _plausible = false, _news = false, _cutoff = false, _low = false, _announced = false;
  int _streak = 0;
};

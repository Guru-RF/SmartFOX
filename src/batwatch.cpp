#include "batwatch.h"

float batVolts(float rawMean) { return rawMean * 3.3f / 4095.0f * 2.0f; }

void BatWatch::begin(float lowVolts, float cutoffVolts) {
  *this = BatWatch();
  _lowV = lowVolts;
  _cutV = cutoffVolts;
}

bool BatWatch::wants(uint32_t nowMs) const {
  if (_cutoff || (_lowV <= 0 && _cutV <= 0))
    return false;
  if (_busy)
    return nowMs != _lastMs;
  return !_started || (uint32_t)(nowMs - _since) >= BAT_PERIOD_MS;
}

void BatWatch::sample(uint32_t nowMs, int raw) {
  if (!wants(nowMs))
    return;
  if (!_busy) {
    _busy = true;
    _started = true;
    _since = nowMs;
    _n = 0;
    _sum = 0;
  }
  _lastMs = nowMs;
  _n++;
  if (_n <= BAT_SETTLE)
    return;
  _sum += (uint32_t)(raw < 0 ? 0 : raw);
  if (_n < BAT_SETTLE + BAT_SAMPLES)
    return;
  _busy = false;
  _volts = batVolts((float)_sum / BAT_SAMPLES);
  judge();
}

void BatWatch::judge() {
  _news = true;
  _plausible = _volts >= 1.0f && _volts <= 6.0f;
  if (!_plausible)
    return;
  if (_cutV > 0 && _volts < _cutV) {
    if (++_streak >= BAT_CUTOFF_READINGS)
      _cutoff = true;
    return;
  }
  _streak = 0;
  _low = _lowV > 0 && _volts < _lowV;
  if (!_low)
    _announced = false;
}

bool BatWatch::news() {
  bool n = _news;
  _news = false;
  return n;
}

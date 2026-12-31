#pragma once
// The transmitter's frequency correction (2 m only), in one place.
//
//   nominal   the channel of config.txt, "freq" and the frequency list:
//             what the fox reports and what band checks look at
//   offset    txOffsetHz: whole Hz added to the nominal on 2 m. A fixed
//             number for this unit, not a ppm model
//   setpoint  what the radio chip is asked for: nominal + offset. A
//             command, not a measurement of what is transmitted
//
// The chip library counts in 1/100 Hz. Everything here is integer
// arithmetic in 64 bits; nothing is clipped: a setpoint that would leave
// the 2 m band is refused.
#include <Arduino.h>
#include <math.h>
#include <stdint.h>

static const long TX_OFFSET_MAX_HZ = 5000;      // -5000 .. +5000 Hz
static const long TX_OFFSET_DEFAULT_2M_HZ = -520; // one unit measured 520 Hz high at 145.450 MHz

static const uint64_t TX_2M_LO_CHZ = 14400000000ULL; // 144.000 MHz
static const uint64_t TX_2M_HI_CHZ = 14800000000ULL; // 148.000 MHz
static const uint64_t TX_VHF_FROM_CHZ = 3000000000ULL; // 30 MHz: below is the HF (80 m) path

enum TxSetResult {
  TXS_OK,
  TXS_OFFSET, // the offset is outside -5000 .. +5000 Hz
  TXS_BAND,   // nominal or setpoint outside 144 .. 148 MHz
};

// MHz as a number to 1/100 Hz, to the nearest (145.450 is not exact in
// binary: cutting off gave 145449999.99 Hz).
static inline uint64_t mhzToCentiHz(double mhz) {
  if (!(mhz > 0) || mhz > 1000.0)
    return 0;
  return (uint64_t)llround(mhz * 1e8);
}

// A frequency in MHz as written in config.txt, a "freq" step or the list,
// read digit by digit: exact to 1/100 Hz (a ninth decimal rounds). Text
// that is not a plain decimal number is read as far as it goes, the way
// the firmware always read it. 0: no frequency.
template <class S> static inline uint64_t mhzTextToCentiHz(const S &text) {
  String s(text);
  s.trim();
  const char *p = s.c_str();
  uint64_t whole = 0, frac = 0;
  int wd = 0, fd = 0;
  bool round = false, plain = *p != 0;
  while (*p >= '0' && *p <= '9' && wd < 5) {
    whole = whole * 10 + (uint64_t)(*p++ - '0');
    wd++;
  }
  if (*p == '.') {
    p++;
    while (*p >= '0' && *p <= '9') {
      if (fd < 8) {
        frac = frac * 10 + (uint64_t)(*p - '0');
        fd++;
      } else if (fd == 8) {
        round = *p >= '5';
        fd++;
      }
      p++;
    }
  }
  if (*p != 0 || (wd == 0 && fd == 0))
    plain = false;
  if (!plain)
    return mhzToCentiHz((double)s.toFloat());
  for (int i = fd > 8 ? 8 : fd; i < 8; i++)
    frac *= 10;
  if (whole > 1000)
    return 0;
  return whole * 100000000ULL + frac + (round ? 1 : 0);
}

// The offset is for the VHF (2 m) path only.
static inline bool txOffsetApplies(uint64_t nominalCentiHz) { return nominalCentiHz >= TX_VHF_FROM_CHZ; }

// out is written only with TXS_OK. HF: the nominal itself, whatever the offset.
static inline TxSetResult txSetpoint(uint64_t nominalCentiHz, long offsetHz, uint64_t &out) {
  if (!txOffsetApplies(nominalCentiHz)) {
    out = nominalCentiHz;
    return TXS_OK;
  }
  if (offsetHz < -TX_OFFSET_MAX_HZ || offsetHz > TX_OFFSET_MAX_HZ)
    return TXS_OFFSET;
  if (nominalCentiHz < TX_2M_LO_CHZ || nominalCentiHz > TX_2M_HI_CHZ)
    return TXS_BAND;
  int64_t set = (int64_t)nominalCentiHz + (int64_t)offsetHz * 100;
  if (set < (int64_t)TX_2M_LO_CHZ || set > (int64_t)TX_2M_HI_CHZ)
    return TXS_BAND;
  out = (uint64_t)set;
  return TXS_OK;
}

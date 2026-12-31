#include "numfmt.h"

// No <stdio.h> in this file, on purpose: see numfmt.h. A host test checks it.

static bool putDigits(char *buf, size_t n, bool neg, unsigned long long whole, unsigned long long frac, int decimals) {
  char tmp[40];
  int len = 0;
  for (int i = 0; i < decimals; i++) {
    tmp[len++] = (char)('0' + frac % 10);
    frac /= 10;
  }
  if (decimals > 0)
    tmp[len++] = '.';
  do {
    tmp[len++] = (char)('0' + whole % 10);
    whole /= 10;
  } while (whole);
  if (neg)
    tmp[len++] = '-';
  if ((size_t)len + 1 > n) {
    if (n)
      buf[0] = 0;
    return false;
  }
  for (int i = 0; i < len; i++)
    buf[i] = tmp[len - 1 - i];
  buf[len] = 0;
  return true;
}

bool fmtFixed(char *buf, size_t n, double v, int decimals) {
  if (n)
    buf[0] = 0;
  if (decimals < 0)
    decimals = 0;
  if (decimals > 6)
    decimals = 6;
  // NaN fails every comparison; infinities and huge values fail the range.
  if (!(v > -1e9 && v < 1e9))
    return false;
  bool neg = v < 0;
  double mag = neg ? -v : v;
  unsigned long long scale = 1;
  for (int i = 0; i < decimals; i++)
    scale *= 10;
  unsigned long long scaled = (unsigned long long)(mag * (double)scale + 0.5);
  if (scaled == 0)
    neg = false; // no "-0.00"
  return putDigits(buf, n, neg, scaled / scale, scaled % scale, decimals);
}

bool fmtInt(char *buf, size_t n, long long v) {
  if (n)
    buf[0] = 0;
  bool neg = v < 0;
  unsigned long long mag = neg ? 0ULL - (unsigned long long)v : (unsigned long long)v;
  return putDigits(buf, n, neg, mag, 0, 0);
}

// <letter> <number> <unit>
static bool reading(char *buf, size_t n, char what, double v, int decimals, char unit) {
  char num[16];
  size_t len = 0;
  if (n)
    buf[0] = 0;
  if (!fmtFixed(num, sizeof(num), v, decimals))
    return false;
  while (num[len])
    len++;
  if (n < len + 5) // the letter, two spaces, the unit, the end
    return false;
  *buf++ = what;
  *buf++ = ' ';
  for (size_t i = 0; i < len; i++)
    *buf++ = num[i];
  *buf++ = ' ';
  *buf++ = unit;
  *buf = 0;
  return true;
}

bool fmtTempCw(char *buf, size_t n, float celsius) {
  if (n)
    buf[0] = 0;
  return celsius > -100.0f && celsius < 200.0f && reading(buf, n, 'T', celsius, 0, 'C');
}

bool fmtBatCw(char *buf, size_t n, float volts) {
  if (n)
    buf[0] = 0;
  return volts >= 0.0f && volts < 100.0f && reading(buf, n, 'B', volts, 1, 'V');
}

#pragma once
#include <stddef.h>

// Numbers to text without printf.
//
// The firmware links newlib's small printf, which has no floating point:
// "%f" and "%.2f" print nothing at all, without an error. (That is how
// 2.0.0-rc.2 sent {"bat":,"temp":,...} from a real fox while the same code
// passed every test on a computer, where printf is complete.) Everything
// that turns a float into text for a file or for JSON goes through here
// instead, on the fox and on the computer alike.

// v with 'decimals' digits after the point (0..6), rounded half away from
// zero, e.g. 3.917 -> "3.92". False, and an empty string, when v is not a
// finite number or its magnitude is 1e9 or more, or the buffer is too small.
bool fmtFixed(char *buf, size_t n, double v, int decimals);

// A whole number. (The small printf is not relied on for "%lld" either.)
bool fmtInt(char *buf, size_t n, long long v);

// What the payload commands "temp" and "bat" send in CW, "T -2 C" and
// "B 4.0 V": one wording for the fox's own payload (payload.cpp) and for an
// RF test (rfprogram.cpp). False, and an empty string: no usable reading.
bool fmtTempCw(char *buf, size_t n, float celsius);
bool fmtBatCw(char *buf, size_t n, float volts);

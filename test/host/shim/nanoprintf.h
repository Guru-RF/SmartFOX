// Host tests: make snprintf behave like the one in the firmware.
//
// The firmware links newlib's small printf (no _printf_float in the ELF):
// floating-point conversions print nothing. A computer's printf is complete,
// which is how firmware 2.0.0-rc.2 passed its tests and still sent invalid
// JSON from a real fox. This header is force-included into every file of the
// host build (test/host/run.sh, -include) and replaces snprintf with a
// version that drops %f %e %g %a exactly like the fox does, so code that
// relies on them fails here too.
#pragma once
#include "Arduino.h"
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

inline int nano_snprintf(char *out, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
inline int nano_snprintf(char *out, size_t n, const char *fmt, ...) {
  std::string res;
  va_list ap;
  va_start(ap, fmt);
  for (const char *p = fmt; *p; p++) {
    if (*p != '%') {
      res += *p;
      continue;
    }
    std::string spec = "%";
    p++;
    while (*p && strchr("-+ #0", *p))
      spec += *p++;
    auto number = [&]() {
      if (*p == '*') {
        spec += std::to_string(va_arg(ap, int));
        p++;
      } else {
        while (*p >= '0' && *p <= '9')
          spec += *p++;
      }
    };
    number();
    if (*p == '.') {
      spec += *p++;
      number();
    }
    std::string len;
    while (*p && strchr("hlzjt", *p))
      len += *p++;
    char conv = *p;
    if (!conv)
      break;
    char piece[128];
    piece[0] = 0;
    spec += len;
    spec += conv;
    switch (conv) {
    case '%':
      res += '%';
      continue;
    case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
      (void)va_arg(ap, double); // taken, and nothing printed: as on the fox
      continue;
    case 'd': case 'i':
      if (len == "ll")
        std::snprintf(piece, sizeof(piece), spec.c_str(), va_arg(ap, long long));
      else if (len == "l")
        std::snprintf(piece, sizeof(piece), spec.c_str(), va_arg(ap, long));
      else if (len == "z")
        std::snprintf(piece, sizeof(piece), spec.c_str(), va_arg(ap, size_t));
      else
        std::snprintf(piece, sizeof(piece), spec.c_str(), va_arg(ap, int));
      break;
    case 'u': case 'x': case 'X': case 'o':
      if (len == "ll")
        std::snprintf(piece, sizeof(piece), spec.c_str(), va_arg(ap, unsigned long long));
      else if (len == "l")
        std::snprintf(piece, sizeof(piece), spec.c_str(), va_arg(ap, unsigned long));
      else if (len == "z")
        std::snprintf(piece, sizeof(piece), spec.c_str(), va_arg(ap, size_t));
      else
        std::snprintf(piece, sizeof(piece), spec.c_str(), va_arg(ap, unsigned));
      break;
    case 'c':
      std::snprintf(piece, sizeof(piece), spec.c_str(), va_arg(ap, int));
      break;
    case 's': {
      const char *s = va_arg(ap, const char *);
      res += s ? s : "(null)";
      continue;
    }
    case 'p':
      std::snprintf(piece, sizeof(piece), spec.c_str(), va_arg(ap, void *));
      break;
    default:
      res += spec;
      continue;
    }
    res += piece;
  }
  va_end(ap);
  if (n) {
    size_t c = res.size() < n - 1 ? res.size() : n - 1;
    memcpy(out, res.data(), c);
    out[c] = 0;
  }
  return (int)res.size();
}
#define snprintf nano_snprintf

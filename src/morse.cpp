#include "morse.h"

static const char *const LETTERS[26] = {
    ".-",   "-...", "-.-.", "-..",  ".",   "..-.", "--.",  "....", "..",
    ".---", "-.-",  ".-..", "--",   "-.",  "---",  ".--.", "--.-", ".-.",
    "...",  "-",    "..-",  "...-", ".--", "-..-", "-.--", "--.."};

static const char *const DIGITS[10] = {"-----", ".----", "..---", "...--",
                                       "....-", ".....", "-....", "--...",
                                       "---..", "----."};

const char *morseFor(char c) {
  if (c >= 'a' && c <= 'z')
    c = (char)(c - 32);
  if (c >= 'A' && c <= 'Z')
    return LETTERS[c - 'A'];
  if (c >= '0' && c <= '9')
    return DIGITS[c - '0'];
  switch (c) {
  case '?': return "..--..";
  case '=': return "-...-";
  case ',': return "--..--";
  case '/': return "-..-.";
  // (2.0.0-rc.20) The point of "B 3.7 V" and the sign of "T -2 C".
  case '.': return ".-.-.-";
  case '-': return "-....-";
  }
  return nullptr;
}

long morseUnits(const char *text) {
  long units = 0;
  for (const char *p = text; p && *p; p++) {
    if (*p == ' ') {
      units += 6;
      continue;
    }
    const char *m = morseFor(*p);
    if (!m)
      continue;
    for (const char *e = m; *e; e++)
      units += (*e == '-') ? 4 : 2;
    units += 2;
  }
  return units;
}

bool morseSends(const char *text) {
  for (const char *p = text; p && *p; p++)
    if (morseFor(*p))
      return true;
  return false;
}

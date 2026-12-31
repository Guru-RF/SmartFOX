#include "ident.h"
#include "band.h"
#include <EEPROM.h>
#include <USB.h>

// In the sector: "RFG1", the length, the characters, a check byte (as in
// SmartCW). Anything else is "no serial number".
static const char MAGIC[4] = {'R', 'F', 'G', '1'};
static const int AT_LEN = 4, AT_TEXT = 5;
static const size_t USED = 256; // one flash page of the sector

static char serial[IDENT_MAX + 1];
// What the computer was told at this start. The core keeps the pointer and
// reads it whenever the computer asks, so "!id set" must not write here.
static char usbSerial[IDENT_MAX + 1];

static uint8_t check(const char *s, size_t n) {
  uint8_t c = 0xa5;
  for (size_t i = 0; i < n; i++)
    c = (uint8_t)((c << 1 | c >> 7) ^ (uint8_t)s[i]);
  return c;
}

static bool allowed(char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-'; }

// From the flash, not from what was meant to be written there.
static void load() {
  serial[0] = 0;
  EEPROM.begin(USED);
  for (int i = 0; i < 4; i++)
    if (EEPROM.read(i) != (uint8_t)MAGIC[i])
      return;
  size_t n = EEPROM.read(AT_LEN);
  if (n < 1 || n > IDENT_MAX)
    return;
  char b[IDENT_MAX + 1];
  for (size_t i = 0; i < n; i++) {
    b[i] = (char)EEPROM.read(AT_TEXT + (int)i);
    if (!allowed(b[i]))
      return;
  }
  b[n] = 0;
  if (EEPROM.read(AT_TEXT + (int)n) == check(b, n))
    memcpy(serial, b, n + 1);
}

void identBegin() {
  load();
  if (!serial[0])
    return; // the core's own: the chip's unique id
  memcpy(usbSerial, serial, sizeof(usbSerial));
  USB.setSerialNumber(usbSerial);
}

// The core calls this before USB.begin() (cores/rp2040/main.cpp); in setup()
// the computer has already been told a serial number. Weak and empty in the
// core, and the Pico's variant does not use it.
void initVariant() { identBegin(); }

const char *identSerial() { return serial; }
const char *identChip() { return rp2040.getChipID(); }
const char *identBand() { return bandDetected() == BAND_80M ? "80m" : "2m"; }

const char *identSet(const char *s) {
  char b[IDENT_MAX + 1];
  size_t n = strlen(s);
  if (n < 1 || n > IDENT_MAX)
    return "1 to 24 characters";
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (c >= 'a' && c <= 'z')
      c = (char)(c - 'a' + 'A');
    if (!allowed(c))
      return "only A-Z, 0-9 and -";
    b[i] = c;
  }
  b[n] = 0;
  if (serial[0])
    return "already set: !id clear first";
  for (int i = 0; i < 4; i++)
    EEPROM.write(i, (uint8_t)MAGIC[i]);
  EEPROM.write(AT_LEN, (uint8_t)n);
  for (size_t i = 0; i < n; i++)
    EEPROM.write(AT_TEXT + (int)i, (uint8_t)b[i]);
  EEPROM.write(AT_TEXT + (int)n, check(b, n));
  bool ok = EEPROM.commit();
  load();
  return ok && !strcmp(serial, b) ? nullptr : "flash write failed";
}

bool identClear() {
  for (int i = 0; i < AT_TEXT + (int)IDENT_MAX + 1; i++)
    EEPROM.write(i, 0xff);
  bool ok = EEPROM.commit();
  load();
  return ok && !serial[0];
}

void identCommand(const String &argRaw, Print &o) {
  String arg = argRaw;
  arg.trim();
  String low = arg;
  low.toLowerCase();
  const char *err = nullptr;
  if (low == "set" || low.startsWith("set ")) {
    String v = arg.substring(3);
    v.trim();
    err = identSet(v.c_str());
  } else if (low == "clear") {
    if (!identClear())
      err = "flash write failed";
  } else if (arg.length()) {
    o.println(F("!err id, id set <serial>, id clear"));
    return;
  }
  if (err) {
    o.print(F("!err id "));
    o.println(err);
    return;
  }
  o.print(F("!id "));
  o.println(serial[0] ? serial : "none");
}

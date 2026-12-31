#pragma once
#include <Arduino.h>

// The fox's serial number (SFX-00001 and up), given once on the provisioning
// bench; the same rules and the same place as in SmartCW (its src/ident.h).
//
// It is stored in the last sector of the flash (0x101FF000, the core's EEPROM
// area), outside the firmware, the drive and config.txt: a firmware update,
// factory settings, "formatdisk" and a restored config.txt all keep it. Only
// flash_nuke.uf2 erases it. Once set it is also the USB serial number, from
// the next start on: it is read before the core starts USB.
//
// Next to it, what the fox is: the RP2040's own unique id and the band it
// detected (band.h). Those are read, never written: nothing a computer sends
// changes them.

static const size_t IDENT_MAX = 24;

// Reads the serial number and makes it the USB serial number. Runs from the
// core's initVariant(), which it calls before USB.begin(), not from setup().
void identBegin();
const char *identSerial(); // "" when none is stored
const char *identChip();   // the RP2040's unique id, 16 uppercase hex digits
const char *identBand();   // "2m" or "80m"

// Stores a serial number: 1 to 24 characters, A-Z, 0-9 and '-'; lowercase is
// raised. Refused while one is stored, whichever it is. nullptr: stored and
// read back; otherwise the reason.
const char *identSet(const char *s);
// Removes it. False: the flash was not written.
bool identClear();

// The serial port's "!id", "!id set <serial>" and "!id clear" (arg: what
// follows "!id"). One line of answer: "!id SFX-00001", "!id none", or
// "!err id <reason>".
void identCommand(const String &arg, Print &o);

#pragma once
#include "band.h"
#include "config.h"

// Named payloads kept on the fox ("saved payloads"), and the built-in
// samples. Pure logic; src/api.cpp serves them, src/storage.cpp stores the
// saved ones as /presets/p01.txt ... p12.txt on the fox's own drive.
//
// A saved payload is text for the editor and nothing else. Loading one
// changes neither config.txt nor what the fox sends; that takes "Save to
// the fox" like any other edit.

static const int PRESET_MAX = 12;
static const size_t PRESET_TITLE_MAX = 40;

// Saved: "p01".."p12". Built-in: "starter", "audio-demo".
bool presetIdOk(const String &id);
String presetIdFor(int slot); // 1..PRESET_MAX
bool presetTitleOk(const String &title, String &why);
// The payload text as it may be stored: printable ASCII and line feeds,
// within the payload limits. Comment lines ("# ...") are allowed and kept.
bool presetTextOk(const String &text, String &why);
// Without comment and empty lines: what the fox would run. lineMap, if
// given, receives for every remaining line its 1-based line in 'text'.
String presetRunnable(const String &text);

String presetEncode(const String &title, const String &text);
bool presetDecode(const String &raw, String &title, String &text);

struct BuiltinPreset {
  const char *id;
  const char *title;
  const char *text;
};
// The samples for this band. 80 m has no audio demo.
size_t presetBuiltins(BandMode band, const BuiltinPreset **out);
const BuiltinPreset *presetBuiltin(BandMode band, const String &id);

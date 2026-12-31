#include "presets.h"

bool presetIdOk(const String &id) {
  if (id.length() != 3 || id.charAt(0) != 'p' || !isDigit(id.charAt(1)) || !isDigit(id.charAt(2)))
    return false;
  int n = (id.charAt(1) - '0') * 10 + (id.charAt(2) - '0');
  return n >= 1 && n <= PRESET_MAX;
}

String presetIdFor(int slot) {
  String id = "p";
  id += (char)('0' + slot / 10);
  id += (char)('0' + slot % 10);
  return id;
}

bool presetTitleOk(const String &title, String &why) {
  if (title.length() == 0) {
    why = "give the payload a title";
    return false;
  }
  if (title.length() > PRESET_TITLE_MAX) {
    why = "the title is longer than 40 characters";
    return false;
  }
  if (title.charAt(0) == ' ' || title.charAt(title.length() - 1) == ' ') {
    why = "the title starts or ends with a space";
    return false;
  }
  for (unsigned i = 0; i < title.length(); i++) {
    unsigned char c = (unsigned char)title.charAt(i);
    if (c < 0x20 || c > 0x7e) {
      why = "the title may only use plain letters, digits and punctuation (no accents)";
      return false;
    }
  }
  return true;
}

bool presetTextOk(const String &text, String &why) {
  if (text.length() == 0) {
    why = "the payload is empty";
    return false;
  }
  if (text.length() > PAYLOAD_MAX_BYTES) {
    why = "the payload is larger than 4 KB";
    return false;
  }
  int lines = 0;
  for (unsigned i = 0; i < text.length(); i++) {
    unsigned char c = (unsigned char)text.charAt(i);
    if (c == '\n') {
      lines++;
    } else if (c < 0x20 || c > 0x7e) {
      why = "the payload has characters that are not plain text";
      return false;
    }
  }
  if (lines > PAYLOAD_MAX_LINES) {
    why = "the payload has more than 200 lines";
    return false;
  }
  if (presetRunnable(text).length() == 0) {
    why = "the payload has no commands";
    return false;
  }
  return true;
}

String presetRunnable(const String &text) {
  String out;
  out.reserve(text.length() + 1);
  unsigned i = 0;
  while (i < text.length()) {
    int nl = text.indexOf('\n', i);
    unsigned end = nl < 0 ? text.length() : (unsigned)nl;
    String line = text.substring(i, end);
    line.trim();
    if (line.length() && line.charAt(0) != '#') {
      out += line;
      out += '\n';
    }
    i = end + 1;
  }
  return out;
}

static const char *const PRESET_HEAD = "# SmartFOX saved payload\n# title: ";

String presetEncode(const String &title, const String &text) {
  String o = PRESET_HEAD;
  o += title;
  o += "\n";
  o += text;
  if (text.length() && text.charAt(text.length() - 1) != '\n')
    o += "\n";
  return o;
}

bool presetDecode(const String &raw, String &title, String &text) {
  if (!raw.startsWith(PRESET_HEAD))
    return false;
  unsigned at = (unsigned)strlen(PRESET_HEAD);
  int nl = raw.indexOf('\n', at);
  if (nl < 0)
    return false;
  title = raw.substring(at, (unsigned)nl);
  text = raw.substring((unsigned)nl + 1);
  String why;
  return presetTitleOk(title, why) && presetTextOk(text, why);
}

// The starters are what a new fox is given as its payload (config.cpp); they
// need no files. The audio demo plays the three files of src/demo_audio.h.
static const BuiltinPreset BUILTIN_2M[] = {
    {"starter", "Starter: message and callsign", nullptr},
    {"audio-demo", "Audio demo: RTTTL, WAV and MOD",
     "# Plays one file of each kind the fox can play.\n"
     "# The three demo files are small and were made for SmartFOX.\n"
     "signal\n"
     "play demo.rtttl\n"
     "wait 1\n"
     "play demo.wav\n"
     "wait 1\n"
     "play demo.mod\n"
     "wait 1\n"
     "id\n"
     "nosignal\n"
     "wait 10\n"},
};
static const BuiltinPreset BUILTIN_80M[] = {
    {"starter", "Starter: message and callsign", nullptr},
};

size_t presetBuiltins(BandMode band, const BuiltinPreset **out) {
  if (band == BAND_80M) {
    *out = BUILTIN_80M;
    return sizeof(BUILTIN_80M) / sizeof(BUILTIN_80M[0]);
  }
  *out = BUILTIN_2M;
  return sizeof(BUILTIN_2M) / sizeof(BUILTIN_2M[0]);
}

const BuiltinPreset *presetBuiltin(BandMode band, const String &id) {
  const BuiltinPreset *list;
  size_t n = presetBuiltins(band, &list);
  for (size_t i = 0; i < n; i++)
    if (id == list[i].id)
      return &list[i];
  return nullptr;
}

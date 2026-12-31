#include "filecheck.h"
#include <string.h>

AudioKind audioKindOf(const String &name) {
  String low = name;
  low.toLowerCase();
  if (low.endsWith(".wav"))
    return AUDIO_WAV;
  if (low.endsWith(".rtttl") || low.endsWith(".rtx"))
    return AUDIO_RTTTL;
  if (low.endsWith(".mod"))
    return AUDIO_MOD;
  return AUDIO_NONE;
}

uint32_t audioMaxBytes(AudioKind k) {
  switch (k) {
  case AUDIO_WAV: return AUDIO_MAX_WAV;
  case AUDIO_MOD: return AUDIO_MAX_MOD;
  case AUDIO_RTTTL: return AUDIO_MAX_RTTTL;
  default: return 0;
  }
}

bool audioNameOk(const String &name, String &why) {
  size_t n = name.length();
  if (n < 5 || n > 32) {
    why = "file names are 5 to 32 characters";
    return false;
  }
  if (name.charAt(0) == '.' || name.charAt(0) == '-') {
    why = "a file name starts with a letter or a digit";
    return false;
  }
  for (size_t i = 0; i < n; i++) {
    char c = name.charAt(i);
    bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.';
    if (!ok) {
      why = "file names use letters, digits, _ - and . only";
      return false;
    }
  }
  if (name.indexOf("..") >= 0) {
    why = "file names use letters, digits, _ - and . only";
    return false;
  }
  if (audioKindOf(name) == AUDIO_NONE) {
    why = "only .wav, .rtttl, .rtx and .mod files are stored";
    return false;
  }
  return true;
}

bool audioOldCopy(const String &file, String &name) {
  String why;
  if (!file.endsWith(".old") || !audioNameOk(file.substring(0, file.length() - 4), why))
    return false;
  name = file.substring(0, file.length() - 4);
  return true;
}

static uint32_t le32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static bool wavOk(const uint8_t *h, size_t n, String &why) {
  if (n < 44 || memcmp(h, "RIFF", 4) != 0 || memcmp(h + 8, "WAVE", 4) != 0) {
    why = "not a WAV file";
    return false;
  }
  size_t pos = 12;
  while (pos + 8 <= n) {
    uint32_t size = le32(h + pos + 4);
    if (memcmp(h + pos, "fmt ", 4) == 0) {
      if (size < 16 || pos + 8 + 16 > n) {
        why = "not a WAV file";
        return false;
      }
      const uint8_t *f = h + pos + 8;
      uint16_t format = le16(f), channels = le16(f + 2), bits = le16(f + 14);
      uint32_t rate = le32(f + 4);
      if (format != 1 || channels != 1 || bits != 16) {
        why = "the fox plays 16-bit mono PCM WAV only (this one: ";
        why += String((long)bits);
        why += "-bit, ";
        why += String((long)channels);
        why += " channel";
        why += format != 1 ? ", compressed)" : ")";
        return false;
      }
      if (rate < 8000 || rate > 48000) {
        why = "WAV sample rate must be 8000 to 48000 Hz";
        return false;
      }
      return true;
    }
    if (memcmp(h + pos, "data", 4) == 0)
      break;
    if (size > 0x7fffffff)
      break;
    pos += 8 + (size_t)size + (size & 1);
  }
  why = "no format block at the start of this WAV file";
  return false;
}

static bool modOk(const uint8_t *h, size_t n, uint32_t total, String &why) {
  if (n < 1084) {
    why = "not a MOD file";
    return false;
  }
  long chans = 0;
  uint16_t sig = (uint16_t)((h[1082] << 8) | h[1083]);
  switch (sig) {
  case 0x4b2e: // M.K.
  case 0x4b21: // M!K!
  case 0x542e: // N.T.
  case 0x5434: // FLT4
    chans = 4;
    break;
  case 0x484e: // xCHN
    chans = h[1080] - 48;
    break;
  case 0x4348: // xxCH
    chans = (h[1080] - 48) * 10 + (h[1081] - 48);
    break;
  }
  if (chans <= 0 || chans > 16) {
    why = "not a ProTracker MOD file";
    return false;
  }
  long patterns = 0;
  for (int i = 0; i < 128; i++) {
    long p = h[952 + i] & 0x7f;
    if (p >= patterns)
      patterns = p + 1;
  }
  long length = 1084 + 4 * chans * 64 * patterns;
  for (int inst = 1; inst < 32; inst++)
    length += (long)((h[inst * 30 + 12] << 8) | h[inst * 30 + 13]) * 2;
  // To the byte, as the player asks for it (src/mod.cpp, ME_CUT). A file it
  // refuses must not take the place of one it plays.
  if ((uint32_t)length > total) {
    why = "this MOD file is cut short";
    return false;
  }
  return true;
}

static bool rtttlOk(const uint8_t *h, size_t n, String &why) {
  int colons = 0;
  for (size_t i = 0; i < n; i++) {
    uint8_t c = h[i];
    if (c == ':')
      colons++;
    if (c != '\r' && c != '\n' && c != '\t' && (c < 0x20 || c > 0x7e)) {
      why = "not an RTTTL ringtone (it is not plain text)";
      return false;
    }
  }
  if (colons < 2) {
    why = "not an RTTTL ringtone (name:settings:notes)";
    return false;
  }
  return true;
}

bool audioHeadOk(AudioKind k, const uint8_t *head, size_t n, uint32_t total, String &why) {
  switch (k) {
  case AUDIO_WAV: return wavOk(head, n, why);
  case AUDIO_MOD: return modOk(head, n, total, why);
  case AUDIO_RTTTL: return rtttlOk(head, n, why);
  default:
    why = "unknown file type";
    return false;
  }
}

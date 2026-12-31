#include "rtttl.h"
#include "audiodur.h"
#include "pwm.h"
#include "rfgate.h"
#include <FatFS.h>
#include <ctype.h>

bool rtttlCheck(const char *path, String &why) {
  File f = FatFS.open(path, "r");
  if (!f) {
    why = "the file cannot be opened";
    return false;
  }
  int colons = 0, n = 0;
  while (f.available() && n < 4097) {
    if ((char)f.read() == ':')
      colons++;
    n++;
  }
  f.close();
  if (n > 4096) {
    why = "an RTTTL tune of more than 4096 bytes is not played in an RF test";
    return false;
  }
  if (colons < 2) {
    why = "not an RTTTL tune (name:settings:notes)";
    return false;
  }
  return true;
}

void playRTTTL(const char *path) {
  audioSetEnd(PLAYED_BAD);
  File f = FatFS.open(path, "r");
  if (!f) {
    audioLog().print("RTTTL not found: ");
    audioLog().println(path);
    return;
  }
  String s;
  s.reserve(f.size() + 1);
  while (f.available())
    s += (char)f.read();
  f.close();
  s.trim();
  if (s.length() == 0) {
    audioLog().print("RTTTL empty: ");
    audioLog().println(path);
    return;
  }
  // The reader of src/audiodur.h: the same one that works out, before an RF
  // test, how long the tune plays. A file may hold several tunes (one a line).
  int pos = 0;
  String one;
  RtttlTune tune;
  if (!rtttlNextTune(s, pos, one) || !rtttlOpen(one, tune)) {
    audioLog().println("RTTTL: bad header");
    return;
  }

  audioLog().print("RTTTL: ");
  audioLog().println(path);

  // The notes go to the audio sink as samples (see src/audiodur.h), the
  // way a WAV does: paced by the sink, to the last sample.
  audioBusy = true;
  audioSinkSetup();
  pwm.setPin(15);
  pwm.begin(RTTTL_RATE);
  AudioEnd end = PLAYED_EOF;
  for (bool have = true; have && end == PLAYED_EOF; have = rtttlNextTune(s, pos, one) && rtttlOpen(one, tune)) {
    const char *p = tune.notes.c_str();
    while (*p && end == PLAYED_EOF) {
      long noteMs = 0;
      int hz = 0;
      if (!rtttlNext(p, tune, noteMs, hz))
        break;
      long tone = 0, all = 0;
      rtttlNoteSamples(noteMs, hz, tone, all);
      RtttlVoice v;
      rtttlVoiceStart(v, hz, tone);
      for (long i = 0; i < all; i++) {
        if ((i & 127) == 0) {
          if (foxAbort()) {
            end = PLAYED_ABORTED;
            break;
          }
          foxAudioTick();
        }
        if (!audioSinkWrite(rtttlVoiceNext(v))) {
          end = foxAbort() ? PLAYED_ABORTED : PLAYED_STALLED;
          break;
        }
      }
    }
  }
  if (end == PLAYED_EOF && foxAbort())
    end = PLAYED_ABORTED;
  // To the last sample: the sink plays out before it is ended.
  if (end == PLAYED_EOF && !audioSinkDrain(RTTTL_RATE))
    end = foxAbort() ? PLAYED_ABORTED : PLAYED_STALLED;
  audioSetEnd(end);
  pwm.end();
  audioIdle();
  audioBusy = false;
}

bool rtttlPlayMs(const char *path, uint64_t &ms, String &why) {
  File f = FatFS.open(path, "r");
  if (!f) {
    why = "the file cannot be opened";
    return false;
  }
  String s;
  int n = 0;
  while (f.available() && n < 4097) {
    s += (char)f.read();
    n++;
  }
  f.close();
  if (n > 4096 || !rtttlDurationMs(s, ms)) {
    why = "not an RTTTL tune of at most 4096 bytes";
    return false;
  }
  ms += 250; // the sink's last buffers, as for a WAV
  return true;
}

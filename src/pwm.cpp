#include "pwm.h"
#include "audiodur.h"
#include "radiocw.h"
#include "rfgate.h"
#include <FatFS.h>

PWMAudio pwm(15);

volatile bool audioBusy = false;

namespace {
class NullPrint : public Print {
public:
  size_t write(uint8_t) override { return 1; }
  size_t write(const uint8_t *, size_t n) override { return n; }
};
NullPrint nullPrint;
} // namespace

Print &audioLog() {
  if (rfTestQuiet())
    return nullPrint;
  return Serial;
}

static const uint32_t SINK_BUFFERS = 8;
static uint32_t sinkWords = 64;   // samples per buffer
static uint32_t sinkWritten = 0;  // samples written since the sink was set up
static uint32_t sinkHeard = 0;    // of these, up to the last one that was a sound
static uint32_t sinkQuietMs = 0;  // the silence after that one, once the file has played to its end
// Up to here a sample is silence: it moves the pin by two steps of its PWM at the most
// (133 MHz / 48 kHz: a step is 24). A silence that was recorded is rarely all zeros.
static const int SINK_SILENCE = 32;
static AudioEnd lastEnd = PLAYED_NONE;
AudioEnd audioLastEnd() { return lastEnd; }

// audioBusy: the file got as far as the sink. What was heard of it ends here, for the
// Morse that comes next. One that was cut off was cut in its sound.
void audioSetEnd(AudioEnd e) {
  lastEnd = e;
  if (audioBusy && sinkHeard > 0)
    radioFileOver(e == PLAYED_EOF ? sinkQuietMs : 0);
}

// The players set up the sink when their file is sure to play, right before its
// first sample: a carrier that went off for a file before it is on again from here.
void audioSinkSetup() {
  radioResume();
  sinkWords = rfTestQuiet() ? 256 : 64;
  sinkWritten = sinkHeard = 0;
  pwm.setBuffers(SINK_BUFFERS, sinkWords);
}

// (2.0.0-rc.19) A MOD played from the drive: the larger buffer whatever
// runs, and what the sink says of itself.
void audioSinkSetupDeep() {
  radioResume();
  sinkWords = 256;
  sinkWritten = sinkHeard = 0;
  pwm.setBuffers(SINK_BUFFERS, sinkWords);
}
uint32_t audioSinkDepth() { return SINK_BUFFERS * sinkWords; }
uint32_t audioSinkQueued() {
  uint32_t all = SINK_BUFFERS * sinkWords;
  uint32_t room = (uint32_t)pwm.availableForWrite() / 4;
  return room >= all ? 0 : all - room;
}
bool audioSinkGap() { return pwm.getUnderflow(); }

bool audioSinkWrite(int16_t v) {
  if (pwm.availableForWrite() == 0 && !audioSinkWait(1))
    return false;
  pwm.write(v);
  sinkWritten++;
  if (v > SINK_SILENCE || v < -SINK_SILENCE)
    sinkHeard = sinkWritten;
  return true;
}

bool audioSinkDrain(uint32_t rate) {
  if (foxAbort() || rate == 0)
    return false;
  sinkQuietMs = (uint32_t)((uint64_t)(sinkWritten - sinkHeard) * 1000 / rate);
  // The buffer being filled reaches the pin only when it is full.
  while (sinkWritten % sinkWords != 0)
    if (!audioSinkWrite(0))
      return false;
  // Played out: every buffer is back with the writer. At most all buffers
  // and the two the sink holds, at the sample rate, and a quarter second.
  const int all = (int)(SINK_BUFFERS * sinkWords * 4);
  const uint32_t most = (uint32_t)(((uint64_t)(SINK_BUFFERS + 2) * sinkWords * 1000) / rate) + 250;
  uint32_t t0 = millis(), tick = t0;
  while (pwm.availableForWrite() < all) {
    uint32_t now = millis();
    if ((uint32_t)(now - t0) > most)
      return false;
    if ((uint32_t)(now - tick) >= 5) {
      tick = now;
      foxAudioTick();
      if (foxAbort())
        return false;
    }
    yield();
  }
  return true;
}

bool audioSinkWait(int need) {
  uint32_t t0 = millis(), tick = t0;
  while (pwm.availableForWrite() < need) {
    uint32_t now = millis();
    if ((uint32_t)(now - t0) > 500)
      return false; // the sink takes nothing
    if ((uint32_t)(now - tick) >= 5) {
      tick = now;
      foxAudioTick();
      if (foxAbort())
        return false;
    }
    yield();
  }
  return true;
}

struct WAVFmt {
  uint32_t sampleRate;
  uint16_t bitsPerSample;
  uint16_t channels;
  uint32_t dataSize;
  uint32_t dataOffset;
};

// The chunks of a WAV file up to its sound. The sizes are the file's own word,
// and the file may come from anywhere: every step goes forward, lands inside
// the file, and there are at most WAV_CHUNKS of them. (Before 2.0.0-rc.20 the
// next position was a 32-bit sum: a size near 4 GB led back to the same chunk,
// for ever.) A chunk of an odd size is followed by one pad byte, which its size
// does not count.
static const int WAV_CHUNKS = 64;

static bool parseWAV(File &f, WAVFmt &fmt) {
  const uint32_t size = (uint32_t)f.size();
  uint8_t h[16];
  if (f.read(h, 12) != 12 || memcmp(h, "RIFF", 4) != 0 || memcmp(h + 8, "WAVE", 4) != 0)
    return false;

  bool haveFmt = false;
  uint32_t at = 12;
  for (int i = 0; i < WAV_CHUNKS && size - at >= 8; i++) { // (at <= size)
    if (!f.seek(at) || f.read(h, 8) != 8)
      return false;
    const uint32_t body = at + 8;
    const uint32_t bytes = (uint32_t)h[4] | ((uint32_t)h[5] << 8) | ((uint32_t)h[6] << 16) | ((uint32_t)h[7] << 24);

    if (memcmp(h, "fmt ", 4) == 0) {
      if (bytes < 16 || f.read(h, 16) != 16)
        return false;
      fmt.channels = (uint16_t)(h[2] | (h[3] << 8));
      fmt.sampleRate = (uint32_t)h[4] | ((uint32_t)h[5] << 8) | ((uint32_t)h[6] << 16) | ((uint32_t)h[7] << 24);
      fmt.bitsPerSample = (uint16_t)(h[14] | (h[15] << 8));
      haveFmt = true;
    } else if (memcmp(h, "data", 4) == 0) {
      if (!haveFmt)
        return false;
      fmt.dataSize = bytes;
      fmt.dataOffset = body;
      return true;
    }
    const uint64_t next = (uint64_t)body + bytes + (bytes & 1);
    if (next > size)
      return false;
    at = (uint32_t)next;
  }
  return false;
}

bool wavCheck(const char *path, String &why) {
  File f = FatFS.open(path, "r");
  if (!f) {
    why = "the file cannot be opened";
    return false;
  }
  WAVFmt fmt;
  bool ok = parseWAV(f, fmt);
  uint32_t size = f.size();
  f.close();
  if (!ok) {
    why = "not a WAV file the fox can read";
    return false;
  }
  if (fmt.bitsPerSample != 16 || fmt.channels != 1) {
    why = "the fox plays 16-bit mono WAV only";
    return false;
  }
  if (fmt.sampleRate < 4000 || fmt.sampleRate > 48000) {
    why = "sample rate outside 4000 to 48000 Hz";
    return false;
  }
  if (fmt.dataSize < 2 || fmt.dataOffset >= size) {
    why = "the WAV file holds no sound";
    return false;
  }
  return true;
}

bool wavPlayMs(const char *path, uint64_t &ms, String &why) {
  ms = 0;
  if (!wavCheck(path, why))
    return false;
  File f = FatFS.open(path, "r");
  if (!f) {
    why = "the file cannot be opened";
    return false;
  }
  WAVFmt fmt;
  bool ok = parseWAV(f, fmt);
  uint32_t size = f.size();
  f.close();
  if (!ok || fmt.dataOffset >= size) {
    why = "not a WAV file the fox can read";
    return false;
  }
  // The player reads dataSize bytes, or to the end of the file if that
  // comes first.
  uint32_t have = size - fmt.dataOffset;
  ms = wavDurationMs(fmt.sampleRate, fmt.dataSize < have ? fmt.dataSize : have);
  return true;
}

void playWAV(const char *path) {
  audioSetEnd(PLAYED_BAD);
  File f = FatFS.open(path, "r");
  if (!f) {
    audioLog().print("WAV not found: ");
    audioLog().println(path);
    return;
  }

  WAVFmt fmt;
  if (!parseWAV(f, fmt)) {
    audioLog().println("WAV parse failed");
    f.close();
    return;
  }
  if (fmt.bitsPerSample != 16 || fmt.channels != 1) {
    audioLog().print("Unsupported WAV (need 16-bit mono), got ");
    audioLog().print(fmt.bitsPerSample);
    audioLog().print("-bit ");
    audioLog().print(fmt.channels);
    audioLog().println("ch");
    f.close();
    return;
  }

  f.seek(fmt.dataOffset);
  audioBusy = true;
  audioSinkSetup();
  pwm.setPin(15);
  pwm.begin(fmt.sampleRate);

  int16_t buf[256];
  uint32_t remaining = fmt.dataSize;
  // The data chunk may say more than the file holds: what is there is played.
  {
    uint32_t have = f.size() > fmt.dataOffset ? (uint32_t)(f.size() - fmt.dataOffset) : 0;
    if (remaining > have)
      remaining = have;
  }
  AudioEnd end = PLAYED_EOF;
  while (remaining >= 2) {
    if (foxAbort()) {
      end = PLAYED_ABORTED;
      break;
    }
    foxAudioTick();
    uint32_t want = remaining < sizeof(buf) ? remaining : sizeof(buf);
    int got = f.read((uint8_t *)buf, want);
    if (got <= 0) {
      end = PLAYED_BAD; // the drive gave less than the file's own size
      break;
    }
    int samples = got / 2;
    bool stalled = false;
    for (int i = 0; i < samples && !stalled; i++)
      if (!audioSinkWrite(buf[i]))
        stalled = true;
    if (stalled) {
      end = foxAbort() ? PLAYED_ABORTED : PLAYED_STALLED;
      break;
    }
    remaining -= got;
  }
  // To the last sample: the sink plays out before it is ended.
  if (end == PLAYED_EOF && !audioSinkDrain(fmt.sampleRate))
    end = foxAbort() ? PLAYED_ABORTED : PLAYED_STALLED;
  audioSetEnd(end);
  pwm.end();
  audioIdle();
  audioBusy = false;
  f.close();
}

static void audioSetup() {
  analogWriteRange(1024);
  analogWriteResolution(10);
}

static AudioTone toneNow;
AudioTone audioToneNow() { return toneNow; }

void audioIdle() {
  toneNow = AudioTone();
  audioSetup();
  analogWriteFreq(100000);
  analogWrite(15, 512);
}

void audioTone(int hz) { audioTone(hz, 512); }

void audioTone(int hz, int duty1024) {
  if (hz <= 0 || duty1024 <= 0) {
    audioIdle();
    return;
  }
  if (duty1024 > 1024)
    duty1024 = 1024;
  toneNow.hz = hz;
  toneNow.duty1024 = duty1024;
  audioSetup();
  analogWriteFreq((uint32_t)hz);
  analogWrite(15, duty1024);
}

void playPWM() { playWAV("/sample.wav"); }

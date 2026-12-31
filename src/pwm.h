#pragma once
#include <Arduino.h>
#include <PWMAudio.h>

extern PWMAudio pwm;

// True while playWAV / playMOD is actively rendering. Used by the FatFSUSB
// driveReady callback to tell the host the drive is not ready, so MSC reads
// don't stall the XIP cache (and FatFS) mid-playback and click the audio.
extern volatile bool audioBusy;

// What the players print. Nothing during an RF test: a write to the serial
// port can wait up to a second for a computer that does not read.
Print &audioLog();
// Before pwm.begin(): the sink's buffer. During an RF test it is larger, so
// that serving the web page (Stop, the page reporting in) does not starve it.
void audioSinkSetup();
// (2.0.0-rc.19) For a MOD played from the drive. Before pwm.begin(): the
// larger buffer, in a test and in the field alike.
void audioSinkSetupDeep();
// Samples the sink can hold, and how many it holds now (written and not
// yet back with the writer: queued, or with the DMA).
uint32_t audioSinkDepth();
uint32_t audioSinkQueued();
// True when the sink had nothing to play (it put silence on the pin) since
// this was asked last.
bool audioSinkGap();
// Waits until the sink takes 'need' samples, looking at the RF gate and
// serving the page meanwhile. False: the sink took nothing for half a second,
// or the test is over; the player stops.
bool audioSinkWait(int need);
// How a player's last file ended (2.0.0-rc.16). Before, a player that gave
// up looked the same as one that had played its file to the end.
enum AudioEnd : uint8_t {
  PLAYED_NONE,    // nothing played yet
  PLAYED_EOF,     // every sample of the file was handed to the sink and left it
  PLAYED_ABORTED, // ended from outside (Stop, the gate): cut where it was
  PLAYED_STALLED, // the sink took nothing for half a second
  PLAYED_BAD,     // the file could not be opened, read or understood
};
AudioEnd audioLastEnd();
// Said by the player: before it opens its file, and when the file is over, before
// audioBusy goes. Morse right after a file that was heard then begins with a pause
// (radiocw.h, radioFileOver).
void audioSetEnd(AudioEnd e);
// After the last sample was written: the sink plays out what it still
// holds (its buffers, and the one being filled, which is first filled up
// with silence), with the gate looked at meanwhile. Before 2.0.0-rc.16
// the players ended the sink at once and its last buffers were never
// played: up to 2048 samples in an RF test, 512 in the field.
// False: ended from outside, or the sink did not play out in its time.
bool audioSinkDrain(uint32_t rate);
// One sample to the sink (waits for room, looking at the gate). False: as
// audioSinkWait().
bool audioSinkWrite(int16_t v);
// A file as an RF test may play it, looked at with the carrier off: header,
// format, size, memory. False: 'why'.
bool wavCheck(const char *path, String &why);
bool modCheck(const char *path, String &why);
bool rtttlCheck(const char *path, String &why);
bool audioFileCheck(const String &path, String &why);
// How long that file plays (2.0.0-rc.15), from the file itself and with the
// players' own arithmetic (src/audiodur.h); the carrier is off, nothing is
// played. False: 'why'.
bool wavPlayMs(const char *path, uint64_t &ms, String &why);
bool audioFilePlayMs(const String &path, uint64_t &ms, String &why);

void playPWM();
void playWAV(const char *path);

// Park pin 15 at 50%-duty inaudible PWM so the FM modulator's DC input stays
// at mid-rail. Call this after any tone/WAV/MOD ends to kill the "stop click".
void audioIdle();

// Click-free PWM tone generator for pin 15. Uses a PWM slice (not tone()'s PIO)
// so switching to audioIdle() only changes frequency — no peripheral swap,
// no dip to 0 V, no modulator click.
void audioTone(int hz);
void audioTone(int hz, int duty1024);  // explicit duty 0..1024, for CW volume
// (2.0.0-rc.20) The tone audioTone() put on pin 15 and audioIdle() has not ended
// yet; hz 0: none. For what interrupts it: audioTone(hz, duty1024) puts it back.
struct AudioTone {
  int hz = 0;
  int duty1024 = 0;
};
AudioTone audioToneNow();

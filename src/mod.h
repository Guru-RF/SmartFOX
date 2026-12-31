#pragma once
#include <Arduino.h>

// The longest song the fox plays (2.0.0-rc.20): 15 minutes, as the page's
// own player (web/preview.js, MAX_SECONDS). A MOD can be made so that its
// song never ends. The fox counts a song before it plays it, and without a
// limit that count did not come back: with the carrier on, in the field.
static const uint32_t MOD_MAX_SECONDS = 900;

// A file that is not played (not a MOD, no end within MOD_MAX_SECONDS, the
// run or the test over while its song is counted) makes no sound. In the
// last two cases the carrier is switched off as well; the payload has it back
// for what it sends next (payload.cpp).
void playMOD(const char *path);
// How long the song plays: loaded and counted by the player's own library
// (as playMOD does before it plays), nothing is sent to the audio pin.
bool modPlayMs(const char *path, uint64_t &ms, String &why);
// For a file that was just uploaded: false, with the reason, when its song
// has no end within MOD_MAX_SECONDS or the file is not whole. True as well
// when there is no memory to tell now: it is counted again before it plays.
bool modHasEnd(const char *path, String &why);

// ---- A MOD that is larger than the memory it may take (2.0.0-rc.19) ----
// It is played from the drive: its patterns and its smaller samples in
// memory, the others read a sector at a time while they are mixed
// (src/modcache.h). What is played is the same, sample for sample.
//
// With the transmitter on, that is done only by a firmware built with
// SMARTFOX_MOD_STREAM_RF=1 (pico_bench_rf: the dummy-load firmware). The
// time a sector takes to read on a fox has not been measured; until it has
// been, the other firmwares play such a MOD only where nothing can be
// transmitted (a test without RF, the hard-inhibit firmware), and refuse
// it for a transmission as they did before, with the reason.
#ifndef SMARTFOX_MOD_STREAM_RF
#define SMARTFOX_MOD_STREAM_RF 0
#endif

// What the last playMOD() did, for "modstat" on the serial port.
struct ModPlayStats {
  bool any = false;        // a MOD was started since power-on
  bool fromDrive = false;  // played from the drive (else: all of it in memory)
  uint8_t end = 0;         // AudioEnd
  uint8_t fault = 0;       // ModCache::Fault
  bool underrun = false;   // the sink ran empty (a gap in the sound) after it was first full
  uint32_t fileBytes = 0;
  uint32_t heapBytes = 0;  // memory the player took, all told
  uint32_t ramSamples = 0, driveSamples = 0; // bytes of samples in memory / left on the drive
  uint16_t driveInstruments = 0;
  uint32_t samples = 0, samplesTotal = 0;    // written to the sink / the song's
  uint32_t playMs = 0;                       // from the first sample to the sink played out
  uint32_t reads = 0, hits = 0;              // sectors read / found in the cache
  uint16_t worstBlock = 0, worstWindow = 0;  // sectors read in one block of 128 samples / in 16 blocks
  uint32_t readUsMax = 0;                    // longest single sector read
  uint32_t blockUsMax = 0;                   // longest time to make one block (mixing and reads)
  uint32_t sinkLow = 0;                      // fewest samples waiting in the sink at the start of a block, once it was full
  uint32_t underruns = 0;                    // blocks after which the sink reported a gap
  bool checked = false;                      // a MOD from the drive was checked before a transmission (modPlayMs)
  uint32_t checkMs = 0;                      // ... and how long going through its patterns took
};
const ModPlayStats &modLastStats();
void modPrintStats(Print &to);

#ifdef MOD_TEST_HOOKS
// Host tests only (test/host/mod_stream_tests.cpp).
extern int modTestForce; // 1: every sample stays on the drive; 2: from the drive whatever is free
extern int modTestPages; // sectors in the cache (0: the firmware's)
extern bool modTestNoLimits;
extern void (*modTestBlockHook)();
struct ModTrace {
  uint32_t reads = 0, hits = 0, blocks = 0, planBytes = 0, driveSamples = 0, ramSamples = 0;
  uint16_t worstBlock = 0, worstWindow = 0;
  int driveCount = 0;
};
bool modTestTrace(const char *path, int pages, ModTrace &t);
#endif

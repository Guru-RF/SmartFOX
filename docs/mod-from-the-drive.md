# A MOD played from the drive *(2.0.0-rc.19; tested on a computer, not on a fox — nothing was measured on a radio)*

A MOD needs its size in memory, and 24,000 bytes stay free beside it for the web page and the radio. Next to the USB network that is a MOD of up to about 172 KB (rc.18). `musiklinjen.mod` (184,930 bytes) was refused: `it needs 184930 bytes and 24000 beside it, 196952 are free`.

From rc.19 a MOD that does not fit is **played from the drive**: its header, its patterns and its smaller samples are in memory, the largest samples stay in the file and are read a sector (512 bytes) at a time while they are mixed. What is played is the same, sample for sample.

**Where.** The time one sector takes to read on a fox has not been measured. Until it has been:

| Firmware | A MOD that does not fit in memory |
| --- | --- |
| web (`pico`), field, transmitting | as rc.18 (loaded without the reserve if it fits, else skipped with the reason) |
| web, RF test from the page | refused as in rc.18, with: `; this firmware plays a MOD from the drive only in a test without RF` |
| web, where nothing can be transmitted (test without RF, `play` on the serial port with a computer attached) | played from the drive |
| hard-inhibit bench (`pico_bench`) | played from the drive (it never transmits) |
| manual-RF bench (`pico_bench_rf`, dummy load) | played from the drive, also in an RF test (`SMARTFOX_MOD_STREAM_RF=1`) |
| classic | as before: it fits in memory there |

One build flag (`-DSMARTFOX_MOD_STREAM_RF=1`, `platformio.ini`) turns it on for a firmware. It belongs in `pico` only after the measurement below.

A MOD that fits in memory is loaded and played exactly as in rc.18. Not every MOD can be played from the drive, and no size is promised: see *Limits*.

## How

- **The plan** comes from the file's header alone: samples are kept in memory, smallest first, until the MOD's memory would pass 150,000 bytes (`MOD_STREAM_RAM`); the others stay on the drive. `musiklinjen.mod`: 79,960 bytes of samples in memory, 57,806 on the drive (5 instruments); 140,340 bytes taken in all, at most 157,104 of the heap's 213,104 in use, 24,000 never touched.
- **The reader** (`src/modfile.cpp`) opens the file read-only, once, and asks FatFs for its map of the file (`CREATE_LINKMAP`, up to 64 pieces). After that a sector asked for is one sector read from the flash layer (a lookup and a copy of 512 bytes out of the flash), with no read of the allocation table and no write. A file in more than 64 pieces is not played from the drive.
- **The cache** (`src/modcache.h`): 16 sectors (8,192 bytes), the one used longest ago is replaced. No allocation while it plays. The player library asks for a piece of a sample, gets up to 512 bytes, and mixes from them (`micromod_set_sample_source`, a marked change in `lib/micromod`); it never asks for a byte at a time.
- **Before a transmission** the song is gone through once from its patterns, without reading or mixing a sample, with the cache's bookkeeping alone: that gives exactly which sectors will be read and when. (Since 2.0.0-rc.20 a song that does not end within 15 minutes is refused before this.) The request reads the header and the patterns (48,248 bytes for `musiklinjen.mod`), never the samples.
- **Limits, checked then and enforced while it plays:** at most 8 sectors read in one block of sound (128 samples, 5.8 ms) and 40 in 16 blocks (93 ms). A MOD that would pass them is refused with its numbers. If a block passes them anyway, or a read fails or is short, that block is not sent and the playing ends as a fault; nothing is made up, padded or left silent.
- **The file stays the same file.** It is open for the whole playing; uploads, deletes and the USB drive are closed to the computer while audio plays, as before. Nothing is written to the flash while it plays.
- **Stop, lease, watchdog, unplugging** are looked at where they were: while loading (every read), in the check, after every block, in the waits for the audio sink, in the drain. A MOD played from the drive without RF stops at once if the transmitter may come on.
- **The sink** is deeper for a MOD from the drive (8 buffers of 256 samples, 93 ms). A gap in the sound (the sink ran empty) is detected: with the transmitter on it ends the playing (`the sink did not keep up`), without it is counted.

## Why 16 sectors

Sectors read with every sample on the drive (reads / most in one block / most in 16 blocks), from `test/host/mod_stream_tests.cpp`:

| sectors in the cache | 1 | 4 | 6 | 8 | 16 | 32 |
| --- | --- | --- | --- | --- | --- | --- |
| `musiklinjen.mod` | 256307/12/101 | 76386/11/62 | 30383/8/22 | 28858/7/20 | 23285/7/20 | 14327/6/18 |
| `aurora.mod` | 242789/13/104 | 98736/13/68 | 34816/6/23 | 33985/6/22 | 29655/6/22 | 23833/5/21 |

Below 6 sectors four channels fight over the cache; from 8 on more sectors buy little. 16 is twice the knee. With the plan, `musiklinjen.mod` reads 2,286 sectors in 334 s, at most 4 in a block and 9 in 16 blocks.

## What is modelled and what is not

Checked on a computer, with the firmware's own loader, reader, cache and player: all six MODs of `data/` from the drive against the unchanged decoder (56.5 million samples, the same); the reader on the core's own FatFs and flash translation layer; the 32-bit build of the library; faults, short reads, truncated files, a drive taken away; Stop, lease and unplugging at every stage.

**Not measured:** how long a sector read and a block of mixing take on an RP2040. From the code, a sector read is a table lookup and a 512-byte copy out of memory-mapped flash; estimated at 35 to 260 µs. A model of the sink (`test/host/mod_sink_tests.cpp`) plays `musiklinjen.mod` without a gap with 4.5 ms of mixing a block and 1 ms a sector; with 5 ms and 2 ms it has gaps. The check before a transmission costs about a fifth of mixing the song (on a computer); on a fox that is estimated at several seconds for a five-minute song, and it is why this is not yet on for transmissions from the regular firmware.

## Measuring it on a fox (no RF, then dummy load)

1. Hard-inhibit firmware (`…-bench-rfinhibit.uf2`) or the web firmware attached to a computer; `musiklinjen.mod` on the drive. Serial port: `play musiklinjen.mod`, wait for its end (334 s), then `modstat`.
2. Expect: `played from the drive`, `played to its end`, samples 7361172 of 7361172, sectors read 2286, most in one block 4, in 16 blocks 9, cache fault 0, gaps 0. Note `longest sector read`, `longest block` (a block is 5,804 µs of sound), the sink's lowest fill, and the time.
3. Only if 2 holds with room: manual-RF firmware (`…-bench-rfmanual.uf2`) **on a dummy load**: Audio files → Transmit `musiklinjen.mod`. Note the time the check takes (`modstat`), that the page keeps reporting in, Stop within the usual time, and the same `modstat` numbers with gaps 0 and a full duration.
4. Then `-DSMARTFOX_MOD_STREAM_RF=1` can go into `pico`.

`modstat` prints counts and times only: no token, no configuration, no file content.

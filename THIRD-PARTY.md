# Third-party code in SmartFOX

SmartFOX itself is MIT licensed (see `LICENSE`). These parts come from other projects.

| Part | Where | From | License |
| --- | --- | --- | --- |
| DHCP server | `src/dhcps.c`, `src/dhcps.h` | MicroPython (Damien P. George), by way of pico-examples and SmartCW; changed for SmartFOX (address range, names) | MIT, notice kept in the files |
| USB network bring-up, Windows descriptors, web bundling | `src/net.cpp`, `tools/build_web.py` | Written for SmartFOX after the approach in [SmartCW](https://github.com/Guru-RF/SmartCW) (same author) | MIT |
| MOD player | `lib/micromod/` | Micromod by Martin Cameron | BSD 3-clause. The text is in `lib/micromod/licence.txt`: copyright line and conditions as upstream's `licence.txt` (github.com/martincameron/micromod) read on 2026-12-04; the body was typed from the standard BSD 3-clause wording. **Before a release: compare that file with upstream's, byte for byte.** **Modified for SmartFOX 2.0.0-rc.18** (`micromod_initialise_parts`: a module given as header, patterns and samples in separate blocks; marked in the source); **and for 2.0.0-rc.19** (`micromod_set_sample_source`, `micromod_sample_fault`, `micromod_trace_audio`: samples that are not in memory are asked for in pieces; marked in the source); **and for 2.0.0-rc.20** (`micromod_calculate_song_duration` takes a limit and can be stopped; the level of a channel is kept in 16 bits; marked in the source). The unmodified source is kept as `test/host/ref/micromod_rc17.c` and the two are compared sample for sample. The file keeps upstream's CRLF line ends (`.gitattributes`). |
| The core's drive library: FatFs and the flash layer SPIFTL under it | `lib/FatFS/` | `libraries/FatFS` of the arduino-pico core, 6.4.0-11-g50815827, with SPIFTL 89a198d9 (Earle F. Philhower, III; FatFs by ChaN) | `src/FatFS.cpp`, `src/FatFS.h`: LGPL-2.1-or-later (`LICENSE`, the core's own file). `lib/SPIFTL/`: LGPL-3.0-or-later (`LICENSE.md` there). FatFs, the other files in `src/`: FatFs license (`lib/fatfs/LICENSE.txt`). **Modified for SmartFOX 2.0.0-rc.20 on 2026-12-31, five changes, all in `lib/SPIFTL/SPIFTL.h`** (the first four are marked in the source). **Line 693, added:** a power cut while the flash layer writes its map of the drive leaves half a map. The core takes that for a whole one, and everything on the drive from about 870 KB on is lost; the line removes the half and takes the map before it. **Line 993 (967 in the core's file), changed:** when the flash layer makes room and only one partly filled block is left, there is nothing more to move. The core stops there with `assert(ebScore > 0)`, and the fox hangs; the line ends the collection instead, and a block that stayed empty counts as empty. **Lines 51, 366, 369, 583 and 876 to 888:** the core erases a block that has just become empty while the last map on the flash still points to it. When the power fails before the next map is written, files are damaged that nobody was writing. Such a block is marked now, and taken only when there is no other. **Lines 963, 1028, 1031 and 1034:** the core evens out the wear of the flash completely within one write, which could take tens of thousands of erases. A write now does only a small part of that, and later writes do the rest. **Lines 890 to 906, 926, 975 and 1037:** when only such marked blocks are empty, a new map is written first, which points to none of them. The core's `metaAgeRewrite()`, which moves a map without writing down where to, is no longer called (line 926, and after every collection in `selectBestEB()`). So a map can be written between any two sectors that FatFs writes; what a power cut can leave after that, a file with two names, is put right by `storageEndRenames()` in `src/storagefree.cpp` at the next start. **Do not take the one without the other.** Nothing else is changed; SPIFTL's own test programs are left out. PlatformIO takes a library in `lib/` before the core's library of the same name. **With another version of the core: compare `lib/FatFS` with its `libraries/FatFS`, copy that again and put these changes back, unless they are solved there.** |
| MOD player for the page's audio preview | `web/preview.js` (the part marked MOD) | A port of the same Micromod C source to JavaScript, made for SmartFOX 2.0.0-rc.16; checked sample for sample against the C library by `test/host/preview_check.js` | BSD 3-clause, as above; the notice is kept in the file, which is part of the page inside every networking UF2 |

Linked in at build time, not stored in this repository:

| Part | License |
| --- | --- |
| arduino-pico core and its libraries (`FatFSUSB`, `lwIP_USB_NCM`, `tusb-ncm`, `SimpleMDNS`) | LGPL-2.1-or-later |
| Raspberry Pi Pico SDK | BSD-3-Clause |
| TinyUSB | MIT |
| lwIP | BSD-3-Clause |
| Si5351Arduino (Etherkit, Guru-RF fork) | GPL-3.0-or-later |

`flash_nuke.uf2` is the Raspberry Pi Pico SDK example of that name, shipped as a binary.

The licenses in the second table are stated from each project's own repository and were not re-read for this list. The GPL of the Si5351 library and the LGPL of the core apply to the distributed UF2 as they did before firmware 2.0; nothing in 2.0 changes that, and it is listed here so it is not overlooked.

## Demo audio (2.0.0-rc.4)

`demo.wav`, `demo.rtttl` and `demo.mod`, embedded in the firmware as `src/demo_audio.h`, are generated from arithmetic by `tools/make_demo_audio.py` (sine sweeps, a C major arpeggio, a 64-byte triangle-wave sample). They are original to this project, under its own license; nothing in them is sampled or transcribed from another work. The audio files under `data/` are **not** part of the firmware image and are not written by it.

## To clear before a release

Nothing here is relicensed; SmartFOX's own code stays MIT. These are the points where publishing a UF2 carries obligations from someone else's license, and someone who can decide should confirm each against the license text.

| Item | Why it needs a decision |
| --- | --- |
| Si5351Arduino (GPL-3.0-or-later), linked into every UF2 since 1.x | A published UF2 is a combined work with GPL code: the complete corresponding source of that exact build and the GPL text have to be offered with it. |
| arduino-pico core and libraries (LGPL-2.1-or-later), statically linked | Recipients must be able to relink against a changed core. Publishing full source and build files normally covers it; the notice and license text have to accompany the binary. |
| SPIFTL, the flash layer inside the core's FatFS library (its headers state LGPL **3**-or-later) | Linked since 1.x through FatFS. From 2.0-rc.2 `src/storageprobe.h` also includes its header directly. From 2.0.0-rc.20 it is a changed copy in this repository (`lib/FatFS`), so that source belongs with the UF2. Same kind of obligation as the core, under version 3. |
| `lib/micromod`, and its port in `web/preview.js` | BSD 3-clause; `lib/micromod/licence.txt` was added in 2.0.0-rc.16. Binary releases have to reproduce that notice (it is in the page; a release's documentation should carry it too). Compare the file with upstream's first. |
| Pico SDK, lwIP (BSD-3-Clause), TinyUSB (MIT), FatFs (ChaN), MicroPython DHCP server (MIT) | Copyright notices and license texts have to be reproduced with binary releases; a release currently ships none. |
| `flash_nuke.uf2` | A third-party binary redistributed in releases; its notice should accompany it. |
| The pinned core version | The table reflects arduino-pico 6.4.0. The platform is not pinned, so a later build may link different code. `lib/FatFS` does not follow it. |

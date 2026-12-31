# Bench and provisioning recipe

How to put firmware 2.0 on a SmartFOX, blank or already in use, without transmitting and without losing what is on it. Written so that it can be followed step by step, by a person or by a script, and stopped at any gate.

**Status: this recipe has not been carried out.** It was written from the firmware source, the RP2040 boot ROM's documented behaviour and the UF2 files; no fox was connected while writing it. The first run should be supervised, on one fox, and its results written into the table in [web-setup.md](web-setup.md).

## What is known, and what is not

- A USB device "RP2 Boot" with a drive `RPI-RP2` is an RP2040 in its boot ROM. It says **nothing** about which board it is (2M or 80M), whether the flash is blank, or what firmware or files it holds. Only a readback tells.
- UF2 files of SmartFOX 1.x carry no embedded description (`picotool info` shows none). A 1.x image cannot be recognised by metadata, only by reading it back and looking.
- The flash is 2 MiB: `0x10000000`–`0x10200000`. The firmware starts at `0x10000000`; the drive is at `0x1007F000`–`0x101FF000` in every release, followed by one 4 KiB block (`0x101FF000`) that the core reserves; since 2.0.0-rc.20 the fox's serial number is in it. Every 2.0 UF2 ends well below the drive (the exact end of each file is in the hand-off notes that carry its checksum; for 2.0.0-rc.4: web and bench `0x1004B600`, classic `0x1002D900`). Before loading any UF2, check that its last block ends below `0x1007F000`.
- `flash_nuke.uf2` erases everything, drive and serial number included. It is **not** part of this recipe.

## Safety gates

A gate is a condition to check and write down before the next step. If it does not hold, stop.

**G0 – RF.** Legacy firmware (1.x) switches its carrier on a few seconds after power-on, every time, before anything can be configured. Before a fox with unknown or 1.x firmware is powered in normal mode, its antenna connector must be on a dummy load or the fox must be in a shielded enclosure. Holding the button for BOOTSEL keeps the firmware from running, so steps 1–3 below are RF-silent by construction; **confirm that on the first unit** by measuring, and confirm how the board's USB power switching and battery behave in BOOTSEL (does the boot ROM start with only the battery connected and the button held? does it need USB power?). Until confirmed, treat BOOTSEL with a battery attached as unverified.

**G1 – one device.** Exactly one RP2040 in BOOTSEL on the machine. `picotool` picks the first it finds.

**G2 – backup exists and verifies.** No write before a full readback is stored, hashed, and verified against the device.

**G3 – band known.** Before `txEnable` is set, the band the fox reports (page header, or `status`) matches the board in hand.

**G4 – dummy load for any RF.** Any step that can transmit (`arm`, or unplugging an enabled fox) only with G0's load or enclosure in place, and only by a licensed operator.

## 1. Preflight, read-only

With the fox unplugged: hold the button (through the small hole), plug in USB, release.

```sh
lsusb -d 2e8a:0003                      # exactly one line: RP2 Boot          (G1)
picotool info -a                        # program/build info, or none for 1.x
F=fox-$(date +%Y%m%dT%H%M%S).bin
picotool save -r 0x10000000 0x10200000 -v "$F" -t bin   # the whole 2 MiB, read back and compared
ls -l "$F"                              # must be exactly 2097152 bytes
sha256sum "$F" | tee "$F.sha256"
picotool verify "$F" -t bin -r 0x10000000 0x10200000 -o 0x10000000   # independent second comparison  (G2)
```

Use the explicit range, not `picotool save -a`. `-a` asks the image in the flash how large the flash is, and **on a blank unit there is no image to ask**: it fails with a message that the flash size cannot be determined, or saves less than the whole device. The range above is the SmartFOX's 2 MiB flash as every release has used it, so it is right for blank and programmed units alike. `-v` makes `save` read the device a second time and compare; the separate `verify` and the file size are checked as well, so that a short or wrong backup cannot pass unnoticed. The option order above is from the help text of picotool 2.3.0; it was not run against a device here. Other versions may differ: check `picotool help save` and `picotool help verify` on the machine first, and stop if the range form is not offered.

`picotool info`, `save` and `verify` only read. Do not mount `RPI-RP2` read-write and do not copy anything onto it in this phase; on macOS, merely mounting it writes nothing to the RP2040 flash (the drive is synthesised by the boot ROM), but a script should not rely on mounting at all.

Look at the backup, offline:

```sh
# blank flash, or blank drive area (0x7F000 .. 0x1FF000)?
python3 - fox-*.bin <<'PY'
import sys
d = open(sys.argv[1], 'rb').read()
fs = d[0x7F000:0x1FF000]
print('whole flash blank' if d.count(255) == len(d) else 'flash not blank')
print('drive area blank' if fs.count(255) == len(fs) else 'drive area holds data')
print('drive bookkeeping blocks:', sum(fs[i:i+8] == b'SPIFTL01' for i in range(0, len(fs), 4096)))
for key in (b'fmFreq', b'idCallsign', b'payload'):
    print(key.decode(), 'found' if key in fs else 'not found')
PY
```

The drive area is **not** a plain FAT image: the firmware keeps a wear-levelling layer between FAT and the flash, so tools like `mdir` or a loop mount cannot read the backup directly. The script above tells whether the area is blank, whether the layer's bookkeeping is present, and whether text from a `config.txt` is in there. The files themselves are listed after the update (step 3) and compared against expectations then. An earlier draft of this page suggested `dd` + `mdir`; that does not work.

Record: blank or not; bookkeeping blocks present; config text present. Whether `force80.flag` exists cannot be seen offline; step 3 shows it (`"bandForced"`).

## 2. Install

For the **first start of this candidate on any unit**, install the bench firmware, `smartfox-2.0.0-rc.20-bench-rfinhibit.uf2`. It is the web firmware with the transmitter output locked off in two independent places in the code (the RF state is always `inhibit`, and the output stage is never powered up), so no `config.txt`, known or unknown, can make it transmit, attached to a computer or not. `arm` has no effect in it. That is a property of the source and the tests, **not yet measured**: G0 stays in force until it has been, once per board variant. The field firmware (`…-web.uf2`) goes on only after steps 3 and 4 pass.

Still in BOOTSEL. One of:

```sh
picotool load -v smartfox-2.0.0-rc.20-bench-rfinhibit.uf2   # -v verifies; does not erase anything else
picotool reboot
```

or drag the `.uf2` onto `RPI-RP2`. Check the file's SHA-256 against the release notes first.

Do **not** use `picotool load` with a `.bin` of the whole flash here (that is the rollback), `picotool erase`, or `flash_nuke.uf2`.

## 3. First start (computer attached: RF held off)

The fox restarts with the computer connected. Firmware 2.0 holds RF off for 15 s after power-on and for as long as a computer is talking to it, so this phase needs no dummy load **once 2.0 is running** — but G0 still applies until that has been measured once per board variant.

```sh
ip -4 addr | grep 10.73.80.             # the computer got an address
curl -s http://10.73.80.1/api/state     # JSON: band, rf, storage, bootIssues
```

The reply must parse as strict JSON (`curl -s http://10.73.80.1/api/state | python3 -m json.tool`); 2.0.0-rc.2 failed exactly this on a real fox, with empty `bat` and `temp`, and the web page could then not save. `"bat"` and `"temp"` are numbers, or `null` when the fox has no valid reading.

Check: `"v"` ends in `+rfinhibit` and `"rf"` is `inhibit` (bench firmware; with the field firmware `"rf"` is `usb`); `"rfOn"` is `false`; `"band"` is right (G3); `"bootIssues"` is empty; on a legacy unit `curl -s http://10.73.80.1/api/config.txt` is the unit's own configuration and the expected files are listed in `/api/files`; `force80.flag` units report `"bandForced":true`.

- **Blank unit** (step 1 said "drive area blank"): the fox makes a new drive and writes a default `config.txt` with `txEnable: false`. It does this only when every byte of the drive area is erased. If power is lost while the drive is being made, the next start finds an area that is neither blank nor readable and holds (see below); `initdisk ERASE` finishes the job, and nothing is lost because there was nothing. It will not transmit when unplugged. Set callsign, frequency and slot on the page, save, restart.
- **Legacy unit:** its `config.txt` has no `txEnable` line and is treated as enabled, as it behaved before. It **will** transmit about 15 s after being powered without a computer. To make it silent first: `txenable off` on the serial port, or untick the box on the Setup page, save, restart.

- **Legacy unit, field firmware:** see the next point. With the bench firmware it cannot transmit; set `txenable off` now if it should stay silent after the field firmware goes on.

If no address appears within 30 s: the network link did not come up on this computer. The `SMARTFOX` drive appears instead; the serial port works (`status`). Write down OS and version; that is a finding for the table in web-setup.md, not a reason to improvise.

### Serial number, chip id and band *(2.0.0-rc.20; tested on a computer, not on a fox)*

What a bench needs to tell one fox from another. All of it can be read on the serial port and in `/api/state`:

| | Serial port | `/api/state` |
| --- | --- | --- |
| Serial number, given once on the bench | `!id`, or `serial:` in `status` | `"serial"` (`""`: none) |
| The RP2040's own unique id, 16 uppercase hex digits | `chip:` in `status` | `"chip"` |
| The band the fox detected, `2m` or `80m` | `band:` in `status` | `"band"` |

| Command | Answer |
| --- | --- |
| `!id` | `!id SFX-00001`, or `!id none` |
| `!id set SFX-00001` | `!id SFX-00001` when it is stored and read back |
| `!id clear` | `!id none` |

- 1 to 24 characters: `A`–`Z`, `0`–`9` and `-`. Lowercase is raised. Anything else is refused and nothing is written: `!err id 1 to 24 characters`, `!err id only A-Z, 0-9 and -`.
- Set once. With a serial number stored, `!id set` answers `!err id already set: !id clear first`, also for the same number.
- It is kept in the last 4 KiB of the flash (`0x101FF000`), outside the firmware, the drive and `config.txt`. A firmware update, factory settings, `formatdisk`, `initdisk` and a restored `config.txt` keep it. `flash_nuke.uf2` erases it, and so does writing a backup of the whole flash that was made before the number was set (Rollback, below): such a backup holds that block too, as it was then.
- It is the USB serial number of the fox **from the next start on**, set before the computer sees the device. Without one the fox has the chip id there, as before.
- The commands are read once the fox has started up (`CLI ready`). It echoes what is typed; the answer is the line after that and begins with `!id` or `!err id`.
- The band is read from the board (and `force80M`). Nothing a computer sends as part of the identity changes it.

### When the drive cannot be read

`"storage":"none"`, a `bootIssues` entry that starts with "the drive…", LED error pattern, `status` says `NOT USABLE`. The firmware has written nothing and will write nothing; it does not transmit; the USB drive is not offered (an operating system would propose to format it).

1. Do not type `initdisk ERASE`. Do not load `flash_nuke.uf2`.
2. The backup from step 1 **is** the recovery copy. Verify its hash again. If step 1 was skipped, take the backup now from BOOTSEL.
3. If the unit worked before the update: roll back (below) and check whether the old firmware reads the drive. If it does, the fault is in this candidate: stop and report, with the backup.
4. Only when the content is known to be worthless or is safely stored: `initdisk` on the serial port explains what will be lost; `initdisk ERASE` makes a new empty drive and restarts.

A script must stop at point 1.

## 4. Function check without RF

With the bench firmware (`+rfinhibit`) the Test page only says that this firmware cannot transmit. The checks without RF are on the serial port (`id`, `cwmsg 1`, `payload`: without RF unless armed) or `POST /api/test` without `rf=1`: LED, callsign, each message, the whole payload. The header must stay "RF off" throughout. **The Test page of the regular firmware transmits** (one RF test per press of a Transmit button): G4 applies to it. On 2M upload one file of each type and play it in a payload test.

## 5. RF check (optional, G4)

Only on a dummy load, by a licensed operator, with a receiver or power meter:

```
arm 60          # serial port; RF allowed for 60 s with the computer attached
cwmsg 1
disarm
```

Then the field behaviour: enable transmitting, unplug from the computer, power from battery; the carrier must stay off for 15 s, then the payload runs.

This last step needs the **field firmware** (`…-web.uf2`, version without `+`). The bench firmwares (`+rfinhibit`, `+rfmanual`) never start by themselves, so a fox that stays silent on battery with one of them installed shows nothing about the field behaviour. With the field firmware the start is 15 s after power-on when no run window or ARDF slot is set; with a slot or a window the fox waits for it in addition (see web-setup.md, "When a fox starts by itself in the field"). Unplugging a running fox from a computer: 10 s after the computer was last seen.

Since 2.0.0-rc.16 the Test page sends the callsign, a message or one pass of a payload to its end per press; it has no field for seconds and no frequency test. A provisioning script that posted `sec=` with `rf=1` or `kind=freqtest` to `/api/test` is refused (422) and starts nothing; `config.txt`, the saved payloads and the drive need no change between rc.15 and rc.16.

Since 2.0.0-rc.17 the Audio files page of the regular firmware on 2 m has a **Transmit** button per file (`POST /api/test` with `kind=file&name=<exact name>&full=1&rf=1…`): it transmits for real, so G4 applies to it as to the Test page. A script must not send it. `config.txt`, the saved payloads and the drive need no change between rc.16 and rc.17.

## Rollback

Any time, from BOOTSEL (hardware button; needs no working firmware):

```sh
picotool load -v fox-<timestamp>.bin -t bin -o 0x10000000    # the whole 2 MiB backup: firmware, drive, everything
picotool reboot
```

This writes the entire flash back as it was, **including 1.x firmware that transmits at power-on (G0)**. To go back to old firmware but keep the current drive, load the old `.uf2` instead. To stay on new code without the network link, load `smartfox-classic-*.uf2`.

## For an unattended run

A script may do steps 1–4. It must stop, not continue, when: G1 fails; the backup is not exactly 2097152 bytes; `save -v` or `picotool verify` fails; the backup has a drive area that is neither blank nor carries bookkeeping blocks; after install `"rfOn"` is ever `true`, or `"rf"` is not `inhibit` (bench firmware) / `usb` (field firmware); `"storage"` is not `fox`; `bootIssues` is not empty. It must never run `arm`, `initdisk` or `formatdisk`, never set `txEnable: true`, never erase, and never load a file it has not hashed. Step 5 is not for a script.

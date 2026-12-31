# Web setup over USB: how it works, what is checked, what is not yet proven

Firmware 2.0 lets you set up a SmartFOX in a browser. This page is the reference behind the short version in the README.

**Nothing on this page has been run on a SmartFOX yet.** Each claim is marked: *tested on a computer* (the automated tests in `test/host/`), *built* (compiles and links for the RP2040), or *to be confirmed on a fox*. The checklist at the end is what has to be filled in before the firmware is called released.

## The link

The fox shows up on USB as three things at once: a serial port (as before), a network adapter, and a storage device (as before, but see [The drive](#the-drive)).

The network adapter is a standard USB CDC-NCM device. The fox runs a small network stack and a DHCP server on it:

| | |
| --- | --- |
| Fox address | `10.73.80.1` |
| Computer gets | `10.73.80.2` to `.9`, netmask `255.255.255.240` |
| Gateway, DNS | none offered: the computer's default route and name servers do not change |
| Name | `smartfox-2m.local` or `smartfox-80m.local` (mDNS, IPv4), by the band the fox runs as, where the computer resolves such names; it only leads to the address |
| Web server | port 80, plain HTTP, 3 connections |

No Wi-Fi, no Bluetooth, no Ethernet socket: the boards have none. The link exists only on the cable between the fox and one computer. The fox does not route and cannot reach anything.

If two foxes are plugged into one computer, both have the same address and the computer will reach only one. Set them up one at a time.

### Operating systems

| System | Expected | Status |
| --- | --- | --- |
| Linux (kernel `cdc_ncm`) | works without setup; NetworkManager may show "connected, no internet" | to be confirmed on a fox |
| macOS | works without setup; appears as a new network service | to be confirmed on a fox |
| Windows 11 | loads the in-box NCM driver (`UsbNcm`) from the device class | to be confirmed on a fox |
| Windows 10 (1903 or later) | loads the same driver because the fox carries a Microsoft OS 2.0 descriptor naming `WINNCM` | to be confirmed on a fox |
| Android, iOS, ChromeOS | unknown | not planned for the first release |

The Windows handling follows SmartCW, which uses the same approach on the same chip; that is a reason to expect it to work, not evidence that it does on a SmartFOX. The core's NCM driver already contains the fix for the 2025 Windows 11 update that rejected some NCM devices.

If the computer never starts the network link, the fox hands it the `SMARTFOX` drive after 20 seconds (setting `usbDisk: auto`), so the old way of editing `config.txt` still works.

## The drive

The flash drive is one FAT filesystem. Two writers at once corrupt it, so exactly one side owns it at any time:

- **The fox** owns it after power-on. The web page can then save settings and files. The computer sees a card reader without a card.
- **The computer** owns it after a handover: the *Give the drive to the computer* button, the `usbdisk` CLI command, `usbDisk: on`, or automatically when the web link is not in use. From then on the fox neither reads nor writes: no saving, no uploads, no audio playback from files. Ejecting the drive restarts the fox, which then reads what the computer wrote.

The handover goes one way. Getting the drive back always means a restart. *(Ownership logic: built. The API refusing every change while the computer owns the drive: tested on a computer. Behaviour of real operating systems during handover and eject: to be confirmed on a fox.)*

If the drive cannot be read at power-on, the fox does not format it and does not write to it at all: it holds the transmitter off, shows the LED error pattern, lists the reason on the Status page and in `status`, and offers no USB drive. There is nothing on the web page that erases or re-creates a drive; that is a typed command on the serial port (`initdisk`, see [provisioning.md](provisioning.md#when-the-drive-cannot-be-read)). *(The decision and the read-only check: tested on a computer against the core's real flash layer. On a fox: to be confirmed.)*

Saving settings never leaves a half-written `config.txt`: the new text goes to `config.new`, is read back and compared, the old file becomes `config.bak`, then the new one takes its name. A power cut at any point leaves either the old or the new file, and the next start repairs the names. After that `config.bak` gets the new text as well, because the old update trigger (the word `firmwareupdate` in `config.txt`) brings back `config.bak`: it must not bring back the version from before the save. If the power fails while that is written, the next start writes it again. When the default is saved, `config.bak` becomes `config.old` instead. A `config.txt` that the fox refuses at start-up, for a frequency outside the bands for example, never becomes `config.bak`. If it says `txEnable: false`, the fox clears the archive attribute of `config.bak`, and the trigger then brings those settings back with transmitting off. `txenable off` on a refused `config.txt` does the same. Uploads work the same way through `upload.tmp`. *(Built; the power-cut cases are to be confirmed on a fox.)*

*(2.0.0-rc.20)* At every start the fox tells its flash layer which part of the drive is free. A computer that deletes or replaces files does not, and once a drive had been written full, however little was left on it, one save could take more than a minute. What you delete on the computer can therefore no longer be recovered after the fox's next start. A power cut during a start, a save, an upload or a copy from the computer does not touch the other files. That holds down to the 16 KB that the page's own check for uploads keeps free, also when songs were replaced several times, and also when the power fails once more during the next start. Where the cut leaves a file with two names, or `config.bak` unfinished, the next start puts that right.

**A nearly full drive costs time.** With 16 KB free a save takes about twice as long as usual. The longest of three million measured saves erased 152 blocks, some 7 seconds by the datasheet; with 64 KB free or more it was at most 115. Songs that are copied until the drive is nearly full take longer, too. And a power cut can cost some room: what was written of a song that was being stored may count as taken without belonging to a file. A check of the drive on the computer (`chkdsk`, `fsck`, Disk Utility) gives that back. If it was just being deleted or replaced, its old copy may stay under a short name (`MY_SON~1.MOD`), which you can delete. *(Measured on a computer, with the flash layer the fox has; not on a fox.)*

## What the page can and cannot do

Can: read status; read, check and save `config.txt`; set the clock (and does so by itself when the page opens, see below); start an **RF test** on the Test page, under the payload editor or, for one audio file (2M), on the Audio files page (not in the hard-inhibit and classic firmware); upload, download and delete audio files (2M); hand over the drive; restart the fox; keep up to 12 titled payloads on the fox; put the three demo audio files on a 2M fox that lacks them.

Cannot, by design: make the fox transmit by itself or arm it (the only RF it can start is one RF test per press of a button: the callsign, one message, one pass of a payload or one audio file, sent once to its end); run arbitrary CLI commands; format or re-create the drive; start the bootloader; update firmware; touch `force80.flag`, `config.bak` or any non-audio file.

Since 2.0.0-rc.7 the page has no tests without RF. The API for them (`POST /api/test` without `rf=1`) is unchanged: such a test holds the transmitter output off for its whole length, stops by itself after at most 180 s, is refused while the transmitter is armed, and can never turn into an RF test.

### The name on the link *(since 2.0.0-rc.5; name selection and request checks tested on a computer, resolution not)*

- The fox announces one mDNS name, chosen after band detection: `smartfox-2m.local` on a 2M fox, `smartfox-80m.local` on an 80M fox, including a 2M board running as 80M through the `force80` override. `smartfox.local` (rc.1 to rc.4) is no longer announced.
- It is announced by the fox's own responder on the USB network link, which is the only network interface the fox has. Nothing is changed on the computer: no hosts file, no route, no DNS server. Whether the computer forwards or repeats mDNS to its other networks is the computer's doing and was not examined.
- *(2.0.0-rc.20)* The page and its API are served under `10.73.80.1` only. A request addressed to the name of **its own band** gets a redirect to `http://10.73.80.1/` and nothing else, whatever it asks for. `smartfox.local` and the other band's name get 403. Why: [Who can talk to the fox](#who-can-talk-to-the-fox).
- **Limits, not solved:** every fox has the same address `10.73.80.1` and every fox of a band the same name. Two foxes on one computer at the same time collide on both; plug in one at a time. Whether a given OS resolves `.local` over this link at all is to be confirmed on a fox (checklist row 6); `http://10.73.80.1/` is the fallback and needs no name service.

### RF tests on the Test page *(2.0.0-rc.7; tested on a computer, not on a fox)*

The Test page is one panel: the transmitter status, STOP, and five buttons: **Transmit callsign**, **Transmit message 1**, **2**, **3**, and **Play full payload once** for a payload chosen from a list. There is no time limit to set: each is sent once, to its end. A test transmits for real, on the frequency shown in the panel.

**Which firmware offers it**

| Firmware | RF tests | Otherwise |
|---|---|---|
| regular (`pico`) | yes, while a computer on the USB cable holds the fox's own transmitting off (RF state `usb`) | field behaviour, schedules and `arm` unchanged |
| manual bench (`pico_bench_rf`, `+rfmanual`) | yes (RF state `manual`) | never transmits by itself, whatever `config.txt` says |
| hard-inhibit bench (`pico_bench`, `+rfinhibit`) | no; the page says that this firmware cannot transmit | transmitter output locked off |
| classic (`pico_classic`) | no web page | as before |

There is no setting that enables RF tests and none is needed: the regular firmware offers them only in the state in which it does not transmit by itself. With `arm` running on the serial port the page refuses ("armed from the serial port").

**The antenna message.** The first time the page of a fox is opened in a browser tab it shows: *"Connect a suitable antenna before transmitting. On a bench, use a correctly rated 50 Ω dummy load instead."* Until it is acknowledged the Transmit buttons are off. Acknowledging closes the message and sends nothing to the fox: it starts nothing, arms nothing and is not a permission the fox remembers. It is noted in the tab's session storage per fox (`smartfox.antenna.v1.<chip id>`); a new tab or browser session shows it again, and so does every reload when the browser offers no session storage. After it, every test is one press of a Transmit button, without a further question.

**What an RF test can send**

- **Callsign, message 1 to 3** of the configuration the fox is running. 2M: carrier with the Morse tone; 80M: keyed carrier.
- **A payload**: one pass of the payload the fox runs, of a built-in sample, or of a payload saved on the fox, from its first step to its last (until rc.15: cut off at a time limit). Choosing one in the list sends nothing. Testing one changes neither `config.txt`, nor the running configuration, nor the saved payloads.
- The fox reads and checks the whole text and turns it into a fixed list of steps **before** it allows any RF. Sent: `wait`, `id`, `cwmsg1`–`cwmsg3`, `temp`, `bat` (the reading taken before the start), `cw0`/`cw1`, `signal`/`nosignal`, `tone`, `homing`, `repeat`…`end`. On 80M the commands the fox skips there are skipped here too.
- **Not sent, and then nothing of that payload is sent:** `freq`, `ring`, `busy`, `congestion`, anything the payload check rejects, and `temp`/`bat` without a valid reading. The list marks such a payload and the page gives the step and the reason.
- **Audio files** (2M; `play`, `random`, `pwm`: WAV, RTTTL, MOD) are sent, at most 16 in one test. The fox checks each one first: if one is missing, cannot be played or has no readable length, nothing of that payload is sent. One file alone is sent from the Audio files page: see "Transmit and Stop for audio files" below.
- An RF test is refused when the fox is tuned outside its band's range.

**Limits and endings** (as in 2.0.0-rc.6, now in both firmwares)

- Until rc.15: at most 60 s, set before the start. Since 2.0.0-rc.16 the page gives no time: see "RF tests to their end" below.
- It ends, and does not resume, on: end of the message or payload; STOP; time up; the computer unplugged or asleep (USB bus); the page not reporting in for 5 s (closed, reloaded, frozen); battery cutoff; configuration not usable; the fox being told to restart or to enter update mode.
- A request is accepted once (it carries a number from the status that is used up by any attempt). A reload repeats nothing and keeps nothing alive.
- Refused during the first 15 s after power-on, while another test or a file transfer runs, without a computer on USB, without the fox holding its drive, with start-up errors, without the session token, from another origin or host name, and for good (until restarted) once the radio chip has failed to confirm that its output is off.
- While an RF test runs the fox serves only the page, its status, the keep-alive and STOP. Saving, files, the drive, the clock, restart and hand-over of the drive answer 409 until it is over.
- After a test the regular firmware is back in the state `usb`. Unplugging the computer then does what it always did: a fox with `txEnable: true` starts its own programme after the usual hold; the test has no part in that.

**Three different things stop the carrier. Only the first is fast.**

1. *The firmware's gate.* While a test runs the sending code looks at the gate every 5 ms (every 20 ms in a payload's `wait`); STOP from the page is served every 200 ms. When the test ends the output is disabled and that is read back from the radio chip (the manual bench firmware also powers the output stage down).
2. *The watchdog.* If the firmware hangs during an RF test, a hardware watchdog restarts the processor after 2 s, and start-up silences the radio chip first thing. Seconds, not milliseconds. In the regular firmware the watchdog runs only during an RF test.
3. *Removing power.* The radio chip is a separate part that keeps doing what it was last told. If the processor is held in its boot ROM (BOOTSEL button, or reset held), no firmware runs and nothing can switch the transmitter off: **remove power (USB and battery)**. Do not press BOOTSEL or reset during an RF test.

Restart and update mode asked for through the firmware (web page, CLI `reboot`/`bootloader`, `firmwareupdate.txt`, the 1200-baud "touch" of upload tools, ejecting the drive) during an RF test first end the test, switch the output off and read that back from the chip; if the chip does not confirm, the fox refuses to leave and says so on the serial port. In the manual bench firmware this guard is always on; in the other firmwares it is on from the start of an RF test until its output is confirmed off and, since 2.0.0-rc.20, whenever the output is on for another reason (`arm` and `signal`, the fox's own payload). "Output off" is the last thing the radio chip is told before every restart and before update mode, in every firmware, also when nothing was transmitting.

**What only a measurement can show** (antenna or 50-ohm dummy load, RF power meter or receiver; none of it has been measured for this version): that RF appears only between pressing Transmit and the end of the test; the real time from STOP / unplugging / time-up to no carrier; the watchdog path; that a payload test sounds like the payload; that the regular firmware's field behaviour is unchanged.

### What the last RF test did *(2.0.0-rc.8; tested on a computer)*

"The page says transmitting" is not the same as RF leaving the fox. Under the panel the page now says what the firmware did for the test asked for last, and the status (`GET /api/state`, field `rfLast`) carries it until the fox restarts:

| `rfLast` | Means |
|---|---|
| `started: false`, `why` | The fox accepted the request and then did not start the test; the reason. Nothing was transmitted. (Before rc.8 this was only on the serial port.) |
| `carrierMs`, `carrierOns` | How long, and how often, the firmware had the radio chip's output switched on during the test. `0`: never (an empty message, or stopped at once). |
| `keyed` | Morse elements keyed (2M: tone bursts; 80M: carrier bursts). |
| `chip` | 2M: the chip's registers, read right after the first switch-on of the test: `on` (output enabled and its stage powered), `off` (they say otherwise), `unread` (no answer). This is the chip's setting, not a measurement of RF. 80M: `keyed`, not read (2.0.0-rc.9): the carrier is the keying there, and a read would sit inside the first Morse element. |
| `stat` | The chip's status register 0 at that moment (-1: not read). |

The panel says "TRANSMITTING" only while the fox reports its transmitter switched on for the test; a request that is accepted and not yet (or never) started is shown as "Accepted, not transmitting yet". Every case other than "carrier on, elements keyed, chip confirms" is shown in the error colour.

**What this cannot tell:** whether RF really left the antenna socket, and whether the tone reached the modulator (2M). `chip: on` with `keyed > 0` and silence on a receiver means: carrier without modulation, a carrier on another frequency, or a fault after the chip. That needs a receiver or a meter.

The page's tab icon is `favicon.ico`, served by the fox itself (`image/x-icon`, cacheable for a day, revalidated by `ETag`); nothing is fetched from the internet.

### Whose test it is *(2.0.0-rc.9; tested on a computer)*

An RF test runs only while the page that started it reports in (`POST /api/test/keep`, once a second; 5 s without a report and the fox stops, as before). Up to rc.8 the page could stop reporting in by mistake: a status answer that the fox had sent *before* it accepted the test, arriving at the page *after* the acceptance, looked like "the test is over". The fox then stopped the test 5 s after its start with "stopped: the web page no longer reported in". A callsign is over in less than 5 s and was never affected; a longer message was cut off.

- The status names the running RF test: `rfRun` is the `seq` it was started with (0: none). The page takes a status as news about its own test only if the fox had already accepted that test when it sent it (`rfSeq` past the test's number).
- A report names its test: `POST /api/test/keep` with `run=<number>`. Any other report is answered 409 and keeps nothing alive, so a page that still believes in an older test cannot keep a newer one running.
- Unchanged: the 5 s, the time limit of a test, STOP, and that a reloaded or closed page keeps nothing alive.
- *(2.0.0-rc.20)* The number alone is not enough any more: it is in the status, for every page to read. The fox's "accepted" answer carries a key (`{"ok":true,"key":"<16 hex digits>"}`, random, another one for every test), and a report must name both: `run=<number>&key=<key>`. Without the right key: 409, counted in `keepRefused`, and nothing is kept alive. The key is in no other answer. A page of rc.19 or earlier that was left open over the update sends no key: its test ends after 5 s. Reload it.
- *(2.0.0-rc.20)* A report that arrives after the 5 s are over does not revive the test, however short the time the fox was busy with something else.
- *(2.0.0-rc.20)* **STOP ends the reports first, then asks the fox.** The page lets go of its test the moment STOP is pressed, whatever becomes of the request: the fox then ends the test within the 5 s even if no STOP ever arrives. The request itself is tried up to three times; if none is answered the page says "STOP DID NOT REACH THE FOX" and what follows from that. Until rc.19 a STOP that was lost left the page reporting in, and the test went on to its end. If the fox's "accepted" arrives only after STOP was pressed, the page does not take the test as its own and sends STOP once more.
- *(2.0.0-rc.10)* A page owns a test only through the fox's "accepted" answer to its own request. The status never makes a test a page's own: its number and session are the same for every open page. If that answer does not arrive, or cannot be read, the page says that it does not know whether a test started; such a test is not kept running and the fox stops it within 5 s. Nothing is sent again by itself; STOP works from every page.

### TX frequency offset, 2 m *(2.0.0-rc.14; tested on a computer, not on a fox)*

`txOffsetHz` in `config.txt`, "TX frequency offset (Hz)" under Setup, Radio. A whole number of Hz from -5000 to 5000 that is added to every frequency the radio chip is asked for on 2 m. `fmFreq`, the frequency list and `freq` steps stay the channel: what you set, what the fox reports and what band checks look at.

- **Default -520 Hz.** One unit was measured at 145.450520 MHz on channel 145.450. With -520 the chip is asked for 145.449480 MHz. This is a starting point for a unit, not a calibration: crystals differ, and the measuring receiver has its own error. Nothing here has been measured after the correction.
- **0 switches it off.** A `config.txt` without the key (every file saved before rc.14) stands for the default, -520; an empty value too. The key is written the next time the settings are saved.
- **Fixed Hz, not ppm.** The same number of Hz at every 2 m frequency. `fmOffset` ("Crystal correction") is a different, older setting and is not changed or combined with this one.
- **Checked before it is used.** Not a whole number, or outside -5000 to 5000: saving is refused; found in a file at start-up, the fox does not transmit and says why. A channel that the correction would move out of 144 to 148 MHz (144.000 with a negative value, 148.000 with a positive one) is refused the same way: nothing is clipped. A `freq` step or serial `freq` command that would do so is ignored and the fox stays where it is.
- **In use after a restart.** Saving retunes nothing and transmits nothing. The status (`tx`: `nominal`, `offsetHz`, `setpoint`) and the Setup page show what the fox has been using since it started, next to the value in the field. `setpoint` is what the chip was asked for, not a measured frequency.
- **80 m:** no correction, no field, no line in `config.txt`; a key found there is ignored.
- Channels are now read from their text exactly. Before, "145.450" was asked for about 3 Hz low (a 32-bit float); the measurement above was made on that.

**The frequency test (rc.14 and rc.15) was removed in 2.0.0-rc.16.** To measure, transmit the callsign or a message from the Test page: 2 m sends its carrier for the whole of it. The offset setting itself is unchanged. A request `kind=freqtest` is refused (422) by name and starts nothing.

### Transmit this payload, in the editor *(2.0.0-rc.14; tested on a computer)*

Under the payload editor ("Play full payload once"; the timed button of rc.14/rc.15 was removed in rc.16): one pass of the payload **saved on the fox**, as an RF test, to its end, with its own STOP and the same status as the Test page. The page tells the fox which text it shows; the fox reads its saved `config.txt` and refuses if the two differ, so a page with older text cannot transmit something else. With unsaved changes the button is off and says "Save payload first": nothing is saved or sent by itself. What an RF test cannot send (`freq`, telephone tones, a missing or unfit audio file) is refused with the reason, as on the Test page. Messages, callsign, speed and frequency are the ones the fox is running, so settings saved but not yet restarted into are not used.

### Field payload, in Setup *(2.0.0-rc.15; tested on a computer, both bands)*

Setup, "Field payload", says which payload is **saved on the fox** for normal operation (by name when it was copied from a sample or a saved payload, otherwise "a custom payload"), shows its steps, and says whether the fox has it **loaded**. A saved payload is loaded at the next restart, like every setting; until then the page says "not loaded yet, restart".

"Use another" lists the samples of this fox's band and the payloads saved on it. **Save as field payload** writes a copy of the chosen payload's lines into `config.txt`, through the same checked save as every setting (`POST /api/config/payload`, `src=sample:<id>` or `saved:<id>`). Nothing else in the file changes.

- **A copy, not a link.** The fox runs the `payload:` block of `config.txt` and nothing else. Deleting, renaming or overwriting the saved payload afterwards changes nothing on the fox. A line `payloadFrom: "<sum> <title>"` notes where the copy came from; it is a note for the page only and is dropped as soon as the payload is another text (edited in the editor, or by hand).
- **Checked as a field payload**, not as an RF test: the fox's whole script syntax is accepted (`freq`, `ring`, `busy`, `congestion`, loops). An audio file that a step names must be on the drive: otherwise it is refused, with the step and the file. Any error of the payload or of the rest of the configuration refuses the save.
- **Not behind your back.** With other unsaved changes in Setup the button is off (save or discard them first). The request names the saved payload the page shows; if the fox has another by now (another page, the drive), it refuses and the page reloads. Not while a test runs, not while the computer holds the drive.
- **Nothing is transmitted** by opening Setup, choosing, saving or restarting with the computer attached. In the field the fox runs this payload when its own conditions are met, exactly as before: transmitting enabled, no computer, 15 s after power-on, inside its slot and run window. There is no time limit of a test in the field. The hard-inhibit and manual-RF bench firmwares never run it by themselves.
- A `config.txt` from before rc.15 has no note and is shown as custom; it is read as before.

### Play full payload once *(2.0.0-rc.15; tested on a computer, not on a fox)*

On the Test page (next to the payload list) and under the payload editor. One whole pass of the payload, first step to last, as an RF test; it ends when the payload is through ("finished"), not after a number of seconds. `POST /api/test` with `kind=payload&full=1` and no `sec`.

- *(rc.15; replaced in rc.16, see the next section)* **The fox sets the time limit**, before the test, from the payload itself: Morse at the running speed, waits, tones, loops as they will run, and for each audio file its length read from the file (WAV: samples and rate; RTTTL: its notes; MOD: the player's own count). The limit is that time, an eighth more, and 5 s. The page shows both.
- *(rc.15 only)* **Never more than 600 s.** A pass that would need more is refused before anything is sent, with the reason; nothing is shortened to make it fit. The same for a payload no time can be given for (a CW text of more than 255 characters, a file whose length cannot be read). Use the timed test for those.
- **If the limit ends the test**, the pass took longer than the fox had worked out. That is reported as a fault ("the payload was not through"), not as the normal end.
- **Everything else is the RF test it was:** the antenna message, one press for one pass, the page reporting in (5 s), STOP on either page, the computer on USB, battery, restart and the watchdog end it at once. It never repeats. What an RF test cannot send (`freq`, telephone tones, a missing or unfit file) is refused as before.
- *(rc.15 only)* The timed test next to it: removed in rc.16.

### RF tests to their end; no timed tests *(2.0.0-rc.16; tested on a computer, not on a fox)*

**What changed for the operator.** The Test page has five buttons: Transmit callsign, Transmit message 1, 2, 3, and Play full payload once. The editor has Play full payload once. There is no field for seconds, no timed payload test and no frequency test. Each press sends that one thing once, from its first element to its last, and ends as "finished". STOP ends it at once.

**Why.** rc.15 could end a healthy transmission early in four ways, each reproduced in a test before it was changed:

1. *The last part of an audio file was dropped.* The player closed its output while samples were still queued. Now the queue is played out (with the gate still looked at) before the output is closed.
2. *A fox slower than its own estimate ran into the limit* (estimate + an eighth + 5 s for a pass, 60 s for a message). Now the bound follows what is actually sent (below).
3. *A file that failed or stopped half way counted as "finished".* Now that is its own ending: "stopped: an audio file did not play to its end (a fault)".
4. *The page missed its 5 s reporting-in although it was open*: its script busy, its timers slowed by the browser for a tab in the background, or status requests waiting on a slow answer and holding up the report behind them. All three end as "stopped: the web page no longer reported in". Now the report is sent by a small worker script of the page with its own timer and its own request (2.5 s time-out each), the page's timer is the fallback, and the status is asked for one request at a time with a time-out. **The 5 s are unchanged and nothing is ignored**: a page that is closed, reloaded or whose computer sleeps still ends the test within them, and a second tab or a reloaded page never keeps a test alive.

**The fox's own bound (a fault bound, not a length).** Before any RF the fox turns what is to be sent into a fixed list of steps and works out the time of each: Morse at the running speed, waits, tones, loops as they will run, and for each audio file its length read from the file. Each step gets its time, plus a half and 3 s (an audio file: twice its time and 5 s). A step that is not through in its time ends the test as "stopped: a step did not finish in its time (a fault)"; the sum of all steps is the bound of the whole test ("stopped: its time was up (a fault)"). A healthy transmission never meets either. There is no 60 s and no 10 minute cap; a test the fox cannot time at all (a file whose length cannot be read, a CW text of more than 255 characters, more than about 24 days) is refused before anything is sent, with the reason. Nothing repeats: one press, one pass.

**Unchanged:** the antenna message; one request per press, with its number; the session token and origin checks; the checks before the start (every file a payload names is on the drive, is what its name says and has a readable length; `freq` and telephone tones refused); STOP from any page; the 5 s reporting-in tied to the one test and the one page that started it; the computer unplugged or asleep; battery cutoff; configuration; restart; the 2 s watchdog; the read-back that the output is off.

**New refusal:** a MOD file that is shorter than its own header says ("this MOD file is cut short") is not played, in a test or in the field. Before, the player read beyond the file.

**API.**

| Request | rc.16 |
| --- | --- |
| `kind=id`, `cwmsg1`…`cwmsg3`, `payload` with `rf=1&full=1` | one transmission to its end |
| any RF request with `sec=` (what the pages of rc.7 to rc.15 sent) | 422, "RF tests with a time from the page were removed in firmware 2.0.0-rc.16", nothing started |
| an RF request with neither `full=1` nor `sec` | 422, nothing started |
| `kind=freqtest` | 422, "the frequency test was removed in firmware 2.0.0-rc.16", nothing started |
| a test **without** `rf=1` (`sec=` up to 180) | as before: transmitter output off for its whole length |
| status | `rfPass` (worked-out seconds) and `testLeft` (bound); `rfMax` and `rfFullMax` are gone |

An old request is never turned into another kind of transmission. A browser that still shows the page of an earlier version gets these refusals with the hint to reload.

The page's content policy now has `worker-src blob:` (for the reporting-in worker; it loads nothing from anywhere).

### Play and Stop for audio files *(2.0.0-rc.16; tested in Chromium on a computer)*

Audio files, 2 m: each WAV, RTTTL and MOD file has **Play**. It plays the file **on the computer**, through the browser, so you can hear what is on the fox. **It is not a transmission and not a test**: the page fetches the file with the same read-only request as Download (`GET /api/files/<name>`), sends nothing else, and the fox does not know that anything is played. Nothing is changed on the drive.

- One file at a time. Play on another file stops the one playing (also while it is still being fetched); the button reads Stop while its file plays and goes back to Play at the end, on Stop and on an error. Leaving the Audio files page, deleting the file or closing the page stops it.
- It is decoded in the page, with no code or data from the internet: WAV as the fox reads it (PCM, mono, 16 bit; anything else is refused with the reason the fox would give), RTTTL as the fox's own samples (since rc.18: the same sine samples the fox sends to its audio pin, number for number; until rc.17 a square wave made at 22050 Hz, which also carried tones that are not in the tune), MOD with a port to JavaScript of the fox's player (micromod, BSD 3-clause, see `THIRD-PARTY.md`), checked sample for sample against it.
- **It is how the file is decoded, not how it sounds on air.** The computer's loudspeaker is not the fox's audio path, modulator and a receiver.
- A file that is not what its name says, is cut short, or would play longer than 15 minutes is not played and the page says why (for a MOD the fox has had the same limit since 2.0.0-rc.20, see *Checks on uploads*). A browser without Web Audio gets "this browser cannot play audio here".
- Not while an RF test runs or the computer holds the drive (the fox serves no files then). 80 m has no audio files and no Play.

### A test that ended in its first step; what the fox saw of the page *(2.0.0-rc.17; tested on a computer, not on a fox — the cause on the fox is not proven)*

On a production fox with rc.16 a full pass of a payload ended in its first step; the fox's status afterwards said `stopped: the web page no longer reported in`. That is the fox's 5 s rule doing what it is for: it took no report from the page that started the test for 5 s. Why none arrived was not visible in rc.16, and it is **not established** which of the possible reasons applied on that fox.

**One reason was found in the page and is repaired.** The page reports in from a small worker; its own timer stands behind it for browsers without workers. In rc.16 the timer stayed away as long as the worker said "I sent a report", also when every one of those reports failed inside the browser or was refused. A browser in which the worker's requests do not reach the fox (while the page's own do) therefore sent the fox nothing, and every test longer than 5 s ended in whatever step was on the air at 5 s: the first. In rc.17 only a report the fox accepted counts; after any other outcome the page reports itself at once, and a worker that is refused is not used again. Whether the browser on the bench is such a browser is not known: this is a repaired defect that produces exactly the symptom, not a proven diagnosis.

**The fox now says what it saw.** `rfLast` in `/api/state` (and the line under the test, when a test did not reach its end) carries, for the last RF test:

| Field | Meaning |
|---|---|
| `keeps` | reports of the page the fox accepted for this test |
| `keepGapMs` | the longest time between two accepted reports (or from the start to the first) |
| `keepAgeMs` | time from the last accepted report to the end of the test (5000 or more: the 5 s rule ended it) |
| `keepRefused` | reports the fox refused for this test: another test's number or (since rc.20) not the key this test was started with |
| `keepDenied` | reports refused before that: wrong session token, another origin or host name |
| `step`, `steps`, `op`, `file` | the step the player was in when the test ended, of how many, what kind (`cwmsg`, `id`, `play`, `wait`, …) and which file |
| `heapMin` | the least free memory seen at the start of a step, in bytes |

No secrets, nothing unbounded, nothing read from the radio while it transmits. Reading them after a test that ended early tells the cases apart: `keeps` 0 and `keepDenied` 0: nothing arrived at all (the page's requests did not leave the browser, or the link did not carry them); `keepDenied` > 0: they arrived and were turned away (token or origin); `keeps` > 0 with a `keepAgeMs` of 5000: they arrived and then stopped (in which step: `step`/`op`); a small `heapMin` in a `play` of a MOD: memory.

**What was checked on a computer, and how far that goes.** `test/host/net_tests.cpp` runs the fox's own web server code (`src/web.cpp`: three connections served, the oldest idle one put out), its request handling, its device code (`src/device.cpp`), the gate, the player and the senders for Morse, WAV, RTTTL and MOD, in the order of the fox's main loop, with the page served only from inside the senders as on the fox. Under it is a model of the fox's TCP limits (5 connections, a send buffer of two segments, a SYN that is not answered when all are in use and is sent again after 1, 2, 4 s) and of a browser that polls, reports from a worker and falls back to its own timer. In it CW (17 s) → WAV → RTTTL → MOD → CW and four other orders run to "finished" with every file's samples whole and in order, reports about once a second, no gap over 1.2 s; with two more tabs and three idle connections kept open the longest gap is 2.3 s. The rc.16 page with a worker that cannot reach the fox ends after 5.0 s in step 1, with `keeps` 0. **Not in that model:** the USB link (NCM) and its losses, lwIP's own timers, retransmissions and packet buffers, time in interrupt handlers, the fox's real memory, and any real browser's connection handling. No transition fault between steps, no silent pause and no step that stops serving the page was found in the fox's code; that is a reading of the code and a model, not a measurement.

**The measurement that settles it** (one fox, dummy load, licensed operator): with rc.17, press *Play full payload once* for a payload whose first step lasts more than 5 s, and when it has ended read `http://<fox>/api/state` once. `rfEnd` = `finished`: the repaired defect was the cause. Otherwise `rfLast.keeps`, `keepGapMs`, `keepAgeMs`, `keepDenied`, `step`, `op` and `heapMin` say which of the cases above it is.

### Transmit and Stop for audio files *(2.0.0-rc.17, 2 m, regular firmware; tested on a computer, not on a fox)*

On the Audio files page every file has, next to **Play** (heard in this browser, nothing transmitted, as before), a **Transmit** button, and the page has its own radio state ("TX off" / "TRANSMITTING: audio file …") and **STOP**.

- **Transmit** sends that one file, once, to its end, on the fox's 2 m frequency: carrier on, the file through the fox's own player, carrier off. No callsign, no message, no repeat, no time to set. It plays nothing in the browser; if that file or another was playing in the browser, that is stopped and the page says why. Play never asks the fox for anything but the file.
- It is an RF test like those of the Test page and under all their rules: the antenna message must have been acknowledged; one at a time; refused while the fox is not held by a computer, without the drive, or after a chip fault; the page that started it reports in and the fox ends it 5 s after the last report (page closed or reloaded, computer unplugged or asleep); STOP on any page or tab ends it at once; the watchdog and the battery and fault paths are those of every RF test. While it runs, the file's own button reads **Stop transmitting**; every other Transmit, Play, Delete and the upload are off, and the rows stay on the page although the fox serves no file list during a test.
- The request is `POST /api/test` with `kind=file&name=<name>&full=1&rf=1&ack=antenna-v1&seq=<rfSeq>`. The fox takes the name as it is: it must be a valid audio file name (no path, no pattern) and must be on the drive under exactly that spelling; otherwise 422 or 404 and nothing starts. Before any RF the file is read and checked like a payload's files (a WAV the fox can play, a whole MOD that fits in memory, an RTTTL tune it can parse; else 409 with the reason). Never another file instead, never a preview instead. `sec=` is refused. Nothing is written: not the configuration, not a saved payload, not a file; deleting or replacing a file is refused (409) while a test runs.
- 80 m: refused (422, "an 80 m fox transmits no audio files"); there is no Audio files page. Locked-off bench firmware: no Transmit button, the request is refused (403). Classic firmware: no page.
- Status: `"test":"file"`, `"testFile":"<name>"` while it runs; `rfLast.kind` = `file`, `rfLast.file` afterwards.

Tested: in `net_tests.cpp` with the fox's own players (the samples that leave the audio pin are exactly that file's, from the first to the last, and nothing else; RTTTL by its duration), STOP, a closed page, a second tab, the refusals above; in Chromium against the simulator (`test/host/browser_firststep.js`): which request each button sends, Play without RF, Transmit without browser sound, button states, STOP both ways, page closed mid-file, two tabs, an unanswered start, refused files, 80 m, the locked-off firmware. **Not tested:** audio and RF on a fox. How it sounds on a receiver (level, deviation) is that of `play` in a payload and has not been measured for this candidate.

### How a ringtone sounds, and MOD files in memory *(2.0.0-rc.18; tested on a computer, not on a fox — nothing was measured on a radio)*

**Ringtones (RTTTL, RTX).** Up to rc.17 (and in 1.x) a note was the audio pin switched as a square wave over its whole swing, hard on and hard off. That is 2 dB more fundamental than the loudest sine the pin can make for a WAV or a MOD, with all odd harmonics on top (the third only 9.5 dB down) and a full-amplitude step at each end of each note; notes under 100 Hz came out at 100 Hz. The page's Play made its own square wave at 22050 Hz, which added tones that belong to no note (2 to 7 % of the power in the shipped tunes). From rc.18:

- A note is a **sine**, sent to the pin through the same audio path as WAV and MOD: 32000 samples a second, 0.9 of full scale, 4 ms fade in and out, every note at its own pitch. Notes, lengths and gaps are unchanged (15/16 of a note sounds, 1/16 is silent).
- **Play in the page hands the browser the same samples** (checked one by one, 2.3 million of them).
- **A file with more than one tune** (one a line, each with its own `name:settings:`) plays them one after the other, each with its own tempo. Before, the second tune's name and settings were read as notes: `doom-map.rtttl` of `data/` played 164 notes in 29.8 s where it holds 148 in 24.4 s.
- A tune takes about 0.25 s longer on the air (the audio path empties its buffer, as for a WAV).
- It will sound softer and rounder than before. That is the intent; how it sounds through a given radio was not measured. CW keeps its own tone (`cwvolume` sets its level) and is not changed.

**MOD files.** Up to rc.17 a MOD was loaded as one block of memory the size of the file — twice for an RF test from the page: once to tell its length, once to play. A fox that has run for a while can have enough memory free and still no single block that large, and then said `not enough memory free to load this MOD`. From rc.18:

- The file is loaded **in its parts**: the header, each pattern, each instrument's samples. The largest block needed is the file's largest sample (26 KB for `elysium.mod`, 130 KB as a file). What is played is the same, sample for sample (all seven MODs of `data/`, 57 million samples).
- To tell the length, only the header and the patterns are read (27 KB of `elysium.mod`), and the fox tries whether the blocks for the samples can be had, before anything is started.
- The total did not change: a MOD needs its size in memory, and 24,000 bytes stay free beside it for the web page and the radio. With about 197 KB free, as a running rc.17 reported, that is a MOD of up to about 172 KB. `musiklinjen.mod` (185 KB) does not fit next to the network and is refused with the numbers: `it needs 184930 bytes and 24000 beside it, 196952 are free`. It plays on the classic firmware. Nothing is cut, shortened or swapped for another file.
- Cost: 512 bytes of RAM (one pointer a pattern) and 2.6 KB of program, both firmwares.
- *(2.0.0-rc.19)* A MOD that does not fit is played **from the drive** where nothing can be transmitted (a test without RF, the hard-inhibit firmware) and in the manual-RF bench firmware; for a transmission from the regular firmware it is still refused, with `; this firmware plays a MOD from the drive only in a test without RF` after the numbers, until the read times have been measured on a fox. See [`mod-from-the-drive.md`](mod-from-the-drive.md).

- *(2.0.0-rc.20)* **MOD volume** holds its meaning up to 256. The level of a channel was kept in 8 bits and came round to 0 beyond them: at 128 a note at full volume was silent, at 256 one at half volume as well, and louder ones were too soft. It is kept in 16 bits now, in the fox and in the page's Play: for the six tunes of `data/` every sample at 64, 128, 192 and 256 is exactly 2, 4, 6 and 8 times that at 32, within the 16 bits the player adds its channels in. Those 16 bits are as they were: up to 64 none of the six passes them, at 128 0.5 to 5 % of their samples do and at 256 8 to 24 %, and that is heard as distortion.
- Not shown: which block was in the way on the user's fox. The computer test reproduces the same refusal with one small block in the wrong place (`test/host/mod_mem_tests.cpp`), and that the new loader then plays; whether the fox's memory looked like that needs a fox.

### When a fox starts by itself in the field *(checked for rc.16 on the production gate and scheduler, on a computer with a simulated clock; no fox was used)*

The regular firmware (`pico`, version without `+`) transmits by itself when **all** of this holds:

1. `config.txt` is valid for the fox's band (frequency in band, callsign, a payload without errors, every file it names on the drive).
2. `txEnable: true`. A new or reset fox has `false` and stays silent.
3. The battery reading is above the cutoff.
4. No computer is on USB. A charger or power bank is no computer; a computer whose port is suspended (asleep) is none either.
5. 15 s have passed since power-on (**the initial hold**).

Then it is armed, and the first RF comes within about 0.3 s. That is 15 s after power-on when nothing else is set.

**Armed is not transmitting** *(2.0.0-rc.20)*. The carrier is switched on in one place only: inside a pass of the payload, which begins when the slot and the run window are open. Until rc.19 it came on for a moment when the fox was armed, also outside its slot, and again when a computer that had the drive was unplugged, just before the restart. The pass ends with the slot or the window, in the middle of a message or a file if need be, and the carrier is off then. The low-battery message ("LOBAT") is sent in the slot only, once per low battery.

**Later than that only by your own settings** (these are schedules, not the hold): a run window (`runWindow`) keeps the fox silent outside its hours once the clock is set, and without a set clock is not applied; an ARDF slot (`ardfSlot` 1 to 5) makes it wait for its minute, counted from the clock when it is set and from power-on when it is not.

**With a computer.** Plugged in at power-on or later: held silent for as long as the computer is there. Unplugged: 10 s after the computer was last seen (and never before the 15 s). A test on the Test page that was stopped, finished or lost has no part in this: it arms nothing, and the same conditions apply afterwards.

**Bench firmwares do not do this.** `+rfinhibit` cannot transmit; `+rfmanual` transmits only for a test from the page and never by itself, whatever `config.txt` says. A fox that "does not start alone" with one of them installed is doing what that firmware is for. Checking the header of the page or `version` on the serial port tells which is installed.

### Morse after a key-down *(2.0.0-rc.20; tested on a computer, not on a fox)*

`cw1` holds the key down: the carrier on 80 m, a tone on it on 2 m. Morse that came next (a message, the callsign, `temp`, `bat`, the fox's own "LOBAT") lost its first element in that key-down, and ON0FOX was heard as MN0FOX. Now the key goes up first, and the Morse begins after a word space: 7 dits, 350 ms at 24 WPM. On 2 m the carrier stays on meanwhile. The same goes for a key that went up less than a dit before, as with `cw0` right before the text, or when one pass ends in `cw1` and the next begins with `id`. On 2 m the sound of `tone`, `homing` and an audio file (WAV, MOD, RTTTL) is a key-down as well: Morse right after it begins after the same pause, also the automatic callsign when it falls due while `homing` or a file sounds. Morse that follows a silence or other Morse is sent as it was, and so is Morse after a file that itself ends in 7 dits of silence or more. The plan under the payload and the time an RF test may take count the pause, after an audio file always: they do not know how it ends.

The automatic callsign (`idIntervalMin`) can fall due in a `wait` after `cw1`, or in a `tone` on 2 m. When it has been sent, the key or that tone is on again for the rest of the step. The step takes no longer for it, unless the callsign ends after the step would have.

### The clock, set by itself *(2.0.0-rc.7; tested on a computer)*

When the page gets its first good status from a fox, and the fox's clock is not set or differs from the computer's by more than 2 s, the page sends the computer's UTC time once, through the same checked request as the button (`POST /api/time`, with `auto=1`). Not with every status; once per start of the fox, with at most three tries. The page says what happened under the clock ("Set from this computer when the page opened", or why not). The button stays.

- Nothing is asked of any time server; the time is the browser's.
- A time before 2024 or after 2099 is never sent, and the fox refuses it.
- The fox refuses the automatic request while its transmitter may be on (field or armed) and refuses any clock request during a test; the page waits and tries when the test is over.
- Setting the clock starts no test and arms nothing. On a fox with a slot schedule the clock decides the slots, as it always did, once the fox runs by itself.

### New foxes: messages 2 and 3 *(2.0.0-rc.7)*

A fox whose drive has no `config.txt` gets `cwMessage2: "VVV VVV TEST"` (a plain test text with word spaces, to judge speed, tone and spacing) and `cwMessage3: "MOE MOI MOS MOH MO5"` (the five ARDF fox identifiers, to check that each can be told apart by ear). Its payload does not send them; they are there for the Test page. An existing `config.txt` is never changed: a missing or empty message stays empty. For an empty message the Setup page offers the text as a suggestion that is filled in only when its button is pressed, and saved only with Save.

### Payload editor and saved payloads *(2.0.0-rc.4; tested on a computer, both bands)*

- **Steps** and **Advanced (text)** are two views of one text. A step the editor has a form for is one line; changing it rewrites that line only and keeps its indentation. Any other line (older commands such as `homing`, `cw0`, a `#` note, unusual spacing, anything unknown) is shown as text and left as typed. Nothing is converted on load.
- The fox checks the text as it is typed; a remark appears under the step it is about. Errors block Save.
- File steps offer the audio files that are on the fox. A file that is not there is shown as "(not on the fox)", with the fox's warning.
- `#` note lines are kept in a saved payload. `config.txt` has never kept them inside the payload; the page says so when there are any.
- **Saved payloads** live on the fox as `/presets/p01.txt` … `p12.txt` (title in the second line, then the text). At most 12, title 1 to 40 plain characters, text within the payload limits and free of errors. Written to a `.new` file, read back, then swapped in; leftovers are tidied at start-up. Saving under an existing title asks before replacing. The title never becomes a file name. A file in that folder that is not a saved payload is not listed, replaced or deleted.
- Loading, saving and deleting a saved payload do not change `config.txt`, do not start a test and cannot switch the transmitter on. They need the session token and the fox holding its drive, like every other change. The built-in samples can be read even when the computer holds the drive.
- The editor no longer has "Try this payload without RF" (2.0.0-rc.7). To hear a payload, save it under a title and choose it on the Test page.

| Request | Does |
| --- | --- |
| `GET /api/presets` | samples for this band, saved payloads (id, title), and for 2M which demo files are present |
| `GET /api/presets/<id>` | title, text, the fox's remarks and timing. `<id>`: `starter`, `audio-demo` (2M), `p01`…`p12` |
| `POST /api/presets` | body `title: <title>` + newline + text. 409 with `exists` if the title is taken; `?overwrite=1` replaces it |
| `DELETE /api/presets/<id>` | deletes a saved payload; samples cannot be deleted |
| `POST /api/demo-files` | 2M: writes `demo.wav`, `demo.rtttl`, `demo.mod` where no file of that name exists |
| `POST /api/test` `kind=text&sec=&text=` | runs that text as a no-RF test (unchanged in rc.16) |

### Two pages open: a save names what it was made from *(2.0.0-rc.20; tested on a computer)*

Save sends the whole form. Until rc.19 a page that had been open for a while could so put back a setting that was changed since, for example switch transmitting on again after somebody had switched it off in another window. Now `GET /api/config` gives a revision with the settings (`rev`, a checksum of `config.txt` as it is on the drive), and `POST /api/config` must name it: `/api/config?rev=<rev>`. If the file has changed since, or no revision is given, the answer is 409 and nothing is written; what is typed in the page stays there, and "Discard changes" shows what the fox has now. A completed save answers with the new revision. A script that saves settings reads them first and passes `rev` on.

### Typing while the fox still saves *(2.0.0-rc.20; tested on a computer, also in Chromium)*

The answer to a save brings the settings as they were sent, and the page fills the form with them. That used to replace what had been typed since the click as well, without a word. Now every field that was changed after the click stays as it is, with the cursor in it, and the page shows it as unsaved ("Changes are not on the fox yet."); the next save brings it to the fox. The same holds for a payload chosen under Setup, *Field payload*. While a save is under way *Save* and *Discard changes* are off: a second save would name the revision before the first and be refused. If no answer comes within 20 s the page says that it does not know whether the settings were saved.

### A computer that stops answering *(2.0.0-rc.20; tested on a computer, not on a fox)*

A computer that goes to sleep, or a browser that hangs, in the middle of a long answer leaves the fox with data that nobody takes. The fox used to wait 20 s for that (the code meant 20 ms; the core takes a time-out below 100 for seconds), and again for the next piece. In that time it did nothing else: in an RF test the 2 s watchdog would restart it, and in the field its payload began late. Now a write waits 0.1 s (up to 0.2 s, as the core counts it), and a connection that has not taken everything by then is closed. What remains: a computer that is silent for longer than that while it loads two long answers at once finds one of them cut off, and has to ask for it again.

### Checks on what is saved *(tested on a computer, both bands)*

- Frequencies must be inside the fox's own band: 3.5–4.0 MHz on 80M, 144–148 MHz on 2M. Values outside the IARU Region 1 limits (3.8 / 146 MHz) are allowed with a warning; the operator is responsible for their own licence and band plan.
- Callsign present and plausible when transmitting is enabled.
- CW speed 5–60 WPM, volumes, slot and cycle, run window, clock format, battery thresholds.
- Payload: every line is a known command for this band, numbers in range, `repeat`/`end` balanced, referenced files exist. The preview shows each step and the length of one pass.
- `config.txt` at most 8 KB, payload at most 4 KB or 200 lines.

A `config.txt` edited by hand on the drive is not held to the full list at power-on, so that files written for 1.x keep working. One check always applies: a frequency outside both bands keeps the transmitter off.

### Checks on uploads *(tested on a computer)*

Names: letters, digits, `-`, `_` and dots, not two dots in a row, and no `-` or dot at the beginning; extensions `.wav`, `.mod`, `.rtttl`, `.rtx`; 5 to 32 characters. Size limits: WAV 1.2 MB, MOD 190 KB, RTTTL 4 KB, and 16 KB of the drive stays free. Content is checked as it arrives: WAV must be 16-bit mono PCM at 8–48 kHz, MOD must have a tracker signature and the length its header implies, RTTTL must be text in ringtone form. *(2.0.0-rc.20)* When a MOD is complete the fox also counts its song, as it does before it plays one: a song that does not end within 15 minutes (it is longer, or its pattern loops start each other again for ever) is refused with that reason. If there is no memory to tell just then, the file is stored; a MOD on the drive, however it came there, is counted again before it is played, and that count ends when the slot, the test or the battery ends the transmission. A MOD that is refused there switches the carrier off, and nothing is sent for it. What the payload sends next (a `tone`, a `wait`, a file that does play) has the carrier back as it was before that file, in the same pass or in a later one. A refused or interrupted upload leaves nothing behind and does not touch a file of the same name already on the fox. No uploads while the fox is playing or testing.

## Who can talk to the fox

Anyone who can plug a cable into the fox can configure it; that was already true of the USB drive. There are no passwords, and none to leak or to forget. What 2.0 adds is a web server, so it defends against what a web server newly exposes: *another web page, open in the same browser, trying to reach the fox behind your back.*

*(All tested on a computer, including in a real browser against the simulator.)*

- The server answers only requests addressed to `10.73.80.1`. A hostile site that points its own name at the fox's address (DNS rebinding) gets `403`.
- *(2.0.0-rc.20; tested on a computer, not on a fox)* The fox's own names are no exception. A computer looks up a `.local` name by asking its network, and any machine there can answer: first with its own address, for a page of its own, and then with the fox's. The fox used to accept `smartfox.local` and the name of its band, so such a page could read the session token and start an RF test. Now a request for the name of its band (`smartfox-2m.local` or `smartfox-80m.local`) gets a redirect to `http://10.73.80.1/` without anything of the fox in it, and `smartfox.local` gets `403`. A bookmark of the band's name still works; one of `smartfox.local` does not.
- Requests carrying another site's `Origin`, or marked cross-site by the browser, get `403`. No CORS headers are ever sent, and preflight requests are refused.
- *(2.0.0-rc.20; tested on a computer, not on a fox)* Only the cable is served. The link has no gateway, and a connection from an address outside `10.73.80.0/28` is dropped unread. A computer that forwards packets, for virtual machines, containers, a VPN or connection sharing, therefore does not lead other machines on its network to the fox. The price: a page that was open while the fox restarted may try again from the computer's other address, and that attempt gets no answer. A new connection does: reload the page if it does not come back by itself.
- Every change needs a token that is random per power-on and is handed out only to the fox's own page.
- The page is sent with a content security policy that allows no external resources and no framing.
- One endpoint transmits: `POST /api/test` with `rf=1` starts one RF test (the callsign, a message, a payload or an audio file, sent once to its end). It needs the same token, and the test ends 5 s after the page that started it stops reporting in. A hole in the above could therefore key the transmitter.

Not defended: someone with the cable in their hand; other software running on your computer; a fox left plugged into a shared machine; a computer that bridges the link into its network or translates addresses (NAT) on the way to it, because other machines then look like that computer itself. The link is unencrypted, which matters only to something already able to watch your computer's USB traffic.

## Memory, and MOD files

The network stack needs RAM that 1.x left to the MOD player, which loads a whole file into memory.

| Firmware | RAM used at rest | Left for the heap |
| --- | --- | --- |
| 1.x (measured from the base commit) | 12.3 KB | about 246 KB |
| 2.0 web, library defaults (measured, not shipped) | 77.6 KB | 184 KB |
| 2.0 web, as shipped (`lwipcfg/lwipopts.h`) | 47.7 KB | 214 KB |
| 2.0 classic (no network) | 12.5 KB | about 246 KB |

Since rc.18 a MOD is loaded in its parts and no longer needs one piece of its whole size; it still needs its size in all, and 24,000 bytes beside it (see *How a ringtone sounds, and MOD files in memory*). A running rc.17 reported 197 KB free, so the largest MOD shipped in `data/` (185 KB) does **not** load on the web firmware and is refused with the numbers; the next largest (130 KB) does. The upload limit for MOD files is 190 KB.

From rc.19 a MOD that does not fit can be played from the drive, for now only where nothing is transmitted and in the manual-RF bench firmware ([`mod-from-the-drive.md`](mod-from-the-drive.md)).

If a MOD does not fit, the fox skips it and says so on the serial port, as 1.x does for oversize files. The fallback for a fox that must play large MODs is the classic firmware.

## Found on the bench so far

2.0.0-rc.2 (RF-inhibited build) on a 2 m board, Linux: the network link, DHCP (`10.73.80.2/28`), unchanged default route and the page itself worked. `/api/state` was **not valid JSON** (`"bat":,"temp":,`): the firmware's printf has no floating point, which the tests on a computer could not see. Because the page gets its session token from that reply, nothing could be saved. Fixed in rc.3 (`src/numfmt.h`); the host tests now run with a printf that behaves like the fox's and parse every reply strictly. rc.3 itself has not been on a fox yet.

## To be confirmed on a fox

Nothing below needs RF: all of it is done with the transmitter held off by a connected computer. See [provisioning.md](provisioning.md) for the order of work and the safety gates.

| # | Check | Result |
| --- | --- | --- |
| 1 | Enumerates as serial + network + storage on Linux | |
| 2 | Same on macOS | |
| 3 | Same on Windows 11, no driver prompt | |
| 4 | Same on Windows 10, no driver prompt | |
| 5 | Computer gets `10.73.80.x`, keeps its default route and DNS | |
| 6 | Page loads at `http://10.73.80.1/`; `smartfox-2m.local` / `smartfox-80m.local` lead there on each OS; the name is not announced on any other interface of the computer (capture) | |
| 7 | Save, restart, settings in effect | |
| 8 | Upload each audio type; plays in a no-RF test | |
| 9 | Largest shipped MOD loads with the page open; free heap noted | |
| 10 | Drive handover and eject on each OS; no corruption (`chkdsk`/`fsck` clean) | |
| 11 | Power cut during save and during upload: old or new file, never neither; the same on a drive filled until 16 KB is free, and every other file there unchanged (compare checksums) | |
| 12 | Update 1.x → 2.0 keeps `config.txt`, audio, `force80.flag`; 2.0 → classic → 2.0 likewise | |
| 13 | Both board variants: 2M and 80M | |
| 15 | Drive that cannot be read (prepared copy on a spare unit): held, bytes identical on readback before and after | |
| 16 | Blank unit: drive made once, default `config.txt`, `txEnable: false` | |
| 17 | `/api/state` and `/api/config` parse as strict JSON on the fox; Save from the page persists (read back) | |
| 18 | Blank 2M unit: `demo.wav`, `demo.rtttl`, `demo.mod` on the new drive; Audio demo plays all three in a no-RF try (LED/internal audio) | |
| 19 | Saved payload survives a power cycle; power cut while saving one leaves the old or the new, never neither | |
| 20 | Free heap with the page open while the demo MOD plays; `/presets` visible and harmless on the USB drive | |
| 14 | No RF output at power-on, during the hold, or with a computer attached (measured, dummy load) | |

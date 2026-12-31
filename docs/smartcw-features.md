# SmartCW features and SmartFOX

SmartCW (https://github.com/Guru-RF/SmartCW, MIT, same author) is the reference for how SmartFOX's web setup should feel. This list goes through what SmartCW offers that could matter to a fox, and says what SmartFOX 2.0 does with each.

SmartCW is a keyer on a desk next to its operator; a SmartFOX is a transmitter left alone in a forest. That difference decides most of the "deferred" rows.

| SmartCW | SmartFOX 2.0 | Why |
| --- | --- | --- |
| USB network link (CDC-NCM), DHCP without gateway or DNS, page served by the device | **Implemented**, written again for SmartFOX | Same chip, same core. Own address range (`10.73.80.0/28`) so both devices can be on one computer. |
| Windows 10 driver binding by OS 2.0 descriptor | **Implemented** | Needs confirming on a fox. |
| `.local` name | **Implemented** (`smartfox-2m.local` / `smartfox-80m.local`, by band) | The numeric address is the documented one; since 2.0.0-rc.20 the name only leads to it. |
| Web page built from `web/`, gzipped into the firmware | **Implemented** | |
| Settings page with live validation | **Implemented**, band-aware | |
| Stored messages | **Already there** (`cwMessage1..3`) | Now editable with a duration preview. |
| Beacon text, repeat interval | **Already there**, as the payload | The payload does more (audio, loops, slots). |
| Serial number / device identity on the page | **Implemented** (2.0.0-rc.20): serial number, chip id, band | The same rules, commands (`!id`) and place as in SmartCW: the last flash sector, written once on the bench. See [provisioning.md](provisioning.md). |
| Backup and restore of settings | **Implemented** (download / load `config.txt`) | |
| Sending from the browser (type and it keys) | **Not implemented, on purpose** | A web page must not be able to key a transmitter. The exception is an RF test, which does transmit: the callsign, a message, a payload or an audio file, once per press of a button. |
| Live event stream (server-sent events) | **Deferred** | The page asks for status every 2 s. A held-open stream costs a connection and RAM the MOD player needs. |
| TCP/telnet port to the device | **Not implemented, on purpose** | It would be a remote shell. The page uses a fixed set of typed requests. |
| `{call}`-style placeholders in messages | **Deferred** | `id` in the payload covers the case. Would need the keyer and the preview to agree; small, but not needed for a first release. |
| Prosigns (`<SK>`, `<AR>`) | **Deferred** | The fox's Morse table is unchanged from 1.x (a test pins it). Adding characters changes what existing messages send. |
| Firmware update from the browser (WebUSB/WebSerial updater site) | **Not in the first release** | No update path is added until the plain UF2 path has been proven on both boards. The README documents BOOTSEL. |
| "Update available" notice | **Not implemented** | The fox has no internet access, and the page loads nothing from outside. |
| Factory reset that keeps the callsign | **Deferred** | Deleting `config.txt` gives defaults; `config.old` keeps the previous settings. |
| Crash report shown after restart | **Deferred** | Worth having; needs care not to write to flash from a fault handler. |
| Watchdog | **Deferred** | A watchdog reset in the field restarts the transmitter unattended; wants bench time (long MOD loads, flash writes) before it is switched on. |
| Drive shown only on request (button held at power-on) | **Different** | SmartFOX has no such button to spare; the drive is handed over on request or when the web link is not used. |
| Paddle, sidetone, keyer modes, contest features | Not applicable | |

Nothing was copied from SmartCW's private or site material. `src/dhcps.c` is the MicroPython DHCP server that SmartCW also uses, with its MIT notice.

#!/bin/sh
# Builds and runs the host tests (no hardware, no PlatformIO needed).
#   test/host/run.sh              all of them
#   test/host/run.sh sim          also builds the simulator: .pio/host/foxsim
#   test/host/run.sh part <name>  one of them (names: PARTS, below)
# The parts run side by side (2.0.0-rc.20), one per processor or JOBS=<n>:
# each builds and runs programs of its own and needs nothing of another's.
# What they print comes at the end, in order, the failed ones last.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT="$ROOT/.pio/host"
mkdir -p "$OUT"
CXX=${CXX:-g++}
CC=${CC:-gcc}
SAN="-fsanitize=address,undefined"

FLAGS="-std=c++17 -O1 -g -Wall -Wextra -Werror $SAN -fno-omit-frame-pointer -I$ROOT/test/host/shim -I$ROOT/test/host -I$ROOT/src -include $ROOT/test/host/shim/nanoprintf.h -Wno-format-nonliteral -Wno-format-security"
PURE="$ROOT/src/config.cpp $ROOT/src/payloadcheck.cpp $ROOT/src/morse.cpp $ROOT/src/rfpolicy.cpp $ROOT/src/rfprogram.cpp $ROOT/src/presets.cpp $ROOT/src/numfmt.cpp $ROOT/src/storageboot.cpp $ROOT/src/filecheck.cpp $ROOT/src/httpcore.cpp $ROOT/src/api.cpp $ROOT/src/httpconn.cpp"
# The keyed-CW senders on the gate, and the audio players on top of them.
SENDERS="$ROOT/src/radiocw.cpp $ROOT/src/cw.cpp $ROOT/src/morse.cpp $ROOT/src/rfgate.cpp $ROOT/src/rfpolicy.cpp $ROOT/src/rfprogram.cpp $ROOT/src/payloadcheck.cpp $ROOT/src/config.cpp $ROOT/src/numfmt.cpp"
PLAYERS="$ROOT/src/pwm.cpp $ROOT/src/mod.cpp $ROOT/test/host/shim_audio/modfile.cpp $ROOT/src/rtttl.cpp $ROOT/src/audiofile.cpp"
MICROMOD="$ROOT/lib/micromod/src"
CORE=${CORE_DIR:-$HOME/.platformio/packages/framework-arduinopico}
# FatFs and the flash translation layer the firmware is built with: the project's
# copy of the core's library, changed in a few places (THIRD-PARTY.md).
SPIFTL=${SPIFTL_DIR:-$ROOT/lib/FatFS/lib/SPIFTL}
FATFS=${FATFS_DIR:-$ROOT/lib/FatFS/src}
[ ! -f "$SPIFTL/SPIFTL.h" ] || FLAGS="$FLAGS -DHAVE_SPIFTL -isystem $SPIFTL"

VARIANTS="regular classic inhibit manual"
PARTS=
for P in whole cw field audio modsink gate; do
  for F in $VARIANTS; do PARTS="$PARTS $P-$F"; done
done
PARTS="tests net $PARTS modstream-1 modstream-0 modmem modtrace fat drive flash modfile preview page dhcp"

part() {
  # The firmware variants (platformio.ini): pico, pico_classic, pico_bench and
  # pico_bench_rf, which alone plays a MOD from the drive with the transmitter on.
  V= G=
  case "$1" in
  *-classic) V="-DSMARTFOX_NET=0" ;;
  *-inhibit) V="-DSMARTFOX_RF_INHIBIT=1" ;;
  *-manual) V="-DSMARTFOX_RF_MANUAL=1" G="-DSMARTFOX_MOD_STREAM_RF=1" ;;
  esac
  EXE="$OUT/$1"
  case "$1" in
  gate-*)
    # The RF gate as it runs on the fox, once per firmware variant.
    $CXX $FLAGS $V -o "$EXE" "$ROOT/test/host/gate_tests.cpp" "$ROOT/src/rfgate.cpp" "$ROOT/src/rfpolicy.cpp"
    "$EXE"
    ;;
  cw-*)
    # The keyed-CW senders (all an RF test runs) on that gate.
    $CXX $FLAGS $V -o "$EXE" "$ROOT/test/host/cw_tests.cpp" $SENDERS
    "$EXE"
    ;;
  field-*)
    # The field payload chosen in Setup, through the real API, the start-up's
    # reading of config.txt and the fox's own payload interpreter.
    $CXX $FLAGS $V -o "$EXE" "$ROOT/test/host/field_tests.cpp" "$ROOT/src/payload.cpp" "$ROOT/src/radiocw.cpp" "$ROOT/src/cw.cpp" \
      "$ROOT/src/rfgate.cpp" "$ROOT/src/scheduler.cpp" $PURE
    "$EXE"
    ;;
  audio-*)
    # The fox's own audio players (WAV, MOD with lib/micromod, RTTTL) on that
    # gate, with a model of the audio sink that keeps every sample (rc.16).
    $CXX -I"$ROOT/test/host/shim_audio" $FLAGS $V -I"$MICROMOD" -o "$EXE" "$ROOT/test/host/audio_tests.cpp" $PLAYERS $SENDERS "$OUT/micromod.o"
    "$EXE"
    ;;
  modsink-*)
    # A MOD played from the drive (rc.19) on that gate and that sink, with the
    # repository's musiklinjen.mod. Only pico_bench_rf does it with the
    # transmitter on (platformio.ini: SMARTFOX_MOD_STREAM_RF=1).
    $CXX -I"$ROOT/test/host/shim_audio" $FLAGS $V $G -DMOD_TEST_HOOKS -I"$MICROMOD" -o "$EXE" "$ROOT/test/host/mod_sink_tests.cpp" $PLAYERS $SENDERS "$OUT/micromod.o"
    "$EXE" "$ROOT/data"
    ;;
  whole-*)
    # The whole firmware (rc.20): its own setup() and loop(), command line,
    # drive code, schedule, gate, senders and players, on a model of the board,
    # over any number of power cycles. All but the network link.
    $CXX -I"$ROOT/test/host/shim_main" -I"$ROOT/test/host/shim_audio" $FLAGS $V $G -I"$MICROMOD" \
      -no-pie -Wl,--defsym=_FS_start=0x1007F000 -Wl,--defsym=_FS_end=0x101FF000 -Wl,--defsym=__flash_binary_end=0x10050000 -o "$EXE" \
      "$ROOT/test/host/main_tests.cpp" "$ROOT/test/host/shim_main/storage_host.cpp" "$ROOT/test/host/shim_main/exitguard_host.cpp" \
      "$ROOT/src/main.cpp" "$ROOT/src/cli.cpp" "$ROOT/src/device.cpp" "$ROOT/src/ident.cpp" "$ROOT/src/band.cpp" "$ROOT/src/leds.cpp" "$ROOT/src/sensors.cpp" \
      "$ROOT/src/batwatch.cpp" "$ROOT/src/scheduler.cpp" "$ROOT/src/payload.cpp" "$ROOT/src/pots.cpp" "$ROOT/src/radiocw.cpp" "$ROOT/src/cw.cpp" "$ROOT/src/rfgate.cpp" \
      $PLAYERS $PURE "$OUT/micromod.o"
    "$EXE"
    ;;
  net)
    # An RF test from the page through the fox's own web server (src/web.cpp),
    # device glue (src/device.cpp), gate and senders, with a model of the fox's
    # TCP limits and of a browser (rc.17; regular firmware).
    $CXX -I"$ROOT/test/host/shim_net" -I"$ROOT/test/host/shim_audio" $FLAGS -DSMARTFOX_NET=1 -I"$MICROMOD" -o "$EXE" "$ROOT/test/host/net_tests.cpp" \
      "$ROOT/src/web.cpp" "$ROOT/src/device.cpp" "$ROOT/src/ident.cpp" $PLAYERS "$ROOT/src/radiocw.cpp" "$ROOT/src/cw.cpp" "$ROOT/src/rfgate.cpp" $PURE "$OUT/micromod.o"
    "$EXE" "$ROOT/lwipcfg/lwipopts.h" "$CORE/include/lwipopts.h" "$CORE/libraries/WiFi/src/WiFiServer.h" \
      "$CORE/libraries/WiFi/src/include/ClientContext.h" "$CORE/libraries/WiFi/src/WiFiClient.h"
    ;;
  dhcp)
    # The address server (src/dhcps.c, C as in the firmware) against what
    # computers send and what none should (rc.20).
    $CC -std=gnu11 -O1 -g -Wall -Wextra -Werror $SAN -fno-omit-frame-pointer -DSMARTFOX_NET=1 -I"$ROOT/test/host/shim_lwip" -I"$ROOT/src" -c -o "$EXE.o" "$ROOT/src/dhcps.c"
    $CXX -std=c++17 -O1 -g -Wall -Wextra -Werror $SAN -fno-omit-frame-pointer -I"$ROOT/test/host/shim_lwip" -I"$ROOT/src" -o "$EXE" "$ROOT/test/host/dhcps_tests.cpp" "$EXE.o"
    "$EXE"
    ;;
  modmem)
    # MOD files in the fox's memory (rc.18): the loader and the player library
    # on a model of the fox's heap, with the MODs of data/, against the library
    # as it was up to rc.17 (test/host/ref).
    $CXX -I"$ROOT/test/host/shim_audio" $FLAGS -I"$MICROMOD" -DMOD_ALLOC=arenaAlloc -DMOD_FREE=arenaFree -include "$ROOT/test/host/arena.h" \
      -o "$EXE" "$ROOT/test/host/mod_mem_tests.cpp" "$ROOT/src/mod.cpp" "$ROOT/test/host/shim_audio/modfile.cpp" "$OUT/micromod.o" "$OUT/micromod_rc17.o"
    "$EXE" "$ROOT/data"
    ;;
  modtrace)
    # Samples that are not in memory (rc.19), with the 32-bit "long" the player
    # library has on the fox: played in pieces against played from one block,
    # and the trace against the playing, for every MOD of data/.
    $CC -O1 -Dlong=int -I"$MICROMOD" -c -o "$EXE.o" "$MICROMOD/micromod.c"
    $CC -O1 -Wall -I"$MICROMOD" -o "$EXE" "$ROOT/test/host/mod_trace32_check.c" "$EXE.o"
    "$EXE" "$ROOT"/data/*.mod
    # The setting "modVolume" up to 256 (rc.20): the same files, with that
    # library and with the host's "long".
    $CC -O1 -Wall -Wextra -DLONG32 -I"$MICROMOD" -o "$EXE-level32" "$ROOT/test/host/mod_level_check.c" "$EXE.o"
    "$EXE-level32" "$ROOT"/data/*.mod
    $CC -O1 -Wall -Wextra $SAN -I"$MICROMOD" -o "$EXE-level64" "$ROOT/test/host/mod_level_check.c" "$MICROMOD/micromod.c"
    "$EXE-level64" "$ROOT"/data/*.mod
    ;;
  modstream-*)
    # MOD files larger than the fox's memory, played from the drive (rc.19):
    # the same loader, player library and heap model, with the sector cache,
    # against the unchanged library of rc.17. Twice: as the firmware that does
    # it with the transmitter on (pico_bench_rf), and as the others, which do
    # it only where nothing can be transmitted.
    $CXX -I"$ROOT/test/host/shim_audio" $FLAGS -I"$MICROMOD" -DMOD_ALLOC=arenaAlloc -DMOD_FREE=arenaFree -include "$ROOT/test/host/arena.h" -DMOD_TEST_HOOKS -DSMARTFOX_MOD_STREAM_RF="${1#modstream-}" \
      -o "$EXE" "$ROOT/test/host/mod_stream_tests.cpp" "$ROOT/src/mod.cpp" "$ROOT/test/host/shim_audio/modfile.cpp" "$OUT/micromod.o" "$OUT/micromod_rc17.o"
    "$EXE" "$ROOT/data"
    ;;
  fat | drive | flash | modfile)
    if [ ! -f "$SPIFTL/SPIFTL.h" ] || [ ! -f "$FATFS/ff.cpp" ]; then
      echo "$1: not run, the FatFs sources are not here (lib/FatFS)"
      return 0
    fi
    $CXX -std=c++17 -O1 -g -w $SAN -fno-omit-frame-pointer -I"$FATFS" -c -o "$EXE-ff.o" "$FATFS/ff.cpp"
    $CXX -std=c++17 -O1 -g -w -I"$FATFS" -c -o "$EXE-ffunicode.o" "$FATFS/ffunicode.cpp"
    if [ "$1" != modfile ]; then
      # Config restore and demo files on the fox's FatFs and flash layer; and
      # (drive) what a drive that has been written full does to the fox, and
      # (flash) which blocks the flash layer erases, how many in one write, and
      # what a power cut leaves on a drive with little room.
      # Both look at the flash layer's own counters: no access control.
      # Only link the parts of storage.cpp used by this drive model.
      $CXX -I"$ROOT/test/host/shim_fat" -I"$ROOT/test/host/shim_main" $FLAGS -isystem "$FATFS" \
        -fno-access-control -ffunction-sections -fdata-sections -Wl,--gc-sections -o "$EXE" "$ROOT/test/host/fat_tests.cpp" "$ROOT/src/filecheck.cpp" "$ROOT/src/storageboot.cpp" "$EXE-ff.o" "$EXE-ffunicode.o"
      "$EXE" "$1"
    else
      # A MOD played from the drive (rc.19): the firmware's own reader
      # (src/modfile.cpp), cache, loader and player on that FatFs and that
      # flash translation layer, with the repository's musiklinjen.mod.
      $CXX -std=c++17 -O1 -g -Wall -Wextra -Werror $SAN -fno-omit-frame-pointer -I"$ROOT/test/host/shim_audio" -I"$ROOT/test/host/shim" -I"$ROOT/test/host" -I"$ROOT/src" \
        -include "$ROOT/test/host/shim/nanoprintf.h" -Wno-format-nonliteral -Wno-format-security -I"$MICROMOD" -isystem "$SPIFTL" -isystem "$FATFS" -DMOD_TEST_HOOKS \
        -o "$EXE" "$ROOT/test/host/modfile_fat_tests.cpp" "$ROOT/src/mod.cpp" "$ROOT/src/modfile.cpp" "$EXE-ff.o" "$EXE-ffunicode.o" "$OUT/micromod.o" "$OUT/micromod_rc17.o"
      "$EXE" "$ROOT/data"
    fi
    ;;
  preview | page)
    if ! command -v node >/dev/null 2>&1; then
      echo "$1: not run, there is no node here"
      return 0
    fi
    if [ "$1" = page ]; then
      # The page's own script (web/app.js): STOP and the reports of an RF test
      # when requests are lost, saving from two windows (rc.20).
      node "$ROOT/test/host/page_check.js"
      return
    fi
    # "Play" on the Audio files page decodes in the browser (web/preview.js):
    # its decoders against the fox's own players, sample for sample and note
    # for note. The MOD reference is built with the host's "long" and with the
    # 32-bit one the library has on the fox.
    $CC -O1 -Wall -I"$ROOT/src" -I"$MICROMOD" -o "$OUT/mod_ref64" "$ROOT/test/host/mod_ref.c" "$MICROMOD/micromod.c"
    $CC -O1 -Dlong=int -I"$MICROMOD" -c -o "$OUT/micromod32.o" "$MICROMOD/micromod.c"
    $CC -O1 -Wall -DREF32 -I"$ROOT/src" -o "$OUT/mod_ref32" "$ROOT/test/host/mod_ref.c" "$OUT/micromod32.o"
    $CXX -std=c++17 -O1 -Wall -I"$ROOT/test/host/shim" -I"$ROOT/src" -include "$ROOT/test/host/shim/nanoprintf.h" -o "$OUT/rtttl_ref" "$ROOT/test/host/rtttl_ref.cpp"
    node "$ROOT/test/host/preview_check.js" "$OUT" "$ROOT"
    ;;
  tests)
    # Everything that needs no gate: settings, payload texts, the web page's
    # protocol and API, storage decisions, RF policy, files, schedule.
    $CXX $FLAGS -DSIM_MICROMOD -I"$MICROMOD" -o "$EXE" "$ROOT/test/host/tests.cpp" $PURE "$ROOT/src/scheduler.cpp" "$ROOT/src/batwatch.cpp" "$OUT/micromod.o"
    "$EXE" "$ROOT/data" "$ROOT/src"
    ;;
  sim)
    $CXX $FLAGS -DSIM_MICROMOD -I"$MICROMOD" -o "$OUT/foxsim" "$ROOT/test/host/foxsim.cpp" $PURE "$OUT/micromod.o"
    echo "simulator: $OUT/foxsim [2m|80m] [port] [nosensors|fresh|rfbench|inhibit]"
    ;;
  *)
    echo "no such part: $1 (one of: $PARTS sim)" >&2
    return 1
    ;;
  esac
}

# What several parts link: the player library, and the one of rc.17.
libraries() {
  $CC -O1 -g $SAN -I"$MICROMOD" -c -o "$OUT/micromod.o" "$MICROMOD/micromod.c"
  $CC -O1 -g $SAN -Dmicromod_get_version=old_micromod_get_version -Dmicromod_calculate_mod_file_len=old_micromod_calculate_mod_file_len -Dmicromod_initialise=old_micromod_initialise -Dmicromod_get_string=old_micromod_get_string -Dmicromod_calculate_song_duration=old_micromod_calculate_song_duration -Dmicromod_set_position=old_micromod_set_position -Dmicromod_mute_channel=old_micromod_mute_channel -Dmicromod_set_gain=old_micromod_set_gain -Dmicromod_get_audio=old_micromod_get_audio \
    -I"$ROOT/test/host/ref" -c -o "$OUT/micromod_rc17.o" "$ROOT/test/host/ref/micromod_rc17.c"
}

if [ "$1" = part ]; then
  [ -z "$LIBS_READY" ] && libraries
  part "$2"
  exit
fi

# ---- first what is quick, or is needed by the parts
# The firmware's printf has no floating point (src/numfmt.h): no float
# conversion may appear in a printf-style format anywhere in the firmware.
if grep -nE '(printf|sprintf)\(.*%[-+ #0-9.*]*(l|L)?[fFeEgGaA]' "$ROOT"/src/*.cpp "$ROOT"/src/*.c "$ROOT"/src/*.h; then
  echo "FAIL: floating-point printf format in firmware source (use fmtFixed, src/numfmt.h)" >&2
  exit 1
fi
# fat_tests spells storagePutIfAbsent() for FatFs; the firmware's own must
# write the same way (a const table is never handed to the drive).
if ! grep -q 'ok = writeThroughRam(f, data, n);' "$ROOT/src/storage.cpp" || grep -q 'f.write(data, n)' "$ROOT/src/storage.cpp"; then
  echo "FAIL src/storage.cpp: storagePutIfAbsent() does not write through RAM" >&2
  exit 1
fi
# The USB link has no gateway (rc.20): with one, a computer that forwards packets
# leads other machines to the fox. No host test compiles src/net.cpp.
if grep -nE 'netif_set_gw|netif_set_addr' "$ROOT"/src/*.cpp "$ROOT"/src/*.c || ! grep -q 'eth.config(ip, IPAddress(0, 0, 0, 0), mask);' "$ROOT/src/net.cpp"; then
  echo "FAIL src/net.cpp: the USB link must have no gateway" >&2
  exit 1
fi
if [ -n "$REQUIRE_SPIFTL" ]; then
  for F in "$SPIFTL/SPIFTL.h" "$FATFS/ff.cpp"; do
    [ -f "$F" ] || { echo "the drive's sources are not here: $F" >&2; exit 1; }
  done
  command -v node >/dev/null 2>&1 || { echo "node not found: the web page's script cannot be checked" >&2; exit 1; }
fi
# The demo audio files are generated; the header in src/ must be what the
# generator makes, and the firmware's own player must accept them.
python3 "$ROOT/tools/make_demo_audio.py" --check
$CC -O1 -Wall $SAN -I"$ROOT/src" -I"$MICROMOD" -o "$OUT/demo_mod_check" "$ROOT/test/host/demo_mod_check.c" "$MICROMOD/micromod.c"
"$OUT/demo_mod_check"
# A full pass needs each MOD's length before it plays: the player library's
# own count must end and be plausible for the MODs the project ships.
$CC -O1 -Wall $SAN -I"$MICROMOD" -o "$OUT/mod_duration_check" "$ROOT/test/host/mod_duration_check.c" "$MICROMOD/micromod.c"
"$OUT/mod_duration_check" "$ROOT"/data/*.mod
libraries
if [ "$1" = sim ]; then
  python3 "$ROOT/tools/build_web.py"
  PARTS="$PARTS sim"
fi

# ---- then the parts, side by side
LOG="$OUT/log"
mkdir -p "$LOG"
rm -f "$LOG"/*.log "$LOG"/*.ok
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 2)}
echo "$(echo $PARTS | wc -w) parts, $JOBS at a time:"
export LIBS_READY=1
printf '%s\n' $PARTS | xargs -P "$JOBS" -I @ sh -c 'if sh "$1" part @ >"$2/@.log" 2>&1; then : >"$2/@.ok"; echo "  ok    @"; else echo "  FAIL  @"; fi' - "$ROOT/test/host/run.sh" "$LOG"
BAD=
for P in $PARTS; do
  if [ -f "$LOG/$P.ok" ]; then cat "$LOG/$P.log"; else BAD="$BAD $P"; fi
done
for P in $BAD; do
  echo "---- $P"
  cat "$LOG/$P.log" || true
done
if [ -n "$BAD" ]; then
  echo "FAIL:$BAD" >&2
  exit 1
fi
echo "All $(echo $PARTS | wc -w) parts passed."

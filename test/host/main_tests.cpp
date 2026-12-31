// The whole firmware from power-on (2.0.0-rc.20): the fox's own setup() and
// loop() (src/main.cpp) over its own drive code, serial port commands, battery
// watch, schedule, payload interpreter, keyer, audio players, device glue and
// RF gate. Left out is the network link (net_tests.cpp has the web server);
// under the firmware stand models: the radio chip, the state of the USB cable,
// the files of the drive, the flash sector with the serial number, the ADC,
// and a simulated clock.
//
// On the fox a start begins with clean memory, so here every start runs in a
// process of its own; the flash is carried over from one to the next. What a
// receiver would hear is put together from what the radio chip and the tone
// pin were told, millisecond by millisecond, and read back as Morse.
//
// Built once per firmware variant (test/host/run.sh). It shows what the
// firmware commands and when, on simulated time. It is not a measurement of a
// fox and not one of RF.
#include "band.h"
#include "config.h"
#include "cw.h"
#include "device.h"
#include "httpconn.h"
#include "loopmod.h"
#include "mod.h"
#include "modfile_shim.h"
#if __has_include("ident.h")
#include "ident.h"
#endif
#include "leds.h"
#include "morse.h"
#include "net.h"
#include "payload.h"
#include "pwm.h"
#include "rfgate.h"
#include "scheduler.h"
#include "si5351.h"
#include "soundfiles.h"
#include "storage.h"
#include "version.h"
#include <EEPROM.h>
#include <FatFS.h>
#include <FatFSUSB.h>
#include <USB.h>
#include <algorithm>
#include <atomic>
#include <functional>
#include <iostream>
#include <sys/mman.h>
#include <sys/wait.h>
#include <tusb.h>
#include <unistd.h>

extern "C" void __wrap_tud_cdc_line_coding_cb(uint8_t itf, cdc_line_coding_t const *coding);
extern "C" void __wrap_tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts);
extern "C" void __real_tud_cdc_line_coding_cb(uint8_t itf, cdc_line_coding_t const *coding);
extern "C" void __real_tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts);

unsigned long shimMillis = 0;
ShimSerial Serial;
bool shimUsbConnected = false, shimUsbMounted = false, shimUsbSuspended = false;
extern Config config;
extern Si5351 si5351;
void setup();
void loop();
void initVariant() __attribute__((weak)); // src/ident.cpp; the core calls it before USB starts

// The network link, as far as the main loop asks for it.
static bool netUp = false;
static std::function<void()> webTurn; // the web server's turn (from the main loop, and from inside an RF test)
void netBegin() {}
void netTick() {
  if (webTurn)
    webTurn();
}
bool netActive() { return SMARTFOX_NET; }
bool netHostUp() { return netUp; }
void netPrintStatus(Print &) {}

#if SMARTFOX_RF_INHIBIT
static const char *const VARIANT = "hard-inhibit bench firmware";
#elif SMARTFOX_RF_MANUAL
static const char *const VARIANT = "manual-RF bench firmware";
#elif !SMARTFOX_NET
static const char *const VARIANT = "classic firmware";
#else
static const char *const VARIANT = "regular firmware";
#endif
// Transmits by itself, and for "arm" on the serial port. The two bench
// firmwares go through every scenario too, and must stay silent in it.
static const bool FIELD = !SMARTFOX_RF_INHIBIT && !SMARTFOX_RF_MANUAL;

// ------------------------------------------------------------------ checks
struct Score {
  std::atomic<int> checks, failures;
};
static Score *score; // shared by all processes
static std::string scene;
#define CHECK(c)                                                                                                     \
  do {                                                                                                               \
    score->checks++;                                                                                                 \
    if (!(c)) {                                                                                                      \
      score->failures++;                                                                                             \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << "  [" << scene << "] " << #c << "\n";                   \
    }                                                                                                                \
  } while (0)

// ----------------------------------------------------------- what is heard
struct Span {
  unsigned long from, to;
  bool carrier, tone, file; // file: the sound of an audio file, on the carrier
};
static std::vector<Span> air;
static std::vector<unsigned long> ons; // every time the chip was told "output on"
static unsigned long seen = 0;
static bool toneNow() { return shimPwmFreq >= 100 && shimPwmFreq <= 5000 && shimPwmDuty > 0; }
// The audio sink had a sound on the pin since this was asked last (pwm.out: every
// sample that left it).
static bool fileSounded() {
  static size_t looked = 0;
  if (audioBusy)
    pwm.drained(); // (brings pwm.out up to now)
  bool sound = false;
  for (; looked < pwm.out.size(); looked++)
    sound = sound || pwm.out[looked] > 32 || pwm.out[looked] < -32;
  return sound;
}
// From the clock, right after it has moved: how it was until now.
static void note() {
  if (shimMillis == seen)
    return;
  bool c = si5351.radiating(), f = fileSounded() && c, t = c && !audioBusy && toneNow();
  if (!air.empty() && air.back().carrier == c && air.back().tone == t && air.back().file == f)
    air.back().to = shimMillis;
  else
    air.push_back({seen, shimMillis, c, t, f});
  seen = shimMillis;
}
static unsigned long overlap(const Span &s, unsigned long from, unsigned long to) {
  unsigned long a = std::max(s.from, from), b = std::min(s.to, to);
  return b > a ? b - a : 0;
}
static unsigned long carrierMs(unsigned long from, unsigned long to) {
  unsigned long n = 0;
  for (auto &s : air)
    n += s.carrier ? overlap(s, from, to) : 0;
  return n;
}
static unsigned long toneMs(unsigned long from, unsigned long to) {
  unsigned long n = 0;
  for (auto &s : air)
    n += s.tone ? overlap(s, from, to) : 0;
  return n;
}
// The last moment before 'by' at which the carrier was on; 0: never.
static unsigned long lastCarrier(unsigned long by) {
  unsigned long t = 0;
  for (auto &s : air)
    if (s.carrier && s.from < by)
      t = std::min(s.to, by);
  return t;
}
static int onsIn(unsigned long from, unsigned long to) {
  int n = 0;
  for (auto t : ons)
    n += t >= from && t < to;
  return n;
}
// The Morse of that time: the tone on the carrier (2 m), or the carrier
// itself (80 m). A sign that is no letter reads as '~'. The sound of an audio file
// reads as '#', with whatever runs on from it: an element that begins in the
// milliseconds between the last sample and the end of the player is lost in it.
static std::string heard(unsigned long from, unsigned long to) {
  bool is80 = bandDetected() == BAND_80M;
  const double dit = 1200.0 / config.cwWPM;
  struct Key {
    bool down, file;
    unsigned long ms;
  };
  std::vector<Key> keys;
  for (auto &s : air) {
    unsigned long n = overlap(s, from, to);
    bool k = is80 ? s.carrier : s.tone || s.file;
    if (!n)
      continue;
    if (!k && !keys.empty() && keys.back().file && (double)n < dit / 3)
      k = true; // too short to hear
    if (!keys.empty() && keys.back().down == k) {
      keys.back().ms += n;
      keys.back().file |= s.file;
    } else
      keys.push_back({k, s.file, n});
  }
  std::string text, sign;
  auto letter = [&] {
    if (sign.empty())
      return;
    char is = '~';
    for (char c = 33; c < 96; c++)
      if (morseFor(c) && sign == morseFor(c))
        is = c;
    text += is;
    sign.clear();
  };
  for (auto &k : keys) {
    if (k.file) {
      letter();
      text += '#';
    } else if (k.down) {
      sign += (double)k.ms < 2 * dit ? '.' : '-';
    } else {
      if ((double)k.ms > 2 * dit)
        letter();
      if ((double)k.ms > 6 * dit && !text.empty() && text.back() != ' ')
        text += ' ';
    }
  }
  letter();
  while (!text.empty() && text.back() == ' ')
    text.pop_back();
  return text;
}
static int countOf(const std::string &in, const std::string &what) {
  int n = 0;
  for (size_t at = in.find(what); at != std::string::npos; at = in.find(what, at + what.size()))
    n++;
  return n;
}
static bool has(const std::string &s, const std::string &what) { return s.find(what) != std::string::npos; }
// How long the carrier was silent after a file, before the first tone: for every file
// that was heard in that time and had a tone after it.
static std::vector<unsigned long> quietAfterFiles(unsigned long from, unsigned long to) {
  std::vector<unsigned long> quiet;
  unsigned long since = 0; // the end of the sound of a file; 0: something else came last
  for (auto &s : air) {
    if (s.to <= from || s.from >= to)
      continue;
    if (s.tone && since)
      quiet.push_back(s.from - since);
    if (s.tone || !s.carrier)
      since = 0;
    if (s.file)
      since = s.to;
  }
  return quiet;
}

// ------------------------------------------------- one start, in a process
struct Flash {
  ShimFiles files;
  std::set<std::string, ShimNoCase> dirs, readOnly, noArchive; // (noArchive: shim_main/FatFS.h)
  long clusters = -1; // the size of the drive (shim_main/FatFS.h)
  std::string sector = std::string(4096, '\xff');
  bool fat = true, blank = false;
};
enum How { RAN, RESTART, UPDATE_MODE, DIED };
struct End {
  How how = DIED;
  unsigned long at = 0;
  bool outputOff = false; // what the radio chip was told last
  std::string said;       // on the serial port
  Flash flash;
};
struct TimeUp {};
struct Left {
  bool updateMode;
};
static End last;
static std::multimap<unsigned long, std::function<void()>> plan;
static unsigned long endAt = 0;
static bool inPlan = false;
static std::function<void(unsigned long)> always; // every time the clock moves; since when it stood still
static bool rfTestAsked = false; // the scenario starts an RF test, as an operator would
static void at(unsigned long ms, std::function<void()> what) { plan.insert({ms, what}); }
static void clockMoved() {
  if (inPlan)
    return;
  inPlan = true;
  const unsigned long now = shimMillis;
  if (always)
    always(seen);
  while (!plan.empty() && plan.begin()->first <= now) {
    auto next = *plan.begin();
    plan.erase(plan.begin());
    if (next.first > seen) { // in the middle of a wait: on time
      shimMillis = next.first;
      note();
    }
    next.second();
  }
  shimMillis = now;
  note();
  inPlan = false;
  if (now >= endAt)
    throw TimeUp();
}
// The length of a MOD's song is counted without a wait, and on the fox that
// takes time. From the last byte of the file until the firmware waits again
// every look at the gate takes this long (0: no time, as anything else here
// that does not wait).
static unsigned long lookMs = 0;
static bool counting = false;
static void lookTaken() {
  if (!counting || inPlan || lookMs == 0)
    return;
  shimMillis += lookMs;
  clockMoved();
}
// Power on, and on until 'until' (ms after it) or until the firmware leaves.
static void run(unsigned long until) {
  endAt = until;
  shimDelayHook = [] {
    counting = false;
    clockMoved();
  };
  shimLookHook = lookTaken;
  shimModFileOnRead = [](uint32_t from, uint32_t n) { counting = from + n == LOOPMOD_BYTES; };
  shimExitHook = [](bool updateMode) { throw Left{updateMode}; };
  shimOnHook = [] { ons.push_back(shimMillis); };
  shimSerialKeep = true;
  si5351.out = false; // as the chip powers up
  try {
    if (initVariant)
      initVariant();
    USB.begin();
    setup();
    for (int still = 0; still < 1000;) {
      unsigned long t = shimMillis;
      loop();
      still = shimMillis == t ? still + 1 : 0;
    }
    CHECK(!"the main loop stands still");
  } catch (const TimeUp &) {
    last.how = RAN;
  } catch (const Left &l) {
    last.how = l.updateMode ? UPDATE_MODE : RESTART;
    // Whatever makes the fox leave: the last thing the chip heard about its
    // output is "off".
    CHECK(!si5351.out);
    int lastTold = 0;
    for (int e : si5351.log)
      if (e == 0 || e == 1)
        lastTold = e;
    CHECK(lastTold == 0);
  }
  last.at = shimMillis;
  last.outputOff = !si5351.out;
  // The two bench firmwares never transmit but for an operator's RF test.
  if (!FIELD && !rfTestAsked)
    CHECK(ons.empty() && carrierMs(0, last.at) == 0);
}

static void put(std::string &o, const std::string &s) {
  uint32_t n = (uint32_t)s.size();
  o.append((const char *)&n, 4);
  o += s;
}
static std::string take(const std::string &i, size_t &p) {
  uint32_t n = 0;
  memcpy(&n, i.data() + p, 4);
  p += 4 + n;
  return i.substr(p - n, n);
}
// Starts a fox with this flash and lets 'what' have it. The flash as it is
// afterwards comes back, with how the start ended.
static End power(const Flash &flash, const std::function<void()> &what) {
  int fd[2];
  if (pipe(fd) != 0)
    abort();
  std::cout.flush();
  pid_t pid = fork();
  if (pid == 0) {
    close(fd[0]);
    shimFiles = flash.files;
    shimDirs = flash.dirs;
    shimReadOnly = flash.readOnly;
    shimNoArchive = flash.noArchive;
    shimClusters = flash.clusters;
    shimHasFat = flash.fat;
    shimFlashBlank = flash.blank;
    memcpy(shimSector.b, flash.sector.data(), 4096);
    what();
    std::string o;
    put(o, std::to_string((int)last.how) + " " + std::to_string(last.at) + " " + (last.outputOff ? "1" : "0") + " " + (shimHasFat ? "1" : "0"));
    put(o, shimSerialOut);
    put(o, std::string((const char *)shimSector.b, 4096));
    for (auto &d : shimDirs) {
      put(o, "D" + d);
      put(o, "");
    }
    for (auto &r : shimReadOnly) {
      put(o, "R" + r);
      put(o, "");
    }
    for (auto &a : shimNoArchive) {
      put(o, "A" + a);
      put(o, "");
    }
    for (auto &f : shimFiles) {
      put(o, "F" + f.first);
      put(o, f.second);
    }
    for (size_t done = 0; done < o.size();) {
      ssize_t n = write(fd[1], o.data() + done, o.size() - done);
      if (n <= 0)
        break;
      done += (size_t)n;
    }
    close(fd[1]);
    std::cout.flush();
    _exit(0);
  }
  close(fd[1]);
  std::string i;
  char b[4096];
  for (ssize_t n; (n = read(fd[0], b, sizeof(b))) > 0;)
    i.append(b, (size_t)n);
  close(fd[0]);
  int st = 0;
  waitpid(pid, &st, 0);
  End e;
  CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0 && i.size() > 4096);
  if (i.size() <= 4096)
    return e;
  size_t p = 0;
  int how = 0, off = 0, fat = 0;
  sscanf(take(i, p).c_str(), "%d %lu %d %d", &how, &e.at, &off, &fat);
  e.how = (How)how;
  e.outputOff = off;
  e.flash.fat = fat;
  e.flash.clusters = flash.clusters;
  e.said = take(i, p);
  e.flash.sector = take(i, p);
  while (p < i.size()) {
    std::string name = take(i, p), data = take(i, p);
    if (name[0] == 'D')
      e.flash.dirs.insert(name.substr(1));
    else if (name[0] == 'R')
      e.flash.readOnly.insert(name.substr(1));
    else if (name[0] == 'A')
      e.flash.noArchive.insert(name.substr(1));
    else
      e.flash.files[name.substr(1)] = data;
  }
  return e;
}

// ------------------------------------------------------- around the fox
static void board(BandMode band) { shimPinLow = band == BAND_80M ? 17 : -1; } // GP17
static void volts(double v) { shimAdc = (int)(v / 2 / 3.3 * 4095 + 0.5); }
static void plug() { shimUsbConnected = shimUsbMounted = true, shimUsbSuspended = false; }
static void pull() { shimUsbConnected = shimUsbMounted = false; }
static void computerSleeps() { shimUsbSuspended = true; }
static void eject() { FatFSUSB.unplug(0); }
static void type(const std::string &line) { shimSerialIn += line + "\r"; }
// Since here, on the serial port.
static size_t saidFrom = 0;
static void mark() { saidFrom = shimSerialOut.size(); }
static std::string said() { return shimSerialOut.substr(saidFrom); }

// A config.txt of a fox that transmits by itself, in its one slot of five
// minutes (slot 2: the second minute), with nothing in it that the scenario
// does not ask for.
static std::string conf(BandMode band, const std::function<void(Config &)> &edit) {
  Config c;
  configDefaults(c, band, true);
  c.txEnable = true;
  c.idCallsign = "ON0FOX";
  c.idIntervalMin = 0;
  c.cwWPM = 24;
  c.ardfSlot = 2;
  c.ardfCycleMin = 5;
  c.payload = "cwmsg1\nwait 3\n";
  c.usbDisk = "off";
  edit(c);
  return configSerialize(c, band).c_str();
}
static Flash drive(const std::string &configText) {
  Flash f;
  f.files["/config.txt"] = configText;
  return f;
}
static const unsigned long MIN = 60000;
// Between slots the fox looks at its schedule once a second (config.txt,
// sleepBetweenSlots), so a slot may begin that much late. Never early.
static const unsigned long LOOK = 1010;
static const unsigned long WHOLE = MIN - LOOK; // a carrier for the whole slot
static const char *bandName(BandMode b) { return b == BAND_80M ? "80 m" : "2 m"; }

// ============================================================ the scenarios

// A fox that transmits by itself goes on the air in its slot, counted from
// power-on, and not a moment before: not when the hold after the start ends
// (15 s), nor when a computer has been gone for ten seconds.
static void firstSlot() {
  for (BandMode band : {BAND_2M, BAND_80M})
    for (bool host : {false, true}) {
      scene = std::string("first slot, ") + bandName(band) + (host ? ", a computer until 40 s" : "");
      power(drive(conf(band, [](Config &) {})), [&] {
        board(band);
        if (host) {
          plug();
          at(40000, pull);
        }
        run(7 * MIN + 10000);
        if (!FIELD)
          return;
        CHECK(!ons.empty() && ons[0] >= 1 * MIN && ons[0] <= 1 * MIN + LOOK);
        CHECK(carrierMs(0, 1 * MIN) == 0 && carrierMs(2 * MIN + 5, 6 * MIN) == 0 && carrierMs(7 * MIN + 5, 8 * MIN) == 0);
        CHECK(onsIn(1 * MIN, 2 * MIN) + onsIn(6 * MIN, 7 * MIN) == (int)ons.size());
        CHECK(countOf(heard(1 * MIN, 2 * MIN), "MOE") >= 8 && countOf(heard(6 * MIN, 7 * MIN), "MOE") >= 8);
        if (band == BAND_2M) // the carrier stays on for the whole slot
          CHECK(carrierMs(1 * MIN, 2 * MIN) >= WHOLE && carrierMs(6 * MIN, 7 * MIN) >= WHOLE);
      });
    }
}

// The computer had the drive and is gone without ejecting it. It may have
// switched transmitting off there. The fox restarts to read that; before it
// has, it transmits nothing, whatever the schedule says.
static void driveWithTheComputer() {
  const char *const how[] = {"the cable is pulled", "the computer goes to sleep", "the drive is ejected"};
  for (int h = 0; h < 3; h++) {
    scene = std::string("the computer has the drive, ") + how[h];
    auto enabled = [](Config &c) {
      c.ardfSlot = 0; // no slots: the schedule is open all the time
      c.usbDisk = "on";
    };
    End e = power(drive(conf(BAND_2M, enabled)), [&] {
      plug();
      at(30000, [&] {
        CHECK(storageOwner() == STORAGE_COMPUTER);
        shimFiles["/config.txt"] = conf(BAND_2M, [&](Config &c) {
          enabled(c);
          c.txEnable = false;
        });
      });
      at(40000, h == 0 ? pull : h == 1 ? computerSleeps : eject);
      run(2 * MIN);
      CHECK(ons.empty());
    });
    CHECK(e.how == RESTART && e.outputOff);
    CHECK(h == 2 ? e.at >= 40000 && e.at <= 40010 : e.at >= 49900 && e.at <= 50300);
    power(e.flash, [&] {
      run(3 * MIN);
      CHECK(!config.txEnable && ons.empty());
    });
  }
}

// A computer is plugged in while the fox sends: off at once, in the middle of
// whatever it is, and on again ten seconds after the cable is out.
static void computerInTheSlot() {
  for (BandMode band : {BAND_2M, BAND_80M}) {
    scene = std::string("a computer is plugged in during the slot, ") + bandName(band);
    power(drive(conf(band, [](Config &c) { c.payload = "cwmsg1\n"; })), [&] {
      board(band);
      at(80000, plug);
      at(90000, pull);
      run(3 * MIN);
      if (!FIELD)
        return;
      CHECK(lastCarrier(95000) <= 80005 && carrierMs(70000, 80000) > 3000);
      CHECK(onsIn(80005, 99900) == 0 && carrierMs(80005, 99900) == 0 && carrierMs(101000, 2 * MIN) > 5000);
    });
  }
}

// The carrier is there in every slot, not in the first one after the start
// only: a payload of nothing but tones is heard.
static void tonesOnly() {
  scene = "a payload of tones, two slots";
  power(drive(conf(BAND_2M, [](Config &c) { c.payload = "tone 800 500\n"; })), [] {
    run(8 * MIN);
    if (!FIELD)
      return;
    for (unsigned long slot : {1 * MIN, 6 * MIN})
      CHECK(carrierMs(slot, slot + MIN) >= WHOLE && toneMs(slot, slot + MIN) >= WHOLE - 1000);
    CHECK(carrierMs(2 * MIN + 5, 6 * MIN) == 0);
  });
  // what the payload itself does with the carrier stays as it is: off when it
  // says so, and on again when it says that
  scene = "a payload that switches the carrier itself";
  auto itself = [](Config &c) {
    c.ardfSlot = 0;
    c.payload = "signal\nwait 4\nnosignal\nwait 6\n";
  };
  power(drive(conf(BAND_2M, itself)), [] {
    run(3 * MIN);
    if (!FIELD)
      return;
    unsigned long on = carrierMs(MIN, 3 * MIN);
    CHECK(on >= 44000 && on <= 52000 && onsIn(MIN, 3 * MIN) >= 11 && onsIn(MIN, 3 * MIN) <= 13);
  });
}

// The battery gets low. The fox says so on the air, in its slot; the
// frequency belongs to other foxes in between.
static void lowBattery() {
  for (BandMode band : {BAND_2M, BAND_80M}) {
    scene = std::string("low battery between two slots, ") + bandName(band);
    power(drive(conf(band, [](Config &c) { c.payload = "wait 5\n"; })), [&] {
      board(band);
      at(2 * MIN + 10000, [] { volts(3.4); });
      at(3 * MIN, [] { CHECK(ledGetState() == LED_LOBAT); }); // the light at once
      run(12 * MIN);
      if (!FIELD)
        return;
      CHECK(!has(heard(0, 2 * MIN), "LOBAT"));
      CHECK(carrierMs(2 * MIN + 5, 6 * MIN) == 0 && onsIn(2 * MIN, 6 * MIN) == 0);
      // once, at the beginning of the next slot, and then the payload goes on
      CHECK(countOf(heard(6 * MIN, 7 * MIN), "LOBAT") == 1 && has(heard(6 * MIN, 6 * MIN + 15000), "LOBAT"));
      if (band == BAND_2M)
        CHECK(carrierMs(6 * MIN + 20000, 7 * MIN) >= 39700);
      CHECK(carrierMs(7 * MIN + 5, 11 * MIN) == 0 && onsIn(7 * MIN, 11 * MIN) == 0);
      CHECK(!has(heard(11 * MIN, 12 * MIN), "LOBAT")); // said once per low battery
    });
  }
  // in the slot itself: said between two passes, the payload goes on
  scene = "low battery during the slot";
  power(drive(conf(BAND_2M, [](Config &) {})), [] {
    at(1 * MIN + 1000, [] { volts(3.4); }); // seen at the reading of 1:07
    run(7 * MIN);
    if (!FIELD)
      return;
    std::string slot = heard(1 * MIN, 2 * MIN);
    CHECK(countOf(slot, "LOBAT") == 1 && countOf(slot.substr(slot.find("LOBAT")), "MOE") >= 8);
    CHECK(carrierMs(2 * MIN + 5, 6 * MIN) == 0 && !has(heard(6 * MIN, 7 * MIN), "LOBAT"));
  });
  // at the very end of a slot: cut there, and said again in the next one
  scene = "low battery as the slot ends";
  auto slow = [](Config &c) {
    c.cwWPM = 5; // LOBAT takes 12.5 s
    c.payload = "wait 17\n";
  };
  power(drive(conf(BAND_2M, slow)), [] {
    at(1 * MIN + 32000, [] { volts(3.4); }); // seen at the reading of 1:37
    run(7 * MIN);
    if (!FIELD)
      return;
    CHECK(toneMs(1 * MIN + 45000, 2 * MIN) > 2000 && !has(heard(1 * MIN, 2 * MIN), "LOBAT"));
    CHECK(lastCarrier(6 * MIN) <= 2 * MIN + 5 && onsIn(2 * MIN, 6 * MIN) == 0);
    CHECK(countOf(heard(6 * MIN, 7 * MIN), "LOBAT") == 1);
  });
}

// "cw1" holds the key down, and what the fox sends next is Morse (2.0.0-rc.20): the
// callsign of the next pass, its own callsign every minute, its "LOBAT". The first
// element was lost in the key-down: MN0FOX for ON0FOX. heard() reads a key-down
// of seconds as the dash of a "T".
static void keyDownBeforeMorse() {
  for (BandMode band : {BAND_2M, BAND_80M}) {
    const bool is80 = band == BAND_80M;
    scene = std::string("a beacon whose pass ends with the key down, ") + bandName(band);
    power(drive(conf(band, [](Config &c) { c.payload = "id\nwait 1\ncw1\nwait 3\n"; })), [&] {
      board(band);
      run(2 * MIN);
      if (!FIELD)
        return;
      const std::string slot = heard(1 * MIN, 2 * MIN);
      CHECK(countOf(slot, "ON0FOX T") >= 6 && countOf(slot, "0FOX") == countOf(slot, "ON0FOX"));
      CHECK(slot.find("ON0FOX T ON0FOX T ON0FOX T ") == 0);
    });
    for (const char *key : {"cw1\nwait 3\n", "tone 900 3000\n", "homing 3\n"}) {
      if (is80 && key[0] != 'c')
        continue; // (80 m skips the sounds)
      scene = std::string("low battery while the key is down (") + std::string(key, 3) + "), " + bandName(band);
      power(drive(conf(band, [&](Config &c) { c.payload = (std::string("wait 2\n") + key).c_str(); })), [&] {
        board(band);
        at(1 * MIN + 1000, [] { volts(3.4); }); // seen at the reading of 1:07
        run(2 * MIN);
        if (!FIELD)
          return;
        const std::string slot = heard(1 * MIN, 2 * MIN);
        CHECK(countOf(slot, "T LOBAT T") == 1 && countOf(slot, "OBAT") == 1);
      });
    }
    // Its own callsign, some 52 s into the first pass, with the tone pin as the
    // firmware sets it: what was on is on again after it, to the end of the step.
    for (const char *step : {"cw1\nwait 59\ncw0\n", "tone 900 59000\n"}) {
      const bool tone = step[0] == 't';
      if (tone && is80)
        continue;
      scene = std::string("the callsign falls due in \"") + (tone ? "tone" : "cw1") + "\", " + bandName(band);
      power(drive(conf(band, [&](Config &c) {
              c.ardfSlot = 0;
              c.idIntervalMin = 1;
              c.cwVolume = 50;
              c.payload = (std::string(step) + "wait 10\n").c_str();
            })),
            [&] {
              board(band);
              unsigned long due = 0, over = 0;
              long hz[2] = {0, 0}; // when it falls due, and once it has been sent
              int duty[2] = {0, 0}, led[2] = {-1, -1}; // (GP11, the status LED)
              always = [&](unsigned long) {
                if (!due && schedulerIDDue()) {
                  due = shimMillis;
                  hz[0] = shimPwmFreq, duty[0] = shimPwmDuty, led[0] = shimPinOut[11];
                } else if (due && !over && !schedulerIDDue()) {
                  over = shimMillis;
                } else if (over && led[1] < 0 && shimMillis >= over + 1000) {
                  hz[1] = shimPwmFreq, duty[1] = shimPwmDuty, led[1] = shimPinOut[11];
                }
              };
              run(2 * MIN);
              if (!FIELD)
                return;
              const unsigned long first = ons.empty() ? 0 : ons[0], end = first + 59000;
              CHECK(due > first + 50000 && over > due + 4000 && over < due + 5000 && over + 2000 < end);
              // on until then, and again from then to the end of the step
              auto on = [&](unsigned long a, unsigned long b) { return is80 ? carrierMs(a, b) : toneMs(a, b); };
              CHECK(on(first, due) == due - first);
              CHECK(heard(due + 100, over - 20) == "ON0FOX");
              CHECK(on(over + 20, end) == end - over - 20 && on(end + 20, end + 10000) == 0);
              CHECK(led[0] == HIGH && led[1] == HIGH);
              if (!is80) {
                for (int i = 0; i < 2; i++)
                  CHECK(hz[i] == (tone ? 900 : 750) && duty[i] == (tone ? 512 : 171));
                CHECK(carrierMs(first, 2 * MIN) >= 2 * MIN - first - 5);
              }
            });
    }
  }
  // The sound of "tone" and "homing" is a key-down as well (2 m), and the callsign is
  // the step after it, or falls due while "homing" sounds.
  for (const char *sound : {"tone 900 3000\n", "homing 3\n"}) {
    scene = std::string("the callsign right after \"") + std::string(sound, 4) + "\"";
    power(drive(conf(BAND_2M, [&](Config &c) { c.payload = (std::string(sound) + "id\nwait 2\n").c_str(); })), [&] {
      run(2 * MIN);
      if (!FIELD)
        return;
      const std::string slot = heard(1 * MIN, 2 * MIN);
      CHECK(slot.find("T ON0FOX T ON0FOX T ON0FOX T ") == 0 && countOf(slot, "0FOX") == countOf(slot, "ON0FOX"));
      CHECK(countOf(slot, "ON0FOX") >= 6);
    });
  }
  scene = "the callsign falls due in \"homing\"";
  power(drive(conf(BAND_2M, [](Config &c) {
          c.ardfSlot = 0;
          c.idIntervalMin = 1;
          c.payload = "homing 59\nwait 10\n";
        })),
        [] {
          run(2 * MIN);
          if (!FIELD)
            return;
          CHECK(heard(0, ons.empty() ? 0 : ons[0] + 69000) == "T ON0FOX");
        });
}

// The battery is empty: three readings in a row, in the middle of whatever
// runs, and the fox is off for good.
static void emptyBattery() {
  scene = "empty battery in the middle of a long pass";
  auto endless = [](Config &c) {
    c.ardfSlot = 0;
    c.payload = "signal\nwait 3600\n";
  };
  power(drive(conf(BAND_2M, endless)), [] {
    at(100000, [] { volts(2.8); });
    run(20 * MIN);
    if (!FIELD)
      return;
    CHECK(carrierMs(20000, 100000) == 80000);
    unsigned long off = lastCarrier(20 * MIN);
    // three readings, 30 s apart, then "LOBAT CUT" (some 5 s)
    CHECK(off >= 100000 + 60000 && off <= 100000 + 90000 + 10000);
    CHECK(has(heard(100000, off), "LOBAT CUT"));
    CHECK(!si5351.pwr && rfPolicy().state() == RF_HOLD_BATTERY);
  });
  scene = "empty battery between two slots";
  power(drive(conf(BAND_2M, [](Config &) {})), [] {
    at(2 * MIN + 10000, [] { volts(2.8); });
    run(8 * MIN);
    if (!FIELD)
      return;
    CHECK(carrierMs(1 * MIN, 2 * MIN) >= WHOLE);
    CHECK(carrierMs(2 * MIN + 5, 8 * MIN) == 0 && onsIn(2 * MIN, 8 * MIN) == 0); // without a word
    CHECK(!si5351.pwr && rfPolicy().state() == RF_HOLD_BATTERY);
  });
  // "arm" and "signal" on the serial port: the carrier would be on for ten
  // minutes with nothing else going on
  scene = "empty battery under \"arm\" and \"signal\"";
  power(drive(conf(BAND_2M, [](Config &) {})), [] {
    plug();
    at(20000, [] { type("arm 600"); });
    at(21000, [] { type("signal"); });
    at(100000, [] { volts(2.8); });
    run(5 * MIN);
    if (!FIELD)
      return;
    CHECK(carrierMs(22000, 100000) == 78000);
    CHECK(lastCarrier(5 * MIN) >= 160000 && lastCarrier(5 * MIN) <= 191000);
  });
  // the same under one long command
  scene = "empty battery in the middle of a command";
  power(drive(conf(BAND_2M, endless)), [] {
    plug();
    at(20000, [] { type("arm 600"); });
    at(21000, [] { type("tone 800 500000"); });
    at(100000, [] { volts(2.8); });
    run(5 * MIN);
    if (!FIELD)
      return;
    CHECK(toneMs(22000, 100000) == 78000);
    CHECK(lastCarrier(5 * MIN) >= 160000 && lastCarrier(5 * MIN) <= 191000 && has(said(), "(stopped: "));
  });
#if SMARTFOX_RF_TESTS
  // and under an RF test from the web page, which has one step of ten minutes
  scene = "empty battery in the middle of an RF test";
  rfTestAsked = true;
  power(drive(conf(BAND_2M, [](Config &c) { c.txEnable = false; })), [] {
    plug();
    at(20000, [] {
      String err;
      CHECK(foxTestRequest("payload", 0, "signal\nwait 600\n", true, err));
    });
    for (unsigned long t = 21000; t < 11 * MIN; t += 1000)
      at(t, [] { foxTestKeepAlive(); });
    at(100000, [] { volts(2.8); });
    run(11 * MIN);
    CHECK(carrierMs(20100, 100000) >= 79800);
    CHECK(lastCarrier(11 * MIN) >= 160000 && lastCarrier(11 * MIN) <= 191000);
    CHECK(rfPolicy().state() == RF_HOLD_BATTERY && foxTestKind() == "");
  });
#endif
}

// GP11 written down: how many times SOS. 0 when it is not a piece of SOS after SOS,
// from its first flash to its last.
static int timesSos(const std::string &light) {
  std::string sos;
  while (sos.size() < light.size() + 12)
    sos += "... --- .../";
  return has(sos, light) ? (int)light.size() / 12 : 0;
}

// A fox that has shut its transmitter off because of a fault says so: the blue LED
// spells SOS from then on, until the fox is switched off (2.0.0-rc.20). It went back to
// the heartbeat of a good fox with the next change of the gate's state: at the battery's
// cutoff in the same pass of loop(), after a failed start when the 15 s hold was over.
// Nothing else ends it either: not a low battery after a failed start, and no command of
// the serial port. While such a command runs, without RF, SOS goes on: the LED does not
// show its Morse, and does not stand still for a file or a telephone tone.
static void filesTakeTime();
static void errorPattern() {
  enum Fault { BATTERY, DRIVE, CONFIG };
  struct Fox {
    const char *what;
    Fault fault;
    int slot; // 0: it transmits all the time
    bool computer, low; // from the start; low: 3.4 V
  };
  for (BandMode band : {BAND_2M, BAND_80M}) {
    for (const Fox &fox : {Fox{"2.8 V between two slots", BATTERY, 2, false, false}, Fox{"2.8 V in the middle of a pass", BATTERY, 0, false, false}, Fox{"2.8 V on a computer", BATTERY, 2, true, false},
                           Fox{"a drive that cannot be read", DRIVE, 2, false, false}, Fox{"a drive that cannot be read, on a computer", DRIVE, 2, true, false},
                           Fox{"a drive that cannot be read, and 3.4 V", DRIVE, 2, false, true}, Fox{"a config.txt larger than 16 KB", CONFIG, 2, false, false},
                           Fox{"a config.txt larger than 16 KB, on a computer", CONFIG, 2, true, false}, Fox{"a config.txt larger than 16 KB, and 3.4 V, on a computer", CONFIG, 2, true, true}}) {
      scene = std::string("the LED after a fault: ") + fox.what + ", " + bandName(band);
      Flash flash = drive(fox.fault == CONFIG ? std::string(17000, '#') : conf(band, [&](Config &c) {
        c.ardfSlot = fox.slot;
        c.cwWPM = 10;
        c.payload = "cw1\nwait 1\ncwmsg1\ncw1\nwait 2\ncwmsg1\nwait 3\n";
      }));
      flash.files["/beep.wav"] = soundWav(8000);
      flash.fat = fox.fault != DRIVE; // (and not blank: there is something that the fox cannot read)
      power(flash, [&] {
        alarm(60);
        filesTakeTime();
        board(band);
        if (fox.computer)
          plug();
        if (fox.low)
          volts(3.4);
        if (fox.fault == BATTERY)
          at(2 * MIN + 30000, [] { volts(2.8); });
        // Somebody looks what is wrong with it, and tries everything that sends.
        const unsigned long end = fox.fault == BATTERY ? 15 * MIN : 6 * MIN, look = end - 3 * MIN;
        at(look, plug);
        at(look + 5000, [] {
          mark();
          for (const char *line : {"status", "nosignal", "disarm", "arm 600", "id", "cw E E E E E E E E E E", "cwmsg 1", "payload", "tone 900 5000", "pots busy", "play beep.wav", "signal"})
            type(line);
        });
        if (fox.fault != BATTERY) // and the checks without RF (none are run after the cutoff)
          for (const char *kind : {"led", "cwmsg1"})
            at(look + (*kind == 'l' ? 90000 : 110000), [=] {
              String err;
              CHECK(foxTestRequest(kind, 10, "", false, err));
            });
        unsigned long from = 0, lasted = 0; // the error pattern is there; GP11 is as it is
        bool kept = true;
        int was = LOW;
        // GP11 as somebody would write it down, once the pattern has settled. A flash or a
        // pause may last a little longer than leds.cpp says: 0.1 s, and after a cutoff, when
        // loop() takes 0.2 s a turn, that much more. '#' is any other length.
        std::string light;
        const auto is = [&](unsigned long ms) { return lasted >= ms && lasted < ms + (fox.fault == BATTERY ? 300 : 100); };
        always = [&](unsigned long since) {
          if (ledGetState() == LED_ERROR && !from)
            from = shimMillis;
          kept = kept && (!from || ledGetState() == LED_ERROR);
          if (shimPinOut[11] != was) {
            if (from && shimMillis > from + 20000)
              light += was == HIGH ? (is(150) ? "." : is(450) ? "-" : "#") : is(150) ? "" : is(600) ? " " : is(1200) ? "/" : "#";
            was = shimPinOut[11];
            lasted = 0;
          }
          lasted += shimMillis - since;
        };
        run(end);
        CHECK(fox.fault == BATTERY ? from >= 3 * MIN + 30000 && from <= 4 * MIN + 10000 : from >= 2000 && from <= 3000);
        CHECK(kept && ledGetState() == LED_ERROR);
        CHECK(timesSos(light) >= 50 && lasted < 1500); // (it does not stand still at the end either)
        CHECK(rfPolicy().state() == (SMARTFOX_RF_INHIBIT ? RF_HOLD_INHIBIT : fox.fault == BATTERY ? RF_HOLD_BATTERY : RF_HOLD_CONFIG));
        CHECK(carrierMs(from, end) == 0 && onsIn(from, end) == 0);
        // (all of it was run, "signal" is the last one; on 80 m there is no "signal", "tone", "pots" and "play")
        CHECK(countOf(said(), "running without RF") == (band == BAND_80M ? 4 : 8) && has(said(), "payload done"));
        CHECK(countOf(said(), "[test] done") == (fox.fault == BATTERY ? 0 : 2));
      });
    }
    // A good fox does not show it: a short blip between two slots, and the heartbeat
    // while a computer holds its transmitter off. (The bench firmwares have no slots.)
    // Its LED does show the Morse of a command without RF, as README.md says.
    scene = std::string("the LED of a good fox, ") + bandName(band);
    power(drive(conf(band, [](Config &) {})), [&] {
      board(band);
      bool never = true;
      const unsigned long typed = 8 * MIN + 40000;
      std::vector<unsigned long> flashes = {0}; // of GP11, while the typed text is sent
      always = [&](unsigned long since) {
        never = never && ledGetState() != LED_ERROR;
        if (since < typed || since >= typed + 2000)
          return;
        if (shimPinOut[11] == HIGH)
          flashes.back() += shimMillis - since;
        else if (flashes.back())
          flashes.push_back(0);
      };
      const LEDState blip = FIELD ? LED_OFF_SCHED : LED_IDLE;
      for (unsigned long t : {30000UL, 4 * MIN, 5 * MIN + 30000, 10 * MIN})
        at(t, [&] { CHECK(ledGetState() == blip); });
      at(8 * MIN, plug);
      at(8 * MIN + 30000, [] { CHECK(ledGetState() == LED_IDLE); });
      at(typed, [] { type("cw MOE"); });
      at(9 * MIN, pull);
      run(15 * MIN);
      CHECK(never && ledGetState() == blip);
      CHECK((flashes == std::vector<unsigned long>{150, 150, 150, 150, 150, 50, 0}));
      if (FIELD)
        CHECK(carrierMs(11 * MIN, 12 * MIN) > 5000 && carrierMs(12 * MIN + 5, 15 * MIN) == 0);
    });
  }
}

// What the fox sends ends with the slot, not with the command it is in, and
// what "arm" allows ends with its time.
static void commandsEndInTime() {
  struct Long {
    const char *what, *payload;
  };
  for (const Long &l : {Long{"ring", "signal\nwait 50\nring\n"}, Long{"busy", "signal\nwait 55\nbusy\nbusy\n"}, Long{"congestion", "wait 58\nrepeat 9\ncongestion\nend\n"},
                        Long{"tone", "wait 58\ntone 800 60000\n"}, Long{"homing", "wait 50\nhoming 600\n"}, Long{"Morse", "wait 56\ncwmsg1\n"},
                        Long{"readings", "wait 57\nbat\ntemp\nbat\ntemp\n"}}) {
    scene = std::string("the slot ends in the middle of: ") + l.what;
    auto with = [&](Config &c) {
      c.payload = l.payload;
      c.cwMessage1 = "00000 00000 00000 00000";
    };
    power(drive(conf(BAND_2M, with)), [] {
      run(7 * MIN);
      if (!FIELD)
        return;
      CHECK(carrierMs(1 * MIN, 2 * MIN) >= WHOLE && toneMs(2 * MIN - 5000, 2 * MIN) > 0);
      CHECK(lastCarrier(6 * MIN) >= 2 * MIN && lastCarrier(6 * MIN) <= 2 * MIN + 5);
      CHECK(onsIn(2 * MIN, 6 * MIN) == 0 && carrierMs(6 * MIN, 7 * MIN) >= WHOLE); // and it goes on in the next one
    });
  }
  for (const char *cmd : {"pots ring", "pots busy", "pots congestion", "tone 800 20000", "cw 00000 00000 00000", "cwmsg 1", "payload", "id"}) {
    scene = std::string("\"arm\" runs out in the middle of: ") + cmd;
    auto slow = [](Config &c) {
      c.ardfSlot = 0;
      c.cwWPM = 5;
      c.cwMessage1 = "00000 00000";
      c.payload = "signal\nwait 60\n";
    };
    power(drive(conf(BAND_2M, slow)), [&] {
      plug();
      at(30000, [] { type("arm 3"); });
      at(31000, [&] {
        mark();
        type(cmd);
      });
      run(2 * MIN);
      if (!FIELD)
        return;
      CHECK(carrierMs(31100, 33000) == 1900 && lastCarrier(2 * MIN) >= 33000 && lastCarrier(2 * MIN) <= 33015);
      CHECK(onsIn(33000, 2 * MIN) == 0 && has(said(), "(stopped: "));
    });
  }
}

// Morse typed on the serial port while "arm" lasts. On 80 m the carrier is the
// key: the first element switches it on, not the space before it. On 2 m it is on
// for the whole text; and after "signal", which there is on 2 m only, it stays on
// through a message with nothing in it.
static void typedMorse() {
  for (BandMode band : {BAND_2M, BAND_80M}) {
    scene = std::string("Morse typed on the serial port, ") + bandName(band);
    auto texts = [](Config &c) {
      c.cwWPM = 12; // a dit is 100 ms
      c.cwMessage1 = "! E";
      c.cwMessage2 = "";
    };
    power(drive(conf(band, texts)), [&] {
      const bool is80 = band == BAND_80M;
      board(band);
      plug();
      at(20000, [] { type("arm 60"); });
      at(21000, [] { type("cw ! E"); });
      at(25000, [] { type("cwmsg 1"); });
      at(29000, [] { type("signal"); });
      at(31000, [] { type("cwmsg 2"); });
      run(40000);
      for (unsigned long from : {21000UL, 25000UL}) {
        CHECK(carrierMs(from, from + 4000) == (!FIELD ? 0 : is80 ? 100 : 1000));
        CHECK(!is80 || carrierMs(from, from + 600) == 0);
      }
      CHECK(FIELD && !is80 ? carrierMs(29000, 40000) >= 10950 : carrierMs(29000, 40000) == 0);
    });
  }
}

// "payload" typed on the serial port. While "arm" lasts, the carrier is on when it starts
// (2 m, 2.0.0-rc.20), as in the field: a payload with no "signal" and no Morse in it was
// not heard at all, and the fox still answered "payload done". Where the carrier is the
// key, on 80 m and with an 80 m frequency on a 2 m board, it stays off until the first
// element. Without "arm" it stays off altogether, also when "arm" comes later.
static void typedPayload() {
  const unsigned long GO = 21000, END = 40000;
  const struct {
    BandMode band;
    const char *mhz; // nullptr: as a new fox of that band has it
    const char *payload;
    unsigned long first, carrier, tone; // ms: from the start to the carrier, and on the air in all
    int ons;
  } passes[] = {
      {BAND_2M, nullptr, "tone 900 5000\nwait 5\n", 0, 10000, 5000, 1},
      {BAND_2M, nullptr, "signal\ntone 900 5000\nwait 5\n", 0, 10000, 5000, 1},
      {BAND_2M, nullptr, "wait 5\ncwmsg1\nwait 3\n", 0, 9400, 800, 1},
      {BAND_2M, nullptr, "tone 900 5000\nnosignal\nwait 5\n", 0, 5000, 5000, 1},
      {BAND_80M, nullptr, "wait 5\ncwmsg1\nwait 3\n", 5000, 800, 0, 6}, // MOE: six elements
      {BAND_2M, "3.580", "wait 5\ncwmsg1\nwait 3\n", 5000, 800, 0, 6},
  };
  for (auto &p : passes)
    for (bool armed : {true, false}) {
      scene = std::string("\"payload\" ") + (armed ? "after \"arm\", " : "without \"arm\", ") + bandName(p.band) + (p.mhz ? " at 3.580 MHz: " : ": ") + p.payload;
      auto with = [&](Config &c) {
        c.ardfSlot = 0;
        c.payload = p.payload;
        if (p.mhz)
          c.fmFreq = p.mhz;
      };
      power(drive(conf(p.band, with)), [&] {
        board(p.band);
        plug();
        at(armed ? 20000 : 35000, [] { type("arm 60"); });
        at(GO, [] { type("payload"); });
        run(END);
        CHECK(has(said(), "payload done") && has(said(), "running without RF") == !(armed && FIELD));
        if (!armed || !FIELD) {
          CHECK(ons.empty() && carrierMs(0, END) == 0);
          return;
        }
        CHECK((int)ons.size() == p.ons && ons[0] >= GO + p.first && ons[0] <= GO + p.first + 5);
        CHECK(carrierMs(0, END) == p.carrier && toneMs(0, END) == p.tone);
      });
    }
  // The time of "arm" is up: the carrier goes, and stays off for the rest of the payload.
  scene = "\"arm\" runs out in a payload without \"signal\"";
  auto tone = [](Config &c) {
    c.ardfSlot = 0;
    c.payload = "tone 900 5000\nwait 5\n";
  };
  power(drive(conf(BAND_2M, tone)), [&] {
    plug();
    at(20000, [] { type("arm 3"); });
    at(GO, [] { type("payload"); });
    run(END);
    if (!FIELD)
      return;
    CHECK(ons.size() == 1 && carrierMs(GO, 23000) >= 1995 && lastCarrier(END) >= 23000 && lastCarrier(END) <= 23015 && has(said(), "(stopped: "));
  });
}

// A command typed after "arm" is sent whole, whatever the schedule says (2.0.0-rc.20).
// While the fox's slot or its run window was closed, "payload", "id", "tone", "play" and
// "random" sent nothing, and what was being sent when it closed was cut short, both
// without a word. What the fox sends by itself is another matter: the scenes after that.
static void typedOutsideTheSlot() {
  // The second minute after power-on is the fox's, by its slot or by its run window.
  auto fox = [](BandMode band, bool window, const char *payload) {
    Flash f = drive(conf(band, [&](Config &c) {
      c.cwMessage1 = "MOE";
      c.payload = payload;
      if (window) {
        c.ardfSlot = 0;
        c.runWindow = "12:01-12:02";
        c.currentTime = "2026-12-31 12:00:00";
      }
    }));
    f.files["/beep.wav"] = soundWav(3000);
    f.files["/tune.rtttl"] = soundTune();
    return f;
  };
  const char *const PASS = "signal\ncwmsg1\nwait 1\nid\nnosignal\n";
  const unsigned long CLOSED = 30000, OPEN = 70000, LONG = 15000; // when it is typed, and how long nothing else is
  const struct {
    BandMode band;
    const char *line;
    unsigned long carrier, tone; // ms on the air; 0, 0: a file, as long as it is inside the slot
    const char *text;
  } lines[] = {
      {BAND_2M, "payload", 6600, 3350, "MOE ON0FOX"}, {BAND_2M, "id", 4200, 2550, "ON0FOX"}, {BAND_2M, "tone 900 5000", 5000, 5000, "T"},
      {BAND_2M, "play beep.wav", 0, 0, "#"},          {BAND_2M, "random *.rtttl", 0, 0, "#"}, {BAND_80M, "payload", 3350, 0, "MOE ON0FOX"},
      {BAND_80M, "id", 2550, 0, "ON0FOX"},
      // (as before)
      {BAND_2M, "cw MOE", 1400, 800, "MOE"}, {BAND_2M, "cwmsg 1", 1400, 800, "MOE"}, {BAND_2M, "pots busy", 5000, 2500, "T T T T T"},
      {BAND_80M, "cw MOE", 800, 0, "MOE"},   {BAND_80M, "cwmsg 1", 800, 0, "MOE"},
  };
  for (auto &l : lines)
    for (bool window : {false, true}) {
      const std::string where = std::string("\"") + l.line + "\", " + bandName(l.band) + (window ? ", run window" : ", slot");
      scene = "typed while it is closed and while it is open: " + where;
      power(fox(l.band, window, PASS), [&] {
        alarm(60);
        filesTakeTime();
        board(l.band);
        plug();
        at(CLOSED - 1000, [] { type("arm 60"); });
        for (unsigned long t : {CLOSED, OPEN}) {
          at(t - 1, [=] { CHECK(schedulerShouldTx() == (t == OPEN)); });
          at(t, [&] { type(l.line); });
        }
        // the player heeds the schedule again when the command is over
        at(CLOSED + LONG, [] {
          const unsigned long from = millis();
          payloadWaitMs(1000);
          CHECK(millis() - from < 100);
        });
        // and so does the fox: silent until its slot comes round, or for good
        at(2 * MIN + 20000, pull);
        run(8 * MIN);
        if (!FIELD)
          return;
        for (unsigned long t : {CLOSED, OPEN}) {
          const unsigned long sent = carrierMs(t, t + LONG);
          CHECK(l.carrier ? sent == l.carrier && toneMs(t, t + LONG) == l.tone : sent > 900 && sent == carrierMs(OPEN, OPEN + LONG));
          CHECK(heard(t, t + LONG) == l.text);
        }
        CHECK(carrierMs(0, CLOSED) == 0 && carrierMs(OPEN + LONG, 6 * MIN) == 0 && onsIn(OPEN + LONG, 6 * MIN) == 0);
        CHECK(window ? carrierMs(6 * MIN, 8 * MIN) == 0 : countOf(heard(6 * MIN, 7 * MIN), "MOE ON0FOX") >= 5 && carrierMs(7 * MIN + 5, 8 * MIN) == 0);
      });
      // without "arm" it runs as long, and nothing is sent
      scene = "typed while it is closed and while it is open, without \"arm\": " + where;
      power(fox(l.band, window, PASS), [&] {
        alarm(60);
        filesTakeTime();
        board(l.band);
        plug();
        unsigned long typed = 0;
        std::vector<unsigned long> took; // until the next line had its turn
        always = [&](unsigned long since) {
          if (typed && has(said(), " C\r\n")) {
            took.push_back(since - typed);
            typed = 0;
          }
        };
        for (unsigned long t : {CLOSED, OPEN})
          at(t, [&] {
            typed = shimMillis;
            mark();
            type(l.line);
            type("temp");
          });
        run(OPEN + LONG);
        CHECK(ons.empty() && has(said(), "running without RF"));
        CHECK(took.size() == 2 && took[0] == took[1] && took[0] >= 900);
      });
    }
  // it closes in the middle of a command
  for (const char *line : {"tone 900 15000", "payload"})
    for (bool window : {false, true}) {
      scene = std::string("the ") + (window ? "run window" : "slot") + " ends in the middle of a typed \"" + line + "\"";
      power(fox(BAND_2M, window, "tone 900 3000\nwait 4\nhoming 4\nid\n"), [&] {
        plug();
        at(2 * MIN - 6000, [] { type("arm 60"); });
        at(2 * MIN - 5000, [&] { type(line); });
        run(3 * MIN);
        if (!FIELD)
          return;
        CHECK(ons.size() == 1 && ons[0] >= 2 * MIN - 5000 && ons[0] <= 2 * MIN - 4995);
        if (line[0] == 't')
          CHECK(carrierMs(0, 3 * MIN) == 15000 && toneMs(0, 3 * MIN) == 15000);
        else
          CHECK(carrierMs(0, 3 * MIN) >= 15000 && has(heard(0, 3 * MIN), "ON0FOX") && has(said(), "payload done"));
      });
    }

  // ---- The fox is on its own again, some seconds after the computer went to sleep or
  // the cable was pulled, and does what its schedule says, whatever was typed before.
  const std::string CW34 = "cw 00000 00000 00000 00000 00000 00000"; // 34 s
  const std::string CW170 = "cw 00000 00000 00000 00000 00000 00000 00000 00000 00000 00000 00000 00000 00000 00000 00000 00000 "
                            "00000 00000 00000 00000 00000 00000 00000 00000 00000 00000 00000 00000 00000 00000";
  // A line that was typed ahead has its turn only now: not sent outside the slot.
  for (const char *line : {"payload", "id", "tone 900 5000", "play beep.wav", "cw MOE", "cwmsg 1", "pots busy"})
    for (bool asleep : {true, false}) {
      scene = std::string("\"") + line + "\" was typed ahead, " + (asleep ? "the computer sleeps" : "the cable is out");
      power(fox(BAND_2M, false, PASS), [&] {
        alarm(60);
        filesTakeTime();
        plug();
        at(2 * MIN + 30000, [&] {
          type(CW34);
          type(line);
        });
        at(2 * MIN + 31000, asleep ? computerSleeps : pull);
        run(7 * MIN);
        if (!FIELD)
          return;
        CHECK(has(said(), std::string(line) + "\r\n") && ons.size() && ons[0] >= 6 * MIN && ons[0] < 6 * MIN + LOOK);
        CHECK(countOf(heard(6 * MIN, 7 * MIN), "MOE ON0FOX") >= 5);
      });
    }
  // Inside the slot it is sent, and it ends with the slot, not with what it is in.
  for (const std::string &line : {std::string("payload"), std::string("tone 900 100000"), std::string("play long.wav"), CW170}) {
    scene = "the slot ends in the middle of a line that was typed ahead: " + line.substr(0, 20);
    Flash d = fox(BAND_2M, false, "play long.wav\n");
    d.files["/long.wav"] = soundWav(1000, 100000);
    power(d, [&] {
      alarm(60);
      filesTakeTime();
      plug();
      at(1 * MIN - 5000, [&] {
        type(CW34);
        type(line);
      });
      at(1 * MIN - 4000, pull);
      run(3 * MIN);
      if (!FIELD)
        return;
      CHECK(has(said(), line + "\r\n") && ons.size() && ons[0] >= 1 * MIN && ons[0] < 1 * MIN + 10000 && carrierMs(0, 2 * MIN) >= 50000);
      CHECK(line[0] == 'p' || toneMs(1 * MIN, 2 * MIN) >= 30000); // (the fox's own payload has no tone)
      CHECK(lastCarrier(3 * MIN) >= 2 * MIN - 1000 && lastCarrier(3 * MIN) <= 2 * MIN + 5 && onsIn(2 * MIN, 3 * MIN) == 0);
    });
  }
  // One that still runs without RF ends there. It does not cost the fox its slot.
  const struct {
    std::string line;
    const char *payload;
  } held[] = {{"payload", "wait 100\n"},         {"payload", "homing 100\n"},     {"payload", "repeat 30\ncwmsg1\nwait 3\nend\n"},
              {"tone 900 100000", "wait 100\n"}, {"play long.wav", "wait 100\n"}, {CW170, "wait 100\n"}};
  for (auto &h : held)
    for (unsigned long typed : {20000, 45000}) { // free before the slot, and in it
      scene = "the cable is pulled while \"" + h.line.substr(0, 20) + "\" runs without RF, typed at " + std::to_string(typed) + ": " + h.payload;
      Flash d = fox(BAND_2M, false, h.payload);
      d.files["/long.wav"] = soundWav(1000, 100000);
      power(d, [&] {
        alarm(60);
        filesTakeTime();
        plug();
        at(typed, [&] { type(h.line); });
        at(typed + 10000, pull);
        run(3 * MIN);
        if (!FIELD)
          return;
        // (counted from the last look at the computer, some milliseconds before it went)
        const unsigned long from = std::max(1 * MIN, typed + 10000 + RF_USB_RELEASE_MS - 20);
        CHECK(ons.size() == 1 && ons[0] >= from && ons[0] < from + LOOK);
        CHECK(lastCarrier(3 * MIN) >= 2 * MIN - 1000 && lastCarrier(3 * MIN) <= 2 * MIN + 5);
      });
    }
}

// "arm" typed behind a command that still runs has its turn when that one is through. If
// the computer is gone by then, asleep or with its cable out, "arm" is refused
// (2.0.0-rc.20). It was carried out, and what was typed behind it went on the air with
// nobody there, for up to ten minutes and from a new fox as well: transmitting off, no
// slot. An "arm" that has its turn before the computer goes ends as it always did, ten
// seconds after that.
static void armTypedAhead() {
  const unsigned long T = 2 * MIN + 10000, GONE = T + 8000, FREE = GONE + RF_USB_RELEASE_MS;
  struct Line {
    unsigned long after; // ms after T
    const char *line;
  };
  const struct {
    std::vector<Line> lines;
    bool refused;
    unsigned long sent[2]; // ms on the air in all: 2 m, 80 m ("signal" is there on 2 m only)
  } table[] = {
      {{{0, "payload"}, {4000, "arm 60"}, {4500, "payload"}}, true, {0, 0}},
      {{{0, "payload"}, {4000, "arm 600"}, {4500, "signal"}}, true, {0, 0}},
      // the command it waits behind transmits, by an "arm" from before the computer went
      {{{0, "arm 600"}, {500, "payload"}, {4000, "arm 600"}, {4500, "signal"}}, true, {6600, 3350}},
      // to compare: no "arm" at all, and one that does not have to wait
      {{{0, "payload"}, {4000, "payload"}}, false, {0, 0}},
      {{{0, "arm 600"}, {500, "payload"}}, false, {6600, 3350}},
      {{{0, "arm 600"}, {500, "signal"}}, false, {FREE - T - 500, 0}},
  };
  auto fox = [](BandMode band, bool field, const char *disk) { // new, or one that transmits by itself in slot 2
    return drive(conf(band, [&](Config &c) {
      c.payload = configStarterPayload(band);
      c.usbDisk = disk;
      c.txEnable = field;
      c.ardfSlot = field ? 2 : 0;
    }));
  };
  for (auto &t : table)
    for (BandMode band : {BAND_2M, BAND_80M})
      for (bool field : {false, true})
        for (bool asleep : {false, true}) {
          scene.clear();
          for (auto &l : t.lines)
            scene += std::string(l.line) + ", ";
          scene += std::string(asleep ? "then the computer sleeps; " : "then the cable is pulled; ") + bandName(band) + (field ? ", slot 2" : ", a new fox");
          power(fox(band, field, "off"), [&] {
            alarm(60);
            board(band);
            plug();
            at(T - 1, mark);
            for (auto &l : t.lines)
              at(T + l.after, [=] { type(l.line); });
            at(GONE, asleep ? computerSleeps : pull);
            const unsigned long END = field ? 7 * MIN : 15 * MIN; // the slot opens again at 6:00; the longest "arm" would be over by 13:00
            run(END);
            for (auto &l : t.lines) // every line has had its turn
              CHECK(has(said(), std::string(l.line) + "\r\n"));
            CHECK(countOf(said(), "a computer must be attached") == (t.refused ? 1 : 0));
            if (!FIELD)
              return;
            const unsigned long want = t.sent[band == BAND_80M], sent = carrierMs(0, FREE + 5), quiet = field ? 6 * MIN : END;
            // (the ten seconds count from the last look at the computer)
            CHECK(want ? sent + 20 >= want && sent <= want + 5 : onsIn(0, quiet) == 0);
            CHECK(carrierMs(FREE + 5, quiet) == 0 && onsIn(FREE + 5, quiet) == 0);
            CHECK(field ? countOf(heard(6 * MIN, END), "MOE ON0FOX") >= 2 : rfPolicy().state() == RF_HOLD_DISABLED);
          });
        }
  // The computer had the drive too. The fox restarts then, but not before the last line
  // has had its turn.
  for (BandMode band : {BAND_2M, BAND_80M}) {
    scene = std::string("payload, arm 600, payload, then the cable is pulled; the drive was with the computer; ") + bandName(band);
    End e = power(fox(band, false, "on"), [&] {
      alarm(60);
      board(band);
      plug();
      at(T, [] {
        for (const char *line : {"payload", "arm 600", "payload"})
          type(line);
      });
      at(GONE, pull);
      run(15 * MIN);
      CHECK(ons.empty() && countOf(said(), "payload done") == 2 && has(said(), "a computer must be attached"));
    });
    CHECK(e.how == RESTART);
  }
  // The computer goes in the last ten seconds of the first payload. The fox still counts it as
  // there when "arm" has its turn (hostSeen()), and "arm" is refused all the same: it asks the
  // USB link. One that had its turn just before the computer went ends with those ten seconds.
  const struct {
    BandMode band;
    const char *arm, *last;
  } rows[] = {{BAND_2M, "arm 60", "payload"}, {BAND_80M, "arm 60", "payload"}, {BAND_2M, "arm 600", "signal"}};
  for (auto &r : rows) {
    const std::string row = std::string("payload, ") + r.arm + ", " + r.last + "; " + bandName(r.band);
    const unsigned long END = T + 12 * MIN;
    struct Seen {
      unsigned long turn = 0, sent = 0, until = 0; // when "arm" had its turn; ms on the air in all, and until when
      std::string said;
    };
    auto start = [&](unsigned long gone, bool asleep) { // 0: the computer stays
      End e = power(fox(r.band, false, "off"), [&] {
        alarm(60);
        board(r.band);
        plug();
        at(T, [&] {
          for (const char *line : {"payload", r.arm, r.last})
            type(line);
        });
        if (gone)
          at(gone, asleep ? computerSleeps : pull);
        unsigned long turn = 0;
        always = [&](unsigned long since) {
          if (!turn && has(said(), std::string(r.arm) + "\r\n"))
            turn = since;
        };
        run(END);
        CHECK(!ons.empty() == (carrierMs(0, END) > 0));
        shimFiles["/seen"] = std::to_string(turn) + " " + std::to_string(carrierMs(0, END)) + " " + std::to_string(lastCarrier(END));
      });
      Seen s;
      sscanf(e.flash.files["/seen"].c_str(), "%lu %lu %lu", &s.turn, &s.sent, &s.until);
      s.said = e.said;
      return s;
    };
    scene = row + ", and the computer stays";
    const unsigned long turn = start(0, false).turn;
    CHECK(turn > T + RF_USB_RELEASE_MS + 10);
    for (int after : {-10010, -10000, -9990, -5000, -1000, -1, 0, 1, 1000})
      for (bool asleep : {false, true}) {
        scene = row + (asleep ? "; the computer sleeps " : "; the cable is pulled ") + std::to_string(after) + " ms after \"arm\" has its turn";
        const unsigned long gone = turn + after;
        const Seen s = start(gone, asleep);
        CHECK(s.turn == turn && has(s.said, std::string(r.last) + "\r\n"));
        CHECK(countOf(s.said, "a computer must be attached") == (after <= 0 ? 1 : 0));
        if (after <= 0 || !FIELD)
          CHECK(s.sent == 0);
        else
          CHECK(s.sent > 2500 && s.until <= gone + RF_USB_RELEASE_MS + 5);
      }
  }
  // The computer is back: "arm" works, also before the fox has had a look at it. (Between
  // two slots it looks once a second.)
  for (bool field : {false, true}) {
    scene = std::string("the computer is back, and \"arm\" comes with it; ") + (field ? "slot 2" : "a new fox");
    power(fox(BAND_2M, field, "off"), [&] {
      alarm(60);
      plug();
      at(T, pull);
      at(T + MIN, [] {
        plug();
        type("arm 5");
        type("signal");
      });
      run(5 * MIN);
      CHECK(!has(said(), "a computer must be attached"));
      if (FIELD)
        CHECK(carrierMs(T, 5 * MIN) >= 4990 && carrierMs(T, 5 * MIN) <= 5010);
    });
  }
}

// A MOD whose song never ends is in the payload (2.0.0-rc.20, loopmod.h). The
// fox counts a song before it plays it, with the carrier on. That count never
// came back: no slot, no battery cutoff and no computer ended the carrier.
static const char *const NO_END = "MOD: its song does not end within 15 minutes, the longest the fox plays";
static Flash driveWithLoop(BandMode band, const std::function<void(Config &)> &edit) {
  Flash f = drive(conf(band, edit));
  f.files["/loop.mod"] = loopMod(1, 2);
  return f;
}
static void songWithoutEnd() {
  scene = "a song without an end, and then a message";
  power(driveWithLoop(BAND_2M, [](Config &c) { c.payload = "play loop.mod\ncwmsg1\nwait 3\n"; }), [] {
    alarm(60); // a firmware that never comes back ends here
    lookMs = 1;
    run(7 * MIN);
    CHECK(!FIELD || countOf(said(), NO_END) >= 10);
    if (!FIELD)
      return;
    for (unsigned long slot : {1 * MIN, 6 * MIN})
      CHECK(countOf(heard(slot, slot + MIN), "MOE") >= 6 && lastCarrier(slot + 4 * MIN) >= slot + MIN && lastCarrier(slot + 4 * MIN) <= slot + MIN + 5);
    CHECK(carrierMs(2 * MIN + 5, 6 * MIN) == 0 && onsIn(2 * MIN, 6 * MIN) == 0);
  });
  // nothing else in the payload: the carrier is on while the song is counted,
  // once in a slot, and not for the file that is refused
  scene = "a song without an end, and nothing else";
  power(driveWithLoop(BAND_2M, [](Config &c) { c.payload = "play loop.mod\n"; }), [] {
    alarm(60);
    lookMs = 1;
    run(7 * MIN);
    if (!FIELD)
      return;
    for (unsigned long slot : {1 * MIN, 6 * MIN})
      CHECK(onsIn(slot, slot + MIN) == 1 && carrierMs(slot, slot + MIN) > 1000 && carrierMs(slot, slot + MIN) < 4000);
    CHECK(onsIn(0, 7 * MIN) == 2);
  });
  // while it is counted; here that takes almost a minute, or two
  scene = "the slot ends while a song is counted";
  power(driveWithLoop(BAND_2M, [](Config &c) { c.payload = "wait 30\nplay loop.mod\n"; }), [] {
    alarm(60);
    lookMs = 20;
    run(7 * MIN);
    if (!FIELD)
      return;
    CHECK(countOf(said(), "MOD: stopped while it was loaded") == 1);
    CHECK(carrierMs(1 * MIN, 2 * MIN) >= WHOLE && lastCarrier(6 * MIN) >= 2 * MIN && lastCarrier(6 * MIN) <= 2 * MIN + 45);
    CHECK(onsIn(2 * MIN, 6 * MIN) == 0 && onsIn(6 * MIN, 7 * MIN) == 1 && carrierMs(6 * MIN, 6 * MIN + 30000) >= 30000 - LOOK); // and the next slot has its carrier
  });
  scene = "a computer is plugged in while a song is counted";
  power(driveWithLoop(BAND_2M, [](Config &c) { c.payload = "wait 5\nplay loop.mod\n"; }), [] {
    alarm(60);
    lookMs = 20;
    at(80000, plug);
    run(3 * MIN);
    if (!FIELD)
      return;
    CHECK(carrierMs(70000, 80000) == 10000 && lastCarrier(3 * MIN) >= 80000 && lastCarrier(3 * MIN) <= 80045 && onsIn(80000, 3 * MIN) == 0);
  });
  scene = "empty battery while a song is counted";
  auto noSlots = [](Config &c) {
    c.ardfSlot = 0;
    c.payload = "wait 5\nplay loop.mod\n";
  };
  power(driveWithLoop(BAND_2M, noSlots), [] {
    alarm(60);
    lookMs = 40;
    at(25000, [] { volts(2.8); });
    run(4 * MIN);
    if (!FIELD)
      return;
    CHECK(carrierMs(22000, 80000) == 58000); // (it is still being counted)
    unsigned long off = lastCarrier(4 * MIN);
    CHECK(off >= 25000 + 60000 && off <= 25000 + 90000 + 10000 && has(heard(25000, off), "LOBAT CUT"));
    CHECK(!si5351.pwr && rfPolicy().state() == RF_HOLD_BATTERY);
  });
  // "arm" and "play" on the serial port
  scene = "\"arm\" runs out while a song is counted";
  power(driveWithLoop(BAND_2M, [](Config &c) { c.ardfSlot = 0; }), [] {
    alarm(60);
    lookMs = 20;
    plug();
    at(20000, [] { type("arm 10"); });
    at(22000, [] { type("play loop.mod"); });
    at(100000, [] {
      CHECK(!FIELD || has(said(), "(stopped: "));
      mark();
      type("play loop.mod"); // without RF: counted to the limit
    });
    run(4 * MIN);
    CHECK(countOf(said(), NO_END) == 1);
    if (!FIELD)
      return;
    CHECK(carrierMs(22100, 30000) == 7900 && lastCarrier(4 * MIN) >= 30000 && lastCarrier(4 * MIN) <= 30045 && onsIn(30000, 4 * MIN) == 0);
  });
}

// What comes after a MOD that is refused is sent (2.0.0-rc.20). The carrier goes off
// for that file, and a "tone", a "play" or a "wait" after it does not ask for it: from
// the first refusal on the fox was silent, in that pass, in all that followed and in
// the next slot. The payload has the carrier back as it was before that file; the
// refused file itself still leaves none on ("a song without an end, and nothing else").
static void filesTakeTime() { // the players wait for the sink around yield()
  shimYieldHook = [] {
    counting = false;
    shimMillis++;
    clockMoved();
  };
}
// Tones of five seconds, heard from their first moment to their last.
static int wholeTones(unsigned long from, unsigned long to) {
  int n = 0;
  for (auto &s : air)
    n += s.tone && s.from >= from && s.to <= to && s.to - s.from >= 5000;
  return n;
}
static void soundAfterRefusedSong() {
  auto payload = [](const char *p, int slot = 2, int idMin = 0) {
    Flash f = driveWithLoop(BAND_2M, [&](Config &c) {
      c.payload = p;
      c.ardfSlot = slot;
      c.idIntervalMin = idMin;
    });
    f.files["/long.mod"] = loopMod(LOOPMOD_ORDERS_LONG, 0); // it ends, after 15:06
    return f;
  };
  const unsigned long slots[] = {1 * MIN, 6 * MIN};
  auto between = [] { return carrierMs(2 * MIN + 5, 6 * MIN) == 0 && onsIn(2 * MIN, 6 * MIN) == 0; };
  const struct {
    const char *payload;
    int tones; // of five seconds, heard whole in one slot
  } sent[] = {
      {"play loop.mod\ntone 900 5000\n", 7},
      {"play long.mod\ntone 900 5000\n", 7},
      {"signal\nplay loop.mod\ntone 900 5000\n", 7},
      {"tone 900 5000\nplay loop.mod\n", 7}, // the tone of the next pass
      {"play loop.mod\nplay long.mod\ntone 900 5000\n", 5},
      {"play loop.mod\nplay gone.mod\ntone 900 5000\n", 7},
      {"repeat 2\nplay loop.mod\nend\nfreq 145.500\ntone 900 5000\n", 5}, // steps that send nothing are in between
      {"random *.mod\ntone 900 5000\n", 7},
  };
  for (auto &p : sent) {
    scene = std::string("heard after a song that is refused: ") + p.payload;
    power(payload(p.payload), [&] {
      alarm(60);
      lookMs = 1;
      run(7 * MIN);
      if (!FIELD)
        return;
      for (unsigned long slot : slots)
        CHECK(wholeTones(slot, slot + MIN) >= p.tones);
      CHECK(between());
    });
  }
  scene = "a pause after a song that is refused has its carrier";
  power(payload("play loop.mod\nwait 5\n"), [&] {
    alarm(60);
    lookMs = 1;
    run(7 * MIN);
    if (!FIELD)
      return;
    for (unsigned long slot : slots)
      CHECK(carrierMs(slot, slot + MIN) >= WHOLE - 200);
    CHECK(between());
  });
  // off before that file, or switched off after it: off
  for (const char *p : {"nosignal\nplay loop.mod\ntone 900 5000\nwait 5\n", "play loop.mod\nnosignal\ntone 900 5000\nwait 5\n"}) {
    scene = std::string("\"nosignal\" and a song that is refused: ") + p;
    power(payload(p), [&] {
      alarm(60);
      lookMs = 1;
      run(7 * MIN);
      if (!FIELD)
        return;
      for (unsigned long slot : slots)
        CHECK(toneMs(slot, slot + MIN) == 0 && onsIn(slot, slot + MIN) == 1 && carrierMs(slot, slot + MIN) < (p[0] == 'n' ? 100 : 4000));
      CHECK(between());
    });
  }
  // nothing but songs that are refused: a carrier while the first one is counted
  for (const char *p : {"play loop.mod\nplay long.mod\n", "repeat 100\nplay loop.mod\nend\n", "random *.mod\nfreq 145.500\n", "play loop.mod\nplay gone.mod\n"}) {
    scene = std::string("nothing but songs that are refused: ") + p;
    power(payload(p), [&] {
      alarm(60);
      lookMs = 1;
      run(7 * MIN);
      if (!FIELD)
        return;
      for (unsigned long slot : slots)
        CHECK(onsIn(slot, slot + MIN) == 1 && carrierMs(slot, slot + MIN) > 1000 && carrierMs(slot, slot + MIN) < 4000);
      CHECK(between());
    });
  }
  // a file that does play, in the same pass or in the next one
  for (const char *p : {"play loop.mod\nplay beep.wav\n", "play beep.wav\nplay loop.mod\n", "play loop.mod\nplay ends.mod\n", "play loop.mod\nplay tune.rtttl\n"}) {
    scene = std::string("a file that plays after a song that is refused: ") + p;
    Flash f = payload(p);
    f.files["/beep.wav"] = soundWav(3000);
    f.files["/ends.mod"] = loopMod(1, 1);
    f.files["/tune.rtttl"] = "tune:d=4,o=5,b=100:c,e,g,c6";
    power(f, [&] {
      alarm(60);
      lookMs = 1;
      filesTakeTime();
      unsigned long plays = 0, heardOf = 0;
      always = [&](unsigned long since) {
        if (audioBusy) {
          plays += shimMillis - since;
          heardOf += si5351.radiating() ? shimMillis - since : 0;
        }
      };
      run(7 * MIN);
      if (!FIELD)
        return;
      CHECK(plays >= 2 * 20000 && heardOf >= plays - 100);
      CHECK(between());
    });
  }
  // the fox's own callsign is due while the song is counted: it is sent, and what
  // comes after it as well
  scene = "the callsign falls due while a song is counted that is refused";
  power(payload("play loop.mod\ntone 900 5000\n", 0, 1), [] {
    alarm(60);
    lookMs = 20; // (a count takes almost a minute)
    unsigned long due = 0;
    bool inTheCount = false;
    always = [&](unsigned long) {
      if (!due && schedulerIDDue())
        due = shimMillis, inTheCount = counting;
    };
    run(3 * MIN);
    if (!FIELD)
      return;
    CHECK(inTheCount && heard(due, due + 40000).find("ON0FOX") != std::string::npos);
    CHECK(wholeTones(due, due + 40000) == 1);
  });
  // the callsign leaves no carrier on for the songs after it, either
  scene = "the callsign every minute, and nothing but a song that is refused";
  power(payload("play loop.mod\n", 0, 1), [] {
    alarm(60);
    lookMs = 1;
    run(4 * MIN);
    if (!FIELD)
      return;
    const std::string all = heard(20000, 4 * MIN);
    CHECK(countOf(all, "ON0FOX") >= 3 && countOf(all, "0FOX") == countOf(all, "ON0FOX"));
    CHECK(carrierMs(20000, 4 * MIN) <= (unsigned long)countOf(all, "ON0FOX") * 4300); // (4.2 s at 24 wpm)
  });
  // and a "LOBAT" between two passes: the next one has the carrier
  scene = "low battery, and the last step was a song that is refused";
  power(payload("tone 900 5000\nplay loop.mod\n", 0), [] {
    alarm(60);
    lookMs = 1;
    at(30000, [] { volts(3.4); });
    run(2 * MIN);
    if (!FIELD)
      return;
    unsigned long said_ = 0; // when it had been sent
    for (unsigned long t = 30000; t < 2 * MIN && !said_; t += 100)
      if (has(heard(30000, t), "LOBAT"))
        said_ = t;
    CHECK(said_ > 30000 && said_ < 1 * MIN + 30000 && wholeTones(said_, 2 * MIN) >= 3);
  });
  // the run is over while the song is counted: the tone after it is not sent
  scene = "a computer is plugged in while a song is counted, and a tone comes next";
  power(payload("play loop.mod\ntone 900 5000\n"), [] {
    alarm(60);
    lookMs = 20;
    at(80000, plug);
    run(3 * MIN);
    if (FIELD)
      CHECK(carrierMs(70000, 80000) == 10000 && lastCarrier(3 * MIN) <= 80045 && onsIn(80000, 3 * MIN) == 0 && toneMs(0, 3 * MIN) == 0);
  });
  scene = "the slot ends while a song is counted, and a tone comes next";
  power(payload("wait 30\nplay loop.mod\ntone 900 5000\n"), [&] {
    alarm(60);
    lookMs = 20;
    run(7 * MIN);
    if (FIELD)
      CHECK(toneMs(0, 6 * MIN) == 0 && lastCarrier(6 * MIN) <= 2 * MIN + 45 && onsIn(2 * MIN, 6 * MIN) == 0 && onsIn(6 * MIN, 7 * MIN) == 1);
  });
  // on the serial port, armed: nothing is left on after a command, nor due
  scene = "serial port: a song that is refused leaves no carrier on";
  power(payload("signal\nplay loop.mod\ntone 900 5000\nplay loop.mod\n", 0), [] {
    alarm(60);
    lookMs = 1;
    plug();
    at(20000, [] { type("arm 60"); });
    at(21000, [] { type("payload"); });
    at(40000, [] { type("id"); });
    at(50000, [] { type("play loop.mod"); });
    at(60000, [] { type("id"); });
    run(75000);
    if (!FIELD)
      return;
    CHECK(wholeTones(21000, 40000) == 1 && carrierMs(35000, 40000) == 0);
    for (unsigned long t : {40000UL, 60000UL})
      CHECK(heard(t, t + 5000) == "ON0FOX" && carrierMs(t + 5000, t + 10000) == 0);
    CHECK(carrierMs(50000, 54000) < 4000 && carrierMs(54000, 60000) == 0);
  });
}

// An audio file is a sound to its last sample, and Morse is what is sent next (2 m,
// 2.0.0-rc.20). Its first element was lost in that sound as in a key-down: ON0FOX was
// heard as MN0FOX. heard() reads a file as "#".
static void morseAfterAFile() {
  const unsigned long PAUSE = 350, LATE = 40; // 7 dits at 24 wpm; the sink's last buffer
  auto fox = [](const std::string &payload, const std::function<void(Config &)> &edit = nullptr) {
    Flash f = drive(conf(BAND_2M, [&](Config &c) {
      c.payload = payload.c_str();
      if (edit)
        edit(c);
    }));
    f.files["/beep.wav"] = f.files["/sample.wav"] = soundWav(1000);
    f.files["/beep.mod"] = soundMod(8);
    f.files["/beep.rtttl"] = soundTune();
    return f;
  };
  // Every silence between a file and the first element after it, in the first slot.
  auto silences = [](size_t least, unsigned long from, unsigned long to) {
    const std::vector<unsigned long> quiet = quietAfterFiles(1 * MIN, 2 * MIN);
    if (quiet.empty())
      return false;
    const unsigned long shortest = *std::min_element(quiet.begin(), quiet.end()), longest = *std::max_element(quiet.begin(), quiet.end());
    if (shortest < from || longest > to)
      std::cerr << "  [" << scene << "] " << shortest << " to " << longest << " ms of silence\n";
    return quiet.size() >= least && shortest >= from && longest <= to;
  };
  auto begins = [](const std::string &slot, const char *with) {
    if (slot.find(with) != 0)
      std::cerr << "  [" << scene << "] heard: " << slot.substr(0, 40) << "\n";
    return slot.find(with) == 0;
  };
  for (const char *file : {"play beep.wav\n", "play beep.mod\n", "play beep.rtttl\n", "random *.wav\n", "random *.mod\n", "random *.rtttl\n", "pwm\n"}) {
    const std::string line = file, name = line.substr(0, line.size() - 1);
    const unsigned long own = has(line, "rtttl") ? SOUND_TUNE_GAP_MS : 0; // a note ends in silence
    scene = "the callsign right after \"" + name + "\"";
    power(fox(line + "id\nwait 2\n"), [&] {
      filesTakeTime();
      run(7 * MIN);
      if (!FIELD)
        return;
      const std::string slot = heard(1 * MIN, 2 * MIN);
      CHECK(begins(slot, "# ON0FOX # ON0FOX # ON0FOX # ") && countOf(slot, "0FOX") == countOf(slot, "ON0FOX"));
      CHECK(countOf(slot, "0FOX") >= 6 && carrierMs(1 * MIN, 2 * MIN) >= WHOLE - 200);
      CHECK(silences(6, own + PAUSE, own + PAUSE + LATE));
      CHECK(begins(heard(6 * MIN, 7 * MIN), "# ON0FOX # ON0FOX # "));
    });
    scene = "a pass ends with \"" + name + "\", and the next one begins with a message";
    power(fox("cwmsg1\nwait 2\n" + line), [&] {
      filesTakeTime();
      run(2 * MIN);
      if (!FIELD)
        return;
      const std::string slot = heard(1 * MIN, 2 * MIN);
      CHECK(begins(slot, "MOE # MOE # MOE # MOE # ") && countOf(slot, "OE") == countOf(slot, "MOE"));
      CHECK(silences(8, own + PAUSE, own + PAUSE + LATE));
    });
    // a silence in between that the payload asks for: nothing is added to it
    scene = "a second after \"" + name + "\"";
    power(fox(line + "wait 1\nid\nwait 2\n"), [&] {
      filesTakeTime();
      run(2 * MIN);
      if (!FIELD)
        return;
      CHECK(begins(heard(1 * MIN, 2 * MIN), "# ON0FOX # ON0FOX # ON0FOX # ") && silences(6, own + 1000, own + 1000 + LATE));
    });
  }
  // A silence at the end of the file itself: the same, once it is a word space.
  const struct {
    const char *name;
    std::string file;
    unsigned long own; // the silence at its end
  } files[] = {
      {"quiet.wav", soundWav(1000, 350), 350},
      {"quiet.mod", soundMod(12, 8), 4 * SOUND_MOD_ROW_MS},
      {"quiet.rtttl", soundTune(true), SOUND_TUNE_GAP_MS + 1000},
      {"short.wav", soundWav(1000, 300), 300},
      {"short.mod", soundMod(10, 8), 2 * SOUND_MOD_ROW_MS},
  };
  for (auto &f : files) {
    scene = std::string("the callsign right after ") + f.name;
    Flash with = fox(std::string("play ") + f.name + "\nid\nwait 2\n");
    with.files[std::string("/") + f.name] = f.file;
    power(with, [&] {
      filesTakeTime();
      run(2 * MIN);
      if (!FIELD)
        return;
      const unsigned long quiet = f.own + (f.own < PAUSE ? PAUSE : 0);
      CHECK(begins(heard(1 * MIN, 2 * MIN), "# ON0FOX # ON0FOX # ON0FOX # ") && silences(6, quiet - 2, quiet + LATE));
    });
  }
  // Nobody heard the file: the callsign comes the moment it is over.
  scene = "the callsign right after a file with the carrier off";
  power(fox("nosignal\nplay beep.wav\nid\nwait 2\n"), [&] {
    filesTakeTime();
    unsigned long over = 0, most = 0; // since the last file ended, to the first tone
    int times = 0;
    always = [&](unsigned long since) {
      if (audioBusy)
        over = shimMillis;
      else if (over && toneNow()) {
        most = std::max(most, since - over);
        times++;
        over = 0;
      }
    };
    run(2 * MIN);
    if (!FIELD)
      return;
    CHECK(times >= 6 && most <= 2 && heard(1 * MIN, 2 * MIN).find("ON0FOX ON0FOX ON0FOX ") == 0);
  });
  // What the fox sends by itself: "LOBAT" between two passes, and its callsign, that
  // falls due while a file plays and is sent when that is over.
  scene = "low battery, and the last step was a file";
  power(fox("wait 2\nplay beep.wav\n"), [&] {
    filesTakeTime();
    at(1 * MIN + 1000, [] { volts(3.4); }); // seen at the reading of 1:07
    run(2 * MIN);
    if (!FIELD)
      return;
    const std::string slot = heard(1 * MIN, 2 * MIN);
    CHECK(countOf(slot, "# LOBAT #") == 1 && countOf(slot, "OBAT") == 1 && silences(1, PAUSE, PAUSE + LATE));
  });
  scene = "the callsign falls due in a file";
  Flash minute = fox("play minute.wav\nwait 10\n", [](Config &c) {
    c.ardfSlot = 0;
    c.idIntervalMin = 1;
  });
  minute.files["/minute.wav"] = soundWav(59000);
  power(minute, [&] {
    filesTakeTime();
    run(2 * MIN);
    if (!FIELD)
      return;
    const unsigned long first = ons.empty() ? 0 : ons[0];
    CHECK(heard(0, first + 69000) == "# ON0FOX");
    const std::vector<unsigned long> quiet = quietAfterFiles(0, first + 69000);
    CHECK(quiet.size() == 1 && quiet[0] >= PAUSE && quiet[0] <= PAUSE + LATE);
  });
}

#if SMARTFOX_NET
// A request of the web page, as the fox's own API and drive code deal with
// it. (The sockets are net_tests.cpp's.)
static std::string http(const std::string &method, const std::string &path, const std::string &body, int &code) {
  static const uint8_t nothing[1] = {0};
  static WebPage page{nothing, sizeof(nothing), "x", nothing, sizeof(nothing), "x"};
  static HttpPolicy policy;
  policy.port = 80;
  policy.token = "synthetic-test-token";
  httpPolicyHosts(policy, bandDetected() == BAND_80M);
  static FoxApi api(foxDevice(), page, policy.token);
  HttpConn c(api, policy);
  std::string req = method + " " + path + " HTTP/1.1\r\nHost: 10.73.80.1\r\nX-Fox-Token: synthetic-test-token\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
  for (size_t at = 0; at < req.size() && !c.replying(); at += 1460)
    c.feed((const uint8_t *)req.data() + at, std::min((size_t)1460, req.size() - at));
  std::string out;
  uint8_t b[512];
  for (size_t n; (n = c.pull(b, sizeof(b))) > 0;)
    out.append((const char *)b, n);
  code = out.size() > 12 ? atoi(out.c_str() + 9) : 0;
  return out;
}
// Such a file does not get onto the fox by the web page, and leaves what is
// there as it was.
static void songWithoutEndUploaded() {
  scene = "a song without an end is uploaded";
  power(drive(conf(BAND_2M, [](Config &c) { c.txEnable = false; })), [] {
    alarm(60);
    plug();
    static bool done = false;
    webTurn = [] {
      if (done || shimMillis < 20000)
        return;
      done = true;
      const std::string ends = loopMod(1, 1), within = loopMod(LOOPMOD_ORDERS_OK, 0);
      int code = 0;
      http("PUT", "/api/files/song.mod", ends, code);
      CHECK(code == 200 && shimFiles["/song.mod"] == ends);
      const ShimFiles before = shimFiles;
      for (const char *name : {"song.mod", "other.mod"})
        for (const std::string &d : {loopMod(1, 2), loopMod(LOOPMOD_ORDERS_LONG, 0)}) {
          std::string why = http("PUT", std::string("/api/files/") + name, d, code);
          CHECK(code == 422 && has(why, "its song does not end within 15 minutes"));
          CHECK(shimFiles == before && !storageUploading()); // no upload.tmp, no ".old", the old file as it was
        }
      http("PUT", "/api/files/song.mod", within, code);
      CHECK(code == 200 && shimFiles["/song.mod"] == within && shimFiles.size() == before.size());
      // the fox has no memory to tell: stored, and counted before it plays
      rp2040.freeHeap = 20000;
      http("PUT", "/api/files/song.mod", loopMod(1, 2), code);
      CHECK(code == 200 && shimFiles["/song.mod"] == loopMod(1, 2));
      rp2040.freeHeap = 180000;
      uint64_t ms = 1;
      String no;
      CHECK(!audioFilePlayMs("/song.mod", ms, no) && ms == 0);
    };
    run(MIN);
    CHECK(done);
  });
}
#endif

// A test without RF, accepted while a computer holds the transmitter off, is
// without RF to its last element: also when the computer goes, and the test's
// own time runs out, in the middle of a character.
static void testWithoutRf() {
  for (BandMode band : {BAND_80M, BAND_2M})
    for (bool open : {true, false}) {
      scene = std::string("a test without RF outlives its holds, ") + bandName(band) + (open ? ", no slots" : ", slot closed");
      auto with = [&](Config &c) {
        c.cwWPM = 5;
        c.cwMessage1 = "0000000000"; // 53 s, in elements of 0.72 s
        c.cwMessage2 = "E";
        c.ardfSlot = open ? 0 : 2;
        c.payload = "wait 1\ncwmsg2\n";
      };
      power(drive(conf(band, with)), [&] {
        board(band);
        plug();
        const unsigned long start = 130000;
        bool began = false;
        unsigned long over = 0;
        at(start, [] {
          String err;
          CHECK(foxTestRequest("cwmsg1", 12, "", false, err));
        });
        at(start + 500, [&] {
          began = foxTestKind() == "cwmsg1" && cwKeyed() > 0;
          pull();
        });
        // Its code has returned: from there on the fox may be on the air.
        always = [&](unsigned long since) {
          if (began && !over && foxTestKind() == "")
            over = since;
        };
        run(7 * MIN);
        CHECK(began && over >= start + 12000 && over <= start + 18000);
        CHECK(carrierMs(0, over) == 0 && onsIn(0, over) == 0);
        if (!FIELD)
          return;
        if (open)
          CHECK(onsIn(over, over + 5000) > 0);
        else
          CHECK(onsIn(over, 6 * MIN) == 0 && onsIn(6 * MIN, 7 * MIN) > 0);
      });
    }
}

// A text tried without RF, not saved, has a "freq" in it. The fox goes out on
// the frequency of its config.txt afterwards.
static void testKeepsFrequency() {
  scene = "a test without RF with \"freq\" in its text";
  power(drive(conf(BAND_2M, [](Config &c) { c.ardfSlot = 0; })), [] {
    plug();
    uint64_t before = 0;
    size_t tunings = 0;
    at(20000, [&] {
      before = si5351.lastFreq;
      tunings = si5351.freqs.size();
      CHECK(rfHwTunedCentiHz() == 14545000000ULL);
      String err;
      CHECK(foxTestRequest("text", 5, "freq 145.500\ncwmsg1\nfreq 144.900\n", false, err));
    });
    at(40000, [&] {
      CHECK(foxTestKind() == "" && rfHwTunedCentiHz() == 14545000000ULL && si5351.lastFreq == before);
      pull();
    });
    run(2 * MIN);
    CHECK(si5351.lastFreq == before && si5351.freqs.size() == tunings);
    if (FIELD)
      CHECK(carrierMs(55000, 2 * MIN) >= 60000);
  });
  // in the fox's own payload it does what it says
  scene = "\"freq\" in the fox's payload";
  auto tunes = [](Config &c) {
    c.ardfSlot = 0;
    c.payload = "freq 145.500\ncwmsg1\nwait 2\n";
  };
  power(drive(conf(BAND_2M, tunes)), [] {
    run(MIN);
    if (FIELD)
      CHECK(rfHwTunedCentiHz() == 14550000000ULL);
  });
}

// What upload tools do to get a board into update mode: open the serial port
// at 1200 baud and let go of it.
static void touch1200() {
  const cdc_line_coding_t slow = {1200, 0, 0, 8};
#if SMARTFOX_RF_INHIBIT // linked without the guard: straight to the core
  __real_tud_cdc_line_state_cb(0, true, false);
  __real_tud_cdc_line_coding_cb(0, &slow);
  __real_tud_cdc_line_state_cb(0, false, false);
#else
  __wrap_tud_cdc_line_state_cb(0, true, false);
  __wrap_tud_cdc_line_coding_cb(0, &slow);
  __wrap_tud_cdc_line_state_cb(0, false, false);
#endif
}

// Every way out of the firmware, with the carrier switched on by hand and in
// the middle of a command that keys: the last thing the radio chip is told is
// "off" (run() looks at that), because it goes on with what it was told.
static void leavingWithTheCarrierOn() {
  struct Way {
    const char *what;
    void (*go)();
    How how;
    bool typed; // on the serial port: read when the command before it is through
  };
  const Way ways[] = {{"bootloader", [] { type("bootloader"); }, UPDATE_MODE, true},
                      {"reboot", [] { type("reboot"); }, RESTART, true},
                      {"force80M", [] { type("force80M"); }, RESTART, true},
                      {"unforce80M", [] { type("unforce80M"); }, RESTART, true},
                      {"formatdisk yes", [] { type("formatdisk yes"); }, RESTART, true},
                      {"Restart on the web page", [] { foxRestartRequest(); }, RESTART, true},
                      {"the drive is ejected", eject, RESTART, false},
                      {"the serial port is opened at 1200 baud", touch1200, UPDATE_MODE, false}};
  for (const char *keys : {"signal", "tone 800 3000", "cw 00000 00000"})
    for (const Way &w : ways) {
      scene = std::string("\"") + keys + "\", then: " + w.what;
      End e = power(drive(conf(BAND_2M, [](Config &c) { c.ardfSlot = 0; })), [&] {
        plug();
        at(20000, [] { type("arm 60"); });
        at(21000, [&] { type(keys); });
        at(23000, [&] {
          CHECK(rfCarrierOn() == FIELD);
          w.go();
        });
        run(2 * MIN);
        if (!w.typed) // from a USB callback: at once, in the middle of the command
          CHECK(lastCarrier(2 * MIN) <= 23005);
      });
      CHECK(e.how == w.how && e.outputOff);
      if (!w.typed) // (Morse returns after the character it is in: 1.1 s at the most)
        CHECK(e.at >= 23000 && e.at <= 24200);
    }
  // The radio chip does not confirm: a fox that may be on the air stays, and
  // says why.
  scene = "the radio chip does not let go";
  End e = power(drive(conf(BAND_2M, [](Config &) {})), [] {
    plug();
    at(20000, [] { type("arm 60"); });
    at(21000, [] { type("signal"); });
    at(22000, [] { si5351.stuckOn = true; });
    at(23000, [] { type("bootloader"); });
    at(30000, [] { si5351.stuckOn = false; });
    at(31000, [] {
      if (FIELD)
        CHECK(has(said(), "[exit] REFUSED: the radio chip did not confirm that its output is off."));
      type("bootloader");
    });
    run(MIN);
  });
  CHECK(e.how == UPDATE_MODE && e.outputOff && (FIELD ? e.at > 31000 : e.at < 24000));
}

// A message of 256 characters and more, which an edited config.txt can hold,
// is sent to its end and the payload goes on.
static void longMessage() {
  for (int n : {255, 256, 300}) {
    scene = "a message of " + std::to_string(n) + " characters";
    auto with = [&](Config &c) {
      c.ardfSlot = 0;
      c.cwWPM = 40;
      c.cwMessage1 = std::string((size_t)n, 'E').c_str();
      c.cwMessage2 = "MOE";
      c.payload = "cwmsg1\ncwmsg2\nwait 1\n";
    };
    power(drive(conf(BAND_2M, with)), [&] {
      run(100000);
      if (!FIELD)
        return;
      std::string all = heard(0, 100000);
      size_t first = all.find("MOE");
      CHECK(first == (size_t)n && all.find("MOE", first + 1) == (size_t)n + 4 + (size_t)n);
    });
  }
}

// config.txt was put aside under a name of the owner's, or by "force80M".
// None of those comes back by itself; an audio file whose replacement was cut
// short by a power failure does.
static void filesPutAside() {
  scene = "files put aside";
  std::string mine = conf(BAND_2M, [](Config &c) { c.idCallsign = "ON9OLD"; });
  Flash f;
  f.files = {{"/config.txt.old", mine}, {"/config-2m.old", mine}, {"/config-80m.old", mine}, {"/config.old", mine}, {"/config-1.old", mine}, {"/notes.old", "x"},
             {"/demo.wav.old", "previous"}, {"/song.mod.old", "previous"}, {"/song.mod", "new"}};
  End e = power(f, [] {
    run(2 * MIN);
    CHECK(!config.txEnable && ons.empty()); // a new default: silent
  });
  for (const char *n : {"/config.txt.old", "/config-2m.old", "/config-80m.old", "/config.old", "/config-1.old"})
    CHECK(e.flash.files.count(n) && e.flash.files[n] == mine);
  CHECK(!has(e.flash.files["/config.txt"], "ON9OLD") && e.flash.files.count("/notes.old"));
  CHECK(e.flash.files["/demo.wav"] == "previous" && !e.flash.files.count("/demo.wav.old"));
  CHECK(e.flash.files["/song.mod"] == "new" && !e.flash.files.count("/song.mod.old"));
  // "force80M" and back, over the starts that follow
  scene = "force80M and back";
  End a = power(drive(mine), [] {
    plug();
    at(20000, [] { type("force80M"); });
    run(MIN);
  });
  CHECK(a.how == RESTART && a.flash.files.count("/force80.flag") && a.flash.files["/config-2m.old"] == mine);
  End b = power(a.flash, [] {
    plug();
    at(20000, [] {
      CHECK(bandDetected() == BAND_80M && bandForced() && config.fmFreq == "3.580" && !config.txEnable);
      type("unforce80M");
    });
    run(MIN);
  });
  CHECK(b.how == RESTART && !b.flash.files.count("/force80.flag") && b.flash.files["/config-2m.old"] == mine && b.flash.files.count("/config-80m.old"));
  End c = power(b.flash, [] {
    run(MIN);
    CHECK(bandDetected() == BAND_2M && config.fmFreq == "145.450" && !config.txEnable && ons.empty());
  });
  CHECK(c.flash.files["/config-2m.old"] == mine && c.flash.files.count("/config-80m.old"));
}

// A reset must leave the owner's settings available beyond the first start: as
// config.old, because config.bak is what the update trigger brings back
// (resetThenUpdate). An edit that is refused is no reset.
static void configBackup() {
  for (BandMode band : {BAND_2M, BAND_80M}) {
    const std::string good = conf(band, [](Config &c) { c.idCallsign = "ON1GOOD"; });
    const std::string bad = conf(band, [](Config &c) { c.fmFreq = "433.500"; });
    const std::string def = configDefaultText(band).c_str();
    const struct {
      const char *name, *before;
      bool refused;
    } cases[] = {{"empty", "", false}, {"empty line", "\n", false}, {"whitespace", " \r\n\t", false},
                 {"deleted", nullptr, false}, {"refused", bad.c_str(), true}};
    for (const auto &row : cases) {
      Flash f;
      f.files["/config.bak"] = good;
      if (row.before)
        f.files["/config.txt"] = row.before;
      for (int start = 1; start <= 2; start++) {
        scene = std::string(bandName(band)) + " " + row.name + " start " + std::to_string(start);
        End e = power(f, [&] {
          board(band);
          run(20000);
          CHECK(ons.empty() && (row.refused || !config.txEnable));
        });
        CHECK(e.flash.files[row.refused ? "/config.bak" : "/config.old"] == good && !e.flash.files.count(row.refused ? "/config.old" : "/config.bak"));
        CHECK(e.flash.files["/config.txt"] == (row.refused ? bad : def));
        CHECK(!e.flash.files.count("/config.new"));
        f = e.flash;
      }
    }

    // A save on the page is in config.bak at once, not only after the next start.
    scene = "owner saves after a reset";
    Flash f = drive(def);
    f.files["/config.bak"] = good;
    const std::string next = conf(band, [](Config &c) { c.idCallsign = "ON2NEXT"; });
    End e = power(f, [&] {
      board(band);
      run(20000);
      CHECK(shimFiles["/config.old"] == good && !shimFiles.count("/config.bak"));
      String err;
      CHECK(foxDevice().saveConfigText(next.c_str(), err));
    });
    CHECK(e.flash.files["/config.bak"] == next && e.flash.files["/config.txt"] == next && e.flash.files["/config.old"] == good);
    e = power(e.flash, [=] {
      board(band);
      run(20000);
    });
    CHECK(e.flash.files["/config.bak"] == next && e.flash.files["/config.old"] == good);

    // A config.old that is there already is no less the owner's: it gets the
    // first free number. The same settings are not kept twice, and a config.bak
    // without any is not kept.
    scene = std::string("a second reset, ") + bandName(band);
    f = Flash();
    f.files = {{"/config.bak", good}, {"/config.old", "by hand"}, {"/config-1.old", "older"}, {"/config-3.old", "of somebody"}};
    e = power(f, [=] {
      board(band);
      run(20000);
    });
    CHECK((e.flash.files == ShimFiles{{"/config.txt", def}, {"/config.old", good}, {"/config-1.old", "older"}, {"/config-2.old", "by hand"}, {"/config-3.old", "of somebody"}}));
    for (const std::string &bak : {good, def, std::string("firmwareupdate\n"), std::string("\n")}) {
      f.files = {{"/config.bak", bak}, {"/config.old", good}};
      e = power(f, [=] {
        board(band);
        run(20000);
      });
      CHECK((e.flash.files == ShimFiles{{"/config.txt", def}, {"/config.old", good}}));
    }

    // The power failed while a save wrote config.bak, which it does last: there is
    // none, an empty one, or one that is not these settings to the end. The next
    // start writes it again, and nothing else.
    std::vector<std::string> unfinished = {"", "\n", next, good + "x", std::string(good.size(), '\0')};
    for (size_t bytes : {(size_t)1, (size_t)100, (size_t)511, (size_t)512, (size_t)513, (size_t)1024, good.size() - 1})
      unfinished.push_back(good.substr(0, bytes));
    for (size_t i = 0; i <= unfinished.size(); i++) {
      scene = std::string("config.bak unfinished, ") + bandName(band) + " " + std::to_string(i);
      f.files = {{"/config.txt", good}, {"/config.old", "by hand"}};
      if (i < unfinished.size())
        f.files["/config.bak"] = unfinished[i];
      e = power(f, [=] {
        board(band);
        run(20000);
      });
      CHECK((e.flash.files == ShimFiles{{"/config.txt", good}, {"/config.bak", good}, {"/config.old", "by hand"}}));
    }
  }
}

// An edit on the drive that the fox has to refuse: it stays silent, and the
// last settings that did work are still in config.bak, for "firmwareupdate".
static void refusedEdit() {
  scene = "an edit that is refused";
  std::string good = conf(BAND_2M, [](Config &c) { c.idCallsign = "ON1GOOD"; });
  std::string bad = conf(BAND_2M, [](Config &c) { c.fmFreq = "433.500"; });
  End e = power(drive(good), [] { run(20000); });
  CHECK(e.flash.files["/config.bak"] == good);
  Flash f = e.flash;
  f.files["/config.txt"] = bad;
  e = power(f, [] {
    run(3 * MIN);
    CHECK(rfPolicy().state() == (SMARTFOX_RF_INHIBIT ? RF_HOLD_INHIBIT : RF_HOLD_CONFIG) && ons.empty());
  });
  CHECK(e.flash.files["/config.bak"] == good && e.flash.files["/config.txt"] == bad);
  f = e.flash;
  f.files["/config.txt"] = "firmwareupdate\n";
  e = power(f, [] { run(MIN); });
  CHECK(e.how == UPDATE_MODE && e.flash.files["/config.txt"] == good);
  CHECK(e.flash.files["/config.bak"] == good && !e.flash.files.count("/config.new"));
  // The trigger is readable, but the longer backup fails part way through: no
  // update mode while the trigger is there (triggerThatStays).
  End failed = power(f, [] {
    shimReadFailAt = 128;
    run(6 * MIN);
    CHECK(ons.empty() && ledGetState() == LED_ERROR);
  });
  CHECK(failed.how == RAN && failed.flash.files == f.files);
  // A directory in the way prevents the creation of config.new.
  Flash blocked = f;
  blocked.dirs.insert("/config.new");
  failed = power(blocked, [] {
    run(6 * MIN);
    CHECK(ons.empty() && ledGetState() == LED_ERROR);
  });
  CHECK(failed.how == RAN && failed.flash.files == f.files);
  End absent = power(drive("firmwareupdate"), [] { run(MIN); });
  CHECK(absent.how == UPDATE_MODE && !absent.flash.files.count("/config.txt"));
  // and an edit that works does become the backup
  scene = "an edit that works";
  std::string next = conf(BAND_2M, [](Config &c) { c.idCallsign = "ON2NEXT"; });
  f = e.flash;
  f.files["/config.txt"] = next;
  e = power(f, [] { run(20000); });
  CHECK(e.flash.files["/config.bak"] == next && e.flash.files["/config.txt"] == next);
}

// The fox was on the air in its slot, by itself, and gave this callsign. (On 80 m the
// Morse is the carrier. The two bench firmwares are silent there too: run().)
static void onTheAir(const char *call) {
  if (FIELD)
    CHECK(carrierMs(1 * MIN, 2 * MIN) > 5000 && has(heard(1 * MIN, 2 * MIN), call));
}

// An update trigger that cannot be taken off the drive. In update mode the fox has no
// drive, no web page and no serial port, and it went there at every start: nobody could
// take the trigger away any more. Now it starts, silent, and says why (2.0.0-rc.20).
static void triggerThatStays() {
  const std::string word = "firmwareupdate";
  for (BandMode band : {BAND_2M, BAND_80M}) {
    const auto settings = [&](const char *call) {
      return conf(band, [=](Config &c) {
        c.idCallsign = call;
        c.payload = "id\nwait 3\n";
      });
    };
    const std::string good = settings("ON1GOOD"), next = settings("ON2NEXT");
    const std::string on = std::string(", ") + bandName(band);
    // Every start: a whole cycle of the schedule on its own, then the owner comes with
    // a computer and asks. Nothing on the drive changes by itself. 'then': what the
    // owner does about it, at the end of the last start.
    const auto stays = [&](const char *what, Flash f, int starts, const char *why, const std::function<void()> &then) {
      for (int start = 1; start <= starts; start++) {
        scene = what + on + ", start " + std::to_string(start);
        End e = power(f, [&] {
          board(band);
          at(6 * MIN, [] {
            CHECK(rfPolicy().state() == (SMARTFOX_RF_INHIBIT ? RF_HOLD_INHIBIT : RF_HOLD_CONFIG) && ledGetState() == LED_ERROR);
            CHECK(FatFSUSB.begun && storageMine() && foxBootIssues().size() == 1); // the drive and the page are there
            plug();
          });
          at(6 * MIN + 10000, [] {
            mark();
            type("status");
          });
          at(6 * MIN + 11000, [&] {
            CHECK(has(said(), std::string("config:  ") + why) && has(said(), "Not transmitting, and no update mode."));
            CHECK(shimFiles == f.files);
            if (start == starts && then)
              then();
          });
          run(7 * MIN);
          CHECK(ons.empty() && carrierMs(0, 7 * MIN) == 0);
        });
        CHECK(e.how == RAN);
        f = e.flash;
      }
      return f;
    };
    // The trigger is gone: update mode, once, and then the fox is what it was.
    const auto once = [&](Flash f) {
      End e = power(f, [&] {
        board(band);
        run(MIN);
      });
      CHECK(e.how == UPDATE_MODE && e.flash.files["/config.txt"] == good && !e.flash.files.count("/config.new") && !e.flash.files.count("/firmwareupdate.txt"));
      e = power(e.flash, [&] {
        board(band);
        run(6 * MIN);
        onTheAir("ON1GOOD");
      });
      CHECK(e.how == RAN && e.flash.files["/config.txt"] == good && e.flash.files["/config.bak"] == good);
    };
    const auto save = [](const std::string &text, bool taken) {
      String err;
      CHECK(foxDevice().saveConfigText(text.c_str(), err) == taken && (taken || has(err.c_str(), "is the drive full?")));
    };

    // A full drive: config.new needs as much room as config.bak has.
    Flash full = drive(word);
    full.files["/config.bak"] = good;
    full.files["/song.wav"] = std::string(200 * 512, 'x');
    const long used = 1 + 200 + (long)(good.size() + 511) / 512, need = (long)(good.size() + 511) / 512;
    const char *noRoom = "config.txt still holds the update trigger: could not write config.new (is the drive full?).";
    full.clusters = used;
    Flash f = stays("the update trigger on a full drive", full, 6, noRoom, [&] {
      save(next, false); // it is as full for the web page
      CHECK(shimFiles == full.files);
    });
    full.clusters = used + need - 1;
    f = stays("the update trigger, one cluster too few", full, 2, noRoom, nullptr);
    scene = "one cluster more" + on;
    full.clusters++;
    once(full);
    scene = "the drive is no longer full" + on;
    f.files.erase("/song.wav");
    once(f);
    // Settings saved on the page over the trigger: what was in config.bak, and nowhere
    // else, is still there after the next start.
    full.clusters = used;
    f = stays("settings saved over the update trigger", full, 1, noRoom, [&] {
      CHECK(storageRemove("song.wav"));
      save(next, true);
      CHECK(shimFiles["/config.txt"] == next && shimFiles["/config.bak"] == next && shimFiles["/config.old"] == good);
    });
    End e = power(f, [&] {
      board(band);
      run(6 * MIN);
      onTheAir("ON2NEXT");
    });
    CHECK(e.how == RAN && (e.flash.files == ShimFiles{{"/config.txt", next}, {"/config.bak", next}, {"/config.old", good}}));

    // A config.bak that is larger than the fox reads. An older firmware left one after an
    // oversized config.txt and a save on the page.
    const std::string big = good + std::string(18867 - good.size(), '#') + "\n";
    f = drive(word);
    f.files["/config.bak"] = big;
    f = stays("a config.bak of 18868 bytes", f, 4, "config.txt still holds the update trigger: config.bak cannot be read (larger than 16 KB?).", [&] { save(next, true); });
    CHECK((f.files == ShimFiles{{"/config.txt", next}, {"/config.bak", next}, {"/config.old", big}}));
    // This one does not: the trigger brings back what was saved.
    scene = "a save over a config.txt of 18868 bytes" + on;
    e = power(drive(big), [&] {
      board(band);
      run(20000);
      save(good, true);
    });
    CHECK(e.how == RAN && (e.flash.files == ShimFiles{{"/config.txt", good}, {"/config.bak", good}}));
    f = e.flash;
    f.files["/config.txt"] = word;
    once(f);

    // A trigger with the read-only attribute, with and without a backup, and the other
    // trigger, which leaves config.txt alone.
    const struct {
      const char *what, *file, *why;
      ShimFiles files;
    } readOnly[] = {
        {"a read-only trigger", "/config.txt", "config.txt still holds the update trigger: could not remove config.txt.", {{"/config.txt", word}, {"/config.bak", good}}},
        {"a read-only trigger without a backup", "/config.txt", "config.txt still holds the update trigger: it cannot be deleted (read-only?).", {{"/config.txt", word}}},
        {"a read-only firmwareupdate.txt", "/firmwareupdate.txt", "firmwareupdate.txt cannot be deleted (read-only?).", {{"/firmwareupdate.txt", ""}, {"/config.txt", good}, {"/config.bak", good}}}};
    for (const auto &row : readOnly) {
      f = Flash();
      f.files = row.files;
      f.readOnly = {row.file};
      f = stays(row.what, f, 2, row.why, nullptr);
      f.readOnly.clear();
      scene = std::string(row.what) + on + ", no longer read-only";
      if (f.files.count("/config.bak"))
        once(f);
      else
        CHECK(power(f, [] { run(MIN); }).how == UPDATE_MODE);
    }
    // Settings saved on the page over a read-only trigger. After that all is as usual: the
    // next save is taken too, and the trigger brings back what was saved last.
    f = Flash();
    f.files = readOnly[0].files;
    f.readOnly = {"/config.txt"};
    f = stays("settings saved over a read-only trigger", f, 1, readOnly[0].why, [&] {
      save(next, true);
      CHECK((shimFiles == ShimFiles{{"/config.txt", next}, {"/config.bak", next}, {"/config.old", word}, {"/config-1.old", good}}));
    });
    scene = "saved again after a read-only trigger" + on;
    e = power(f, [&] {
      board(band);
      at(MIN, [&] {
        CHECK(shimFiles["/config.bak"] == next);
        save(good, true);
      });
      run(2 * MIN);
    });
    e = power(e.flash, [&] {
      board(band);
      run(20000);
    });
    CHECK(e.how == RAN && (e.flash.files == ShimFiles{{"/config.txt", good}, {"/config.bak", good}, {"/config.old", word}, {"/config-1.old", good}}));
    f = e.flash;
    f.files["/config.txt"] = word;
    once(f);

    // The trigger in config.bak as well: it is no backup, and does not come back.
    scene = "the update trigger in both files" + on;
    f = drive(word);
    f.files["/config.bak"] = word + "\r\n";
    e = power(f, [&] {
      board(band);
      run(MIN);
    });
    CHECK(e.how == UPDATE_MODE && !e.flash.files.count("/config.txt"));
    e = power(e.flash, [&] {
      board(band);
      run(6 * MIN);
      CHECK(ons.empty() && !config.txEnable);
    });
    CHECK(e.how == RAN && (e.flash.files == ShimFiles{{"/config.txt", configDefaultText(band).c_str()}}));
  }
}

// Starts it as often as asked, the last time for a cycle of the schedule.
static Flash starts(Flash f, int n, BandMode gp17, const std::function<void()> &look) {
  for (int start = 1; start <= n; start++) {
    End e = power(f, [&] {
      board(gp17);
      const unsigned long until = start < n ? 20000 : 6 * MIN;
      run(until);
      look();
    });
    CHECK(e.how == RAN);
    f = e.flash;
  }
  return f;
}
// The word in config.txt, and the start that goes into update mode.
static Flash update(Flash f, BandMode gp17) {
  f.files["/config.txt"] = "firmwareupdate";
  f.readOnly.erase("/config.txt"); // (or the owner could not write it)
  End e = power(f, [&] {
    board(gp17);
    run(MIN);
  });
  CHECK(e.how == UPDATE_MODE);
  return e.flash;
}
// What the fox saves itself: "txenable" lines typed on the serial port, and texts saved on
// the page.
static Flash saves(const Flash &was, BandMode gp17, const std::vector<std::string> &what) {
  return power(was, [&] {
           board(gp17);
           plug();
           for (size_t i = 0; i < what.size(); i++)
             at(20000 + 10000 * i, [&, i] {
               String err;
               if (what[i].compare(0, 8, "txenable") == 0)
                 type(what[i]);
               else
                 CHECK(foxDevice().saveConfigText(what[i].c_str(), err));
             });
           run(MIN);
         }).flash;
}

// The owner sets the fox back to the default, which does not transmit, or to the other
// band, and later updates it with the word in config.txt. That brought back the settings
// from before, and the fox transmitted with them, an 80 m fox on 2 m. It is to bring back
// what config.txt held last (2.0.0-rc.20). That includes what the page or "txenable" saved
// after the last start: a fox that was told not to transmit came back on the air. (An edit
// over USB that no start has seen is not known to the fox.)
static void resetThenUpdate() {
  for (BandMode band : {BAND_2M, BAND_80M}) {
    const std::string old = conf(band, [](Config &c) {
      c.idCallsign = "ON1OLD";
      c.payload = "id\nwait 3\n";
    });
    const std::string def = configDefaultText(band).c_str();
    const std::string on = std::string(", ") + bandName(band);
    const auto sends = [] { onTheAir("ON1OLD"); };
    const auto silent = [&] { CHECK(ons.empty() && carrierMs(0, 6 * MIN) == 0 && !config.txEnable && ledGetState() != LED_ERROR); };
    // No reset: the trigger brings the settings back, and the fox transmits again.
    scene = "an update without a reset" + on;
    const Flash before = starts(drive(old), 1, band, sends);
    CHECK(before.files.at("/config.bak") == old);
    Flash f = starts(update(before, band), 1, band, sends);
    CHECK((f.files == ShimFiles{{"/config.txt", old}, {"/config.bak", old}}));
    const auto type = [&](Flash was, const char *line) {
      return power(was, [&] {
               board(band);
               plug();
               at(20000, [&] { ::type(line); });
               run(MIN);
             }).flash;
    };
    const auto page = [&](Flash was, const std::string &text) {
      return power(was, [&] {
               board(band);
               run(20000);
               String err;
               CHECK(foxDevice().saveConfigText(text.c_str(), err));
             }).flash;
    };
    const struct {
      const char *what;
      std::function<Flash()> reset;
    } rows[] = {{"config.txt deleted", [&] { Flash is = before; is.files.erase("/config.txt"); return is; }},
                {"config.txt emptied", [&] { Flash is = before; is.files["/config.txt"] = "\r\n"; return is; }},
                {"the default copied to the drive", [&] { Flash is = before; is.files["/config.txt"] = def; return is; }},
                {"the default saved on the page", [&] { return page(before, def); }}};
    for (const auto &row : rows)
      for (int n = 1; n <= 3; n++) {
        scene = std::string(row.what) + on + ", " + std::to_string(n) + " start(s), then the update";
        const ShimFiles after = {{"/config.txt", def}, {"/config.old", old}};
        f = starts(row.reset(), n, band, silent);
        CHECK(f.files == after);
        f = update(f, band);
        CHECK((f.files == ShimFiles{{"/config.old", old}}));
        CHECK(starts(f, 2, band, silent).files == after);
      }
    // The same without a reset: a fox with the default that was allowed to transmit for a
    // while.
    scene = "txenable on, and off again" + on;
    f = type(drive(def), "txenable on");
    CHECK(f.files["/config.txt"] != def);
    f = starts(f, 1, band, [] { CHECK(config.txEnable && !ons.empty() == FIELD); });
    f = type(f, "txenable off");
    CHECK(f.files["/config.txt"] == def);
    f = starts(update(starts(f, 1, band, silent), band), 1, band, silent);
    CHECK(f.files["/config.txt"] == def && !f.files.count("/config.bak"));

    // Saved by the fox itself, and the trigger before the next start. 'saves': lines typed on
    // the serial port, or texts saved on the page. 'call': who is on the air after the update.
    const auto settings = [&](const char *call, bool tx) {
      return conf(band, [=](Config &c) {
        c.idCallsign = call;
        c.payload = "id\nwait 3\n";
        c.txEnable = tx;
      });
    };
    const std::string off = settings("ON1OLD", false), next = settings("ON2NEXT", true), nextOff = settings("ON2NEXT", false);
    const std::string defOn = saves(drive(def), band, {"txenable on"}).files["/config.txt"];
    const struct {
      const char *what;
      std::string from;
      std::vector<std::string> saves;
      std::string last;
      const char *call;
    } saved[] = {{"txenable off", old, {"txenable off"}, off, nullptr},
                 {"saved on the page with transmitting off", old, {off}, off, nullptr},
                 {"other settings saved on the page, then txenable off", old, {next, "txenable off"}, nextOff, nullptr},
                 {"other settings saved on the page", old, {next}, next, "ON2NEXT"},
                 {"txenable off, and on again", old, {"txenable off", "txenable on"}, old, "ON1OLD"},
                 {"txenable on, on a fox that was silent", off, {"txenable on"}, old, "ON1OLD"},
                 {"the default saved on the page", old, {def}, def, nullptr},
                 {"txenable off, which makes it the default", defOn, {"txenable off"}, def, nullptr}};
    for (const auto &row : saved)
      for (bool readOnly : {false, true}) {
        scene = std::string(row.what) + on + (readOnly ? ", config.txt read-only" : "") + ", then the update before the next start";
        f = starts(drive(row.from), 1, band, [] {});
        if (readOnly)
          f.readOnly = {"/config.txt"};
        f = saves(f, band, row.saves);
        ShimFiles after = {{"/config.txt", row.last}};
        if (row.last != def)
          after["/config.bak"] = row.last;
        if (row.last == def || readOnly) // (a read-only file can only be renamed)
          after["/config.old"] = row.from;
        CHECK(f.files == after);
        f = update(f, band);
        f = row.call ? starts(f, 1, band, [&] { onTheAir(row.call); }) : starts(f, 2, band, silent);
        CHECK(f.files == after);
      }
    // A drive with just enough room for the save, and with one cluster less.
    for (int less : {0, 1}) {
      scene = "txenable off on a nearly full drive" + on;
      f = starts(drive(old), 1, band, sends);
      const long need = (long)(off.size() + 511) / 512;
      f.files["/song.wav"] = std::string(200 * 512, 'x');
      f.clusters = 200 + (long)(old.size() + 511) / 512 * 2 + need - less;
      f = saves(f, band, {"txenable off"});
      CHECK(f.files["/config.txt"] == (less ? old : off) && f.files["/config.bak"] == f.files["/config.txt"]);
      if (!less)
        CHECK(starts(update(f, band), 1, band, silent).files["/config.txt"] == off);
    }
  }
  // The other band, and back, on a board without the strap for 80 m.
  const struct {
    const char *command, *kept, *freq;
    BandMode from, to;
    unsigned long long tuned; // in 0.01 Hz
  } rows[] = {{"force80M", "/config-2m.old", "3.580", BAND_2M, BAND_80M, 358000000ULL}, {"unforce80M", "/config-80m.old", "145.450", BAND_80M, BAND_2M, 14545000000ULL}};
  for (const auto &row : rows) {
    const std::string old = conf(row.from, [](Config &c) {
      c.idCallsign = "ON1OLD";
      c.payload = "id\nwait 3\n";
    });
    const std::string def = configDefaultText(row.to).c_str();
    scene = std::string(row.command) + ", then the update";
    Flash f = drive(old);
    if (row.from == BAND_80M)
      f.files["/force80.flag"] = "force80";
    f = starts(f, 1, BAND_2M, [&] {
      CHECK(bandDetected() == row.from);
      onTheAir("ON1OLD");
    });
    CHECK(f.files["/config.bak"] == old);
    End e = power(f, [&] {
      plug();
      at(20000, [&] { type(row.command); });
      run(MIN);
    });
    CHECK(e.how == RESTART);
    ShimFiles kept = {{row.kept, old}, {"/config.old", old}};
    if (row.to == BAND_80M)
      kept["/force80.flag"] = "force80";
    CHECK(e.flash.files == kept);
    const auto stays = [&] {
      CHECK(bandDetected() == row.to && config.fmFreq == row.freq && rfHwTunedCentiHz() == row.tuned && !config.txEnable);
      CHECK(ons.empty() && carrierMs(0, 6 * MIN) == 0 && ledGetState() != LED_ERROR);
    };
    f = update(starts(e.flash, 2, BAND_2M, stays), BAND_2M);
    CHECK(f.files == kept);
    kept["/config.txt"] = def;
    CHECK(starts(f, 2, BAND_2M, stays).files == kept);
  }
}

// A config.txt that the fox read and refused, and then the word in config.txt. What comes
// back is the last configuration that worked, not the refused one (refusedEdit). But when the
// refused one had transmitting off, that put the fox back on the air (2.0.0-rc.20). It is to
// stay silent then, with the frequency and the callsign that worked.
static void refusedThenUpdate() {
  for (BandMode band : {BAND_2M, BAND_80M}) {
    const std::string on = std::string(", ") + bandName(band), freq = band == BAND_80M ? "3.580" : "145.450", def = configDefaultText(band).c_str();
    typedef std::function<void(Config &)> Edit;
    const auto settings = [&](bool tx, const Edit &edit) {
      return conf(band, [&](Config &c) {
        c.idCallsign = "ON1GOOD";
        c.payload = "id\nwait 3\n";
        c.txEnable = tx;
        edit(c);
      });
    };
    const Edit nothing = [](Config &) {}, outside = [](Config &c) { c.fmFreq = "433.500"; }, bare = [](Config &c) { c.payload = ""; };
    const std::string good = settings(true, nothing), quiet = settings(false, nothing);
    const std::string refusedOn = settings(true, outside), refusedOff = settings(false, outside);
    const auto put = [](Flash f, const std::string &text) {
      f.files["/config.txt"] = text;
      return f;
    };
    const auto sends = [] { onTheAir("ON1GOOD"); };
    const auto refuses = [] { CHECK(ons.empty()); };
    const auto off = [] { CHECK(ons.empty() && carrierMs(0, 6 * MIN) == 0 && !config.txEnable && ledGetState() != LED_ERROR); };
    const auto silent = [&] {
      off();
      CHECK(config.fmFreq == freq.c_str() && config.idCallsign == "ON1GOOD");
    };
    const Flash was = starts(drive(good), 1, band, sends);

    // Everything that start-up refuses a config.txt for. config.bak stays as it is, to the byte.
    const struct {
      const char *what;
      Edit edit;
      size_t more; // bytes of comment
    } ways[] = {{"its frequency", outside, 0},
                {"a frequency in its list", [&](Config &c) { c.fmFreqList = (freq + ",433.500").c_str(); }, 0},
                {"a frequency in its payload", [](Config &c) { c.payload = "id\nfreq 433.500\nwait 3\n"; }, 0},
                {"its correction", [](Config &c) { c.txOffsetHz = "5001"; }, 0},
                {"no payload", bare, 0},
                {"more than 16 KB", nothing, 16384}};
    for (const auto &way : ways)
      for (bool tx : {false, true})
        for (int n : {1, 3}) {
          if (band == BAND_80M && has(way.what, "correction"))
            continue; // (2 m only)
          scene = std::string("refused for ") + way.what + (tx ? ", transmitting on" : ", transmitting off") + on + ", " + std::to_string(n) + " start(s), then the update";
          const std::string text = settings(tx, way.edit) + std::string(way.more, '#'), back = tx ? good : quiet;
          Flash f = starts(put(was, text), n, band, refuses);
          CHECK((f.files == ShimFiles{{"/config.txt", text}, {"/config.bak", good}}));
          f = update(f, band);
          CHECK((f.files == ShimFiles{{"/config.txt", back}, {"/config.bak", good}}));
          f = tx ? starts(f, 1, band, sends) : starts(f, 2, band, silent);
          CHECK((f.files == ShimFiles{{"/config.txt", back}, {"/config.bak", back}}));
          if (!tx) // and the update after that
            CHECK(starts(update(f, band), 1, band, silent).files == f.files);
        }

    // Several files, each with a start: the last one that mentions transmitting counts.
    const struct {
      const char *what;
      std::vector<std::string> texts;
      std::string bak, back; // config.bak before the update, config.txt after it
    } rows[] = {{"refused with transmitting off, then refused with it on", {refusedOff, refusedOn}, good, good},
                {"refused with transmitting on, then refused with it off", {refusedOn, refusedOff}, good, quiet},
                {"a mistyped trigger", {"firmwareupdat\n"}, good, good},
                {"refused with transmitting off, then a mistyped trigger", {refusedOff, "firmwareupdat\n"}, good, quiet},
                {"refused with transmitting off, then the settings that worked", {refusedOff, good}, good, good},
                {"settings with transmitting off, then refused with it on", {quiet, refusedOn}, quiet, quiet}};
    for (const auto &row : rows) {
      scene = row.what + on + ", then the update";
      Flash f = was;
      for (const std::string &text : row.texts)
        f = starts(put(f, text), 1, band, [] {});
      CHECK((f.files == ShimFiles{{"/config.txt", row.texts.back()}, {"/config.bak", row.bak}}));
      f = update(f, band);
      CHECK(f.files["/config.txt"] == row.back);
      starts(f, 1, band, row.back == good ? std::function<void()>(sends) : silent);
    }

    // Saved by the fox itself on top of a refused file, and the update before or after the next
    // start. "txenable off" is saved in the refused file, which does not become config.bak.
    const std::string next = conf(band, [](Config &c) {
      c.idCallsign = "ON2NEXT";
      c.payload = "id\nwait 3\n";
    });
    const struct {
      const char *what;
      std::string from, save, last, bak, back;
      std::function<void()> look;
    } saved[] = {{"txenable off", refusedOn, "txenable off", refusedOff, good, quiet, silent},
                 {"txenable off, which it had", refusedOff, "txenable off", refusedOff, good, quiet, silent},
                 {"txenable off, without a payload", settings(true, bare), "txenable off", settings(false, bare), good, quiet, silent},
                 {"txenable on, which is not saved", refusedOff, "txenable on", refusedOff, good, quiet, silent},
                 {"other settings on the page", refusedOff, next, next, next, next, [] { onTheAir("ON2NEXT"); }}};
    for (const auto &row : saved)
      for (int n : {0, 1})
        for (bool readOnly : {false, true}) {
          scene = std::string("on a refused config.txt") + (readOnly ? ", read-only" : "") + ": " + row.what + on + ", " + std::to_string(n) + " start(s), then the update";
          Flash f = put(was, row.from);
          if (readOnly)
            f.readOnly = {"/config.txt"};
          f = starts(saves(f, band, {row.save}), n, band, [] {});
          ShimFiles after = {{"/config.txt", row.last}, {"/config.bak", row.bak}};
          if (readOnly && row.save == next) // (as over any read-only config.txt, resetThenUpdate)
            after["/config.old"] = row.from;
          CHECK(f.files == after);
          f = update(f, band);
          CHECK(f.files["/config.txt"] == row.back);
          starts(f, 1, band, row.look);
        }

    // The last settings that worked are from firmware 1.x, without "txEnable": such a fox
    // transmits. Or they are the default, allowed to transmit. Or they almost fill the 16 KB
    // of a config.txt. Or they had it off. All of them come back as the owner wrote them, but
    // for that one line.
    std::string old = good, oldOff = quiet, large = "# mine\n" + good;
    old.replace(old.find("txEnable: true\n"), 15, "");
    oldOff = old;
    oldOff.insert(oldOff.find("payload: |\n"), "txEnable: false\n");
    while (large.size() < 16370)
      large += "  wait 1\n";
    std::string largeOff = large;
    largeOff.replace(largeOff.find("txEnable: true\n"), 15, "txEnable: false\n");
    const std::string defOn = saves(drive(def), band, {"txenable on"}).files["/config.txt"], mine = "# mine\n" + quiet;
    const struct {
      const char *what;
      std::string worked, back;
    } kinds[] = {{"settings from firmware 1.x", old, oldOff}, {"the default, transmitting on", defOn, def}, {"settings of almost 16 KB", large, largeOff}, {"settings with transmitting off", mine, mine}};
    for (const auto &kind : kinds) {
      scene = std::string("refused with transmitting off, after ") + kind.what + on;
      Flash f = starts(drive(kind.worked), 1, band, [&] { CHECK(config.txEnable == (kind.worked != mine)); });
      f = starts(put(f, refusedOff), 1, band, refuses);
      CHECK(f.files["/config.bak"] == kind.worked);
      f = update(f, band);
      CHECK(f.files["/config.txt"] == kind.back);
      starts(f, 2, band, kind.worked == defOn ? std::function<void()>(off) : silent);
    }
    // There are none: the default, with "txenable off" as without it.
    Flash f;
    for (bool typed : {false, true}) {
      scene = std::string("refused with transmitting ") + (typed ? "on, then txenable off" : "off") + ", and nothing before it" + on;
      f = starts(drive(typed ? refusedOn : refusedOff), 1, band, refuses);
      if (typed)
        f = saves(f, band, {"txenable off"});
      CHECK((f.files == ShimFiles{{"/config.txt", refusedOff}}));
      f = update(f, band);
      CHECK(f.files.empty());
      CHECK((starts(f, 1, band, off).files == ShimFiles{{"/config.txt", def}}));
    }

    // The other trigger leaves config.txt alone: refused before, refused after.
    scene = "refused with transmitting off, then firmwareupdate.txt" + on;
    const Flash refused = starts(put(was, refusedOff), 1, band, refuses);
    f = refused;
    f.files["/firmwareupdate.txt"] = "";
    End e = power(f, [&] {
      board(band);
      run(MIN);
    });
    CHECK(e.how == UPDATE_MODE && e.flash.files == refused.files);
    starts(e.flash, 1, band, refuses);

    // A full drive: the fox still knows, and when there is room for the settings again they
    // come back with transmitting off.
    scene = "refused with transmitting off, on a full drive" + on;
    f = put(was, refusedOff);
    f.files["/song.wav"] = std::string(200 * 512, 'x');
    f.clusters = 0;
    for (auto &file : f.files)
      f.clusters += (long)((file.second.size() + 511) / 512);
    f = starts(f, 1, band, refuses);
    f = put(f, "firmwareupdate" + std::string(refusedOff.size() - 14, '\n')); // as large as it was
    f = starts(f, 2, band, refuses);
    CHECK(f.files["/config.bak"] == good && !f.files.count("/config.new"));
    f.files.erase("/song.wav");
    f = update(f, band);
    CHECK((f.files == ShimFiles{{"/config.txt", quiet}, {"/config.bak", good}}));
    starts(f, 1, band, silent);

    // "txenable off" typed while the fox cannot clear the trigger: config.txt then has no
    // payload, and is refused for that. The settings, which are in config.bak only, are put
    // aside: a save on the page after it does not replace them.
    for (bool page : {false, true}) {
      scene = std::string("txenable off on a trigger that stays") + (page ? ", then other settings on the page" : "") + on;
      f = put(was, "firmwareupdate");
      f.readOnly = {"/config.txt"};
      f = power(f, [&] {
            board(band);
            at(45000, plug); // (without its settings the fox gives the drive to a computer after a while)
            at(50000, [] { type("txenable off"); });
            if (page)
              at(53000, [&] {
                String err;
                CHECK(foxDevice().saveConfigText(next.c_str(), err));
              });
            run(MIN);
          }).flash;
      const std::string text = f.files["/config.txt"];
      CHECK(page ? text == next : has(text, "txEnable: false"));
      CHECK((f.files == ShimFiles{{"/config.txt", text}, {"/config.bak", text}, {"/config.old", "firmwareupdate"}, {"/config-1.old", good}}));
      f = update(starts(f, 1, band, [] {}), band);
      CHECK(f.files["/config.txt"] == text && f.files["/config-1.old"] == good);
      starts(f, 1, band, page ? std::function<void()>([] { onTheAir("ON2NEXT"); }) : refuses);
    }

    // A reset after the refused file. The settings go to config.old, and from there back to
    // config.txt by hand: nothing of the refused file is left.
    scene = "refused with transmitting off, then a reset" + on;
    f = refused;
    f.files.erase("/config.txt");
    f = starts(f, 1, band, off);
    CHECK((f.files == ShimFiles{{"/config.txt", def}, {"/config.old", good}}));
    f = starts(put(f, good), 1, band, sends);
    starts(update(f, band), 1, band, sends);
  }
}

// "slot 3" on the serial port counts from that moment on, without a restart.
static void slotCommand() {
  scene = "slot 3";
  End e = power(drive(conf(BAND_2M, [](Config &) {})), [] {
    plug();
    at(20000, [] { type("slot 3"); });
    at(21000, [] {
      CHECK(has(said(), "ardfSlot -> 3") && schedulerSlot() == 3);
      mark();
      type("status");
    });
    at(22000, [] {
      CHECK(has(said(), "slot=3 cycleMin=5"));
      mark();
      type("slot 6");
      type("slot -1");
      type("slot x");
    });
    at(23000, [] {
      CHECK(countOf(said(), "slot: 0 (off) to 5") == 3 && schedulerSlot() == 3);
      pull();
    });
    run(9 * MIN);
    if (!FIELD)
      return;
    CHECK(!ons.empty() && ons[0] >= 2 * MIN && ons[0] <= 2 * MIN + LOOK);
    CHECK(carrierMs(2 * MIN, 3 * MIN) >= WHOLE && carrierMs(3 * MIN + 5, 7 * MIN) == 0 && carrierMs(7 * MIN, 8 * MIN) >= WHOLE);
  });
  // config.txt is not touched: the slot of the next start is the old one
  power(e.flash, [] {
    run(20000);
    CHECK(schedulerSlot() == 2);
  });
}

// A volume of 0 is no tone, not the loudest one.
static void volumeZero() {
  for (int volume : {0, 100}) {
    scene = "cwVolume: " + std::to_string(volume);
    power(drive(conf(BAND_2M, [&](Config &c) { c.cwVolume = volume; })), [&] {
      run(2 * MIN);
      if (!FIELD)
        return;
      CHECK(carrierMs(1 * MIN, 2 * MIN) >= WHOLE);
      CHECK(volume ? has(heard(1 * MIN, 2 * MIN), "MOE") : toneMs(0, 2 * MIN) == 0);
    });
  }
}

// What "bat" and "temp" send is what was measured.
static void readings() {
  struct Reading {
    double v;
    float t;
    const char *sent;
  };
  for (const Reading &r : {Reading{3.97, -2.0f, "B 4.0 V T -2 C"}, Reading{3.71, 24.6f, "B 3.7 V T 25 C"}, Reading{4.0, -0.3f, "B 4.0 V T 0 C"}, Reading{3.92, 9.7f, "B 3.9 V T 10 C"}}) {
    scene = std::string("readings: ") + r.sent;
    for (BandMode band : {BAND_2M, BAND_80M})
      power(drive(conf(band, [](Config &c) { c.payload = "bat\nwait 1\ntemp\nwait 60\n"; })), [&] {
        board(band);
        volts(r.v);
        shimTemp = r.t;
        run(2 * MIN);
        if (FIELD)
          CHECK(heard(1 * MIN, 2 * MIN) == r.sent);
      });
  }
}

// "repeat 1" is a loop with an "end" of its own.
static void nestedLoops() {
  scene = "repeat 1 inside repeat 2";
  auto nested = [](Config &c) {
    c.payload = "repeat 2\nrepeat 1\ncwmsg1\nend\nwait 5\ncwmsg2\nend\nwait 60\n";
    c.cwMessage1 = "A";
    c.cwMessage2 = "N";
  };
  power(drive(conf(BAND_2M, nested)), [] {
    run(2 * MIN);
    if (FIELD)
      CHECK(heard(1 * MIN, 2 * MIN) == "A NA N"); // (the second round follows the first at once)
  });
}

#if __has_include("ident.h")
// The provisioning bench gives the fox its serial number: on the serial port,
// once, in the flash behind the drive, and to USB from the next start on.
static std::string answer(const std::string &line) { // of the last command typed at mark()
  std::string s = said();
  size_t a = s.find(line + "\r\n");
  if (a == std::string::npos)
    return "(nothing)";
  a += line.size() + 2;
  return s.substr(a, s.find("\r\n", a) - a);
}
static void identity() {
  const char *const CHIP = "E660000000000000";
  auto ask = [](unsigned long t, const std::string &line, const std::string &want) {
    at(t, [=] {
      mark();
      type(line);
    });
    at(t + 100, [=] {
      if (answer(line) != want)
        std::cerr << "  " << line << " -> " << answer(line) << "\n";
      CHECK(answer(line) == want);
    });
  };
  std::string cfg = conf(BAND_2M, [](Config &) {});
  scene = "a new fox gets its serial number";
  End e = power(drive(cfg), [&] {
    plug();
    at(1, [&] { CHECK(USB.begun && !USB.lateSerial && USB.asked() == CHIP); });
    ask(20000, "!id", "!id none");
    ask(20200, "!id clear", "!id none");
    ask(20400, "!id set sfx-00001", "!id SFX-00001");
    ask(20600, "!id", "!id SFX-00001");
    ask(20800, "!id set SFX-00002", "!err id already set: !id clear first");
    ask(21000, "!id set SFX-00001", "!err id already set: !id clear first");
    ask(21200, "!id serial", "!err id, id set <serial>, id clear");
    ask(21400, "!id band 80m", "!err id, id set <serial>, id clear");
    at(22000, [] {
      mark();
      type("status");
    });
    at(22100, [&] {
      CHECK(has(said(), "SmartFOX " SMARTFOX_VERSION "\r\nserial:  SFX-00001\r\nchip:    E660000000000000\r\nband:    2m\r\nrf:      "));
      CHECK(USB.asked() == CHIP && !USB.lateSerial); // the computer was told this one, until the next start
    });
    at(23000, [] { type("reboot"); });
    run(MIN);
  });
  CHECK(e.how == RESTART);
  scene = "the next start";
  auto still = [&](const Flash &f, BandMode band, const char *serial, const std::string &then) {
    return power(f, [&] {
      board(band);
      plug();
      at(1, [&] { CHECK(USB.begun && !USB.lateSerial && USB.asked() == (serial ? serial : CHIP)); });
      ask(20000, "!id", serial ? std::string("!id ") + serial : "!id none");
      at(21000, [] {
        mark();
        type("status");
      });
      at(21100, [&] {
        CHECK(has(said(), std::string("serial:  ") + (serial ? serial : "none") + "\r\nchip:    " + CHIP + "\r\nband:    " + (band == BAND_80M ? "80m" : "2m") + "\r\n"));
      });
      at(22000, [&] { type(then); });
      run(MIN);
    });
  };
  // Everything that erases or replaces the drive or its config.txt leaves it.
  e = still(e.flash, BAND_2M, "SFX-00001", "formatdisk yes");
  CHECK(e.how == RESTART && !e.flash.files.count("/config.txt"));
  scene = "after formatdisk";
  e = still(e.flash, BAND_2M, "SFX-00001", "reboot");
  scene = "after a restored config.txt, on an 80 m board";
  e.flash.files["/config.bak"] = conf(BAND_80M, [](Config &) {});
  e.flash.files["/config.txt"] = "firmwareupdate";
  e = power(e.flash, [] { run(MIN); });
  CHECK(e.how == UPDATE_MODE);
  e = still(e.flash, BAND_80M, "SFX-00001", "!id clear");
  CHECK(e.how == RAN);
  scene = "after !id clear";
  e = still(e.flash, BAND_2M, nullptr, "!id set ABCDEFGHIJKLMNOPQRSTUVW9");
  scene = "24 characters";
  still(e.flash, BAND_2M, "ABCDEFGHIJKLMNOPQRSTUVW9", "reboot");
  // The band is the strap on GP17 or force80.flag; nothing that is typed as an
  // identity changes it, and the number is no part of a file.
  for (auto &f : e.flash.files)
    CHECK(!has(f.second, "SFX-00001") && !has(f.second, "ABCDEFGHIJKL"));

  // The rules, one by one, and a flash that does not take it.
  scene = "the rules for a serial number";
  power(Flash(), [] {
    identBegin();
    struct Wrong {
      std::string s;
      const char *why;
    };
    for (const Wrong &w : {Wrong{"", "1 to 24 characters"}, Wrong{std::string(25, 'A'), "1 to 24 characters"}, Wrong{"SFX_00001", "only A-Z, 0-9 and -"}, Wrong{"SFX 00001", "only A-Z, 0-9 and -"},
                           Wrong{"SFX-00001!", "only A-Z, 0-9 and -"}, Wrong{"SFX\"1", "only A-Z, 0-9 and -"}, Wrong{"SFX-\xc3\x89", "only A-Z, 0-9 and -"}, Wrong{"@[`{/:", "only A-Z, 0-9 and -"}}) {
      const char *why = identSet(w.s.c_str());
      CHECK(why && std::string(why) == w.why && !identSerial()[0] && shimSector.erases == 0);
    }
    shimSector.dead = true;
    const char *why = identSet("SFX-00001");
    CHECK(why && std::string(why) == "flash write failed" && !identSerial()[0]);
    shimSector.dead = false;
    CHECK(!identSet("a-1") && std::string(identSerial()) == "A-1" && shimSector.erases == 1);
    shimSector.dead = true;
    CHECK(!identClear() && std::string(identSerial()) == "A-1"); // still there, and it says so
    shimSector.dead = false;
    // What is in the sector is "RFG1", the length, the characters, a check
    // byte. One bit wrong anywhere in it: no serial number, rather than
    // another one.
    ShimSector good = shimSector;
    CHECK(!memcmp(good.b, "RFG1\x03" "A-1", 8) && good.b[9] == 0xFF);
    for (int bit = 0; bit < 9 * 8; bit++) {
      shimSector = good;
      shimSector.b[bit / 8] ^= (uint8_t)(1 << (bit % 8));
      identBegin();
      CHECK(!identSerial()[0]);
    }
    shimSector = good;
    identBegin();
    CHECK(std::string(identSerial()) == "A-1" && identClear() && !identSerial()[0]);
    for (int i = 0; i < 4096; i++)
      if (shimSector.b[i] != 0xFF) {
        CHECK(!"erased again");
        break;
      }
  });
}
#endif

int main() {
  score = (Score *)mmap(nullptr, sizeof(Score), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  if (score == MAP_FAILED)
    return 1;
  new (score) Score{{0}, {0}};
  const struct {
    const char *name;
    void (*run)();
  } all[] = {{"firstSlot", firstSlot},
             {"driveWithTheComputer", driveWithTheComputer},
             {"computerInTheSlot", computerInTheSlot},
             {"tonesOnly", tonesOnly},
             {"lowBattery", lowBattery},
             {"keyDownBeforeMorse", keyDownBeforeMorse},
             {"emptyBattery", emptyBattery},
             {"errorPattern", errorPattern},
             {"commandsEndInTime", commandsEndInTime},
             {"typedMorse", typedMorse},
             {"typedPayload", typedPayload},
             {"typedOutsideTheSlot", typedOutsideTheSlot},
             {"armTypedAhead", armTypedAhead},
             {"songWithoutEnd", songWithoutEnd},
             {"soundAfterRefusedSong", soundAfterRefusedSong},
             {"morseAfterAFile", morseAfterAFile},
#if SMARTFOX_NET
             {"songWithoutEndUploaded", songWithoutEndUploaded},
#endif
             {"testWithoutRf", testWithoutRf},
             {"testKeepsFrequency", testKeepsFrequency},
             {"leavingWithTheCarrierOn", leavingWithTheCarrierOn},
             {"longMessage", longMessage},
             {"filesPutAside", filesPutAside},
             {"configBackup", configBackup},
             {"refusedEdit", refusedEdit},
             {"triggerThatStays", triggerThatStays},
             {"resetThenUpdate", resetThenUpdate},
             {"refusedThenUpdate", refusedThenUpdate},
             {"slotCommand", slotCommand},
             {"volumeZero", volumeZero},
             {"readings", readings},
#if __has_include("ident.h")
             {"identity", identity},
#endif
             {"nestedLoops", nestedLoops}};
  // Each on its own, all at the same time.
  std::vector<pid_t> pids;
  for (auto &one : all) {
    std::cout.flush();
    pid_t pid = fork();
    if (pid == 0) {
      scene = one.name;
      int before = score->checks;
      one.run();
      CHECK(score->checks > before);
      _exit(0);
    }
    pids.push_back(pid);
  }
  for (size_t i = 0; i < pids.size(); i++) {
    int st = 0;
    waitpid(pids[i], &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
      score->failures++;
      std::cerr << "FAIL " << all[i].name << " did not get to its end\n";
    }
  }
  std::cout << "whole firmware (" << VARIANT << "): " << score->checks << " checks, " << score->failures << " failed\n";
  return score->failures ? 1 : 0;
}

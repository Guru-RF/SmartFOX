// foxsim: the real web page and the real HTTP/API code (src/httpconn.cpp,
// src/api.cpp, ...) behind a TCP socket on this computer, with a simulated
// fox (simdevice.h). For looking at the page and for browser tests without
// hardware. Listens on 127.0.0.1 only. Synthetic data; nothing transmits.
//
//   foxsim [2m|80m] [port] [nosensors|fresh|rfbench|inhibit]    then open http://127.0.0.1:<port>/
// The regular firmware by default: RF tests on the Test page, its own
// transmitting held because a computer is there.
// "rfbench": the manual-RF bench firmware. "inhibit": the hard-inhibit bench
// firmware (cannot transmit, no RF tests).
// "fresh": first start of a new fox (2 m: its three demo audio files are there).
// "nosensors": battery and temperature have no valid reading (sent as null).
#include "api.h"
#include "demo_audio.h"
#include "httpconn.h"
#include "simdevice.h"
#include "web_assets.h"
#include <arpa/inet.h>
#include <chrono>
#include <cmath>
#include <csignal>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

unsigned long shimMillis = 0;
ShimSerial Serial;

int main(int argc, char **argv) {
  BandMode band = (argc > 1 && strcmp(argv[1], "80m") == 0) ? BAND_80M : BAND_2M;
  int port = argc > 2 ? atoi(argv[2]) : 8073;
  signal(SIGPIPE, SIG_IGN);

  SimDevice dev(band);
  if (argc > 3 && strcmp(argv[3], "nosensors") == 0) {
    dev.batV = NAN;
    dev.tempC = NAN;
  }
  // "rfbench": the manual-RF bench firmware (RF tests on the Test page).
  bool rfbench = argc > 3 && strcmp(argv[3], "rfbench") == 0;
  auto realMs = [] {
    return (unsigned long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  };
  shimMillis = realMs();
  bool inhibit = argc > 3 && strcmp(argv[3], "inhibit") == 0;
  if (rfbench)
    dev.rfBench();
  else if (inhibit)
    dev.rf = RF_HOLD_INHIBIT;
  else
    dev.rfField();
  // With "SAVED" in the environment: two saved payloads, one an RF test can
  // send and one it cannot (browser tests).
  if (getenv("FOXSIM_ID_MS"))
    dev.idPlayMs = strtoul(getenv("FOXSIM_ID_MS"), nullptr, 10);
  // A fox that takes this many percent of the time it worked out (browser tests).
  if (getenv("FOXSIM_SLOW_PCT"))
    dev.slowPct = (uint32_t)strtoul(getenv("FOXSIM_SLOW_PCT"), nullptr, 10);
  // The fox runs at this Morse speed (browser tests: at 5 wpm a message
  // takes long enough to lose the page, stop it or watch it).
  if (getenv("FOXSIM_WPM"))
    dev.cfg.cwWPM = atoi(getenv("FOXSIM_WPM"));
  // A full pass ends this many times sooner than the fox would take (browser tests).
  if (getenv("FOXSIM_FULLPASS_DIV"))
    dev.fullPassDiv = (uint32_t)strtoul(getenv("FOXSIM_FULLPASS_DIV"), nullptr, 10);
  if (dev.fullPassDiv < 1)
    dev.fullPassDiv = 1;
  // Payloads for the field-payload and full-pass browser tests.
  if (getenv("FOXSIM_FIELD")) {
    dev.presets["p04"] = presetEncode("Long pass", "cwmsg1\nwait 40\nid\nwait 35\ncwmsg1\n").c_str();
    dev.presets["p05"] = presetEncode("Much too long", "repeat 30\nwait 30\nend\nid\n").c_str();
    dev.presets["p07"] = presetEncode("Longer pass", "cwmsg1\nwait 200\nid\n").c_str();
    dev.presets["p06"] = presetEncode("Field only", band == BAND_80M ? "cwmsg1\nfreq 3.560\nid\n" : "signal\ncwmsg1\nring\nid\n").c_str();
  }
  if (getenv("FOXSIM_SAVED")) {
    dev.presets["p01"] = presetEncode("CW loop", "repeat 2\ncwmsg2\nwait 1\nend\nid\n").c_str();
    dev.presets["p02"] = presetEncode("With a file", "signal\nplay gone.wav\nid\n").c_str();
    dev.presets["p03"] = presetEncode("With a tune", "signal\nplay nokia.rtttl\nid\n").c_str();
  }
  // The demo files on the drive of any 2 m simulator, and next to them
  // files that are not what their names say, as a drive filled over USB
  // can hold them (browser tests of "Play" on the Audio files page).
  if (getenv("FOXSIM_DEMO") && band == BAND_2M) {
    for (size_t i = 0; i < DEMO_FILE_COUNT; i++)
      dev.files[DEMO_FILES[i].name] = std::string((const char *)DEMO_FILES[i].data, DEMO_FILES[i].size);
    std::string wav = dev.files["demo.wav"], mod = dev.files["demo.mod"];
    dev.files["junk.wav"] = std::string(3000, 'x');
    dev.files["stereo.wav"] = wav;
    dev.files["stereo.wav"][22] = 2;
    dev.files["slow.wav"] = wav; // 4000 Hz: below what a browser has to play
    dev.files["slow.wav"][24] = (char)0xA0;
    dev.files["slow.wav"][25] = 0x0F;
    dev.files["cut.mod"] = mod.substr(0, 1200);
    dev.files["junk.mod"] = std::string(3000, 'x');
    dev.files["junk.rtttl"] = "this is no tune";
  }
  // A file that takes longer than the fox waits for a page (browser tests
  // of "Transmit" on the Audio files page): 9 s of tone, 8 kHz.
  if (getenv("FOXSIM_LONG") && band == BAND_2M) {
    std::string pcm;
    for (int i = 0; i < 9 * 8000; i++) {
      int16_t v = (int16_t)(9000 * std::sin(i * 0.5));
      pcm.append((const char *)&v, 2);
    }
    auto u32 = [](uint32_t v) { return std::string((const char *)&v, 4); };
    auto u16 = [](uint16_t v) { return std::string((const char *)&v, 2); };
    uint32_t n = (uint32_t)pcm.size();
    dev.files["long.wav"] = "RIFF" + u32(36 + n) + "WAVEfmt " + u32(16) + u16(1) + u16(1) + u32(8000) + u32(16000) + u16(2) + u16(16) + "data" + u32(n) + pcm;
  }
  // The audio files of a directory on the drive (browser tests with the
  // repository's own tunes and MODs: FOXSIM_DATA=data), and the free
  // memory the fox's MOD check sees (FOXSIM_FREE, bytes).
  if (getenv("FOXSIM_DATA") && band == BAND_2M) {
    for (const char *n : {"elysium.mod", "musiklinjen.mod", "doom-map.rtttl", "mario.rtttl"}) {
      FILE *f = fopen((std::string(getenv("FOXSIM_DATA")) + "/" + n).c_str(), "rb");
      if (!f)
        continue;
      std::string d;
      char buf[4096];
      size_t got;
      while ((got = fread(buf, 1, sizeof(buf), f)) > 0)
        d.append(buf, got);
      fclose(f);
      dev.files[n] = d;
    }
  }
  if (getenv("FOXSIM_FREE"))
    SimDevice::simFreeHeapRef() = (uint32_t)strtoul(getenv("FOXSIM_FREE"), nullptr, 10);
  // (2.0.0-rc.19) only the manual-RF bench firmware plays a MOD from the drive with the transmitter on
  SimDevice::simModFromDriveRef() = rfbench;
  // "fresh": a fox whose drive was just made - on 2 m with the demo files.
  bool fresh = argc > 3 && strcmp(argv[3], "fresh") == 0;
  if (fresh && band == BAND_2M) {
    for (size_t i = 0; i < DEMO_FILE_COUNT; i++)
      dev.files[DEMO_FILES[i].name] = std::string((const char *)DEMO_FILES[i].data, DEMO_FILES[i].size);
  } else if (band == BAND_2M) {
    dev.files["nokia.rtttl"] = "Nokia:d=4,o=5,b=180:8e6,8d6,f#,g#,8c#6,8b,d,e,8b,8a,c#,e,2a";
    dev.files["notes.txt"] = "not an audio file";
  }
  HttpPolicy policy;
  httpPolicyHosts(policy, band == BAND_80M); // what the fox itself answers to
  policy.hosts.push_back("127.0.0.1");
  policy.hosts.push_back("localhost");
  policy.port = port;
  policy.token = "simtoken00000000";
  WebPage page{WEB_INDEX_GZ, WEB_INDEX_GZ_LEN, WEB_ETAG, WEB_FAVICON, WEB_FAVICON_LEN, WEB_FAVICON_ETAG};
  FoxApi api(dev, page, policy.token);

  int ls = socket(AF_INET, SOCK_STREAM, 0);
  int one = 1;
  setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons((uint16_t)port);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(ls, (sockaddr *)&a, sizeof(a)) != 0 || listen(ls, 8) != 0) {
    perror("listen");
    return 1;
  }
  printf("foxsim %s on http://127.0.0.1:%d/\n", band == BAND_80M ? "80m" : "2m", port);
  fflush(stdout);

  for (;;) {
    int s = accept(ls, nullptr, nullptr);
    if (s < 0)
      continue;
    // One connection at a time: a socket the browser opened in advance and
    // sends nothing on must not hold up the real requests behind it.
    timeval tv{0, 300000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    shimMillis = realMs(); // RF tests run on real time, by the real policy
    dev.tick();
    // a test without RF "runs" for a moment, then ends
    if (!dev.testKind.empty() && !dev.testWithRf) {
      if (dev.testLeftMs <= 2000)
        dev.stopTest();
      else
        dev.testLeftMs -= 2000;
    }
    HttpConn c(api, policy);
    uint8_t buf[1460];
    while (!c.replying()) {
      ssize_t n = recv(s, buf, sizeof(buf), 0);
      if (n <= 0)
        break;
      c.feed(buf, (size_t)n);
    }
    if (c.replying()) {
      size_t n;
      while ((n = c.pull(buf, sizeof(buf))) > 0)
        if (send(s, buf, n, 0) < 0)
          break;
    } else {
      c.closed();
    }
    shutdown(s, SHUT_WR);
    close(s);
  }
}

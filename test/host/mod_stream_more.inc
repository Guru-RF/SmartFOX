// Part of mod_stream_tests.cpp: what only the player of 2.0.0-rc.19 can be
// asked (not built for the "before" run).
namespace more {

// How this build plays from the drive: with the transmitter on where the
// firmware does that (SMARTFOX_MOD_STREAM_RF=1), else in a test without RF.
static const bool withRf = SMARTFOX_MOD_STREAM_RF;
static void playFromDrive(const char *path) {
  mayRadiate = withRf;
  out.clear();
  playMOD(path);
  mayRadiate = false;
}
static bool prefixOf(const std::vector<int16_t> &part, const std::vector<int16_t> &whole) {
  return part.size() <= whole.size() && std::equal(part.begin(), part.end(), whole.begin());
}

// How often the gate is looked at while the length of this song is counted
// (2.0.0-rc.20): the library asks every 32 ticks of the song.
static long looksInCount(const std::string &file) {
  static long n;
  n = 0;
  std::string d = file;
  if (micromod_initialise((signed char *)&d[0], 22050) < 0)
    return -1;
  micromod_calculate_song_duration((long)MOD_MAX_SECONDS * 22050, []() -> long {
    n++;
    return 0;
  });
  return n;
}

// After section 1 of main(): the play of musiklinjen.mod that just ended.
static void witness(const std::vector<int16_t> &musRef) {
  const ModPlayStats &s = modLastStats();
  CHECK(s.any && s.fromDrive && s.end == PLAYED_EOF && s.fault == 0 && s.samples == musRef.size() && s.samplesTotal == musRef.size());
  CHECK(s.fileBytes == 184930 && s.ramSamples + s.driveSamples == 137766 && s.driveInstruments > 0);
  CHECK(s.heapBytes <= 150000 && arena.peakUsed <= LIVE_WEB + 150000);
  CHECK(s.reads > 0 && s.worstBlock <= 8 && s.worstWindow <= 40 && s.underruns == 0);
  CHECK(sinkDeep == 1 && sinkPlain == 0); // the sink's larger buffer
  ModTrace t;
  CHECK(modTestTrace("/musiklinjen.mod", 0, t));
  // what the patterns said it would read is what it read
  CHECK(t.reads == s.reads && t.hits == s.hits && t.worstBlock == s.worstBlock && t.worstWindow == s.worstWindow);
  std::cout << "     of its 137,766 bytes of samples " << s.ramSamples << " in memory and " << s.driveSamples << " on the drive (" << s.driveInstruments << " instruments); memory taken "
            << s.heapBytes << " bytes (150,000 is the most)\n";
  std::cout << "     sectors read " << s.reads << ", found in the cache " << s.hits << "; most in one block of 128 samples " << s.worstBlock << ", in 16 blocks " << s.worstWindow
            << " (told before from the patterns: " << t.worstBlock << " and " << t.worstWindow << ")\n";
}

// ------------------------------------------------------------ MODs made here
struct Smp {
  int len = 0, loopStart = 0, loopLen = 0, vol = 64;
};
struct Cell {
  int period = 0, ins = 0, fx = 0, param = 0;
};
// A MOD of 'channels' channels (4, 6, 8, 16), with the samples 'smp' (noise)
// and the cells cell(pattern, row, channel).
static std::string makeMod(int channels, int patterns, const std::vector<Smp> &smp, const std::function<Cell(int, int, int)> &cell, int songLen = 0) {
  std::string d(1084, '\0');
  memcpy(&d[0], "made for a test", 15);
  for (size_t i = 0; i < smp.size() && i < 31; i++) {
    size_t h = 20 + i * 30;
    d[h + 22] = (char)((smp[i].len / 2) >> 8);
    d[h + 23] = (char)((smp[i].len / 2) & 0xFF);
    d[h + 25] = (char)smp[i].vol;
    d[h + 26] = (char)((smp[i].loopStart / 2) >> 8);
    d[h + 27] = (char)((smp[i].loopStart / 2) & 0xFF);
    d[h + 28] = (char)((smp[i].loopLen / 2) >> 8);
    d[h + 29] = (char)((smp[i].loopLen / 2) & 0xFF);
  }
  d[950] = (char)(songLen ? songLen : patterns);
  for (int i = 0; i < (songLen ? songLen : patterns); i++)
    d[952 + i] = (char)(i % patterns);
  if (channels == 4)
    memcpy(&d[1080], "M.K.", 4);
  else if (channels < 10) {
    d[1080] = (char)('0' + channels);
    memcpy(&d[1081], "CHN", 3);
  } else {
    d[1080] = (char)('0' + channels / 10);
    d[1081] = (char)('0' + channels % 10);
    memcpy(&d[1082], "CH", 2);
  }
  for (int p = 0; p < patterns; p++)
    for (int r = 0; r < 64; r++)
      for (int c = 0; c < channels; c++) {
        Cell x = cell(p, r, c);
        d += (char)((x.ins & 0xF0) | ((x.period >> 8) & 0x0F));
        d += (char)(x.period & 0xFF);
        d += (char)(((x.ins & 0x0F) << 4) | (x.fx & 0x0F));
        d += (char)x.param;
      }
  uint32_t seed = 12345;
  for (auto &s : smp)
    for (int i = 0; i < s.len; i++) {
      seed = seed * 1664525u + 1013904223u;
      d += (char)(seed >> 24);
    }
  return d;
}

// The worst a file can ask of the drive: 16 channels, the fastest ticks
// (speed 1, tempo 255: 216 samples a tick), on every row every channel
// starts another large looped sample at another place (9xx) at the highest
// pitch, retriggered (E9x) or with a short loop across a sector's edge.
static std::string thrashMod(int channels) {
  std::vector<Smp> smp;
  for (int i = 0; i < 8; i++)
    smp.push_back({16000 + i * 2000, i % 2 ? 1000 : 510, i % 2 ? 14000 : 6, 64}); // long loops, and loops of 6 bytes across the edge at 512
  return makeMod(channels, 2, smp, [channels](int p, int r, int c) {
    Cell x;
    if (p == 0 && r == 0 && c == 0)
      return Cell{113, 1, 0xF, 1}; // speed 1
    if (p == 0 && r == 0 && c == 1)
      return Cell{113, 2, 0xF, 255}; // tempo 255
    x.ins = 1 + (r + c * 3 + p) % 8;
    x.period = (r + c) % 3 == 0 ? 28 : (r + c) % 3 == 1 ? 113 : 226; // (28: the highest pitch the player takes)
    if ((r + c) % 4 == 0) {
      x.fx = 0xE;
      x.param = 0x91; // retrigger every tick
    } else {
      x.fx = 0x9;
      x.param = (r * 7 + c * 13 + p * 29) % 60; // sample offset, in 256 bytes
    }
    (void)channels;
    return x;
  });
}

static void all(const std::string &dir, const char **names, int nNames, std::map<std::string, std::vector<int16_t>> &ref) {
  (void)dir;
  const std::vector<int16_t> &musRef = ref["musiklinjen"];

  // ---- 4. every MOD of the repository played from the drive: with every sample on the drive, and with the plan
  std::cout << "---- every MOD of data/, from the drive, against the unchanged decoder\n";
  unsigned long long compared = 0;
  for (int force : {1, 2}) {
    for (int k = 0; k < nNames; k++) {
      std::string path = std::string("/") + names[k] + ".mod";
      fresh();
      modTestForce = force;
      size_t live0 = arena.live;
      playFromDrive(path.c_str());
      const ModPlayStats s = modLastStats();
      bool same = lastEnd == PLAYED_EOF && out == ref[names[k]];
      CHECK(same && arena.live == live0 && shimModFileOpens == shimModFileCloses);
      compared += out.size();
      ModTrace t;
      modTestForce = force;
      if (s.fromDrive)
        CHECK(modTestTrace(path.c_str(), 0, t) && t.reads == s.reads && t.hits == s.hits && t.worstBlock == s.worstBlock && t.worstWindow == s.worstWindow && s.heapBytes <= 150000);
      if (force == 1)
        CHECK(s.fromDrive && s.ramSamples == 0 && s.driveSamples + 1084 <= shimFiles[path].size());
      std::cout << "     " << names[k] << ".mod, " << (force == 1 ? "every sample on the drive" : "the plan") << ": " << (same ? "the reference's " + std::to_string(out.size()) + " samples" : "DIFFERS")
                << (s.fromDrive ? "; on the drive " + std::to_string(s.driveSamples) + " bytes, sectors read " + std::to_string(s.reads) + " (found " + std::to_string(s.hits) + "), most in a block " +
                                      std::to_string(s.worstBlock) + ", in 16 blocks " + std::to_string(s.worstWindow) + ", memory " + std::to_string(s.heapBytes)
                                : "; all of it fits the plan: from memory")
                << "\n";
      modTestForce = 0;
    }
  }
  std::cout << "     " << compared << " samples compared\n";

  // ---- 5. how many sectors the cache holds: the traces
  std::cout << "---- the cache's size: sectors read with every sample on the drive (reads / most in one block / most in 16 blocks)\n";
  {
    modTestForce = 1;
    const int sizes[] = {1, 2, 4, 6, 8, 12, 16, 24, 32};
    std::cout << "     pages:";
    for (int p : sizes)
      printf(" %14d", p);
    printf("\n");
    fflush(stdout);
    for (int k = 0; k < nNames; k++) {
      std::string path = std::string("/") + names[k] + ".mod";
      printf("     %-12s", names[k]);
      unsigned long prev = 0xFFFFFFFFul;
      for (int p : sizes) {
        ModTrace t;
        CHECK(modTestTrace(path.c_str(), p, t));
        printf(" %7lu/%2u/%3u", (unsigned long)t.reads, t.worstBlock, t.worstWindow);
        CHECK(t.reads <= prev); // more pages never read more
        prev = t.reads;
        if (p == 16) {
          // the firmware's 16 pages: every MOD of data/ is far inside what is allowed
          CHECK(t.worstBlock <= 8 && t.worstWindow <= 40);
        }
      }
      printf("\n");
      fflush(stdout);
    }
    // the size of a page: bytes read from the drive with 16 pages of 512 against the sample bytes the song needs
    ModTrace t16;
    CHECK(modTestTrace("/musiklinjen.mod", 16, t16));
    double perSec = (double)t16.reads / ((double)musRef.size() / 22050.0);
    std::cout << "     musiklinjen.mod, 16 pages, every sample on the drive: " << t16.reads << " sectors in " << musRef.size() / 22050 << " s = " << (long)(perSec + 0.5) << " a second, "
              << (double)t16.reads / (double)t16.blocks << " a block on average; " << t16.hits << " askings answered from the cache (" << 100.0 * t16.hits / (t16.hits + t16.reads) << " %)\n";
    modTestForce = 0;
    ModTrace plan;
    CHECK(modTestTrace("/musiklinjen.mod", 16, plan));
    std::cout << "     musiklinjen.mod, 16 pages, the plan (" << plan.driveSamples << " bytes on the drive): " << plan.reads << " sectors, most in a block " << plan.worstBlock << ", in 16 blocks "
              << plan.worstWindow << "\n";
    CHECK(plan.reads < t16.reads);
  }

  // ---- 6. the cache thrashing: one page, two pages; the same samples
  std::cout << "---- a cache of one and of two sectors (every asking of another sector is a read)\n";
  for (int pages : {1, 2}) {
    fresh();
    modTestForce = 1;
    modTestPages = pages;
    modTestNoLimits = true;
    playFromDrive("/musiklinjen.mod");
    const ModPlayStats s = modLastStats();
    CHECK(lastEnd == PLAYED_EOF && out == musRef && arena.live == 1);
    std::cout << "     musiklinjen.mod, " << pages << " page" << (pages > 1 ? "s" : "") << ": " << (out == musRef ? "the reference's samples" : "DIFFERS") << "; sectors read " << s.reads << ", most in a block "
              << s.worstBlock << "\n";
    modTestForce = modTestPages = 0;
    modTestNoLimits = false;
  }

  // ---- 7. the worst a file can ask: many channels, loops, retrigger, sample offsets at the fastest ticks
  std::cout << "---- made-up MODs that ask the most of the drive\n";
  for (int ch : {4, 8, 16}) {
    std::string name = std::string("/thrash") + std::to_string(ch) + ".mod";
    shimFiles[name] = thrashMod(ch);
    std::vector<int16_t> want = reference(shimFiles[name], 32);
    CHECK(want.size() > 20000);
    // (a) read on however much it asks: the same samples, with 1, 2 and 16 pages
    for (int pages : {1, 2, 16}) {
      fresh();
      modTestForce = 1;
      modTestPages = pages;
      modTestNoLimits = true;
      playFromDrive(name.c_str());
      const ModPlayStats s = modLastStats();
      CHECK(lastEnd == PLAYED_EOF && out == want && s.fromDrive && arena.live == 1);
      ModTrace t;
      CHECK(modTestTrace(name.c_str(), pages, t) && t.reads == s.reads && t.worstBlock == s.worstBlock && t.worstWindow == s.worstWindow);
      std::cout << "     " << ch << " channels, " << pages << " page" << (pages > 1 ? "s" : "") << ", no limit: " << (out == want ? "the unchanged decoder's " + std::to_string(out.size()) + " samples" : "DIFFERS")
                << "; sectors read " << s.reads << ", most in one block " << s.worstBlock << ", in 16 blocks " << s.worstWindow << "\n";
    }
    modTestNoLimits = false;
    modTestPages = 0;
    // (b) as the firmware is: told from the patterns, before anything is sent
    fresh();
    modTestForce = 1;
    ModTrace t;
    CHECK(modTestTrace(name.c_str(), 0, t));
    bool over = t.worstBlock > 8 || t.worstWindow > 40;
#if SMARTFOX_MOD_STREAM_RF
    {
      String why;
      uint64_t ms = 0;
      size_t live0 = arena.live;
      bool ok = modCheck(name.c_str(), why) && modPlayMs(name.c_str(), ms, why);
      CHECK(ok == !over && arena.live == live0);
      if (over) {
        std::string expect = "this MOD cannot be played from the drive: it reads " + std::to_string(t.worstBlock) + " sectors in one block of sound and " + std::to_string(t.worstWindow) +
                             " in 16; 8 and 40 are the most the fox takes";
        CHECK(std::string(why.c_str()) == expect && ms == 0);
        std::cout << "     " << ch << " channels, before a transmission: refused: " << why.c_str() << "\n";
      } else
        std::cout << "     " << ch << " channels, before a transmission: accepted (most in a block " << t.worstBlock << ", in 16 blocks " << t.worstWindow << ")\n";
    }
#endif
    // (c) played without that check (the field, a test without RF): it stops at the limit, on a whole block,
    //     and what went to the sink until then is the song
    fresh();
    modTestForce = 1;
    playFromDrive(name.c_str());
    const ModPlayStats s = modLastStats();
    if (over) {
      CHECK(lastEnd == PLAYED_BAD && (s.fault == ModCache::BLOCK_LIMIT || s.fault == ModCache::WINDOW_LIMIT));
      CHECK(out.size() % 128 == 0 && out.size() < want.size() && prefixOf(out, want) && arena.live == 1);
      CHECK(s.worstBlock <= 8 && s.worstWindow <= 40); // never more than the limit was read
      std::cout << "     " << ch << " channels, played without the check: stops after " << out.size() << " samples (all of them the song's), as a fault; no block read more than " << s.worstBlock
                << " sectors\n";
    } else {
      CHECK(lastEnd == PLAYED_EOF && out == want && arena.live == 1);
      std::cout << "     " << ch << " channels, played without the check: plays to its end\n";
    }
    modTestForce = 0;
  }

  // ---- 8. the drive fails while the MOD plays
  std::cout << "---- faults of the drive\n";
  {
    // an error from a read, from the n-th sector on
    for (long after : {0L, 300000L, 5000000L}) {
      fresh();
      bool armed = false;
      shimModFileOnRead = [&](uint32_t, uint32_t) {
        if (!armed && lastEnd == PLAYED_BAD && (long)out.size() >= after && modLastStats().any && audioBusy) {
          armed = true;
          shimModFileFailRead = shimModFileReads + 1;
        }
      };
      playFromDrive("/musiklinjen.mod");
      const ModPlayStats s = modLastStats();
      CHECK(armed && lastEnd == PLAYED_BAD && s.fault == ModCache::READ && out.size() % 128 == 0 && out.size() >= (size_t)after && out.size() < musRef.size() && prefixOf(out, musRef));
      CHECK(arena.live == 1 && shimModFileOpens == shimModFileCloses && !audioBusy);
      std::cout << "     the drive gives an error after " << after << " samples: stops after " << out.size() << " (all of them the song's; the block that could not be made is not sent), fault\n";
    }
    // fewer bytes than asked for, without an error (a sector of a sample that is on the drive)
    {
      std::vector<uint32_t> sectors;
      fresh();
      shimModFileSectorLog = &sectors;
      bool armed = false;
      shimModFileOnRead = [&](uint32_t, uint32_t) {
        if (!armed && audioBusy && out.size() >= 1000000 && !sectors.empty()) {
          armed = true;
          shimModFileShortAt = (long)sectors.back() * 512 + 1024 + 100; // two sectors on: 100 bytes of it and no more
        }
      };
      playFromDrive("/musiklinjen.mod");
      CHECK(armed && lastEnd == PLAYED_BAD && modLastStats().fault == ModCache::READ && out.size() % 128 == 0 && out.size() < musRef.size() && prefixOf(out, musRef) && arena.live == 1);
      std::cout << "     the drive gives 100 bytes of a sector and no error: stops after " << out.size() << " samples, fault\n";
    }
    // while it loads: header, patterns, a sample that is kept in memory
    for (long at : {500L, 5000L, 40000L, 60000L}) {
      fresh();
      shimReadFailAt = at;
      playFromDrive("/musiklinjen.mod");
      CHECK(lastEnd == PLAYED_BAD && out.empty() && arena.live == 1 && shimModFileOpens == shimModFileCloses);
    }
    std::cout << "     the drive gives an error while it loads (header, patterns, samples kept in memory): nothing played, everything given back\n";
    // files that are not what they say, as a MOD from the drive
    const std::string &mus = shimFiles["/musiklinjen.mod"];
    shimFiles["/cut.mod"] = mus.substr(0, 150000);
    shimFiles["/cut1.mod"] = mus.substr(0, mus.size() - 1);
    shimFiles["/tiny.mod"] = mus.substr(0, 1083);
    std::string odd = mus;
    odd[1082] = 'Z'; // not a kind the player knows
    shimFiles["/odd.mod"] = odd;
    std::string longer = mus; // an instrument says it is 2 bytes longer than the file has
    {
      unsigned v = (((unsigned char)longer[20 + 22]) << 8 | (unsigned char)longer[20 + 23]) + 1;
      longer[20 + 22] = (char)(v >> 8);
      longer[20 + 23] = (char)(v & 0xFF);
    }
    shimFiles["/longer.mod"] = longer;
    std::string pats = mus; // the pattern table names a pattern the file does not have
    pats[952 + 5] = 100;
    shimFiles["/pats.mod"] = pats;
    std::string loop = mus; // a loop that runs past its sample: the player library's own rule cuts it; the same samples as the decoder's
    for (int i = 0; i < 31; i++) {
      loop[20 + i * 30 + 26] = 0x7F;
      loop[20 + i * 30 + 28] = 0x7F;
    }
    shimFiles["/loop.mod"] = loop;
    struct { const char *path, *why; } bads[] = {{"/cut.mod", "this MOD file is cut short"}, {"/cut1.mod", "this MOD file is cut short"}, {"/tiny.mod", "too small to be a MOD file"},
                                                 {"/odd.mod", "not a MOD file the fox can play"}, {"/longer.mod", "this MOD file is cut short"}, {"/pats.mod", "this MOD file is cut short"},
                                                 {"/gone.mod", "the file cannot be opened"}};
    for (auto &b : bads) {
      fresh();
      String why;
      uint64_t ms = 0;
      bool ok = modCheck(b.path, why) && modPlayMs(b.path, ms, why);
      CHECK(!ok && std::string(why.c_str()) == b.why && arena.live == 1);
      for (int force : {0, 1, 2}) {
        fresh();
        modTestForce = force;
        playFromDrive(b.path);
        CHECK(lastEnd == PLAYED_BAD && out.empty() && arena.live == 1 && shimModFileOpens == shimModFileCloses);
        modTestForce = 0;
      }
    }
    std::cout << "     cut short (by 1 byte, by 35 KB), too small, unknown kind, a sample or a pattern the file does not have, no such file: refused with the reason, nothing played\n";
    {
      std::vector<int16_t> want = reference(loop, 32);
      fresh();
      modTestForce = 1;
      modTestNoLimits = true;
      playFromDrive("/loop.mod");
      CHECK(lastEnd == PLAYED_EOF && out == want && arena.live == 1);
      modTestForce = 0;
      modTestNoLimits = false;
      std::cout << "     every loop set to run past its sample: " << (out == want ? "the unchanged decoder's samples" : "DIFFERS") << " (" << out.size() << "), nothing read beyond a sample\n";
    }
    // the file lies in more pieces on the drive than the map holds
    {
      fresh();
      shimModFileManyPieces = true;
      String why;
      uint64_t ms = 0;
      bool ok = modCheck("/musiklinjen.mod", why) && modPlayMs("/musiklinjen.mod", ms, why);
      CHECK(!ok && arena.live == 1);
#if SMARTFOX_MOD_STREAM_RF
      CHECK(std::string(why.c_str()) == "the file lies in too many pieces on the drive to be played from it (copy it to the drive again)");
#endif
      playFromDrive("/musiklinjen.mod");
      CHECK(lastEnd == PLAYED_BAD && out.empty() && arena.live == 1);
      // ... where it fits in memory it is loaded as ever (the map is not needed for that)
      fresh(HEAP_CLASSIC, LIVE_CLASSIC);
      shimModFileManyPieces = true;
      playFromDrive("/musiklinjen.mod");
      CHECK(lastEnd == PLAYED_EOF && out == musRef && !modLastStats().fromDrive);
      std::cout << "     a file in more than 64 pieces on the drive: not played from it (" << why.c_str() << "); loaded into memory where it fits\n";
    }
  }

  // ---- 9. stopped: while it loads, while the cache fills, in the middle, while the sink plays out
  std::cout << "---- Stop, the page gone, the time over (foxAbort) at every stage\n";
  {
    for (long tick : {0L, 1L, 5L, 12L, 30L}) { // looks at the gate: the first ones are in the loading
      fresh();
      abortAtTick = tick;
      playFromDrive("/musiklinjen.mod");
      CHECK(lastEnd == PLAYED_ABORTED && prefixOf(out, musRef) && out.size() < 30 * 128 && arena.live == 1 && shimModFileOpens == shimModFileCloses && !audioBusy);
    }
    std::cout << "     at the 1st, 2nd, 6th, 13th, 31st look at the gate (loading, first blocks): ended as stopped, nothing kept\n";
    for (long n : {1L, 127L, 128L, 4000L, 2000000L, (long)musRef.size() - 1}) {
      fresh();
      abortAfter = n;
      playFromDrive("/musiklinjen.mod");
      CHECK(lastEnd == PLAYED_ABORTED && out.size() == (size_t)n && prefixOf(out, musRef) && arena.live == 1 && shimModFileOpens == shimModFileCloses);
    }
    std::cout << "     after 1, 127, 128, 4,000, 2,000,000 and all but one sample: cut there, ended as stopped, nothing kept\n";
    fresh();
    drainAbort = true;
    playFromDrive("/musiklinjen.mod");
    CHECK(lastEnd == PLAYED_ABORTED && out == musRef && arena.live == 1 && shimModFileOpens == shimModFileCloses);
    std::cout << "     while the sink plays out its last samples: ended as stopped, nothing kept\n";
    // the gate is looked at in every block, in the loading every 4 KB, and
    // (2.0.0-rc.20) all through the count of the song's length
    fresh();
    playFromDrive("/musiklinjen.mod");
    long blocks = ((long)musRef.size() + 127) / 128, counted = looksInCount(shimFiles["/musiklinjen.mod"]);
    long loading = ticks - blocks - counted;
    CHECK(counted > 400 && loading >= 12 && loading <= 200);
    std::cout << "     looks at the gate in one play: " << ticks << " (" << blocks << " blocks of sound, " << counted << " while it is counted, " << loading << " while loading)\n";
    // stopped in that count: no sound, the carrier off, nothing kept
    for (long k : {1L, 2L, counted / 2, counted}) {
      fresh();
      abortAtTick = loading + k;
      playFromDrive("/musiklinjen.mod");
      CHECK(ticks == loading + k && lastEnd == PLAYED_ABORTED && modLastStats().end == PLAYED_ABORTED && out.empty() && carrierOffs == 1);
      CHECK(sinkDeep == 0 && sinkPlain == 0 && arena.live == 1 && shimModFileOpens == shimModFileCloses && !audioBusy);
    }
    std::cout << "     while its length is counted, at the first look, the second, half way, the last: ended there, no sound, the carrier off, nothing kept\n";
  }

  // ---- 9b. a song that never ends (2.0.0-rc.20), in a file too large for memory: musiklinjen.mod with
  // pattern loops on two channels of its first pattern (loopmod.h)
  std::cout << "---- a song that never ends\n";
  {
    std::string round = shimFiles["/musiklinjen.mod"];
    size_t first = 1084 + (size_t)((uint8_t)round[952] & 0x7F) * 1024;
    auto e6 = [&](int row, int ch, int par) {
      size_t at = first + (size_t)row * 16 + (size_t)ch * 4;
      round[at + 2] = (char)(((uint8_t)round[at + 2] & 0xF0) | 0x0E);
      round[at + 3] = (char)(0x60 | par);
    };
    e6(0, 0, 0);
    e6(5, 0, 1);
    e6(12, 0, 1);
    e6(0, 1, 0);
    e6(10, 1, 1);
    shimFiles["/round.mod"] = round;
    auto says = [](const std::string &s, const char *what) { return s.find(what) != std::string::npos; };
    fresh();
    playFromDrive("/round.mod");
    CHECK(lastEnd == PLAYED_BAD && modLastStats().end == PLAYED_BAD && out.empty() && carrierOffs == 1 && says(logged, "15 minutes"));
    CHECK(sinkDeep == 0 && sinkPlain == 0 && arena.live == 1 && shimModFileOpens == shimModFileCloses && !audioBusy);
    // before a transmission
    fresh();
    Try t = rfTest("/round.mod", nullptr);
    CHECK(!t.timed && out.empty() && says(t.why, withRf ? "15 minutes" : "only in a test without RF"));
    // as it is uploaded: the header, the patterns and the reader are all it takes, and all is given back
    fresh();
    String why;
    CHECK(!modHasEnd("/round.mod", why) && says(why.c_str(), "15 minutes") && arena.live == 1 && shimModFileOpens == shimModFileCloses);
    CHECK(arena.peakUsed <= LIVE_WEB + ModFile::heapBytes() + 1084 + 45 * 1024 + 47 * 16);
    for (int i = 0; i < nNames; i++) {
      fresh();
      why = "";
      CHECK(modHasEnd((std::string("/") + names[i] + ".mod").c_str(), why) && why.length() == 0 && arena.live == 1);
    }
    // no memory to tell now: it is let through (and counted before it plays), and the page keeps its share
    fresh();
    held.push_back(arena.alloc(196952 - 70000));
    CHECK(modHasEnd("/round.mod", why) && arena.live == 2 && arena.peakUsed + 24000 <= HEAP_WEB);
    fresh();
    held.push_back(arena.alloc(196952 - 3000));
    CHECK(modHasEnd("/round.mod", why) && arena.live == 2 && shimModFileOpens == shimModFileCloses);
    // not there, or not whole
    fresh();
    CHECK(modHasEnd("/gone.mod", why) && arena.live == 1);
    shimModFileFailRead = shimModFileReads + 3; // (the header and one pattern are read)
    CHECK(!modHasEnd("/musiklinjen.mod", why) && says(why.c_str(), "read whole") && arena.live == 1);
    fresh();
    shimFiles.erase("/round.mod");
    std::cout << "     musiklinjen.mod made to go round for ever: not stored, not sent, not played; no sound, the carrier off, nothing kept\n";
  }

  // ---- 10. again and again, with small things kept in the heap in between
  std::cout << "---- repeats\n";
  {
    fresh();
    int good = 0;
    for (int i = 0; i < 6; i++) {
      size_t live0 = arena.live;
      playFromDrive("/musiklinjen.mod");
      if (lastEnd == PLAYED_EOF && out == musRef && arena.live == live0)
        good++;
      held.push_back(arena.pin(LIVE_WEB + 15000 + (size_t)i * 21000, 48));
    }
    CHECK(good == 6 && shimModFileOpens == shimModFileCloses);
    std::cout << "     musiklinjen.mod 6 times over from the drive, a small block kept in the heap after each: " << good << " played, the reference's samples each time; " << rp2040.freeHeap
              << " bytes free at the end, largest piece " << arena.largest() << "\n";
    // a heap in pieces of 20 KB: its largest block is the cache or a sample of 13,762 bytes
    fresh();
    for (size_t off = 30000; off + 100 < HEAP_WEB; off += 20000)
      held.push_back(arena.pin(off, 64));
    size_t live0 = arena.live;
    modTestForce = 2;
    playFromDrive("/musiklinjen.mod");
    modTestForce = 0;
    CHECK(lastEnd == PLAYED_EOF && out == musRef && arena.live == live0);
    std::cout << "     with a block in use every 20,000 bytes of the heap (largest piece " << arena.largest() << "): plays from the drive\n";
  }

  // ---- 11. what the check before a transmission costs, and what it reads
  std::cout << "---- the check in the request\n";
  {
    fresh();
    std::vector<uint32_t> sectors;
    shimModFileSectorLog = &sectors;
    shimBytesRead = 0;
    long reads0 = shimModFileReads;
    ticks = 0;
    String why;
    uint64_t ms = 0;
    size_t allocs0 = arena.allocs;
    bool ok = modCheck("/musiklinjen.mod", why) && modPlayMs("/musiklinjen.mod", ms, why);
#if SMARTFOX_MOD_STREAM_RF
    CHECK(ok && ms == modDurationMs((long)musRef.size(), 22050));
    // header twice (the check, the timing) and the 45 patterns once: no byte of a sample
    CHECK(shimBytesRead == 2 * 1084 + 46080);
    CHECK(ticks >= ((long)musRef.size() / 128) / 256); // the gate is looked at while the song is gone through
    std::cout << "     musiklinjen.mod: " << shimBytesRead << " bytes read from the drive in " << shimModFileReads - reads0 << " reads (header, 45 patterns; none of its 137,766 bytes of samples), "
              << arena.allocs - allocs0 << " blocks taken and given back, the gate looked at " << ticks << " times\n";
#else
    (void)reads0;
    (void)allocs0;
    CHECK(!ok && shimBytesRead == 1084);
    std::cout << "     musiklinjen.mod: refused after " << shimBytesRead << " bytes read (the header)\n";
#endif
    CHECK(arena.live == 1);
  }

  // ---- 12. the sink runs empty
  std::cout << "---- a gap in the sound (the sink had nothing to play)\n";
  {
    fresh();
    sinkGapFrom = 3000000;
    playFromDrive("/musiklinjen.mod");
    const ModPlayStats s = modLastStats();
    if (withRf) {
      CHECK(lastEnd == PLAYED_STALLED && s.underruns == 1 && out.size() < musRef.size() && out.size() >= 3000000 && out.size() < 3000000 + 256 && prefixOf(out, musRef) && arena.live == 1);
      std::cout << "     with the transmitter on: the file ends there (after " << out.size() << " samples), as a fault\n";
    } else {
      CHECK(lastEnd == PLAYED_EOF && out == musRef && s.underrun && s.underruns > 1000 && arena.live == 1);
      std::cout << "     without RF: counted (" << s.underruns << " blocks), played on to the end\n";
    }
  }

  // ---- 13. the field, with too little memory for all of it
  std::cout << "---- the field (no check before), web firmware\n";
  {
    fresh(HEAP_WEB, HEAP_WEB - 170000); // 170,000 bytes free: 184,930 are not there
    mayRadiate = true;
    out.clear();
    playMOD("/musiklinjen.mod");
    if (withRf) {
      CHECK(lastEnd == PLAYED_EOF && out == musRef && modLastStats().fromDrive && arena.live == 1);
      std::cout << "     170,000 bytes free: played from the drive, the reference's samples\n";
    } else {
      CHECK(lastEnd == PLAYED_BAD && out.empty() && arena.live == 1); // as 2.0.0-rc.18: not played
      std::cout << "     170,000 bytes free, transmitter on: not played, as in 2.0.0-rc.18 (no memory)\n";
    }
    // a MOD that fits in memory beside the page's share is played from memory, in every firmware, with RF and without
    for (bool rf : {true, false}) {
      fresh();
      mayRadiate = rf;
      out.clear();
      playMOD("/stardstm.mod");
      CHECK(lastEnd == PLAYED_EOF && out == ref["stardstm"] && !modLastStats().fromDrive && sinkPlain >= 1 && modLastStats().reads == 0);
    }
    std::cout << "     stardstm.mod (153,676 bytes, fits beside the page's share): from memory, with RF and without, as before\n";
    // classic heap: from memory, always
    fresh(HEAP_CLASSIC, LIVE_CLASSIC);
    mayRadiate = false;
    playMOD("/musiklinjen.mod");
    CHECK(lastEnd == PLAYED_EOF && out == musRef && !modLastStats().fromDrive);
    std::cout << "     classic heap, without RF: musiklinjen.mod from memory\n";
  }
}

} // namespace more

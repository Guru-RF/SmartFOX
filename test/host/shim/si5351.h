// Host tests only: a Si5351 that records what the RF gate tells it.
#pragma once
#include <cstdint>
#include <vector>

enum si5351_clock { SI5351_CLK0 = 0, SI5351_CLK1, SI5351_CLK2, SI5351_CLK3, SI5351_CLK4, SI5351_CLK5, SI5351_CLK6, SI5351_CLK7 };
enum si5351_pll { SI5351_PLLA, SI5351_PLLB };
enum si5351_drive { SI5351_DRIVE_2MA, SI5351_DRIVE_4MA, SI5351_DRIVE_6MA, SI5351_DRIVE_8MA };
#define SI5351_BUS_BASE_ADDR 0x60
#define SI5351_CRYSTAL_LOAD_0PF 0

extern unsigned long shimMillis;
// Told every time the output is switched on, the moment it is (a test may ask
// there whether it was allowed to).
inline void (*shimOnHook)() = nullptr;

class Si5351 {
public:
  bool out = true; // unknown at power-on: assume the worst, on
  bool pwr = true;
  int enables = 0;              // times the output was switched on
  unsigned long lastOffMs = 0;  // when it was last switched off
  unsigned long lastOnMs = 0;
  std::vector<int> log;         // 1 on, 0 off, 3 power up, 2 power down, 9 set_freq
  int dropLibraryOff = 0; // this many "off" commands of the library are lost
  bool ignoreOn = false; // the chip takes "output on" and stays off
  void output_enable(si5351_clock clk, uint8_t on) {
    if (clk != SI5351_CLK0 || busDead || (stuckOn && !on) || (ignoreOn && on))
      return;
    if (!on && dropLibraryOff > 0) {
      dropLibraryOff--;
      return;
    }
    if (on) {
      enables++;
      lastOnMs = shimMillis;
    } else
      lastOffMs = shimMillis;
    out = on != 0;
    log.push_back(on ? 1 : 0);
    if (on && shimOnHook)
      shimOnHook();
  }
  // The set-up of src/main.cpp: nothing of it switches the output.
  bool init(int, uint32_t, int32_t) { return !busDead; }
  void reset() {}
  void drive_strength(si5351_clock, si5351_drive) {}
  void set_ms_source(si5351_clock, si5351_pll) {}
  void pll_reset(si5351_pll) {}
  void set_vcxo(uint64_t, uint8_t) {}
  // Register 16 (CLK0 control) below its power-down bit: which PLL and
  // divider feed the output, and its drive. Set up once at start (0x6C
  // here); an output with other settings is not on the fox's frequency.
  uint8_t ctlLow = 0x6C;
  int failReads = 0; // this many register reads get no answer
  bool onFrequency() const { return ctlLow == 0x6C; }
  void set_clock_pwr(si5351_clock clk, uint8_t on) {
    if (clk != SI5351_CLK0 || busDead)
      return;
    pwr = on != 0;
    log.push_back(on ? 3 : 2);
  }
  // Every frequency asked of the chip, in 1/100 Hz, in order.
  std::vector<uint64_t> freqs;
  uint64_t lastFreq = 0;
  uint8_t set_freq(uint64_t f, si5351_clock) {
    log.push_back(9);
    freqs.push_back(f);
    lastFreq = f;
    return 0;
  }
  // Host tests: the two registers the gate reads back, and bus faults.
  bool busDead = false;   // nothing is acknowledged, nothing changes
  bool stuckOn = false;   // acknowledges, but the output stays enabled
  int regReads = 0;
  // What a read costs on the real bus (Wire1, 25 ms per transfer, two
  // transfers per read): time passes while the gate is not looked at.
  unsigned long readDelayMs = 0;     // a chip that answers, slowly
  unsigned long deadReadDelayMs = 0; // no answer: the read ends at its time limit
  bool shimRegWrite(uint8_t reg, uint8_t v) {
    if (busDead)
      return false;
    if (reg == 3 && !stuckOn) {
      out = !(v & 1);
      if (!out)
        lastOffMs = shimMillis;
    }
    if (reg == 16) {
      pwr = !(v & 0x80);
      ctlLow = v & 0x7F;
    }
    return true;
  }
  bool shimRegRead(uint8_t reg, uint8_t &v) {
    regReads++;
    shimMillis += busDead ? deadReadDelayMs : readDelayMs;
    if (busDead)
      return false;
    if (failReads > 0) {
      failReads--;
      return false;
    }
    v = reg == 3 ? (out ? 0xFE : 0xFF) : reg == 16 ? (uint8_t)((pwr ? 0 : 0x80) | ctlLow) : 0;
    return true;
  }
  // RF leaves the chip only with the stage powered and the output enabled.
  bool radiating() const { return out && pwr; }
  // ... and on the fox's frequency only with its settings intact.
  bool onAir() const { return out && pwr && onFrequency(); }
};

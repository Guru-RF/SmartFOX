// Just enough of the Arduino API to compile SmartFOX's hardware-free
// modules (config, payload check, scheduler, RF policy, HTTP, API) on a
// computer. Host tests only; never part of the firmware.
#pragma once
#include <cctype>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <type_traits>

class String {
public:
  String() {}
  String(const char *s) : v(s ? s : "") {}
  String(const String &o) : v(o.v) {}
  String(char c) : v(1, c) {}
  String(int n) : v(std::to_string(n)) {}
  String(unsigned n) : v(std::to_string(n)) {}
  String(long n) : v(std::to_string(n)) {}
  String(unsigned long n) : v(std::to_string(n)) {}
  String &operator=(const String &o) {
    v = o.v;
    return *this;
  }
  String &operator=(const char *s) {
    v = s ? s : "";
    return *this;
  }
  unsigned length() const { return (unsigned)v.size(); }
  const char *c_str() const { return v.c_str(); }
  char charAt(unsigned i) const { return i < v.size() ? v[i] : 0; }
  char operator[](unsigned i) const { return charAt(i); }
  void reserve(unsigned n) { v.reserve(n); }
  String &operator+=(const String &o) {
    v += o.v;
    return *this;
  }
  String &operator+=(const char *s) {
    v += s;
    return *this;
  }
  String &operator+=(char c) {
    v += c;
    return *this;
  }
  bool concat(const char *s, unsigned n) {
    v.append(s, n);
    return true;
  }
  bool operator==(const String &o) const { return v == o.v; }
  bool operator==(const char *s) const { return v == s; }
  bool operator!=(const String &o) const { return v != o.v; }
  bool operator!=(const char *s) const { return v != s; }
  int indexOf(char c, unsigned from = 0) const {
    size_t p = v.find(c, from);
    return p == std::string::npos ? -1 : (int)p;
  }
  int indexOf(const char *s, unsigned from = 0) const {
    size_t p = v.find(s, from);
    return p == std::string::npos ? -1 : (int)p;
  }
  int indexOf(const String &s, unsigned from = 0) const { return indexOf(s.c_str(), from); }
  int lastIndexOf(char c) const {
    size_t p = v.rfind(c);
    return p == std::string::npos ? -1 : (int)p;
  }
  String substring(unsigned a) const { return substring(a, (unsigned)v.size()); }
  String substring(unsigned a, unsigned b) const {
    if (b > v.size())
      b = (unsigned)v.size();
    if (a >= b)
      return String();
    String r;
    r.v = v.substr(a, b - a);
    return r;
  }
  void trim() {
    size_t a = 0, b = v.size();
    while (a < b && isspace((unsigned char)v[a]))
      a++;
    while (b > a && isspace((unsigned char)v[b - 1]))
      b--;
    v = v.substr(a, b - a);
  }
  long toInt() const { return atol(v.c_str()); }
  float toFloat() const { return (float)atof(v.c_str()); }
  bool startsWith(const String &p) const { return v.compare(0, p.v.size(), p.v) == 0; }
  bool endsWith(const String &p) const {
    return v.size() >= p.v.size() && v.compare(v.size() - p.v.size(), p.v.size(), p.v) == 0;
  }
  void replace(const String &a, const String &b) {
    if (a.v.empty())
      return;
    size_t p = 0;
    while ((p = v.find(a.v, p)) != std::string::npos) {
      v.replace(p, a.v.size(), b.v);
      p += b.v.size();
    }
  }
  void toLowerCase() {
    for (auto &c : v)
      c = (char)tolower((unsigned char)c);
  }
  void remove(unsigned i) { v.erase(i); }
  bool operator<(const String &o) const { return v < o.v; }

private:
  std::string v;
};

inline String operator+(const String &a, const String &b) {
  String r(a);
  r += b;
  return r;
}
inline String operator+(const String &a, const char *b) {
  String r(a);
  r += b;
  return r;
}
inline String operator+(const char *a, const String &b) {
  String r(a);
  r += b;
  return r;
}
inline String operator+(const String &a, char b) {
  String r(a);
  r += b;
  return r;
}

#define F(x) x
inline bool isDigit(int c) { return c >= '0' && c <= '9'; }

// The test sets the clock.
extern unsigned long shimMillis;
inline unsigned long millis() { return shimMillis; }
// Pins: nothing behind them on a computer.
#ifndef PI
#define PI 3.14159265358979323846
#endif
#define HIGH 1
#define LOW 0
#define INPUT 0
#define OUTPUT 1
#define INPUT_PULLUP 2
#define A2 28
inline int shimPinOut[32] = {0}; // what each pin was last set to
inline void digitalWrite(int pin, int v) {
  if (pin >= 0 && pin < 32)
    shimPinOut[pin] = v;
}
inline void pinMode(int, int) {}
inline int shimPinLow = -1; // the pin that is strapped to ground (GP17: an 80 m board)
inline int digitalRead(int pin) { return pin == shimPinLow ? LOW : HIGH; }
// The battery's divider (every analogRead) and the chip's own temperature.
inline int shimAdc = 2482; // 4.00 V
inline unsigned long shimAdcReads = 0;
inline float shimTemp = 24.6f;
inline void analogReadResolution(int) {}
inline int analogRead(int) {
  shimAdcReads++;
  return shimAdc;
}
inline float analogReadTemp() { return shimTemp; }
inline void randomSeed(unsigned long) {}

// Tests may watch every wait (after the clock has moved) and count what
// is written to the serial port.
inline void (*shimDelayHook)() = nullptr;
inline unsigned long shimSerialWrites = 0;
inline void delay(unsigned long ms) {
  shimMillis += ms;
  if (shimDelayHook)
    shimDelayHook();
}

// Arduino's random(n): 0 here, so that "random" picks the first match.
inline long random(long) { return 0; }



class Print {
public:
  virtual ~Print() {}
  virtual size_t write(uint8_t) { return 1; }
  virtual size_t write(const uint8_t *, size_t n) { return n; }
  size_t write(char c) { return write((uint8_t)c); }
  template <typename T> void print(const T &v) { put(text(v)); }
  template <typename T> void print(const T &v, int digits) { put(text(v, digits)); }
  template <typename T> void println(const T &v) { put(text(v) + "\r\n"); }
  template <typename T> void println(const T &v, int digits) { put(text(v, digits) + "\r\n"); }
  void println() { put("\r\n"); }
  void printf(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
    char b[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    put(b);
  }

private:
  void put(const std::string &s) { write((const uint8_t *)s.data(), s.size()); }
  static std::string text(const char *s) { return s; }
  static std::string text(const String &s) { return s.c_str(); }
  static std::string text(char c) { return std::string(1, c); }
  template <typename T> static std::string text(const T &v) {
    if constexpr (std::is_floating_point_v<T>)
      return text(v, 2);
    else
      return std::to_string(v);
  }
  template <typename T> static std::string text(const T &v, int digits) {
    char b[64];
    snprintf(b, sizeof(b), "%.*f", digits, (double)v); // (the fox's Print does this without printf)
    return b;
  }
};
// The serial port: what the fox writes is counted, and kept where a test asks
// for it; what a test puts in shimSerialIn is what somebody types.
inline std::string shimSerialIn, shimSerialOut;
inline bool shimSerialKeep = false;
struct ShimSerial : Print {
  using Print::write;
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t *b, size_t n) override {
    shimSerialWrites++;
    if (shimSerialKeep)
      shimSerialOut.append((const char *)b, n);
    return n;
  }
  int available() { return (int)shimSerialIn.size(); }
  int read() {
    if (shimSerialIn.empty())
      return -1;
    int c = (uint8_t)shimSerialIn[0];
    shimSerialIn.erase(0, 1);
    return c;
  }
  void flush() {}
};
extern ShimSerial Serial;
// The audio players (src/pwm.cpp, src/mod.cpp) on the host (audio_tests.cpp).
inline void (*shimYieldHook)() = nullptr;
inline void yield() {
  if (shimYieldHook)
    shimYieldHook();
}
inline long shimPwmFreq = 0;
inline int shimPwmDuty = 0;
inline void analogWriteRange(int) {}
inline void analogWriteResolution(int) {}
inline void analogWriteFreq(uint32_t hz) { shimPwmFreq = (long)hz; }
inline void analogWrite(int, int duty) { shimPwmDuty = duty; }
// The two ways out of the firmware. They do not come back on the fox; a test
// that has to see that throws from here.
inline void (*shimExitHook)(bool updateMode) = nullptr;
struct ShimRp2040 {
  uint32_t freeHeap = 180000;
  uint32_t getFreeHeap() { return freeHeap; }
  // (test/host/net_tests.cpp runs the firmware's own device glue)
  int reboots = 0;
  uint32_t rnd = 0x5eed1234;
  void reboot() {
    reboots++;
    if (shimExitHook)
      shimExitHook(false);
  }
  const char *getChipID() { return "E660000000000000"; }
  uint32_t hwrand32() { return rnd = rnd * 1664525u + 1013904223u; }
};
inline int shimUsbBoots = 0;
inline void reset_usb_boot(uint32_t, uint32_t) {
  shimUsbBoots++;
  if (shimExitHook)
    shimExitHook(true);
}
inline unsigned long micros() { return shimMillis * 1000UL; }
class IPAddress {
public:
  IPAddress(uint8_t a = 0, uint8_t b = 0, uint8_t c = 0, uint8_t d = 0) : v{a, b, c, d} {}
  uint8_t operator[](int i) const { return v[i]; }
  uint8_t v[4];
};
inline ShimRp2040 rp2040;

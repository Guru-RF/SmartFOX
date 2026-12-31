// Host tests only (test/host/main_tests.cpp): the chip is a model of its own
// (shim/si5351.h); the bus to it needs nothing.
#pragma once
struct ShimWire {
  void setSDA(int) {}
  void setSCL(int) {}
  void begin() {}
  void setTimeout(int) {}
};
inline ShimWire Wire, Wire1;

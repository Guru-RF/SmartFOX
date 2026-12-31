// Host tests only (test/host/net_tests.cpp). The figures of the fox's own
// lwIP configuration (lwipcfg/lwipopts.h on top of arduino-pico 6.4.0's
// include/lwipopts.h); net_tests.cpp checks them against those files.
#pragma once
#define TCP_MSS 1460
#define TCP_SND_BUF (2 * TCP_MSS)

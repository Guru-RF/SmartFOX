#pragma once

// SmartFOX: lwIP options for the USB network link (CDC-NCM).
//
// The core's own include/lwipopts.h, with smaller memory pools on top. This
// directory is first on the include path (platformio.ini), so lwIP finds
// this file; it pulls in the core's and then replaces five values. The link
// carries one browser on a USB cable, and every byte of RAM taken here is a
// byte a MOD file cannot use:
//
//   PBUF_POOL_SIZE     24 -> 8       (about 24 KB)
//   MEM_SIZE           16 KB -> 8 KB
//   TCP_WND            8 -> 2 segments, so the smaller pool cannot be overrun
//   TCP_SND_BUF        8 -> 2 segments
//   MEMP_NUM_TCP_SEG   32 -> 16
//
// Measured with arduino-pico 6.4.0: RAM in use at rest 77.6 KB -> 47.7 KB.
// When the core is updated, check that these five names still exist there.
#include_next "lwipopts.h"

#undef PBUF_POOL_SIZE
#define PBUF_POOL_SIZE 8
#undef MEM_SIZE
#define MEM_SIZE 8192
#undef TCP_WND
#define TCP_WND (2 * TCP_MSS)
#undef TCP_SND_BUF
#define TCP_SND_BUF (2 * TCP_MSS)
#undef MEMP_NUM_TCP_SEG
#define MEMP_NUM_TCP_SEG (16)

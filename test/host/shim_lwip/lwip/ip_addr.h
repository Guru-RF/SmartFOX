// Host tests only (test/host/dhcps_tests.cpp): the few pieces of lwIP that
// src/dhcps.c uses. An IPv4 address is one 32-bit word in network order.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef int8_t err_t;
typedef uint16_t u16_t;
#define ERR_OK 0
typedef struct {
  uint32_t addr;
} ip4_addr_t;
typedef ip4_addr_t ip_addr_t;
#define ip_2_ip4(a) (a)
#define ip_addr_copy(to, from) ((to).addr = (from).addr)
#define IP_ADDR4(a, w, x, y, z) \
  ((a)->addr = (uint32_t)((w)&0xff) | (uint32_t)((x)&0xff) << 8 | (uint32_t)((y)&0xff) << 16 | (uint32_t)((z)&0xff) << 24)
#ifdef __cplusplus
}
#endif

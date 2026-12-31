/*
    This file is part of the MicroPython project, http://micropython.org/

    The MIT License (MIT)

    Copyright (c) 2018-2019 Damien P. George

    Permission is hereby granted, free of charge, to any person obtaining a copy
    of this software and associated documentation files (the "Software"), to deal
    in the Software without restriction, including without limitation the rights
    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in
    all copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
    THE SOFTWARE.
*/
#ifndef FOX_DHCPS_H
#define FOX_DHCPS_H
#ifdef __cplusplus
extern "C" {
#endif // __cplusplus


#include "lwip/ip_addr.h"
#include "lwip/netif.h"

// (the core's WiFi library has a dhcpserver.h with the same macro names)
#undef DHCPS_BASE_IP
#define DHCPS_BASE_IP (2)
#define DHCPS_MAX_IP (8)

typedef struct _fox_dhcps_lease_t {
    uint8_t mac[6];
    uint16_t expiry;
} fox_dhcps_lease_t;

typedef struct _fox_dhcps_t {
    ip_addr_t ip;
    ip_addr_t nm;
    fox_dhcps_lease_t lease[DHCPS_MAX_IP];
    struct udp_pcb *udp;
    struct netif *netif; // If set, bind DHCP to this specific interface
} fox_dhcps_t;

void fox_dhcps_init(fox_dhcps_t *d, ip_addr_t *ip, ip_addr_t *nm, struct netif *netif);
void fox_dhcps_deinit(fox_dhcps_t *d);
// Called (in lwIP context) when an address is handed out. The firmware has none
// (the link gets no gateway, net.cpp); the host test counts with it.
void fox_dhcps_leased(struct netif *netif, const uint8_t ip[4]) __attribute__((weak));
#ifdef __cplusplus
}
#endif // __cplusplus


#endif // FOX_DHCPS_H

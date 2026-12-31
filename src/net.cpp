// USB network link for SmartFOX.
//
// The transport is the one SmartCW ships (https://github.com/Guru-RF/SmartCW,
// src/net.cpp, MIT, same author): arduino-pico's CDC-NCM driver with lwIP, a
// DHCP server without router and DNS options, and the descriptors Windows 10
// needs to load its own NCM driver. What SmartCW learned on real computers
// is kept here as comments next to the code it led to.
#include "httpcore.h"
#include "band.h"
#include "net.h"
#include "version.h"
#include "web.h"

#if SMARTFOX_NET

#include <NCMEthernetlwIP.h>
#include <RP2040Version.h>
#include <SimpleMDNS.h>
#include <lwip_wrap.h>
#include <pico/unique_id.h>
#include <tusb.h>
extern "C" {
#include "dhcps.h"
#include <lwip/apps/mdns.h>
#include <lwip/priv/tcp_priv.h>
#include <lwip/timeouts.h>
}

#if ARDUINO_PICO_MAJOR != 6
#warning "lwipcfg/lwipopts.h was derived from arduino-pico 6.4.0: compare it with this core's include/lwipopts.h"
#endif

static NCMEthernetlwIP eth;
static fox_dhcps_t dhcps;
static bool active = false;

// The NCM driver drops a frame when its transmit queue is full, and the
// generic interface code then reports ERR_MEM. lwIP never retries a segment
// whose very first transmission failed, so an unlucky SYN-ACK would leave a
// connection hanging. The USB link is treated as what it is, a lossy link:
// every frame is reported as sent and TCP's retransmissions recover a drop.
static netif_linkoutput_fn ncmLinkOutput = nullptr;

// The host has started the NCM data interface (alternate setting 1). Until
// it has, nothing is read from the fox, so frames are dropped instead of
// queued for a host that may never come.
static volatile bool ncmDataOn = false;

static err_t lossyLinkOutput(struct netif *n, struct pbuf *p) {
  if (ncmDataOn)
    ncmLinkOutput(n, p);
  return ERR_OK;
}

// The link has no gateway, so the fox can answer nobody beyond the cable: a
// computer that forwards packets does not lead other machines to it. (Until the
// review of 2.0.0-rc.20 that computer was made the gateway.) What comes from
// there all the same, such as a browser that had the page open while the fox
// restarted and tries again from the computer's LAN address, waits for an answer
// that cannot be sent. Each of those would hold one of the five connection
// blocks for 20 s, and with five of them the page does not open any more: they
// are dropped here. By their address: ip_route() finds the link, the default
// interface, for every one.
static void dropOffCable() {
  LWIPMutex m;
  for (struct tcp_pcb *p = tcp_active_pcbs; p;) {
    struct tcp_pcb *next = p->next;
    if (p->state == SYN_RCVD && !netOnCable(IPAddress(p->remote_ip)))
      tcp_abort(p);
    p = next;
  }
}

extern "C" bool __real_netd_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const *request);
extern "C" bool __wrap_netd_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const *request) {
  if (stage == CONTROL_STAGE_SETUP && request->bmRequestType_bit.type == TUSB_REQ_TYPE_STANDARD &&
      request->bRequest == TUSB_REQ_SET_INTERFACE)
    ncmDataOn = request->wValue == 1; // only the data interface has two settings
  return __real_netd_control_xfer_cb(rhport, stage, request);
}

extern "C" void __real_netd_reset(uint8_t rhport);
extern "C" void __wrap_netd_reset(uint8_t rhport) {
  ncmDataOn = false; // a bus reset: the host starts the data interface again
  __real_netd_reset(rhport);
}

// Windows 10 only loads its NCM class driver (UsbNcm.sys) by itself when the
// device names it in a Microsoft OS 2.0 descriptor: compatible ID "WINNCM"
// on the NCM control interface (Windows 11 binds it by class). The core
// builds no BOS descriptor in this configuration, so the device descriptor
// is patched to USB 2.1 (the host then asks for the BOS) and the BOS points
// at the descriptor set below, the layout of TinyUSB's net_lwip_webserver
// example. bcdDevice is raised with it, so that a Windows which knew the fox
// as a serial port and a drive only (REV_0100) reads the new device afresh.
#define MS_OS_20_DESC_LEN 0xB2
static const uint8_t desc_bos[] = {
    TUD_BOS_DESCRIPTOR(TUD_BOS_DESC_LEN + TUD_BOS_MICROSOFT_OS_DESC_LEN, 1),
    TUD_BOS_MS_OS_20_DESCRIPTOR(MS_OS_20_DESC_LEN, 1), // vendor code 1
};
static uint8_t desc_ms_os_20[] = {
    // Set header: length, type, windows version, total length
    U16_TO_U8S_LE(0x000A), U16_TO_U8S_LE(MS_OS_20_SET_HEADER_DESCRIPTOR), U32_TO_U8S_LE(0x06030000),
    U16_TO_U8S_LE(MS_OS_20_DESC_LEN),
    // Configuration subset header: length, type, configuration index, reserved, total length
    U16_TO_U8S_LE(0x0008), U16_TO_U8S_LE(MS_OS_20_SUBSET_HEADER_CONFIGURATION), 0, 0,
    U16_TO_U8S_LE(MS_OS_20_DESC_LEN - 0x0A),
    // Function subset header: length, type, first interface (filled in), reserved, subset length
    U16_TO_U8S_LE(0x0008), U16_TO_U8S_LE(MS_OS_20_SUBSET_HEADER_FUNCTION), 0, 0,
    U16_TO_U8S_LE(MS_OS_20_DESC_LEN - 0x0A - 0x08),
    // Compatible ID descriptor: length, type, compatible ID, sub compatible ID
    U16_TO_U8S_LE(0x0014), U16_TO_U8S_LE(MS_OS_20_FEATURE_COMPATBLE_ID), 'W', 'I', 'N', 'N', 'C', 'M', 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0,
    // Registry property descriptor: DeviceInterfaceGUIDs (REG_MULTI_SZ)
    U16_TO_U8S_LE(MS_OS_20_DESC_LEN - 0x0A - 0x08 - 0x08 - 0x14), U16_TO_U8S_LE(MS_OS_20_FEATURE_REG_PROPERTY),
    U16_TO_U8S_LE(0x0007), U16_TO_U8S_LE(0x002A),
    'D', 0, 'e', 0, 'v', 0, 'i', 0, 'c', 0, 'e', 0, 'I', 0, 'n', 0, 't', 0, 'e', 0,
    'r', 0, 'f', 0, 'a', 0, 'c', 0, 'e', 0, 'G', 0, 'U', 0, 'I', 0, 'D', 0, 's', 0, 0, 0,
    U16_TO_U8S_LE(0x0050), // {47C2ACED-0550-445C-8C1B-4AC6196A4F9E}, SmartFOX's own
    '{', 0, '4', 0, '7', 0, 'C', 0, '2', 0, 'A', 0, 'C', 0, 'E', 0, 'D', 0, '-', 0,
    '0', 0, '5', 0, '5', 0, '0', 0, '-', 0, '4', 0, '4', 0, '5', 0, 'C', 0, '-', 0,
    '8', 0, 'C', 0, '1', 0, 'B', 0, '-', 0, '4', 0, 'A', 0, 'C', 0, '6', 0, '1', 0,
    '9', 0, '6', 0, 'A', 0, '4', 0, 'F', 0, '9', 0, 'E', 0, '}', 0, 0, 0, 0, 0,
};
static_assert(sizeof(desc_ms_os_20) == MS_OS_20_DESC_LEN, "MS OS 2.0 descriptor length");
static const size_t MS_OS_20_ITF_OFFSET = 0x0A + 0x08 + 4; // bFirstInterface of the function subset

// The NCM control interface number: the core numbers the interfaces at run time.
static uint8_t ncmControlInterface() {
  const uint8_t *d = tud_descriptor_configuration_cb(0);
  if (!d)
    return 0;
  uint16_t total = (uint16_t)(d[2] | (d[3] << 8));
  for (uint16_t i = 0; i + 1 < total && d[i]; i += d[i]) {
    if (d[i + 1] == TUSB_DESC_INTERFACE && d[i + 5] == TUSB_CLASS_CDC &&
        d[i + 6] == CDC_COMM_SUBCLASS_NETWORK_CONTROL_MODEL)
      return d[i + 2];
  }
  return 0;
}

extern "C" const uint8_t *tud_descriptor_bos_cb(void) { return desc_bos; }

extern "C" bool tud_vendor_control_xfer_cb(uint8_t rhport, uint8_t stage, tusb_control_request_t const *request) {
  if (stage != CONTROL_STAGE_SETUP)
    return true;
  if (request->bmRequestType_bit.type == TUSB_REQ_TYPE_VENDOR && request->bRequest == 1 && request->wIndex == 7) {
    desc_ms_os_20[MS_OS_20_ITF_OFFSET] = ncmControlInterface();
    return tud_control_xfer(rhport, request, desc_ms_os_20, MS_OS_20_DESC_LEN);
  }
  return false;
}

extern "C" const uint8_t *__real_tud_descriptor_device_cb(void);
extern "C" const uint8_t *__wrap_tud_descriptor_device_cb(void) {
  static tusb_desc_device_t d;
  memcpy(&d, __real_tud_descriptor_device_cb(), sizeof(d));
  d.bcdUSB = 0x0210;    // a BOS descriptor follows
  d.bcdDevice = 0x0200; // 2.0: the fox with a network interface
  return (const uint8_t *)&d;
}

bool netActive() { return active; }
bool netHostUp() { return active && ncmDataOn; }

void netPrintStatus(Print &o) {
  o.print(F("net:     "));
  if (!active) {
    o.println(F("off"));
    return;
  }
  o.print(F("http://" SMARTFOX_IP_STR "/ (or http://"));
  o.print(httpBandName(bandDetected() == BAND_80M));
  o.print(F(".local/), computer "));
  o.println(ncmDataOn ? F("connected") : F("not using the link"));
}

void netBegin() {
  IPAddress ip(SMARTFOX_IP_A, SMARTFOX_IP_B, SMARTFOX_IP_C, SMARTFOX_IP_D);
  IPAddress mask(255, 255, 255, 240);

  pico_unique_board_id_t id;
  pico_get_unique_board_id(&id);
  // Locally administered address, different for every fox.
  uint8_t mac[6] = {0x02, 0x46, id.id[4], id.id[5], id.id[6], id.id[7]};

  eth.config(ip, IPAddress(0, 0, 0, 0), mask);
  if (!eth.begin(mac))
    return;
  ncmLinkOutput = eth.getNetIf()->linkoutput;
  eth.getNetIf()->linkoutput = lossyLinkOutput;
  netif_set_default(eth.getNetIf());

  ip_addr_t a, m;
  IP_ADDR4(&a, ip[0], ip[1], ip[2], ip[3]);
  IP_ADDR4(&m, mask[0], mask[1], mask[2], mask[3]);
  fox_dhcps_init(&dhcps, &a, &m, eth.getNetIf());

  // One name, by the band this fox runs as (strap or force80 override,
  // decided before this). Announced on the USB network link, the only
  // network interface there is.
  MDNS.begin(httpBandName(bandDetected() == BAND_80M));
  {
    LWIPMutex lock;
    mdns_resp_add_service(eth.getNetIf(), "SmartFOX", "_http", DNSSD_PROTO_TCP, 80, nullptr, nullptr);
  }

  webBegin();
  active = true;
}

void netTick() {
  if (!active)
    return;
  // arduino-pico runs lwIP's timers (retransmissions, delayed ACKs, mDNS)
  // only next to a polled Ethernet driver, and the NCM driver is not polled:
  // without this a dropped frame stalls a connection until the next packet
  // happens to arrive. The NCM worker is nudged as well so frames queued
  // while USB was busy go out without waiting for traffic.
  static uint32_t lastTimers = 0, lastKick = 0, lastDrop = 0;
  uint32_t nowMs = millis();
  if (ncmDataOn && nowMs - lastKick >= 5) {
    lastKick = nowMs;
    NCMEthernet::_set_recv_pending();
  }
  if (nowMs - lastTimers >= 10) {
    lastTimers = nowMs;
    sys_check_timeouts();
  }
  if (nowMs - lastDrop >= 200) {
    lastDrop = nowMs;
    dropOffCable();
  }
  webTick();
}

#else // !SMARTFOX_NET

void netBegin() {}
void netTick() {}
bool netActive() { return false; }
bool netHostUp() { return false; }
void netPrintStatus(Print &o) { o.println(F("net:     not in this build (classic firmware)")); }

#endif

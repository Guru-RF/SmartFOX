#pragma once

// Firmware version reported by the CLI, the web interface and /api/state.
#if defined(SMARTFOX_RF_INHIBIT) && SMARTFOX_RF_INHIBIT
// Bench firmware: the transmitter output cannot be switched on (rfgate.cpp).
#define SMARTFOX_VERSION "2.0.0-rc.20+rfinhibit"
#elif defined(SMARTFOX_RF_MANUAL) && SMARTFOX_RF_MANUAL
// Manual-RF bench firmware: never transmits by itself; transmits only during
// an RF test started on the web page (rfpolicy.h). Not a field firmware.
#define SMARTFOX_VERSION "2.0.0-rc.20+rfmanual"
#else
#define SMARTFOX_VERSION "2.0.0-rc.20"
#endif

// Address plan of the USB network link (CDC-NCM). The fox is the first host
// of a /28; the computer gets one of the next eight addresses from the
// fox's own DHCP server. No gateway and no DNS server are handed out.
#define SMARTFOX_IP_A 10
#define SMARTFOX_IP_B 73
#define SMARTFOX_IP_C 80
#define SMARTFOX_IP_D 1
#define SMARTFOX_IP_STR "10.73.80.1"
// The name the fox announces on the USB link (mDNS) follows its band:
// smartfox-2m.local or smartfox-80m.local. The web server sends a request for it
// on to the address, and serves nothing under it (2.0.0-rc.20, httpcore.h).
#define SMARTFOX_MDNS_NAME_2M "smartfox-2m"
#define SMARTFOX_MDNS_NAME_80M "smartfox-80m"

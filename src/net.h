// WiFi station, HTTP control server and mDNS.
#pragma once

#include <stddef.h>
#include <stdbool.h>

// On a plain Pico 2 (no CYW43) these come from no_wireless.c: net_present()
// is false and the rest do nothing.
bool net_present(void);              // true if this board has WiFi/BLE hardware
void net_init(void);                 // after cyw43_arch_init()
void net_task(void);                 // reconnect logic; call from main loop
void net_apply_settings(void);       // (re)connect using settings.wifi_*
const char *net_state_str(void);
void net_ip_str(char *buf, size_t cap);

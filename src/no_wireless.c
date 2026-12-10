// Stand-ins for net.c and ble.c on a plain Raspberry Pi Pico 2 (no CYW43439):
// built instead of them when PICO_BOARD is pico2. Settings keep their WiFi
// fields, so the same flash image layout works on both boards.
#include "net.h"
#include "ble.h"

#include <stdio.h>

bool net_present(void) { return false; }
void net_init(void) {}
void net_task(void) {}
void net_apply_settings(void) {}
const char *net_state_str(void) { return "absent"; }
void net_ip_str(char *buf, size_t cap) { snprintf(buf, cap, "-"); }

void ble_init(void) {}
bool ble_connected(void) { return false; }

// BLE GATT control service (text commands in, replies notified).
#pragma once

#include <stdbool.h>

void ble_init(void);         // after cyw43_arch_init()
bool ble_connected(void);

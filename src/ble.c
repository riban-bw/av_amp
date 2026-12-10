// BLE peripheral exposing the command language over GATT.
//   Command characteristic: write a command (several lines may be separated by '\n').
//   Reply characteristic:   read the last reply, or enable notifications to receive
//                           it in MTU-sized chunks.

#include "ble.h"
#include "control.h"
#include "board_config.h"

#include <string.h>
#include <stdio.h>
#include "btstack.h"
#include "mixer_gatt.h"   // generated from mixer_gatt.gatt

#define CMD_HANDLE   ATT_CHARACTERISTIC_9f3c0002_5e4b_4b8a_9d6e_6c3a2f1b0a01_01_VALUE_HANDLE
#define REPLY_HANDLE ATT_CHARACTERISTIC_9f3c0003_5e4b_4b8a_9d6e_6c3a2f1b0a01_01_VALUE_HANDLE
#define REPLY_CCC    ATT_CHARACTERISTIC_9f3c0003_5e4b_4b8a_9d6e_6c3a2f1b0a01_01_CLIENT_CONFIGURATION_HANDLE

static btstack_packet_callback_registration_t hci_cb;
static hci_con_handle_t con = HCI_CON_HANDLE_INVALID;
static bool notify_on;
static char reply[1024];
static size_t reply_len, reply_sent;

// Advertising: flags + complete local name. Service UUID goes in the scan response.
static const uint8_t adv_data[] = {
    0x02, BLUETOOTH_DATA_TYPE_FLAGS, 0x06,
    0x0D, BLUETOOTH_DATA_TYPE_COMPLETE_LOCAL_NAME, 'r', 'i', 'b', 'a', 'n', ' ', 'A', 'V', ' ', 'A', 'm', 'p',   // DEVICE_NAME
};
static const uint8_t scan_resp[] = {
    0x11, BLUETOOTH_DATA_TYPE_COMPLETE_LIST_OF_128_BIT_SERVICE_CLASS_UUIDS,
    // 9f3c0001-5e4b-4b8a-9d6e-6c3a2f1b0a01, little-endian
    0x01, 0x0a, 0x1b, 0x2f, 0x3a, 0x6c, 0x6e, 0x9d, 0x8a, 0x4b, 0x4b, 0x5e, 0x01, 0x00, 0x3c, 0x9f,
};

bool ble_connected(void) { return con != HCI_CON_HANDLE_INVALID; }

static void send_next_chunk(void) {
    if (!notify_on || con == HCI_CON_HANDLE_INVALID || reply_sent >= reply_len) return;
    uint16_t mtu = att_server_get_mtu(con);
    size_t n = reply_len - reply_sent;
    if (n > (size_t)(mtu - 3)) n = mtu - 3;
    att_server_notify(con, REPLY_HANDLE, (const uint8_t *)reply + reply_sent, (uint16_t)n);
    reply_sent += n;
    if (reply_sent < reply_len) att_server_request_can_send_now_event(con);
}

static void packet_handler(uint8_t type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel; (void)size;
    if (type != HCI_EVENT_PACKET) return;
    switch (hci_event_packet_get_type(packet)) {
    case ATT_EVENT_CONNECTED:
        con = att_event_connected_get_handle(packet);
        break;
    case ATT_EVENT_DISCONNECTED:
        con = HCI_CON_HANDLE_INVALID;
        notify_on = false;
        reply_len = reply_sent = 0;
        break;
    case ATT_EVENT_CAN_SEND_NOW:
        send_next_chunk();
        break;
    default:
        break;
    }
}

static uint16_t att_read(hci_con_handle_t h, uint16_t att_handle, uint16_t offset, uint8_t *buffer,
                         uint16_t buffer_size) {
    (void)h;
    if (att_handle == REPLY_HANDLE)
        return att_read_callback_handle_blob((const uint8_t *)reply, (uint16_t)reply_len, offset, buffer, buffer_size);
    return 0;
}

static int att_write(hci_con_handle_t h, uint16_t att_handle, uint16_t mode, uint16_t offset,
                     uint8_t *buffer, uint16_t size) {
    (void)mode; (void)offset;
    if (att_handle == REPLY_CCC) {
        notify_on = little_endian_read_16(buffer, 0) == GATT_CLIENT_CHARACTERISTICS_CONFIGURATION_NOTIFICATION;
        con = h;
        return 0;
    }
    if (att_handle != CMD_HANDLE) return 0;
    con = h;

    // Execute each line; concatenate replies.
    char line[193];
    reply_len = 0;
    size_t start = 0;
    for (size_t i = 0; i <= size; i++) {
        if (i == size || buffer[i] == '\n' || buffer[i] == '\r') {
            size_t n = i - start;
            if (n > 0) {
                if (n >= sizeof line) n = sizeof line - 1;
                memcpy(line, buffer + start, n);
                line[n] = 0;
                if (reply_len && reply_len < sizeof reply - 1) reply[reply_len++] = '\n';
                control_exec(line, reply + reply_len, sizeof reply - reply_len);
                reply_len += strlen(reply + reply_len);
            }
            start = i + 1;
        }
    }
    reply_sent = 0;
    if (notify_on) att_server_request_can_send_now_event(con);
    return 0;
}

void ble_init(void) {
    l2cap_init();
    sm_init();
    // "Just works" pairing is optional; commands work without pairing.
    sm_set_io_capabilities(IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
    att_server_init(profile_data, att_read, att_write);

    bd_addr_t null_addr = {0};
    gap_advertisements_set_params(160, 320, 0, 0, null_addr, 0x07, 0x00);   // 100-200 ms
    gap_advertisements_set_data(sizeof adv_data, (uint8_t *)adv_data);
    gap_scan_response_set_data(sizeof scan_resp, (uint8_t *)scan_resp);
    gap_advertisements_enable(1);

    hci_cb.callback = packet_handler;
    hci_add_event_handler(&hci_cb);
    att_server_register_packet_handler(packet_handler);
    hci_power_control(HCI_POWER_ON);
}

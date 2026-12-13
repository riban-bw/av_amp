#include "console.h"
#include "control.h"
#include "board_config.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/stdio/driver.h"
#include "tusb.h"

#define LINE_MAX 192
#define REPLY_MAX 4096    // twice the largest reply (state, help: ~1.6 kB); the web API caps replies at 2 kB

typedef struct {
    char buf[LINE_MAX];
    size_t len;
} line_t;

static line_t cdc_line;
static char reply[REPLY_MAX];

// Returns true when a complete line is ready in l->buf.
static bool feed(line_t *l, int c) {
    if (c == '\r' || c == '\n') {
        if (l->len == 0) return false;
        l->buf[l->len] = 0;
        l->len = 0;
        return true;
    }
    if (c == 0x08 || c == 0x7F) {             // backspace
        if (l->len) l->len--;
        return false;
    }
    if (c >= 0x20 && l->len < LINE_MAX - 1) l->buf[l->len++] = (char)c;
    return false;
}

static void cdc_write_all(const char *s, size_t n) {
    absolute_time_t deadline = make_timeout_time_ms(500);
    while (n && tud_cdc_connected()) {
        uint32_t w = tud_cdc_write(s, (uint32_t)n);
        s += w;
        n -= w;
        tud_cdc_write_flush();
        if (n) {
            tud_task();
            if (time_reached(deadline)) break;
        }
    }
}

// printf output goes to the USB CDC console (the UART pins drive the front
// panel encoder). Output is dropped when no terminal is open or the FIFO is full.
static void cdc_out_chars(const char *buf, int len) {
    if (!tud_cdc_connected()) return;
    tud_cdc_write(buf, (uint32_t)len);
    tud_cdc_write_flush();
}

static stdio_driver_t cdc_stdio = {
    .out_chars = cdc_out_chars,
#if PICO_STDIO_ENABLE_CRLF_SUPPORT
    .crlf_enabled = true,
#endif
};

void console_init(void) {
    stdio_set_driver_enabled(&cdc_stdio, true);
    printf("\n%s ready. Type 'help'.\n", DEVICE_NAME);
}

void console_task(void) {
    while (tud_cdc_available()) {
        char ch;
        if (tud_cdc_read(&ch, 1) != 1) break;
        if (feed(&cdc_line, (unsigned char)ch)) {
            control_exec(cdc_line.buf, reply, sizeof reply);
            cdc_write_all(reply, strlen(reply));
            cdc_write_all("\r\n", 2);
        }
    }
}

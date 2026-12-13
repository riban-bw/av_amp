#include "panel.h"
#include "panel_input.h"
#include "board_config.h"
#include "ui/ui.h"
#include "ui/gfx.h"
#include "control.h"
#include "usb_audio.h"
#include "i2s.h"
#include "net.h"
#include "ble.h"
#include "hdmi.h"
#include "cec.h"
#include "spdif.h"
#include "audio_engine.h"

#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/spi.h"
#include "hardware/dma.h"
#include "hardware/adc.h"
#include "hardware/gpio.h"
#include "hardware/clocks.h"
#include "hardware/irq.h"
#include "hardware/pwm.h"
#include <math.h>

#define LCD_SPI spi1

static int dma_ch = -1;
static uint bl_slice, bl_chan;
static float bl_level;            // current backlight level, % (fades toward the target)
#define BL_WRAP 6000u             // 25 kHz: the divider is worked out from clk_sys
static bool started;
static absolute_time_t next_frame, next_key;

// ---------------------------------------------------------------------------
// Encoder (GPIO interrupt; a raw handler so it coexists with the IR callback)
// ---------------------------------------------------------------------------
static volatile int32_t enc_quarters;
static uint8_t enc_ab;
static int32_t enc_used;

static inline uint8_t enc_read(void) {
    return (uint8_t)((gpio_get(PIN_ENC_A) ? 2u : 0u) | (gpio_get(PIN_ENC_B) ? 1u : 0u));
}

static void enc_irq(void) {
    uint32_t mask = GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL;
    if (gpio_get_irq_event_mask(PIN_ENC_A) & mask) gpio_acknowledge_irq(PIN_ENC_A, mask);
    if (gpio_get_irq_event_mask(PIN_ENC_B) & mask) gpio_acknowledge_irq(PIN_ENC_B, mask);
    uint8_t ab = enc_read();
    enc_quarters += enc_delta(enc_ab, ab);
    enc_ab = ab;
}

// ---------------------------------------------------------------------------
// ST7789
// ---------------------------------------------------------------------------
static void lcd_cmd(uint8_t c, const uint8_t *data, size_t n) {
    spi_set_format(LCD_SPI, 8, SPI_CPOL_1, SPI_CPHA_1, SPI_MSB_FIRST);
    while (spi_is_busy(LCD_SPI)) tight_loop_contents();
    gpio_put(PIN_LCD_DC, 0);
    spi_write_blocking(LCD_SPI, &c, 1);
    while (spi_is_busy(LCD_SPI)) tight_loop_contents();
    gpio_put(PIN_LCD_DC, 1);
    if (n) spi_write_blocking(LCD_SPI, data, n);
}

static void lcd_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    uint8_t ca[4] = { (uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1 };
    uint8_t ra[4] = { (uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1 };
    lcd_cmd(0x2A, ca, 4);   // CASET
    lcd_cmd(0x2B, ra, 4);   // RASET
    lcd_cmd(0x2C, NULL, 0); // RAMWR
}

static void lcd_init(void) {
    spi_init(LCD_SPI, LCD_SPI_HZ);
    gpio_set_function(PIN_LCD_SCK, GPIO_FUNC_SPI);
    gpio_set_function(PIN_LCD_MOSI, GPIO_FUNC_SPI);
    gpio_init(PIN_LCD_DC);
    gpio_set_dir(PIN_LCD_DC, GPIO_OUT);
    gpio_put(PIN_LCD_DC, 1);

    // RES is held by an RC at power-up; a software reset covers warm restarts.
    lcd_cmd(0x01, NULL, 0);                     // SWRESET
    sleep_ms(150);
    lcd_cmd(0x11, NULL, 0);                     // SLPOUT
    sleep_ms(120);
    uint8_t colmod = 0x55;                      // 16 bits per pixel
    lcd_cmd(0x3A, &colmod, 1);
    uint8_t madctl = LCD_MADCTL;
    lcd_cmd(0x36, &madctl, 1);
    lcd_cmd(LCD_INVERT ? 0x21 : 0x20, NULL, 0); // INVON / INVOFF
    lcd_cmd(0x13, NULL, 0);                     // NORON

    dma_ch = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config((uint)dma_ch);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_16);
    channel_config_set_dreq(&c, spi_get_dreq(LCD_SPI, true));
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    dma_channel_configure((uint)dma_ch, &c, &spi_get_hw(LCD_SPI)->dr, gfx_fb, 0, false);
}

// Send the whole framebuffer by DMA (16-bit SPI frames: RGB565 big-endian on the wire).
static void lcd_push_frame(void) {
    lcd_window(0, 0, GFX_W - 1, GFX_H - 1);
    while (spi_is_busy(LCD_SPI)) tight_loop_contents();
    spi_set_format(LCD_SPI, 16, SPI_CPOL_1, SPI_CPHA_1, SPI_MSB_FIRST);
    dma_channel_set_read_addr((uint)dma_ch, gfx_fb, false);
    dma_channel_set_trans_count((uint)dma_ch, GFX_W * GFX_H, true);
}

static bool lcd_busy(void) {
    return dma_channel_is_busy((uint)dma_ch) || spi_is_busy(LCD_SPI);
}

// ---------------------------------------------------------------------------
// Backlight: PWM through Q1, with a perceptual (gamma 2.2) curve
// ---------------------------------------------------------------------------
static void bl_init(void) {
    bl_slice = pwm_gpio_to_slice_num(PIN_LCD_BL);
    bl_chan = pwm_gpio_to_channel(PIN_LCD_BL);
    pwm_config c = pwm_get_default_config();
    pwm_config_set_clkdiv(&c, (float)clock_get_hz(clk_sys) / ((float)BL_WRAP * (float)LCD_BL_PWM_HZ));
    pwm_config_set_wrap(&c, BL_WRAP - 1u);
    pwm_config_set_output_polarity(&c, LCD_BL_ACTIVE_LOW && bl_chan == PWM_CHAN_A,
                                   LCD_BL_ACTIVE_LOW && bl_chan == PWM_CHAN_B);
    pwm_init(bl_slice, &c, true);
    pwm_set_chan_level(bl_slice, bl_chan, 0);
    gpio_set_function(PIN_LCD_BL, GPIO_FUNC_PWM);
}

static void bl_update(uint8_t target) {
    float t = (float)target;
    bl_level += (t - bl_level) * 0.25f;          // about 150 ms fade at 25 fps
    if (fabsf(t - bl_level) < 0.2f) bl_level = t;
    float duty = powf(bl_level / 100.0f, 2.2f);
    pwm_set_chan_level(bl_slice, bl_chan, (uint16_t)(duty * (float)BL_WRAP + 0.5f));
}

// ---------------------------------------------------------------------------
// UI host interface
// ---------------------------------------------------------------------------
void ui_host_exec(const char *cmd, char *reply, size_t cap) {
    control_exec(cmd, reply, cap);
}

void ui_host_status(ui_status_t *st) {
    const usb_audio_status_t *u = usb_audio_status();
    st->clock_ok = i2s_clock_present();
    st->usb_mounted = u->mounted;
    st->usb_streaming = u->play_streaming || u->rec_streaming;
    st->wireless = net_present();
    st->ble = ble_connected();
    st->wifi = net_state_str();
    net_ip_str(st->ip, sizeof st->ip);
    spdif_status_t sp;
    spdif_status(&sp);
    st->spdif_signal = sp.src >= 0;
    st->spdif_on = sp.state == SPDIF_ACTIVE;
    st->spdif_src = spdif_src_name(sp.src);
    st->spdif_fs = sp.fs;
    st->fs = AUDIO_FS;
    st->usb_ok = u->ok;
    st->usb_resampling = u->resampling;
    control_spdif_desc(st->spdif_fmt, sizeof st->spdif_fmt);
    st->ac3 = strncmp(st->spdif_fmt, "Dolby", 5) != 0 ? 0 : (engine_ac3.play == AC3_PLAYING ? 2 : 1);
    st->prologic = engine_pl_active;
    st->tv_play = (uint8_t)sp.play;
    hdmi_status_t h;
    hdmi_status(&h);
    st->tv = h.tv;
    cec_pa_str(h.pa, st->tv_pa, sizeof st->tv_pa);
    st->cec_claimed = h.la == CEC_LA_AUDIO;
    st->arc = h.arc;
    st->arc_refused = h.arc_refused;
    st->sam = h.sam;
}

// ---------------------------------------------------------------------------
// Keys (ADC ladder, sampled every 5 ms, 3 equal samples to accept)
// ---------------------------------------------------------------------------
static uint8_t key_raw_last, key_stable, key_count;
static uint32_t push_down_ms;
static bool push_long_sent;

static void keys_poll(uint32_t now) {
    adc_select_input(KEYS_ADC_INPUT);
    uint8_t k = keys_decode(adc_read());
    if (k != key_raw_last) {
        key_raw_last = k;
        key_count = 0;
    } else if (key_count < 3 && ++key_count == 3 && k != key_stable) {
        uint8_t down = k & (uint8_t)~key_stable, up = key_stable & (uint8_t)~k;
        key_stable = k;
        if (down & KEY_PUSH) { push_down_ms = now; push_long_sent = false; }
        if ((up & KEY_PUSH) && !push_long_sent) ui_event(UI_PRESS, 0, now);
        if (down & KEY_K0) ui_event(UI_BACK, 0, now);
    }
    if ((key_stable & KEY_PUSH) && !push_long_sent && now - push_down_ms >= KEY_LONG_MS) {
        push_long_sent = true;
        ui_event(UI_LONG, 0, now);
    }
}

// ---------------------------------------------------------------------------
void panel_init(void) {
    gpio_init(PIN_ENC_A);
    gpio_init(PIN_ENC_B);
    gpio_set_dir(PIN_ENC_A, GPIO_IN);
    gpio_set_dir(PIN_ENC_B, GPIO_IN);
    gpio_pull_up(PIN_ENC_A);            // external 10k pull-ups are fitted too
    gpio_pull_up(PIN_ENC_B);
    enc_ab = enc_read();
    gpio_add_raw_irq_handler_masked((1u << PIN_ENC_A) | (1u << PIN_ENC_B), enc_irq);
    gpio_set_irq_enabled(PIN_ENC_A, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, true);
    gpio_set_irq_enabled(PIN_ENC_B, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, true);
    irq_set_enabled(IO_IRQ_BANK0, true);

    adc_init();
    adc_gpio_init(PIN_KEYS);

    lcd_init();
    ui_init();
    ui_render(to_ms_since_boot(get_absolute_time()));
    lcd_push_frame();
    while (lcd_busy()) tight_loop_contents();   // first frame complete: now light it
    lcd_cmd(0x29, NULL, 0);                     // DISPON (the panel starts in display-off after SWRESET)
    bl_init();
    next_frame = make_timeout_time_ms(1000 / LCD_FPS_MAX);
    next_key = get_absolute_time();
    started = true;
}

bool panel_present(void) { return started; }

void panel_task(void) {
    if (!started) return;
    uint32_t now = to_ms_since_boot(get_absolute_time());

    if (time_reached(next_key)) {
        next_key = make_timeout_time_ms(5);
        keys_poll(now);
    }

    int32_t q = enc_quarters;
    int32_t detents = (q - enc_used) / ENC_STEPS_PER_DETENT;
    if (detents) {
        enc_used += detents * ENC_STEPS_PER_DETENT;
        ui_event(UI_ROTATE, ENC_REVERSE ? -(int)detents : (int)detents, now);
    }

    // Render only between DMA transfers, so the frame never tears mid-draw.
    if (time_reached(next_frame) && !lcd_busy()) {
        next_frame = make_timeout_time_ms(1000 / LCD_FPS_MAX);
        ui_render(now);
        lcd_push_frame();
        bl_update(ui_backlight(now));
    }
}

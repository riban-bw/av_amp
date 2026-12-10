// I2S capture/playback on PIO, slaved to BCK/LRCK from the master PCM1808.
// PIO0 SM0 receives all 8 ADC lines, PIO1 SM0 transmits all 8 DAC lines.
// Each streams through an endless DMA channel into a 4 KiB ring: no
// interrupts, no chaining.

#include "i2s.h"
#include "i2s_programs.h"

#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"

uint32_t i2s_rx_ring[RING_WORDS] __attribute__((aligned(RING_BYTES)));
uint32_t i2s_tx_ring[RING_WORDS] __attribute__((aligned(RING_BYTES)));

#define PIO_RX pio0
#define PIO_TX pio1
#define SM 0u

static uint16_t rx_prog[I2S_PROG_LEN];
static uint16_t tx_prog[I2S_PROG_LEN];
static int rx_dma, tx_dma;

static void preload_y(PIO pio, uint sm) {
    // y = loop count via the TX FIFO; then empty the OSR so the first 'out' autopulls.
    pio_sm_put_blocking(pio, sm, I2S_FRAME_LOOP_COUNT);
    pio_sm_exec(pio, sm, pio_encode_pull(false, true));
    pio_sm_exec(pio, sm, pio_encode_mov(pio_y, pio_osr));
    pio_sm_exec(pio, sm, pio_encode_out(pio_null, 32));
}

void i2s_init(void) {
    i2s_build_programs(rx_prog, tx_prog, PIN_BCK);

    gpio_init(PIN_BCK);
    gpio_set_dir(PIN_BCK, GPIO_IN);
    gpio_init(PIN_LRCK);
    gpio_set_dir(PIN_LRCK, GPIO_IN);
    // I2S: LRCK low = left. Invert so the programs' frame sync is high for the left slot.
    gpio_set_inover(PIN_LRCK, GPIO_OVERRIDE_INVERT);

    pio_program_t prog_rx = { .instructions = rx_prog, .length = I2S_PROG_LEN, .origin = -1 };
    pio_program_t prog_tx = { .instructions = tx_prog, .length = I2S_PROG_LEN, .origin = -1 };
    uint off_rx = pio_add_program(PIO_RX, &prog_rx);
    uint off_tx = pio_add_program(PIO_TX, &prog_tx);

    // ---- Receive: 8 ADC lines ----
    pio_sm_claim(PIO_RX, SM);
    for (uint n = 0; n < I2S_LANES; n++) {
        uint pin = PIN_ADC_BASE + n;
        gpio_init(pin);
        gpio_set_dir(pin, GPIO_IN);
        gpio_pull_up(pin);   // an unfitted ADC reads all ones (see hw.c presence detection)
    }
    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, off_rx, off_rx + I2S_PROG_LEN - 1);
    sm_config_set_in_pins(&c, PIN_ADC_BASE);
    sm_config_set_jmp_pin(&c, PIN_LRCK);
    sm_config_set_in_shift(&c, false, true, 32);
    sm_config_set_clkdiv_int_frac8(&c, 1, 0);
    pio_sm_init(PIO_RX, SM, off_rx, &c);
    preload_y(PIO_RX, SM);
    pio_sm_clear_fifos(PIO_RX, SM);

    rx_dma = dma_claim_unused_channel(true);
    dma_channel_config d = dma_channel_get_default_config(rx_dma);
    channel_config_set_transfer_data_size(&d, DMA_SIZE_32);
    channel_config_set_read_increment(&d, false);
    channel_config_set_write_increment(&d, true);
    channel_config_set_ring(&d, true, RING_BITS);
    channel_config_set_dreq(&d, pio_get_dreq(PIO_RX, SM, false));
    channel_config_set_high_priority(&d, true);
    dma_channel_configure(rx_dma, &d, i2s_rx_ring, &PIO_RX->rxf[SM], dma_encode_endless_transfer_count(), true);

    // ---- Transmit: 8 DAC lines ----
    pio_sm_claim(PIO_TX, SM);
    for (uint n = 0; n < I2S_LANES; n++) pio_gpio_init(PIO_TX, PIN_DAC_BASE + n);
    pio_sm_set_consecutive_pindirs(PIO_TX, SM, PIN_DAC_BASE, I2S_LANES, true);
    c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, off_tx, off_tx + I2S_PROG_LEN - 1);
    sm_config_set_out_pins(&c, PIN_DAC_BASE, I2S_LANES);
    sm_config_set_jmp_pin(&c, PIN_LRCK);
    sm_config_set_out_shift(&c, false, true, 32);
    sm_config_set_clkdiv_int_frac8(&c, 1, 0);
    pio_sm_init(PIO_TX, SM, off_tx, &c);
    preload_y(PIO_TX, SM);
    pio_sm_clear_fifos(PIO_TX, SM);

    for (uint i = 0; i < RING_WORDS; i++) i2s_tx_ring[i] = 0;

    tx_dma = dma_claim_unused_channel(true);
    d = dma_channel_get_default_config(tx_dma);
    channel_config_set_transfer_data_size(&d, DMA_SIZE_32);
    channel_config_set_read_increment(&d, true);
    channel_config_set_write_increment(&d, false);
    channel_config_set_ring(&d, false, RING_BITS);
    channel_config_set_dreq(&d, pio_get_dreq(PIO_TX, SM, true));
    channel_config_set_high_priority(&d, true);
    dma_channel_configure(tx_dma, &d, &PIO_TX->txf[SM], i2s_tx_ring, dma_encode_endless_transfer_count(), true);
}

void i2s_start(void) {
    // PIO0 SM0 and PIO1 SM0 started in the same cycle (RP2350 multi-PIO sync).
    pio_enable_sm_multi_mask_in_sync(PIO_RX, 0, 1u << SM, 1u << SM);
}

uint32_t __not_in_flash_func(i2s_rx_frame_pos)(void) {
    uint32_t addr = dma_hw->ch[rx_dma].write_addr;
    return ((addr - (uint32_t)i2s_rx_ring) & (RING_BYTES - 1u)) / (RAW_WORDS_PER_FRAME * 4u);
}

uint32_t __not_in_flash_func(i2s_tx_frame_pos)(void) {
    uint32_t addr = dma_hw->ch[tx_dma].read_addr;
    return ((addr - (uint32_t)i2s_tx_ring) & (RING_BYTES - 1u)) / (RAW_WORDS_PER_FRAME * 4u);
}

bool i2s_clock_present(void) {
    uint32_t seen = 0;
    for (int i = 0; i < 4000 && seen != 3u; i++) {
        seen |= gpio_get(PIN_LRCK) ? 2u : 1u;
        busy_wait_at_least_cycles(50);   // ~1.3 ms total: > one 48 kHz period
    }
    return seen == 3u;
}

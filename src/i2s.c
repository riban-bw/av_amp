// I2S capture/playback on PIO. PIO2 makes SCKI, BCK and LRCK from clk_sys
// (153.6 MHz = 3200 fs) on GP9/GP14/GP15, for every converter. PIO0 SM0
// receives all 4 ADC lines and PIO1 SM0-SM2 transmit the three DAC lines; they
// follow BCK/LRCK by reading GP14/GP15 back. PIO0 SM1 and SM2 are the digital
// input receivers (optical on GP10, ARC on GP13), each at its source's rate.
// Each streams through an endless DMA channel into a 4 KiB ring: no
// interrupts, no chaining.

#include "i2s.h"
#include "i2s_programs.h"

#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/clocks.h"
#include <stdio.h>

uint32_t i2s_rx_ring[RX_RING_WORDS] __attribute__((aligned(RX_RING_BYTES)));
uint32_t i2s_tx_ring[N_DAC][TX_RING_WORDS] __attribute__((aligned(TX_RING_BYTES)));   // each row 512 B
uint32_t i2s_sp_ring[N_SPDIF][SP_RING_WORDS] __attribute__((aligned(SP_RING_BYTES)));   // each row 2 KiB

#define PIO_RX pio0
#define PIO_TX pio1
#define PIO_CLK pio2
#define SM 0u
#define SM_SP0 1u      // receivers: PIO0 SM1 (optical), SM2 (ARC)
#define SM_SCKI 0u
#define SM_BCK 1u

static uint16_t rx_prog[I2S_PROG_LEN];
static uint16_t tx_prog[I2S_PROG_LEN];
static uint16_t scki_prog[CLK_SCKI_PROG_LEN];
static uint16_t bck_prog[CLK_BCK_PROG_LEN];
static bool clock_ok;
static int rx_dma, tx_dma[N_DAC], sp_dma[N_SPDIF];
static const uint dac_pins[N_DAC] = { PIN_DAC, PIN_DAC2, PIN_DAC3 };
#define TX_SM_MASK ((1u << N_DAC) - 1u)      // PIO1 SM0..SM(N_DAC-1)
static uint16_t sp_prog[SPDIF_RX_PROG_LEN];
static uint off_sp;
static const uint sp_pins[N_SPDIF] = { PIN_SPDIF_OPT, PIN_ARC };

// Receiver settings: P polls (odd), K = 2P + 5 cycles per UI, clock divider
// 153.6 MHz / (K x 128 fs) in 1/256 steps (i2s_programs.h; checked against
// jittered signals by test/pio_sim.py).
const uint32_t sp_rate_hz[SP_RATES] = { 32000, 44100, 48000, 88200, 96000 };
static const uint8_t sp_p[SP_RATES] = { 15, 11, 9, 3, 3 };
static const uint16_t sp_div256[SP_RATES] = { 274, 258, 278, 317, 291 };

static void preload_y(PIO pio, uint sm) {
    // y = loop count via the TX FIFO; then empty the OSR so the first 'out' autopulls.
    pio_sm_put_blocking(pio, sm, I2S_FRAME_LOOP_COUNT);
    pio_sm_exec(pio, sm, pio_encode_pull(false, true));
    pio_sm_exec(pio, sm, pio_encode_mov(pio_y, pio_osr));
    pio_sm_exec(pio, sm, pio_encode_out(pio_null, 32));
}

// Clock outputs: PIO2 SM0 = SCKI, SM1 = BCK + LRCK. Configured stopped, low.
static void clock_init(void) {
    i2s_build_clock_programs(scki_prog, bck_prog);
    // clk_sys must be exactly 3200 fs for exact 256 fs / 64 fs / fs clocks (CMakeLists.txt).
    clock_ok = clock_get_hz(clk_sys) == AUDIO_SYS_CLK_HZ;
    if (!clock_ok)
        printf("i2s: clk_sys is %lu Hz, not %lu: audio clocks disabled\n",
               (unsigned long)clock_get_hz(clk_sys), (unsigned long)AUDIO_SYS_CLK_HZ);

    pio_program_t ps = { .instructions = scki_prog, .length = CLK_SCKI_PROG_LEN, .origin = -1 };
    pio_program_t pb = { .instructions = bck_prog, .length = CLK_BCK_PROG_LEN, .origin = -1 };
    uint off_s = pio_add_program(PIO_CLK, &ps);
    uint off_b = pio_add_program(PIO_CLK, &pb);
    pio_sm_claim(PIO_CLK, SM_SCKI);
    pio_sm_claim(PIO_CLK, SM_BCK);

    const uint pins[3] = { PIN_SCKI, PIN_BCK_OUT, PIN_LRCK_OUT };
    for (int i = 0; i < 3; i++) {
        pio_gpio_init(PIO_CLK, pins[i]);
        gpio_set_slew_rate(pins[i], GPIO_SLEW_RATE_FAST);
        gpio_set_drive_strength(pins[i], GPIO_DRIVE_STRENGTH_8MA);
    }

    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, off_s, off_s + CLK_SCKI_PROG_LEN - 1);
    sm_config_set_set_pins(&c, PIN_SCKI, 1);
    sm_config_set_clkdiv_int_frac8(&c, 1, 0);
    pio_sm_init(PIO_CLK, SM_SCKI, off_s, &c);
    pio_sm_set_pins_with_mask(PIO_CLK, SM_SCKI, 0, 1u << PIN_SCKI);
    pio_sm_set_consecutive_pindirs(PIO_CLK, SM_SCKI, PIN_SCKI, 1, true);

    c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, off_b, off_b + CLK_BCK_PROG_LEN - 1);
    sm_config_set_sideset(&c, 2, false, false);
    sm_config_set_sideset_pins(&c, PIN_BCK_OUT);      // BCK = GP14, LRCK = GP15
    sm_config_set_clkdiv_int_frac8(&c, 1, 0);
    pio_sm_init(PIO_CLK, SM_BCK, off_b, &c);
    pio_sm_set_pins_with_mask(PIO_CLK, SM_BCK, 0, (1u << PIN_BCK_OUT) | (1u << PIN_LRCK_OUT));
    pio_sm_set_consecutive_pindirs(PIO_CLK, SM_BCK, PIN_BCK_OUT, 2, true);
}

void i2s_init(void) {
    i2s_build_programs(rx_prog, tx_prog, PIN_BCK);

    clock_init();
    // The receive/transmit machines read BCK/LRCK back from the clock pins.
    // I2S: LRCK low = left. Invert LRCK's input (only the input: the pin still
    // drives true LRCK) so the programs' frame sync is high for the left slot.
    gpio_set_inover(PIN_LRCK, GPIO_OVERRIDE_INVERT);

    pio_program_t prog_rx = { .instructions = rx_prog, .length = I2S_PROG_LEN, .origin = -1 };
    pio_program_t prog_tx = { .instructions = tx_prog, .length = I2S_PROG_LEN, .origin = -1 };
    uint off_rx = pio_add_program(PIO_RX, &prog_rx);
    uint off_tx = pio_add_program(PIO_TX, &prog_tx);

    // ---- Receive: 4 ADC lines ----
    pio_sm_claim(PIO_RX, SM);
    for (uint n = 0; n < I2S_RX_LANES; n++) {
        uint pin = PIN_ADC_BASE + n;
        gpio_init(pin);
        gpio_set_dir(pin, GPIO_IN);
        gpio_pull_up(pin);   // an unfitted ADC line reads a steady level (the ADC count is a build setting)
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
    channel_config_set_ring(&d, true, RX_RING_BITS);
    channel_config_set_dreq(&d, pio_get_dreq(PIO_RX, SM, false));
    channel_config_set_high_priority(&d, true);
    dma_channel_configure(rx_dma, &d, i2s_rx_ring, &PIO_RX->rxf[SM], dma_encode_endless_transfer_count(), true);

    // ---- Digital input receivers: PIO0 SM1 (optical), SM2 (ARC), one program ----
    i2s_build_spdif_program(sp_prog);
    pio_program_t prog_sp = { .instructions = sp_prog, .length = SPDIF_RX_PROG_LEN, .origin = -1 };
    off_sp = pio_add_program(PIO_RX, &prog_sp);
    for (uint n = 0; n < N_SPDIF; n++) {
        uint sm = SM_SP0 + n, pin = sp_pins[n];
        pio_sm_claim(PIO_RX, sm);
        gpio_init(pin);
        gpio_set_dir(pin, GPIO_IN);
        gpio_pull_down(pin);             // nothing fitted: a steady level, never a signal
        c = pio_get_default_sm_config();
        sm_config_set_wrap(&c, off_sp, off_sp + 11u);      // rwait (11) wraps to hi (0)
        sm_config_set_in_pins(&c, pin);
        sm_config_set_jmp_pin(&c, pin);
        sm_config_set_in_shift(&c, false, true, 32);       // MSB first, autopush 32
        sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
        pio_sm_init(PIO_RX, sm, off_sp, &c);
        for (uint i = 0; i < SP_RING_WORDS; i++) i2s_sp_ring[n][i] = 0;
        sp_dma[n] = dma_claim_unused_channel(true);
        d = dma_channel_get_default_config(sp_dma[n]);
        channel_config_set_transfer_data_size(&d, DMA_SIZE_32);
        channel_config_set_read_increment(&d, false);
        channel_config_set_write_increment(&d, true);
        channel_config_set_ring(&d, true, SP_RING_BITS);
        channel_config_set_dreq(&d, pio_get_dreq(PIO_RX, sm, false));
        dma_channel_configure(sp_dma[n], &d, i2s_sp_ring[n], &PIO_RX->rxf[sm], dma_encode_endless_transfer_count(),
                              true);
        i2s_sp_set_rate(n, SP_RATE_44K1);
    }

    // ---- Transmit: one machine per DAC line (PIO1 SM n -> DAC n+1), same program ----
    for (uint n = 0; n < N_DAC; n++) {
        uint pin = dac_pins[n];
        pio_sm_claim(PIO_TX, n);
        pio_gpio_init(PIO_TX, pin);
        pio_sm_set_consecutive_pindirs(PIO_TX, n, pin, I2S_TX_LANES, true);
        c = pio_get_default_sm_config();
        sm_config_set_wrap(&c, off_tx, off_tx + I2S_PROG_LEN - 1);
        sm_config_set_out_pins(&c, pin, I2S_TX_LANES);
        sm_config_set_jmp_pin(&c, PIN_LRCK);
        sm_config_set_out_shift(&c, false, true, 32);
        sm_config_set_clkdiv_int_frac8(&c, 1, 0);
        pio_sm_init(PIO_TX, n, off_tx, &c);
        preload_y(PIO_TX, n);
        pio_sm_clear_fifos(PIO_TX, n);

        for (uint i = 0; i < TX_RING_WORDS; i++) i2s_tx_ring[n][i] = 0;

        tx_dma[n] = dma_claim_unused_channel(true);
        d = dma_channel_get_default_config(tx_dma[n]);
        channel_config_set_transfer_data_size(&d, DMA_SIZE_32);
        channel_config_set_read_increment(&d, true);
        channel_config_set_write_increment(&d, false);
        channel_config_set_ring(&d, false, TX_RING_BITS);
        channel_config_set_dreq(&d, pio_get_dreq(PIO_TX, n, true));
        channel_config_set_high_priority(&d, true);
        dma_channel_configure(tx_dma[n], &d, &PIO_TX->txf[n], i2s_tx_ring[n], dma_encode_endless_transfer_count(),
                              true);
    }
}

void i2s_start(void) {
    // Clocks first: both clock machines from the same cycle, so SCKI and BCK keep
    // a fixed phase (the PCM1808 needs SCKI and LRCK synchronous, any phase).
    if (clock_ok) {
        pio_clkdiv_restart_sm_mask(PIO_CLK, (1u << SM_SCKI) | (1u << SM_BCK));
        pio_enable_sm_mask_in_sync(PIO_CLK, (1u << SM_SCKI) | (1u << SM_BCK));
    }
    // PIO0 SM0 and PIO1 SM0-2 started in the same cycle (RP2350 multi-PIO
    // sync); each waits for the next frame start, so the ADC ring fills in
    // step with the three DAC rings being read. (The digital input receivers
    // run on their own: their data is not in step with our clocks.)
    pio_enable_sm_multi_mask_in_sync(PIO_RX, 0, 1u << SM, TX_SM_MASK);
}

void i2s_sp_set_rate(uint32_t n, sp_rate_t r) {
    uint sm = SM_SP0 + n;
    pio_sm_set_enabled(PIO_RX, sm, false);
    pio_sm_set_clkdiv_int_frac8(PIO_RX, sm, sp_div256[r] >> 8, sp_div256[r] & 0xFFu);
    // OSR = P, X = P - 1, via the TX FIFO (joined to RX, so unjoin briefly).
    pio_sm_restart(PIO_RX, sm);
    hw_clear_bits(&PIO_RX->sm[sm].shiftctrl, PIO_SM0_SHIFTCTRL_FJOIN_RX_BITS);
    pio_sm_clear_fifos(PIO_RX, sm);
    pio_sm_put(PIO_RX, sm, sp_p[r] - 1u);
    pio_sm_exec(PIO_RX, sm, pio_encode_pull(false, true));
    pio_sm_exec(PIO_RX, sm, pio_encode_mov(pio_x, pio_osr));
    pio_sm_put(PIO_RX, sm, sp_p[r]);
    pio_sm_exec(PIO_RX, sm, pio_encode_pull(false, true));
    hw_set_bits(&PIO_RX->sm[sm].shiftctrl, PIO_SM0_SHIFTCTRL_FJOIN_RX_BITS);
    pio_sm_clkdiv_restart(PIO_RX, sm);
    pio_sm_exec(PIO_RX, sm, pio_encode_jmp(off_sp));
    pio_sm_set_enabled(PIO_RX, sm, true);
}

uint32_t __not_in_flash_func(i2s_sp_word_pos)(uint32_t n) {
    uint32_t addr = dma_hw->ch[sp_dma[n]].write_addr;
    return ((addr - (uint32_t)i2s_sp_ring[n]) & (SP_RING_BYTES - 1u)) / 4u;
}

uint32_t __not_in_flash_func(i2s_rx_frame_pos)(void) {
    uint32_t addr = dma_hw->ch[rx_dma].write_addr;
    return ((addr - (uint32_t)i2s_rx_ring) & (RX_RING_BYTES - 1u)) / (RX_WORDS_PER_FRAME * 4u);
}

uint32_t __not_in_flash_func(i2s_tx_frame_pos)(void) {
    uint32_t addr = dma_hw->ch[tx_dma[0]].read_addr;
    return ((addr - (uint32_t)i2s_tx_ring[0]) & (TX_RING_BYTES - 1u)) / (TX_WORDS_PER_FRAME * 4u);
}

bool i2s_clock_present(void) {
    uint32_t seen = 0;
    for (int i = 0; i < 4000 && seen != 3u; i++) {
        seen |= gpio_get(PIN_LRCK) ? 2u : 1u;
        busy_wait_at_least_cycles(50);   // ~1.3 ms total: > one 48 kHz period
    }
    return seen == 3u;
}

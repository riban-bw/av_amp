#include "i2s_programs.h"

// One state machine per direction: every BCK rising edge the RX machine shifts
// in 4 bits (one per ADC line, line n = bit n), so each word carries 8
// bit-times and the engine transposes them into samples. The TX machine shifts
// out 1 bit per BCK on the single DAC line: its words are plain samples.
//
// Framing: the frame sync is LRCK with its input inverted (gpio inover), so it
// is HIGH during the left channel. I2S starts the left channel one BCK after
// the LRCK edge, so "FS" is high when the last bit of the previous frame is
// sampled. The programs use this to check alignment every frame.
//
// Receive program
//  0 fs_low:   wait 0 gpio BCK
//  1           wait 1 gpio BCK
//  2           jmp pin fs_low         ; wait until FS seen low on a rising edge
//  3 fs_high:  wait 0 gpio BCK
//  4           wait 1 gpio BCK
//  5           jmp pin frame          ; FS high: next rising edge is left MSB
//  6           jmp fs_high
//  7 frame:    mov x, y               ; y preloaded with 62
//  8 bitloop:  wait 0 gpio BCK
//  9           wait 1 gpio BCK
// 10           in pins, 4             ; autopush every 8 bit-times
// 11           jmp x-- bitloop
// 12           wait 0 gpio BCK
// 13           wait 1 gpio BCK
// 14           in pins, 4             ; last bit-time of frame
// 15           jmp pin frame          ; FS high here = still aligned
// 16           jmp fs_high            ; lost alignment: resynchronise
//
// Transmit program: same framing. Each bit is launched on the BCK falling
// edge (as I2S specifies), which at 64 fs gives set-up and hold of about half a
// BCK period (~160 ns) each, minus synchroniser delay (see test/pio_sim.py).
//  7 frame:   mov x, y
//  8 bitloop: wait 0 gpio BCK
//  9          out pins, 1          ; autopull every 32 bit-times
// 10          wait 1 gpio BCK      ; converters sample here
// 11          jmp x-- bitloop
// 12          wait 0 gpio BCK
// 13          out pins, 1          ; last bit-time of frame
// 14          wait 1 gpio BCK      ; FS sampled here
// 15          jmp pin frame
// 16          jmp fs_high
void i2s_build_programs(uint16_t *rx_prog, uint16_t *tx_prog, uint bck) {
    uint16_t *p = rx_prog;
    p[0]  = pio_encode_wait_gpio(false, bck);
    p[1]  = pio_encode_wait_gpio(true, bck);
    p[2]  = pio_encode_jmp_pin(0);
    p[3]  = pio_encode_wait_gpio(false, bck);
    p[4]  = pio_encode_wait_gpio(true, bck);
    p[5]  = pio_encode_jmp_pin(7);
    p[6]  = pio_encode_jmp(3);
    p[7]  = pio_encode_mov(pio_x, pio_y);
    p[8]  = pio_encode_wait_gpio(false, bck);
    p[9]  = pio_encode_wait_gpio(true, bck);
    p[10] = pio_encode_in(pio_pins, I2S_RX_LANES);
    p[11] = pio_encode_jmp_x_dec(8);
    p[12] = pio_encode_wait_gpio(false, bck);
    p[13] = pio_encode_wait_gpio(true, bck);
    p[14] = pio_encode_in(pio_pins, I2S_RX_LANES);
    p[15] = pio_encode_jmp_pin(7);
    p[16] = pio_encode_jmp(3);

    p = tx_prog;
    for (int i = 0; i < 8; i++) p[i] = rx_prog[i];
    p[8]  = pio_encode_wait_gpio(false, bck);
    p[9]  = pio_encode_out(pio_pins, I2S_TX_LANES);
    p[10] = pio_encode_wait_gpio(true, bck);
    p[11] = pio_encode_jmp_x_dec(8);
    p[12] = pio_encode_wait_gpio(false, bck);
    p[13] = pio_encode_out(pio_pins, I2S_TX_LANES);
    p[14] = pio_encode_wait_gpio(true, bck);
    p[15] = pio_encode_jmp_pin(7);
    p[16] = pio_encode_jmp(3);
}

// SCKI program (set pins = SCKI):
//  0  set pins, 1 [5]    ; 6 high
//  1  set pins, 0 [5]    ; 6 low   -> 12
//  2  set pins, 1 [5]    ; 6 high
//  3  set pins, 0 [6]    ; 7 low   -> 13, wrap
//
// BCK/LRCK program (2 side-set pins: BCK = bit 0, LRCK = bit 1; no opt bit):
//  0  left:  set x, 31      side 0b00 [7]   ; first left bit: BCK low, LRCK low
//  1         jmp lmid       side 0b00 [7]
//  2  lbit:  nop            side 0b00 [7]
//  3         nop            side 0b00 [7]
//  4  lmid:  nop            side 0b00 [7]
//  5         nop            side 0b00       ; 25 low
//  6         nop            side 0b01 [7]
//  7         nop            side 0b01 [7]
//  8         nop            side 0b01 [7]
//  9         jmp x-- lbit   side 0b01       ; 25 high, 32 bits
// 10..19     the same with LRCK high (right channel), then wrap to 0
static uint16_t ss(uint16_t instr, uint side, uint delay) {
    return (uint16_t)(instr | pio_encode_sideset(2, side) | pio_encode_delay(delay));
}

void i2s_build_clock_programs(uint16_t *scki, uint16_t *bck) {
    scki[0] = (uint16_t)(pio_encode_set(pio_pins, 1) | pio_encode_delay(5));
    scki[1] = (uint16_t)(pio_encode_set(pio_pins, 0) | pio_encode_delay(5));
    scki[2] = (uint16_t)(pio_encode_set(pio_pins, 1) | pio_encode_delay(5));
    scki[3] = (uint16_t)(pio_encode_set(pio_pins, 0) | pio_encode_delay(6));

    for (uint h = 0; h < 2; h++) {
        uint16_t *p = &bck[h * 10];
        uint base = h * 10, lr = h << 1;
        p[0] = ss(pio_encode_set(pio_x, 31), lr, 7);
        p[1] = ss(pio_encode_jmp(base + 4), lr, 7);
        p[2] = ss(pio_encode_nop(), lr, 7);
        p[3] = ss(pio_encode_nop(), lr, 7);
        p[4] = ss(pio_encode_nop(), lr, 7);
        p[5] = ss(pio_encode_nop(), lr, 0);
        p[6] = ss(pio_encode_nop(), lr | 1u, 7);
        p[7] = ss(pio_encode_nop(), lr | 1u, 7);
        p[8] = ss(pio_encode_nop(), lr | 1u, 7);
        p[9] = ss(pio_encode_jmp_x_dec(base + 2), lr | 1u, 0);
    }
}

void i2s_build_spdif_program(uint16_t *p) {
    p[0]  = pio_encode_in(pio_osr, 1);
    p[1]  = pio_encode_mov(pio_y, pio_osr);
    p[2]  = pio_encode_jmp_pin(12);
    p[3]  = pio_encode_mov(pio_y, pio_x);
    p[4]  = pio_encode_jmp_y_dec(4);
    p[5]  = pio_encode_in(pio_null, 1);
    p[6]  = pio_encode_mov(pio_y, pio_osr);
    p[7]  = pio_encode_jmp_pin(10);
    p[8]  = pio_encode_jmp_y_dec(7);
    p[9]  = pio_encode_jmp(5);
    p[10] = pio_encode_mov(pio_y, pio_x);
    p[11] = pio_encode_jmp_y_dec(11);
    p[12] = pio_encode_jmp_y_dec(2);
    p[13] = pio_encode_jmp(0);
}

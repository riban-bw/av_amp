#include "i2s_programs.h"

// One state machine per direction handles all 8 data lines: every BCK rising
// edge the RX machine shifts in 8 bits (one per line, line n = bit n) and the
// TX machine shifts out 8 bits. Words therefore carry 4 bit-times each, and
// the engine transposes bits to and from per-channel samples.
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
// 10           in pins, 8             ; autopush every 4 bit-times
// 11           jmp x-- bitloop
// 12           wait 0 gpio BCK
// 13           wait 1 gpio BCK
// 14           in pins, 8             ; last bit-time of frame
// 15           jmp pin frame          ; FS high here = still aligned
// 16           jmp fs_high            ; lost alignment: resynchronise
//
// Transmit program: same framing. Each bit is launched on the BCK falling
// edge (as I2S specifies), which at 64 fs gives set-up and hold of about half a
// BCK period (~160 ns) each, minus synchroniser delay (see test/pio_sim.py).
//  7 frame:   mov x, y
//  8 bitloop: wait 0 gpio BCK
//  9          out pins, 8          ; autopull every 4 bit-times
// 10          wait 1 gpio BCK      ; converters sample here
// 11          jmp x-- bitloop
// 12          wait 0 gpio BCK
// 13          out pins, 8          ; last bit-time of frame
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
    p[10] = pio_encode_in(pio_pins, I2S_LANES);
    p[11] = pio_encode_jmp_x_dec(8);
    p[12] = pio_encode_wait_gpio(false, bck);
    p[13] = pio_encode_wait_gpio(true, bck);
    p[14] = pio_encode_in(pio_pins, I2S_LANES);
    p[15] = pio_encode_jmp_pin(7);
    p[16] = pio_encode_jmp(3);

    p = tx_prog;
    for (int i = 0; i < 8; i++) p[i] = rx_prog[i];
    p[8]  = pio_encode_wait_gpio(false, bck);
    p[9]  = pio_encode_out(pio_pins, I2S_LANES);
    p[10] = pio_encode_wait_gpio(true, bck);
    p[11] = pio_encode_jmp_x_dec(8);
    p[12] = pio_encode_wait_gpio(false, bck);
    p[13] = pio_encode_out(pio_pins, I2S_LANES);
    p[14] = pio_encode_wait_gpio(true, bck);
    p[15] = pio_encode_jmp_pin(7);
    p[16] = pio_encode_jmp(3);
}

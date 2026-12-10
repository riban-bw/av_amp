// Board-level configuration for the Pico Mixer.
//
// A mixer with 5.1 outputs: 4 stereo analogue inputs (4 x PCM1808), USB playback
// (input 5) and S/PDIF (input 6, from a DIR9001 receiver module, optical or
// coax; PCM, or Dolby Digital decoded to 5.1 in firmware) mixed to six outputs on
// three PCM5102A DACs: front L/R (line out and the speaker amplifier), centre/LFE
// and surround L/R. The stereo inputs feed the front pair; a Dolby Digital
// stream feeds all six. USB record carries a stereo downmix.
//
// Clocks: a 74LVC157 (U5) chooses the clock master for every converter and the
// Pico's own I2S machines:
//   - the Pico: clk_sys 153.6 MHz = 3200 fs, PIO2 makes SCKI 256 fs, BCK 64 fs
//     and LRCK at 48 kHz (used when there is no S/PDIF signal), or
//   - the DIR9001, while it is locked to an S/PDIF signal: its SCKO (256 fs),
//     BCKO and LRCKO, at the source's rate (32-96 kHz). Its data is then
//     synchronous with everything else, so no sample-rate conversion is needed.
// The Pico reads BCK/LRCK back from the mux outputs (GP2/GP3), so its receive
// and transmit machines follow whichever master is selected. All PCM1808s are
// slaves; the PCM5102A runs from BCK (its own PLL).
//
// HDMI: CEC makes the mixer the TV's Audio System (the TV remote sets the
// master level). ARC (HDMI pin 14) is brought out on an RCA socket, to be
// patched into the DIR9001's coax input when the TV's sound is wanted.
#pragma once

// ---------------------------------------------------------------------------
// Audio format
// ---------------------------------------------------------------------------
#define AUDIO_FS                48000u   // rate of the Pico's own clocks and of USB audio (Hz)
#define AUDIO_SYS_CLK_HZ        (AUDIO_FS * 3200u)   // clk_sys 153.6 MHz: set in CMakeLists.txt
#define SCKI_FS                 256u     // PCM1808 system clock = 256 fs = 12.288 MHz
#define ADC_STARTUP_MS          250u     // PCM1808 start-up after SCKI starts (~190 ms) plus margin
#define I2S_SLOTS               2u       // stereo per data line
#define I2S_SLOT_BITS           32u      // 64 BCK per frame
#define I2S_FRAME_BITS          (I2S_SLOTS * I2S_SLOT_BITS)
#define I2S_RX_LANES            4u       // ADC data lines (one PIO SM reads all 4)
#define I2S_TX_LANES            1u       // data lines per transmit machine (one machine per DAC)
#define N_DAC                   3u       // PCM5102A: front L/R, centre/LFE, surround L/R

// ---------------------------------------------------------------------------
// Mixer topology: everything is stereo
// ---------------------------------------------------------------------------
#define N_ADC                   I2S_RX_LANES        // stereo analogue inputs
#define IN_USB                  N_ADC               // input 5: USB playback
#define IN_SPDIF                (N_ADC + 1u)        // input 6: S/PDIF (DIR9001)
#define N_IN                    (N_ADC + 2u)        // stereo mixer inputs: In 1-4, USB, S/PDIF
#define N_OUT                   (N_DAC * 2u)        // outputs, in this order:
#define OUT_FL                  0u                  //   DAC 1 left: front left (and speaker amp)
#define OUT_FR                  1u                  //   DAC 1 right: front right (and speaker amp)
#define OUT_C                   2u                  //   DAC 2 left: centre
#define OUT_LFE                 3u                  //   DAC 2 right: LFE (subwoofer)
#define OUT_SL                  4u                  //   DAC 3 left: surround left
#define OUT_SR                  5u                  //   DAC 3 right: surround right

// ---------------------------------------------------------------------------
// USB audio (Full Speed UAC2): stereo or off each way, 16- or 24-bit, at
// 44.1 or 48 kHz (the computer chooses). When the mixer's clocks run at the
// other rate, a fixed 147:160 resampler bridges the two (usb_audio.c).
// ---------------------------------------------------------------------------
#define USB_FS_44K              44100u
#define USB_REC_MAX             2u       // device -> computer (the mix)
#define USB_PLAY_MAX            2u       // computer -> device (input "USB")
#define USB_EP_MAX_BYTES        1023u    // Full Speed isochronous packet limit
#define USB_BUDGET_BYTES        1200u    // rec + play payload per 1 ms frame (safe FS margin)
#define USB_DEFAULT_REC         2u
#define USB_DEFAULT_PLAY        2u
#define USB_DEFAULT_BYTES       3u       // 3 = 24-bit, 2 = 16-bit

// ---------------------------------------------------------------------------
// Engine timing
// ---------------------------------------------------------------------------
#define BLOCK_FRAMES            16u      // frames processed per block (333 us)
#define RING_BLOCKS             4u       // blocks in each DMA ring
#define RING_FRAMES             (BLOCK_FRAMES * RING_BLOCKS)
// Raw PIO words per frame. Receive: 64 bit-times x 4 lines = 8 words (each word
// 8 bit-times, one nibble each). Transmit: one line per DAC, so a frame is simply
// the left and right samples, 2 words, in each DAC's own ring.
#define RX_WORDS_PER_FRAME      (I2S_FRAME_BITS * I2S_RX_LANES / 32u)   // 8
#define TX_WORDS_PER_FRAME      (I2S_FRAME_BITS * I2S_TX_LANES / 32u)   // 2
#define RX_RING_WORDS           (RING_FRAMES * RX_WORDS_PER_FRAME)
#define TX_RING_WORDS           (RING_FRAMES * TX_WORDS_PER_FRAME)
#define RX_RING_BYTES           (RX_RING_WORDS * 4u)     // 2048, power of two
#define TX_RING_BYTES           (TX_RING_WORDS * 4u)     // 512, power of two
#define RX_RING_BITS            11u                      // log2(RX_RING_BYTES)
#define TX_RING_BITS            9u                       // log2(TX_RING_BYTES)

// ---------------------------------------------------------------------------
// GPIO allocation (Pico 2 W)
// ---------------------------------------------------------------------------
#define PIN_ENC_A               0u       // front panel EC11 encoder A (10k pull-up, 10 nF)
#define PIN_ENC_B               1u       // front panel EC11 encoder B
#define PIN_BCK                 2u       // BCK in, from the clock mux U5 (PWM1 A)
#define PIN_LRCK                3u       // LRCK in, from U5 (low = left channel; PWM1 B counts it: fs)
#define PIN_ADC_BASE            4u       // ADC data line n on GP4+n (GP4..GP7; consecutive)
#define PIN_DAC                 8u       // DAC 1 data (front L/R; DIN of the first PCM5102A)
#define PIN_DAC2                17u      // DAC 2 data (centre / LFE)
#define PIN_DAC3                12u      // DAC 3 data (surround L/R). Also sampled as bit 2 of the
                                         // S/PDIF machine's nibbles (ignored there)
#define PIN_SCKI                9u       // the Pico's SCKI out, 12.288 MHz (PIO2) -> U5 1A
#define PIN_SPDIF_DATA          10u      // DIR9001 DATA (I2S). Read by a second receive machine
                                         // with `in pins, 4`: GP11-GP13 fill its unused bits
#define PIN_CEC                 11u      // HDMI CEC (pin 13) via R27; open drain, R26 27k pull-up via D5
#define PIN_DIR_ERROR           13u      // DIR9001 ERROR: high = not locked to an S/PDIF signal
#define PIN_BCK_OUT             14u      // the Pico's BCK out (PIO2 side-set bit 0) -> U5 2A
#define PIN_LRCK_OUT            15u      // the Pico's LRCK out (side-set bit 1) -> U5 3A; must be PIN_BCK_OUT + 1
#define PIN_CLK_SEL             16u      // U5 S: low = the Pico's clocks, high = the DIR9001's
#define PIN_DDC_SDA             18u      // I2C1 SDA -> level shifter M8 -> HDMI pin 16 (EDID)
#define PIN_DDC_SCL             19u      // I2C1 SCL -> level shifter M8 -> HDMI pin 15
// No GPIO is free. HDMI hot plug (pin 19) is not wired: the TV is detected by
// polling its EDID over DDC (hdmi.c).
#define PIN_IR                  20u      // IR receiver output (active low)
#define PIN_LCD_BL              21u      // display backlight PWM, via PNP Q1 (low = on)
#define PIN_LCD_DC              22u      // ST7789 data/command
#define PIN_LCD_SCK             26u      // SPI1 SCK  -> module SCL
#define PIN_LCD_MOSI            27u      // SPI1 TX   -> module SDA
#define PIN_KEYS                28u      // ADC2: PUSH and K0 on a resistor ladder
#define KEYS_ADC_INPUT          2u
// The module's CS is tied to GND (SPI mode 3), RES has an RC power-on reset and
// the backlight is switched by Q1 from GP21, so the display needs only SCK, MOSI, DC and BL.
// PCM5102A XSMT has a hardware power-on delay (R1/C17/D2) instead of a GPIO.

// ---------------------------------------------------------------------------
// Front panel: 2.4" ST7789 320 x 240 display + EC11 encoder module
// ---------------------------------------------------------------------------
#define LCD_SPI_HZ              40000000u   // actual rate is clk_peri / even divisor (38.4 MHz at 153.6 MHz)
#define LCD_MADCTL              0x60u       // landscape (MV|MX); 0xA0 turns it upside down
#define LCD_INVERT              1           // most IPS ST7789 panels need INVON
#define LCD_FPS_MAX             25u
#define LCD_BL_ACTIVE_LOW       1           // Q1 is a PNP high-side switch
#define LCD_BL_PWM_HZ           25000u      // above audio; keep the PWM current off the audio ground
#define LCD_BL_DIM_PCT          8u          // level when dimmed after idle
#define ENC_STEPS_PER_DETENT    4           // quadrature transitions per click (EC11: 4, some: 2)
#define ENC_REVERSE             0           // 1 if clockwise counts down
#define KEY_LONG_MS             600u        // encoder push held this long = back

// ---------------------------------------------------------------------------
// HDMI
// ---------------------------------------------------------------------------
#define DDC_I2C_HZ              100000u  // EDID read (DDC is a 100 kHz bus)
#define DDC_POLL_MS             2000u    // probe the EDID address this often to detect the TV

// ---------------------------------------------------------------------------
// S/PDIF clock master
// ---------------------------------------------------------------------------
#define SPDIF_LOCK_MS           300u     // DIR9001 locked this long before taking over the clocks
#define CLK_SWITCH_MUTE_MS      30u      // fade the output before switching clocks
#define CLK_SETTLE_MS           300u     // after a switch: PCM1808 restart (~190 ms) and DIR PLL

// ---------------------------------------------------------------------------
// Device identity
// ---------------------------------------------------------------------------
#define DEVICE_NAME             "Pico Mixer"
#define DEVICE_HOSTNAME         "pico-mixer"
#define USB_VID                 0xCAFEu  // placeholder: replace before shipping
#define USB_PID                 0x4D58u

// Settings sector: just below BTstack's two-sector bond store at top of flash.
#define SETTINGS_FLASH_OFFSET   (PICO_FLASH_SIZE_BYTES - 3u * 4096u)

// ---------------------------------------------------------------------------
// Dolby Digital (AC-3) from S/PDIF: decoded on core 1 between engine interrupts
// ---------------------------------------------------------------------------
#define AC3_RING_FRAMES         2048u    // decoded 5.1 frames buffered for the engine (power of two)
#define AC3_START_FRAMES        1536u    // one syncframe decoded before playing starts
#define AC3_PAD_FRAMES          256u     // then this much silence first: margin for decode jitter
#define ENGINE_TICKS_PER_BLOCK  4u       // SysTick interrupts per 48 kHz block (each checks the DMA)

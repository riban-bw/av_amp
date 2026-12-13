// Board-level configuration for the riban AV Amp.
//
// A mixer with 5.1 outputs: 4 stereo analogue inputs (4 x PCM1808), USB playback
// and a digital input (HDMI ARC from the TV, or S/PDIF from an optical
// receiver, decoded by the Pico; PCM, or Dolby Digital decoded to 5.1 in
// firmware) mixed to six outputs on
// three PCM5102A DACs: front L/R (line out and the speaker amplifier), centre/LFE
// and surround L/R. The stereo inputs feed the front pair; a Dolby Digital
// stream feeds all six. USB record carries a stereo downmix.
//
// Clocks: the Pico is the only clock master. clk_sys 153.6 MHz = 3200 fs; PIO2
// makes SCKI 256 fs, BCK 64 fs and LRCK at 48 kHz for every converter, and the
// Pico's own receive and transmit machines follow its BCK/LRCK pins. All
// PCM1808s are slaves; the PCM5102A runs from BCK (its own PLL).
//
// Digital inputs: two lines, each followed by a PIO state machine that
// recovers the biphase-mark signal (i2s_programs.h): HDMI ARC (pin 14, through
// a small receiver) and an optical (TOSLINK) receiver. The one with a signal
// plays, ARC first. Its frames are decoded in firmware (spdif_rx.h) and
// converted to 48 kHz by an adaptive resampler (asrc.h) that follows the
// source's clock.
//
// HDMI: CEC makes the mixer the TV's Audio System (the TV remote sets the
// master level) and asks the TV to start ARC.
#pragma once

// ---------------------------------------------------------------------------
// Audio format
// ---------------------------------------------------------------------------
#define AUDIO_FS                48000u   // rate of the Pico's own clocks and of USB audio (Hz)
#define AUDIO_SYS_CLK_HZ        (AUDIO_FS * 3200u)   // clk_sys 153.6 MHz: set in CMakeLists.txt
#define SCKI_FS                 256u     // PCM1808 system clock = 256 fs = 12.288 MHz
#define I2S_SLOTS               2u       // stereo per data line
#define I2S_SLOT_BITS           32u      // 64 BCK per frame
#define I2S_FRAME_BITS          (I2S_SLOTS * I2S_SLOT_BITS)
#define I2S_RX_LANES            4u       // ADC data lines (one PIO SM reads all 4)
#define I2S_TX_LANES            1u       // data lines per transmit machine (one machine per DAC)
#define N_DAC                   3u       // PCM5102A: front L/R, centre/LFE, surround L/R

// ---------------------------------------------------------------------------
// Mixer topology: stereo inputs, 5.1 output
// ---------------------------------------------------------------------------
// Number of PCM1808 boards fitted, set at build time (cmake -DAMP_ADCS=n,
// 0-4; they fill data lines GP4 upwards). Nothing is detected at run time.
#ifndef AMP_ADCS
#define AMP_ADCS              4
#endif
#define N_ADC                   ((uint32_t)(AMP_ADCS))   // stereo analogue inputs (ADC 1..n)
#if AMP_ADCS < 0 || AMP_ADCS > 4
#error "AMP_ADCS must be 0-4"
#endif
// ADC 1 is the TV's analogue input; ADC 2.. are the line inputs.
#define ADC_TV                  0u                  // ADC carrying the TV's analogue sound
#define HAVE_TV_ANALOGUE        (AMP_ADCS >= 1)
#define N_LINE                  (N_ADC ? N_ADC - 1u : 0u)   // line inputs ("Line 1".."Line n")
#define ADC_LINE0               1u                  // ADC of Line 1
// Inputs, in order: 1 TV (S/PDIF, HDMI ARC or analogue), 2..N_LINE+1 the lines, then USB.
#define IN_TV                   0u                  // input 1: the TV
#define IN_LINE0                1u                  // inputs 2..: Line 1..N_LINE
#define IN_USB                  (N_LINE + 1u)       // last input: USB playback
#define N_IN                    (N_LINE + 2u)       // stereo mixer inputs
#define N_OUT                   (N_DAC * 2u)        // outputs, in this order:
#define OUT_FL                  0u                  //   DAC 1 left: front left (and speaker amp)
#define OUT_FR                  1u                  //   DAC 1 right: front right (and speaker amp)
#define OUT_C                   2u                  //   DAC 2 left: centre
#define OUT_LFE                 3u                  //   DAC 2 right: LFE (subwoofer)
#define OUT_SL                  4u                  //   DAC 3 left: surround left
#define OUT_SR                  5u                  //   DAC 3 right: surround right

// ---------------------------------------------------------------------------
// USB audio (Full Speed UAC2): stereo or off each way, 16- or 24-bit, at
// 44.1 or 48 kHz (the computer chooses). At 44.1 kHz a fixed 147:160
// resampler bridges it to the mixer's 48 kHz (usb_audio.c).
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
#define PIN_ADC_BASE            4u       // ADC data line n on GP4+n (GP4..GP7; consecutive)
#define PIN_DAC                 8u       // DAC 1 data (front L/R; DIN of the first PCM5102A)
#define PIN_DAC2                17u      // DAC 2 data (centre / LFE)
#define PIN_DAC3                12u      // DAC 3 data (surround L/R)
#define PIN_SCKI                9u       // SCKI out, 12.288 MHz (PIO2) -> U2 A1-A4
#define PIN_SPDIF_OPT           10u      // optical (TOSLINK) receiver output, 3.3 V logic
#define PIN_CEC                 11u      // HDMI CEC (pin 13) via R27; open drain, R26 27k pull-up via D5
#define PIN_ARC                 13u      // HDMI ARC (pin 14) through its receiver (U5), 3.3 V logic
#define PIN_BCK_OUT             14u      // BCK out (PIO2 side-set bit 0) -> U2, U3
#define PIN_LRCK_OUT            15u      // LRCK out (side-set bit 1) -> U3; must be PIN_BCK_OUT + 1
// The receive and transmit machines follow the clock pins themselves (their
// input side): LRCK's input is inverted for them (gpio inover), not its output.
#define PIN_BCK                 PIN_BCK_OUT
#define PIN_LRCK                PIN_LRCK_OUT
#define PIN_DDC_SDA             18u      // I2C1 SDA -> level shifter M8 -> HDMI pin 16 (EDID)
#define PIN_DDC_SCL             19u      // I2C1 SCL -> level shifter M8 -> HDMI pin 15
#define PIN_HDMI_HPD            16u      // HDMI hot plug (pin 19) through divider R31/R32 (5 V -> 3.0 V)
// GP2 and GP3 are free.
#define PIN_IR                  20u      // IR receiver output (active low)
#define PIN_LCD_BL              21u      // display backlight PWM, via PNP Q1 (low = on)
#define PIN_LCD_DC              22u      // ST7789 data/command
#define PIN_LCD_SCK             26u      // SPI1 SCK  -> module SCL
#define PIN_LCD_MOSI            27u      // SPI1 TX   -> module SDA
#define PIN_KEYS                28u      // ADC2: PUSH and BACK on a resistor ladder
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
#define DDC_POLL_MS             2000u    // while hot plug is low, probe the EDID address this often
#define HPD_POLL_MS             20u      // hot plug sample period
#define HPD_DEBOUNCE            5        // equal samples in a row before a change counts

// ---------------------------------------------------------------------------
// Digital inputs (ARC, optical): receivers, decoding and rate conversion
// ---------------------------------------------------------------------------
#define N_SPDIF                 2u       // receivers: 0 = optical, 1 = ARC
#define SP_OPT                  0u
#define SP_ARC                  1u
#define SP_RING_WORDS           512u     // raw receiver words per input (4 per frame: 2.7 ms at 48 kHz)
#define SP_RING_BYTES           (SP_RING_WORDS * 4u)     // 2048, power of two
#define SP_RING_BITS            11u
#define SP_FIFO_FRAMES          256u     // decoded stereo frames waiting for the resampler (power of two)
#define SP_TARGET_FRAMES        40.0f    // fill the resampler holds: 16 for its filter + margin (0.8 ms)
#define SP_ACQ_BLOCKS           150u     // 50 ms of good frames to measure the rate before playing
#define SP_POLL_MS              20u      // input manager: check each receiver this often
#define SP_PRESENT_POLLS        3u       // good checks in a row before an input counts as there
#define SP_ABSENT_POLLS         5u       // bad checks in a row before it is gone (100 ms)

// ---------------------------------------------------------------------------
// Device identity
// ---------------------------------------------------------------------------
#define DEVICE_NAME             "riban AV Amp"
#define DEVICE_HOSTNAME         "riban-av-amp"
#ifndef AMP_VERSION
#define AMP_VERSION             "0.1.0"      // set by CMakeLists.txt (project VERSION)
#endif
#define AMP_COPYRIGHT           "Copyright 2026 riban"
#define USB_VID                 0xCAFEu  // placeholder: replace before shipping
#define USB_PID                 0x4D58u

// Settings sector: just below BTstack's two-sector bond store at top of flash.
#define SETTINGS_FLASH_OFFSET   (PICO_FLASH_SIZE_BYTES - 3u * 4096u)

// ---------------------------------------------------------------------------
// Dolby Digital (AC-3) from the digital input: decoded on core 1 between engine interrupts
// ---------------------------------------------------------------------------
#define AC3_RING_FRAMES         2048u    // decoded 5.1 frames buffered for the engine (power of two)
#define AC3_START_FRAMES        1536u    // one syncframe decoded before playing starts
#define AC3_PAD_FRAMES          256u     // then this much silence first: margin for decode jitter
// Lip-sync delay, Dolby Digital from the digital input only (PCM is never delayed). The
// decoded output starts that much later while the syncframes wait, still
// compressed, in the queue. Worst case 640 kbit/s at 32 kHz (3840-byte frames):
// 250 ms + the decoded ring's 2048 frames + the 256-frame cushion is 9 frames,
// 34.6 KB; test_engine checks it at the size below.
#define LIPSYNC_MAX_MS          250u
#define LIPSYNC_MAX_FRAMES      12000u   // 250 ms at 48 kHz (AC-3 is 32-48 kHz)
#define AC3_QUEUE_BYTES         36864u   // compressed syncframes waiting
// Per-output delay (speaker distance), a 1024-frame line per output: 21 ms at 48 kHz.
#define OUT_DELAY_FRAMES        1024u
#define OUT_DELAY_MAX_MS        20u
#define ENGINE_TICKS_PER_BLOCK  4u       // SysTick interrupts per 48 kHz block (each checks the DMA)

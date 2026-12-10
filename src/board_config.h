// Board-level configuration for the Pico Mixer.
//
// Hardware: up to 8 x PCM1808 stereo ADCs (16 inputs) and 8 x PCM5102A stereo
// DACs (16 outputs), all on one I2S clock domain at 64 x fs. ADC #1 is the clock
// master: it is strapped for master mode at 512 x fs and drives BCK and LRCK to
// every other converter and to the Pico. A 24.576 MHz oscillator feeds SCKI on
// all PCM1808s. The PCM5102As run without MCLK (SCK tied low, internal PLL).
#pragma once

// ---------------------------------------------------------------------------
// Audio format
// ---------------------------------------------------------------------------
#define AUDIO_FS                48000u   // fixed sample rate (Hz)
#define I2S_SLOTS               2u       // stereo per data line
#define I2S_SLOT_BITS           32u      // 64 BCK per frame
#define I2S_FRAME_BITS          (I2S_SLOTS * I2S_SLOT_BITS)
#define I2S_LANES               8u       // data lines per direction (fixed: one PIO SM reads/writes all 8)

#define N_HW_IN                 (I2S_LANES * I2S_SLOTS)   // 16 analogue inputs
#define N_HW_OUT                (I2S_LANES * I2S_SLOTS)   // 16 analogue outputs

// ---------------------------------------------------------------------------
// USB audio (Full Speed UAC2). Channel counts and sample size are chosen at run
// time (`usbcfg` command) within these maxima and the bus bandwidth budget.
// ---------------------------------------------------------------------------
#define USB_REC_MAX             10u      // device -> computer
#define USB_PLAY_MAX            10u      // computer -> device
#define USB_EP_MAX_BYTES        1023u    // Full Speed isochronous packet limit
#define USB_BUDGET_BYTES        1200u    // rec + play payload per 1 ms frame (safe FS margin)
#define USB_DEFAULT_REC         6u
#define USB_DEFAULT_PLAY        2u
#define USB_DEFAULT_BYTES       3u       // 3 = 24-bit, 2 = 16-bit

// ---------------------------------------------------------------------------
// Mixer topology
// ---------------------------------------------------------------------------
#define N_BUSES                 4u                         // stereo buses: main, aux1..3
#define N_BUS_CH                (N_BUSES * 2u)
#define N_SRC                   (N_HW_IN + USB_PLAY_MAX)   // mixer inputs
#define N_DST                   (N_HW_OUT + USB_REC_MAX)   // mixer outputs
#define N_PAIRS                 (N_SRC / 2u)               // stereo input pairs (1/2, 3/4 ...)
#define CTR_MAX_ACTIVE          4u                         // centre extraction: ~120 cycles/sample per pair
#define N_SIGNALS               (N_SRC + N_BUS_CH + N_PAIRS) // selectable output sources

// ---------------------------------------------------------------------------
// Engine timing
// ---------------------------------------------------------------------------
#define BLOCK_FRAMES            16u      // frames processed per block (333 us)
#define RING_BLOCKS             4u       // blocks in each DMA ring
#define RING_FRAMES             (BLOCK_FRAMES * RING_BLOCKS)
// Raw PIO words per frame: 64 bit-times x 8 lanes = 512 bits = 16 words.
#define RAW_WORDS_PER_FRAME     (I2S_FRAME_BITS * I2S_LANES / 32u)
#define RING_WORDS              (RING_FRAMES * RAW_WORDS_PER_FRAME)
#define RING_BYTES              (RING_WORDS * 4u)        // 4096, power of two
#define RING_BITS               12u                      // log2(RING_BYTES)

// ---------------------------------------------------------------------------
// GPIO allocation (Pico 2 W)
// ---------------------------------------------------------------------------
#define PIN_ENC_A               0u       // front panel EC11 encoder A (10k pull-up, 10 nF)
#define PIN_ENC_B               1u       // front panel EC11 encoder B
#define PIN_BCK                 2u       // from master PCM1808
#define PIN_LRCK                3u       // from master PCM1808 (low = left channel)
#define PIN_ADC_BASE            4u       // ADC data line n on GP4+n (GP4..GP11)
#define PIN_DAC_BASE            12u      // DAC data line n on GP12+n (GP12..GP19)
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
#define LCD_SPI_HZ              40000000u   // actual rate is clk_peri / even divisor (37.5 MHz at 150 MHz)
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
// Device identity
// ---------------------------------------------------------------------------
#define DEVICE_NAME             "Pico Mixer"
#define DEVICE_HOSTNAME         "pico-mixer"
#define USB_VID                 0xCAFEu  // placeholder: replace before shipping
#define USB_PID                 0x4D58u

// Settings sector: just below BTstack's two-sector bond store at top of flash.
#define SETTINGS_FLASH_OFFSET   (PICO_FLASH_SIZE_BYTES - 3u * 4096u)

// Core-1 audio engine: I2S ring + digital input + USB ring -> 5.1 mix -> 3 DAC
// rings + USB ring, plus the Dolby Digital (AC-3) decoder for the digital input.
//
// Input IN_TV (first) is the TV: the digital input (ARC or optical, whichever
// spdif.c selects: decoded here and resampled to 48 kHz) or ADC 1 (its
// analogue output), cross-faded when it changes; IN_LINE0.. the other
// PCM1808s and IN_USB (last) USB playback: all stereo. Each input has a gain (incl. mute); the stereo inputs are
// summed into the front pair. A Dolby Digital stream on S/PDIF is decoded to
// 5.1 and feeds all six outputs through the S/PDIF input's gain. The master
// gain and each output's trim are applied, then the output limit; USB record
// gets a stereo downmix (before trims, delays and limit). The S/PDIF input has
// a lip-sync delay for Dolby Digital; each output has its own delay (speaker distance).
// The TV input's stereo can be decoded by Pro Logic (prologic.h) to L/C/R and
// surround; the line inputs and USB never are.
//
// Core 1 runs two contexts: the mixer in a SysTick interrupt (it checks the DMA
// ENGINE_TICKS_PER_BLOCK times per block and processes each completed block),
// and the AC-3 decoder in thread mode, pre-empted by the mixer.
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "board_config.h"
#include "spsc.h"

// Pro Logic decoding of the TV input. Auto: only Dolby Digital 2/0 marked
// Dolby Surround encoded (PCM and analogue carry no such mark); on: whatever
// the TV input plays, PCM, analogue or Dolby Digital 2/0; never discrete
// multichannel Dolby Digital.
typedef enum { PL_MODE_OFF, PL_MODE_AUTO, PL_MODE_ON } engine_pl_mode_t;

// Linear targets, written by core 0 and smoothed by core 1.
typedef struct {
    float in_gain[N_IN];              // input gain incl. mute
    float master;                     // master gain incl. mute
    float out_trim[N_OUT];            // per-output trim (speaker level), linear
    float out_ceil;                   // DAC ceiling, linear; 0 = none (full scale)
    uint8_t usb_mute;                 // USB can't follow the clocks: USB play is silent, record zeros
    uint8_t sp_src;                   // digital input to decode: 0 none, 1 + SP_OPT / SP_ARC (spdif.c)
    uint8_t tv_analog;                // the TV input plays ADC 1 instead of the digital input
    uint8_t sp_gen;                   // changed by core 0 when it retunes that receiver: start over
    uint8_t ac3_drc;                  // apply the stream's dynamic range control
    uint8_t pl_mode;                  // Pro Logic: engine_pl_mode_t
    uint32_t sp_delay;                // lip-sync delay for Dolby Digital from S/PDIF, frames (<= LIPSYNC_MAX_FRAMES)
    uint16_t out_delay[N_OUT];        // per-output delay, frames (< OUT_DELAY_FRAMES)
} engine_params_t;

// Peak meters (linear, 0..1+), written by core 1, read and cleared by core 0.
typedef struct {
    float in[N_IN][2];                // post gain (S/PDIF with AC-3: left / right side of the 5.1 mix)
    float out[N_OUT];                 // to the DACs, post limit
} engine_meters_t;

typedef struct {
    uint32_t blocks;              // blocks processed
    uint32_t late_blocks;         // engine fell behind the DMA
    uint32_t tx_realigns;         // TX ring offset recomputed
    uint32_t usb_play_underruns;
    uint32_t usb_rec_overruns;
    uint32_t clipped;             // output samples clipped
    uint32_t max_cycles;          // worst-case processing time per block (cycles)
} engine_stats_t;

// Dolby Digital status, written by core 1.
typedef enum { AC3_IDLE, AC3_BUFFERING, AC3_PLAYING } ac3_play_t;
typedef struct {
    bool bitstream;               // the S/PDIF input carries IEC 61937 bursts (not PCM)
    uint8_t data_type;            // IEC 61937 type of the last burst (1 = AC-3)
    uint8_t play;                 // ac3_play_t
    uint8_t acmod, lfeon;         // channel mode of the last good frame (A/52 acmod)
    uint8_t dsurmod;              // 2/0 only: 2 = Dolby Surround encoded (A/52 dsurmod)
    uint16_t bitrate;             // kbit/s
    uint32_t fs;                  // Hz
    uint32_t frames;              // syncframes decoded
    uint32_t errors;              // syncframes that failed (CRC or data)
    uint32_t dropped;             // syncframes dropped (decoder behind)
    uint32_t underruns;           // decoded audio ran out while playing
    uint32_t other;               // bursts of other formats (DTS, ...): silent
    uint32_t max_cycles;          // worst decode time of one syncframe (cycles)
} engine_ac3_t;

// Digital input, written by core 1.
typedef enum { SPE_OFF, SPE_ACQUIRE, SPE_RUN } sp_engine_state_t;
typedef struct {
    uint8_t state;                // sp_engine_state_t
    uint8_t src;                  // engine_params.sp_src it is working on
    uint8_t decimate;             // 88.2/96 kHz: halved before the resampler
    uint32_t fs;                  // source rate (Hz, a standard rate when within 0.5 %), 0 until measured
    float ppm;                    // resampler's correction to the nominal ratio
    uint32_t frames;              // frames decoded
    uint32_t parity_errors, sync_losses;
    uint32_t restarts;            // buffer ran dry or over: measured again
    uint32_t words[N_SPDIF];      // receiver words seen per input (4 per frame), free-running
    uint32_t blocks;              // engine blocks when words[] were read (the rate's time base)
} engine_sp_t;

extern volatile engine_params_t engine_params;
extern volatile engine_sp_t engine_sp;
extern volatile engine_meters_t engine_meters;
extern volatile engine_stats_t engine_stats;
extern volatile engine_ac3_t engine_ac3;
extern volatile bool engine_pl_active;   // Pro Logic is decoding (written by core 1)

// Set by core 0 when the computer is streaming to us (enables underrun counting).
extern volatile bool engine_usb_play_active;

// Active USB channel counts (0 or 2: frame sizes in the USB rings). Core 0 sets
// both to 0, waits for the engine to drain, then sets new values when reconfiguring USB.
extern volatile uint8_t engine_usb_play_ch;
extern volatile uint8_t engine_usb_rec_ch;

// Rings between cores (allocated in audio_engine.c). Samples at the mixer's rate.
extern spsc_t usb_play_ring;   // core 0 -> core 1, interleaved engine_usb_play_ch
extern spsc_t usb_rec_ring;    // core 1 -> core 0, interleaved engine_usb_rec_ch

void engine_init(void);
void engine_launch_core1(void);

// True once the start-up fade-in has completed.
bool engine_faded_in(void);

// Decode one waiting AC-3 syncframe if there is one and room for its output.
// Core 1 thread mode (and host tests). Returns true if it decoded a frame.
bool engine_ac3_poll(void);

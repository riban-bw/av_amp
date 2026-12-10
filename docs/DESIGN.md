# Pico Mixer — Design

An instant-on digital audio mixer built on a Raspberry Pi Pico 2 W (RP2350).
It has up to **16 analogue inputs** (8 × PCM1808 stereo ADC) and **16 analogue
outputs** (8 × PCM5102A stereo DAC) on one I²S clock domain. Inputs are summed
through mix buses, with level control on every input, bus and output. It can be
remotely controlled over **infrared**, **WiFi** (web UI + HTTP API), **Bluetooth
LE**, a **USB serial console** and a **front panel** (2.4-inch display and
rotary encoder). It also appears on a
computer as a **class-compliant USB Audio 2.0 interface**. Its channel counts in
each direction are set in the device (`usbcfg`).

The firmware is written for the full 8 + 8 boards. **The fitted hardware decides
how many channels exist.** ADC boards are detected automatically from their data
lines. The PCM5102A cannot be detected, so the number of DAC boards is a setting.

---

## 1. Requirements and how they are met

| Requirement | Design decision |
|---|---|
| Instant-on | No OS; audio engine starts within a few ms of power-up, before USB, WiFi or BLE. Outputs fade in from silence. An RC delay holds the DACs' XSMT soft mute for about 120 ms after power-up and mutes them as the supply falls. |
| Several inputs summed to stereo | Input strips → mix buses (Main L/R + 3 stereo aux buses) → outputs. |
| Level control per input and output | Input gain, mute, pan, per-bus send; bus master gain/mute; per-output gain/mute/source. All changes are smoothed (no zipper noise). |
| Up to 16 in / 16 out | 8 ADC data lines into **one** PIO state machine, 8 DAC data lines out of **one** state machine (8 bits per BCK edge); the engine bit-transposes. |
| Hardware defines channel count | ADC presence detected from pulled-up data lines; DAC board count in settings (`hw dacs <n>`). |
| One clock for everything | **The Pico is the clock master**: with its system clock at 153.6 MHz (3200 fs, from its own crystal), PIO makes SCKI (256 fs) for the PCM1808s and BCK (64 fs) and LRCK for every converter. All converters are slaves. |
| IR control | NEC protocol decoder on one GPIO (TSOP38238-type receiver), learnable key map. |
| WiFi control | Station mode, HTTP server with embedded web UI and JSON API, mDNS name `pico-mixer.local`. |
| Bluetooth control | BLE GATT service carrying the same text command language. Also used to set WiFi credentials. |
| USB audio interface | UAC2, Full Speed, asynchronous, 48 kHz. **Record and playback channel counts (1–10 each) and 16/24-bit are configurable** at run time within the Full Speed bandwidth; the device re-enumerates. Default 6 record + 2 playback at 24-bit. |
| Settings survive power-off | Settings stored in flash with CRC, saved a few seconds after the last change. |

---

## 2. Hardware architecture

```
  Pico 2 W, clk_sys 153.6 MHz = 3200 fs, PIO2 (clock master):
     GP21 ──► SCKI 12.288 MHz (256 fs) ──► buffered to every PCM1808
     GP2  ──► BCK 3.072 MHz (64 fs)    ─┐
     GP3  ──► LRCK 48 kHz              ─┴► buffered to every converter
  In  1/2  ─► ADC 1 ─► DOUT ─► GP4  ┐
  In  3/4  ─► ADC 2 ─► DOUT ─► GP5  │     (all PCM1808s slave: MD1 = MD0 = 0)
     …                              ├─► Pico 2 W ───────┬──► GP12 ─► DAC 1 (PCM5102A) ─► Out 1/2
  In 15/16 ─► ADC 8 ─► DOUT ─► GP11 ┘                   ├──► …                            …
                                                        └──► GP19 ─► DAC 8 (PCM5102A) ─► Out 15/16
                                           ├─ RC delay ─► XSMT, all DACs (soft mute)
                                           ├─ IR receiver
                                           ├─ Out 1/2 sockets ─► TPA3118 2 × 30 W ─► K1 relay ─► speakers
                                           ├─ Front panel: ST7789 320×240 (SPI1) + EC11 encoder + keys
                                           ├─ USB (UAC2 + CDC console)
                                           └─ WiFi / BLE (on-module CYW43439)
```

### 2.1 Clocking: the Pico is the clock master

* **Where the clocks come from.** The RP2350's 12 MHz crystal can make exact
  48 kHz-family clocks only with its PLL at 1536 MHz (128 × 12 MHz = 125 ×
  12.288 MHz). The firmware runs clk_sys at 1536 / 5 / 2 = **153.6 MHz = 3200 fs**
  (set in `CMakeLists.txt`; 2.4 % above the 150 MHz default), and two PIO2 state
  machines, started in the same cycle, make:
  * **BCK = 64 fs = 3.072 MHz**: exactly 50 cycles, 25 high and 25 low (GP2);
  * **LRCK = 48 kHz**: changes with BCK falling, low for the left 32 bits (GP3);
  * **SCKI = 256 fs = 12.288 MHz** (GP21): 153.6 / 12.288 = 12.5, so the periods
    alternate 12 and 13 cycles (±3.3 ns of fixed, repeating jitter; high and low
    at least 39 ns, duty 46–54 %).
* **Why the SCKI pattern should be harmless.** The PCM1808 divides SCKI by 4 to
  clock its 64 fs delta-sigma modulator, and every 4 SCKI periods are exactly 50
  cycles, the same as one BCK. So the modulator's own clock is perfectly even;
  the 12/13 pattern sits at 6.144 MHz, far outside the audio band. This is a
  reasoned expectation: compare noise floor and spurs against a crystal
  oscillator on the bench (section 9).
* **PCM1808** ([TI SLES177](https://www.ti.com/lit/ds/symlink/pcm1808.pdf)): all
  eight are slaves (MD1 = MD0 = 0), which accepts 256, 384 or 512 fs SCKI and
  detects the ratio itself. SCKI and LRCK must stay synchronous (any phase);
  here they come from one state machine pair on one clock. A PCM1808 starts
  1024 SCKI + 8960/fs (≈ 190 ms) after SCKI appears, so the firmware scans for
  ADC boards 250 ms after starting the clocks.
* **PCM5102A** is slave only and needs **no system clock**: with SCK tied low,
  its internal PLL derives one from BCK
  ([TI SLAS859](https://www.ti.com/lit/pdf/slas859)), the "3-wire" mode.
* **Receive and transmit** state machines (PIO0, PIO1) still follow BCK and LRCK
  through their GPIO inputs, exactly as they would an external master: the
  clock outputs are read back on the same pins.
* **Clock quality.** The clocks inherit the RP2350 PLL's jitter, which is not
  specified and is surely worse than a dedicated audio oscillator; it may cost a
  little of the PCM1808's ≈ 99 dB dynamic range. The DACs re-derive their clock
  with their own PLL from BCK.
* **Distribution**: GP21 drives all eight inputs of U2 (SCKI), GP2 all inputs of
  U3 and U4 (BCK) and GP3 all inputs of U5 and U6 (LRCK), each through 33 Ω
  (R11–R13). The five 74LVC245A buffers (DIR tied high, one-way) give every
  converter its own copy of each clock through a 47 Ω series resistor. The full
  wiring diagrams, connector pinouts and BOM are in
  [`docs/hardware/index.html`](hardware/index.html) (generated by
  `tools/make_hardware_doc.py`; the BOM is also in `docs/hardware/bom.csv`).
* **No converter board is special.** Any ADC position can be empty. If clk_sys
  is not 153.6 MHz the firmware refuses to start the clocks, and `hw` reports
  `clock=MISSING`.

### 2.2 I²S format (all data lines)

| Parameter | Value |
|---|---|
| Sample rate | 48 kHz (fixed) |
| Frame | 64 BCK: left 32 bits, right 32 bits (made by the Pico's PIO2) |
| Data | 24-bit, MSB first, I²S (1 BCK delay after LRCK edge); PCM1808 FMT = 0 (I²S); PCM5102A FMT = 0 (I²S) |
| LRCK | Low = left. The Pico inverts its LRCK input (`gpio_set_inover`) so the PIO frame sync is high during the left slot. |
| Capture | The Pico samples on BCK rising edges. The ADCs change data on falling edges, leaving about 150 ns of margin. |
| Launch | The Pico launches DAC data on BCK falling edges: ≈130 ns set-up and ≈190 ns hold at the DACs (simulated). |
| Frame check | Every frame the PIO checks LRCK at the last bit and re-synchronises if a BCK edge was lost. |

### 2.3 Pin allocation (Pico 2 W)

| GPIO | Function |
|---|---|
| GP0 / GP1 | Front-panel encoder A / B (10k pull-ups, 10 nF) |
| GP2 | BCK out (PIO2), also read back by the receive/transmit machines |
| GP3 | LRCK out (PIO2), also read back |
| GP4–GP11 | ADC data lines 1–8 (internal pull-ups; consecutive pins are required) |
| GP12–GP19 | DAC data lines 1–8 (consecutive pins are required) |
| GP20 | IR receiver output (active low) |
| GP21 | SCKI out, 12.288 MHz (PIO2), to every PCM1808 |
| GP22 | Display DC |
| GP26 / GP27 | SPI1 SCK / TX to the display (37.5 MHz, mode 3; CS tied low) |
| GP28 | ADC2: PUSH (select) and KO (back) keys on a resistor ladder |
| GP23–25, GP29 | Used internally by the CYW43439 |

All of these are in `src/board_config.h`. No I²C is needed: both converters are
configured by pins. Every user GPIO is now in use; the debug UART was given
up for the encoder, and the console and `printf` output are on USB CDC.

### 2.4 Converter strapping

| Part | Pin | Setting |
|---|---|---|
| all PCM1808 | MD1/MD0 | 0/0: slave (SCKI ratio detected) |
| all PCM1808 | FMT | 0 (I²S) |
| all PCM1808 | SCKI | 12.288 MHz (256 fs) from Pico GP21 |
| all PCM5102A | SCK | GND (internal PLL from BCK) |
| all PCM5102A | FMT, FLT, DEMP | 0 (I²S, normal-latency filter, no de-emphasis) |
| all PCM5102A | XSMT | R1 100k / C17 1 µF delay from 3V3_A, D2 discharge |

Most PCM1808 and PCM5102A breakout boards have solder jumpers for these pins.

### 2.5 Presence detection

* **ADCs**: every ADC data line has a pull-up. An empty socket reads all ones in
  both slots of every frame, which a working ADC never produces (that would be
  a constant −1 LSB on both channels). 250 ms after the clocks start (once the
  PCM1808s have finished starting up), the firmware scans the whole receive ring (64 frames) and marks each ADC board
  present or absent. `hw scan` repeats the scan.
* **DACs**: a PCM5102A cannot be read back. `hw dacs <0–8>` says how many boards
  are fitted, on DAC lines 1..n (default 8).
* **USB** channels are present up to the configured counts.

Absent channels are still processed, since that costs very little and keeps the
engine simple. The UI hides them by default.

### 2.6 Front panel

A 2.4-inch ST7789 module with an EC11 encoder on one 12-way header (GND, VCC,
SCL, SDA, RES, DC, CS, BLK, A, B, PUSH, KO). PUSH is the encoder's push switch
(select) and KO a separate key (back). To fit the six pins available:

* **CS** is tied to GND, so the SPI runs in mode 3 (the ST7789 needs that when
  CS never rises). **RES** has an RC power-on reset; the firmware also sends
  SWRESET. **BLK** goes to 3V3_A: the backlight is always on, with no
  brightness control, because GP21 is now the PCM1808 SCKI (it was XSMT, then
  the backlight PWM). When idle, the firmware blanks the screen with the
  ST7789's DISPOFF command, which an IPS panel shows as black.
* **Keys**: PUSH and KO pull one ADC pin down through 10k and 33k against a 10k
  pull-up: 3.30 V idle, 2.53 V KO, 1.65 V PUSH, 1.43 V both. Sampled every 5 ms,
  accepted after three equal readings.
* **Encoder**: GPIO edge interrupts on both lines, decoded with a transition
  table (bounce cancels itself), 4 transitions per detent. A raw IRQ handler is
  used because the IR decoder owns the SDK's shared GPIO callback.
* **Display**: a 150 KB RGB565 framebuffer, sent by DMA in 16-bit SPI frames
  (33 ms per frame). The UI redraws only between transfers, at up to 25 fps,
  so frames never tear.

**Menu** (`src/ui/ui.c`, portable C, no SDK calls). The home screen shows the
main level in large type, main L/R meters and a meter for each input. Turning
the knob there sets the main level and KO mutes it. A press opens the menu:

| Screen | Contents |
|---|---|
| Inputs, Mix buses, Outputs, USB record | Channel lists with name, level meter, gain and mute. Press opens a channel strip: gain, mute, pan, link, a send level per bus (inputs), or source, level, mute (outputs). |
| Routing | Grid of inputs × buses; press toggles a send. |
| USB audio | Record and playback channel counts and sample size, a live bandwidth bar against the 1200 bytes/ms budget, Apply (re-enumerates). |
| Hardware | Clock status, detected ADC boards, DAC board count, rescan. |
| Display | Screen off when idle (never, 1–60 min). Also `display off <min>` on the console and the web page's Settings tab. |
| Network | WiFi state, network, address, Bluetooth, WiFi on/off. |
| Save settings now | |

Turning faster takes bigger steps (×2, ×4). Press starts and ends editing a
value. KO, or holding the knob for 0.6 s, goes back. After 30 s untouched the
panel returns home; after the idle time set on the Display screen the screen
goes off, and the first touch only wakes it. The display stays off (DISPOFF
after reset) until the first frame has been drawn, so the panel never shows
power-up noise. The menu changes nothing directly: it issues the same text
commands as the web UI, BLE and the console.

**Emulator.** `tools/make_emulator.py` compiles `ui.c`, `gfx.c`, the fonts,
`mixer.c` and `control.c` unchanged to WebAssembly with plain clang (a small
libc and stand-ins for flash, USB, WiFi and I²S are in `emu/`). The output is
one page, `docs/emulator/index.html`, with simulated test signals. The fonts are
Noto Sans (SIL OFL), rasterised at 4 bits per pixel by `tools/make_fonts.py`.

### 2.7 Power and speaker outputs

One 24 V 4 A supply feeds everything. The TPA3118 stereo amplifier board (2 × 30 W)
takes it directly; an LM2596 buck module makes 5.15 V for the mixer, filtered
by an LC stage (22 µH, 470 µF) and fused by a 1 A PPTC. The mixer draws about
0.16 A from 24 V; the amplifier up to about 2.9 A at full power.

DAC 1 (Out 1/2, named Amp L / Amp R by default) feeds its RCA line outputs and,
wired in parallel from the back of those sockets, the amplifier. The two share
one level and limit; feeding the amplifier from another DAC pair would separate
them. The amplifier board's mute pins are
not accessible, so relay K1 switches the + side of each speaker. It needs no
GPIO: an LM393 compares the 24 V rail (through a 100k/33k divider, with
hysteresis) and a delayed copy of it (1M/330k with 2.2 µF, about 1 s) against a
5.1 V zener. The relay closes about 1 s after power-up and opens as soon as the
rail falls below about 19.4 V, well before the amplifier loses power. A standard
speaker-protection board would not work: bridged class-D outputs idle at
PVCC/2 (12 V), which such boards treat as a DC fault.

**Output limit.** Every output has a hard ceiling (`out <n> limit <-40..0>`, in
dBFS; `off` = full scale), applied in the engine after the output gain. Out 1/2
default to −3 dBFS: with the amplifier at 20 dB gain, the PCM5102A's 2.1 V rms
full scale would otherwise drive it about 2 dB into clipping on a 24 V supply.
It is a safety ceiling, not a compressor; set levels so it rarely acts.

### 2.8 Board option: Pico 2 without wireless

The firmware builds for either module, chosen at configure time:

| | Pico 2 W (default) | Pico 2 (`-DPICO_BOARD=pico2`) |
|---|---|---|
| Control | Front panel, IR, USB console, web page + HTTP API, BLE | Front panel, IR, USB console |
| Status LED | On the CYW43 (solid = WiFi connected) | GP25 (solid = audio clock running, fast blink = missing) |
| Flash / RAM | ≈ 595 KB / 342 KB | ≈ 163 KB / 243 KB |
| Supply | ≈ 200 mA | ≈ 50 mA less (no radio) |

Both have the same pinout and footprint, so the main board does not change.
The plain Pico 2's extra internal pins (GP23 SMPS mode, GP24 VBUS sense, GP25
LED, GP29 VSYS/3) are not on the header, so no extra I/O becomes available.
`src/no_wireless.c` replaces `net.c` and `ble.c`: `net_present()` is false,
the `wifi` command reports that the board has no WiFi, the front panel hides
the WiFi indicator and the Network screen, and the state JSON carries
`"wireless": false`. The settings layout is the same on both boards.

---

## 3. Firmware architecture

```
                 ┌────────────────────────── core 1 (RAM only) ───────────────────────────┐
 PIO0 SM0 ─DMA─► RX raw ring ─► unpack ─┐                                                 │
                                        ├─► engine: input gain → bus sends → output select/gain ─► pack ─► TX raw ring ─DMA─► PIO1 SM0
 USB play ring (SPSC) ──────────────────┘                    │                     │      │
                                                       meters (peak)        USB rec ring ─┼──► core 0
                 └───────────────────────────────────────────────────────────────────────┘
                 ┌──────────────────────────────── core 0 ───────────────────────────────┐
                 │ super-loop: tud_task (USB audio + CDC) · cyw43/lwIP/BTstack poll ·     │
                 │ IR events · console lines · deferred settings save · LED status        │
                 │          all control paths ─► control.c (one command language)        │
                 │                                   └─► mixer model → target gains ────►│ core 1
                 └───────────────────────────────────────────────────────────────────────┘
```

### 3.1 Core 1: audio engine (`audio_engine.c`)

* Runs **only from RAM** (`__not_in_flash_func`, no library calls, no const
  data in flash). Core 0 can therefore write flash (settings, BLE bonding) at any
  time without stopping audio. `PICO_FLASH_ASSUME_CORE1_SAFE=1` tells the SDK this.
* **Capture/playback**: one PIO state machine per direction handles all 8 lines.
  On each BCK rising edge, `in pins, 8` captures one bit of every ADC line, and on
  each falling edge `out pins, 8` drives one bit to every DAC line. A 32-bit word
  therefore holds 4 bit-times × 8 lines, and a frame is 16 words. Each direction
  uses one *endless* RP2350 DMA channel into a 4 KiB ring (64 frames) with address
  wrapping. There are no interrupts and only 2 DMA channels. PIO2 stays free for
  the CYW43, and PIO0/1 have 3 spare state machines each.
* **Bit transpose** (`i2s_pack.h`): an 8 × 8 bit-matrix transpose (Hacker's
  Delight) turns 2 raw words into one byte of each of 8 samples. That is 8
  transposes per frame each way, about 2 % of one core.
* **Block processing**: 16 frames (333 µs). Core 1 polls the RX DMA write pointer;
  when a block is complete it processes it and writes the result two blocks ahead
  of the TX DMA read pointer. Latency from analogue in to analogue out is about
  1 ms plus converter delay.
* **Signal flow per frame** (float, ±1.0 full scale):
  1. `x[i] = in[i] × input_gain[i]` for 16 ADC inputs + up to 10 USB playback channels.
  2. `bus[k] += x[i] × send[i][k]` for 8 bus channels (4 stereo buses). Sources
     with all-zero sends are skipped.
  3. For each destination (16 DAC outputs + up to 10 USB record channels):
     `y = signal[src] × output_gain`, clipped to ±1.0 and converted to 24-bit-in-32.
* **USB channel counts** are read from `engine_usb_play_ch` / `engine_usb_rec_ch`
  once per block. Both are 0 while USB is being reconfigured. The engine then
  flushes the playback ring and stops writing record data.
* **Smoothing**: every gain has a target written by core 0 and a current value on
  core 1. Once per block, `current += (target − current) × 0.065`, which gives a
  time constant of about 5 ms, and within the block the gain is linearly
  interpolated. Gains snap exactly onto their target, so unity gain is bit-exact.
  A changed output source fades out over one block, switches, then fades back in.
* **Meters**: peak per input, bus and output, held until core 0 reads them.
* **Start-up**: master fade-in from silence over about 200 ms. XSMT rises on
  its own about 120 ms after power-up (PCM5102A soft un-mute ramp).
* **CPU budget**: 26 sources × 8 bus channels + 26 outputs ≈ 12 M multiply-adds/s
  plus the transposes, well under one 153.6 MHz core (3200 cycles per frame). Each active centre extractor
  (§3.4) adds about 120 cycles per sample (≈ 4 % of the core); at most 4 run at once.

### 3.2 Inter-core data

* **Parameters**: a struct of float targets plus output source indices. Aligned
  32-bit writes are atomic, so no locking is needed.
* **USB audio**: two single-producer/single-consumer ring buffers of 32-bit
  samples with memory barriers (computer → mixer and mixer → computer). They are
  interleaved at the currently configured channel counts.
* **Meters and statistics**: written by core 1, read and cleared by core 0. A rare
  lost peak is acceptable.

### 3.3 Core 0: control super-loop (`main.c`)

Boot order (instant-on first):

1. clk_sys 153.6 MHz (SDK start-up, from `CMakeLists.txt`); clock pins held low.
2. Load settings from flash, or use defaults.
3. Start the PIO2 clocks, then PIO/DMA, and launch core 1 → **audio is running**
   (a few ms after power-up; ADC data follows about 190 ms later).
4. 250 ms after the clocks start, the main loop scans the receive ring for
   fitted ADC boards.
5. CYW43 (WiFi + BLE). This takes about 1 s; audio is already playing.
6. USB stack, using descriptors built from the saved channel configuration.
7. IR decoder and consoles.
8. Front panel: display reset (about 300 ms), then the home screen.

Loop: `tud_task()` → USB audio bridging → `cyw43_arch_poll()` (lwIP + BTstack)
→ IR events → console input → meters/status → deferred settings save
→ front panel (keys, encoder, redraw).

The network stack runs in **poll mode**, so all control code runs in one thread
on core 0 and needs no locks.

### 3.4 Centre extraction (input pairs)

Any stereo input pair (1/2, 3/4 … 25/26; never across the ADC/USB boundary) can
produce a centre signal, `ctr1/2` … `ctr25/26`, selectable as an output source.

* **Where**: after input gain, before the bus sends, so a centre taken out of L/R
  is taken out of everything the pair feeds. Input mute and pan do not apply to
  the centre (it reads the gained inputs directly).
* **Modes**: `off`; `sum`, an exact (L+R)/2; `extract`, which keeps only what is
  common to both sides.
* **Extract**: the pair is split into three bands with two one-pole low-passes
  (200 Hz and 2 kHz; the bands add back to the input exactly). Per band the
  engine tracks ⟨L²⟩, ⟨R²⟩ and ⟨LR⟩ over about 30 ms and forms the similarity
  2⟨LR⟩/(⟨L²⟩+⟨R²⟩): 1 for identical signals, 0 for hard-panned, uncorrelated or
  anti-phase ones. The band's contribution to the centre is (L+R)/2 times
  similarity¹, ² or ⁴ (`focus 1–3`, wide to strict). Gains are worked out once
  per block and ramped across the next one, so there is no zipper noise.
* **Options**: `remove 0–100` subtracts that share of the centre from L and R
  (100 % gives a left/centre/right split, with a centred voice removed from L/R);
  `bass off` keeps the low band out of the centre (for a centre speaker that
  should not get the bass).
* **Limits**: this is a time-domain, three-band method, not an FFT upmixer. A
  solo centred voice comes out cleanly (measured: centre within 0.5 dB, residue
  in L/R below −40 dB with remove 100 %); with dense mixes, centred and panned
  sounds in the same band at the same moment share one gain, so separation is
  partial. Uncorrelated stereo gives a centre about 55 dB down.
* **Cost**: about 120 cycles per sample per active pair, so at most 4 pairs can
  be on at once (`CTR_MAX_ACTIVE`); `centre` refuses a fifth.
* **Command**: `centre <in> [off|sum|extract] [focus 1-3] [remove <0-100>] [bass on|off]`
  (`center` also works; `<in>` is either input of the pair). Panel: the Centre
  rows on a paired input's strip. Web: the centre selectors on the pair's first input.

---

## 4. Mixer model

| Object | Count | Parameters |
|---|---|---|
| Input (ADC) | 16 | name, gain (−80…+24 dB), mute, pan (−100…+100), stereo link (pairs 1/2, 3/4 …), send per bus (−80…+12 dB or off), present |
| Input (USB playback) | up to 10 | same as ADC inputs; channels 17–26, present up to the configured count |
| Bus | 4 stereo (Main, Aux 1–3) | name, gain (−80…+12 dB), mute |
| Output (DAC) | 16 | name, source, gain (−80…+12 dB), mute, present |
| Output (USB record) | up to 10 | source, gain, mute |

* **Source** for an output can be `none`, `in<n>` (direct, post input gain),
  `<bus>.l` / `<bus>.r`, or `ctr<n>/<n+1>`, the centre of an input pair (§3.4).
* **Centre** per input pair: mode (off / sum / extract), focus 1–3, remove 0–100 %, bass on/off.
* **Pan law**: −3 dB constant power. A linked pair uses the pan control as balance.
  By default odd inputs are hard left and even inputs hard right, so stereo
  sources on pairs "just work".
* **Defaults**: all inputs at 0 dB sending to Main. Outputs 1/2 = Main L/R,
  3/4 = Aux 1, 5/6 = Aux 2, 7/8 = Aux 3, repeating. USB record 1/2 = Main L/R,
  3–10 = inputs 1–8 direct. USB playback is sent to Main (odd channels left,
  even right).
* **"Master volume"** is the Main bus gain. The IR volume keys control it.

---

## 5. Control interfaces

All interfaces use **one text command language** (`control.c`), so every feature
can be reached from every interface.

```
help                              list commands
status                            one-line summary
state                             full state as JSON
meters                            peak meters as JSON (dBFS)
in <n> gain <dB>|up|down          n = 1..26 (17+ = USB playback)
in <n> mute on|off|toggle
in <n> pan <-100..100>
in <n> send <bus> <dB>|off        bus = main|aux1|aux2|aux3
in <n> link on|off
in <n> name <text>
bus <bus> gain <dB>|up|down
bus <bus> mute on|off|toggle
bus <bus> name <text>
out <n> gain <dB>|up|down         n = 1..16
out <n> mute on|off|toggle
out <n> src none|in<m>|<bus>.l|<bus>.r
out <n> limit <-40..0>|off        output ceiling in dBFS (speaker protection)
out <n> name <text>
usb <n> src|gain|mute ...         USB record channels 1..(configured)
usbcfg [<rec> <play> [16|24]]     show / set USB channel counts and bits (re-enumerates)
hw [scan | dacs <0-8>]            converter boards: rescan ADCs, set DAC board count
display [off <min>]              front panel: screen off when idle; 0 = never
master <dB>|up|down|mute|unmute   shorthand for 'bus main'
select <n>|next|prev              channel selected for IR up/down
wifi <ssid> [password]            set credentials and connect
wifi off | wifi status
ir list | ir learn <action> | ir clear
save                              save settings now
defaults                          restore factory defaults
reboot
```

Every command returns `ok`, `err <reason>` or a value/JSON line.

### 5.1 USB

* **UAC2 Full Speed, asynchronous.** The device's audio clock is the master and
  the computer follows. The playback endpoint has an explicit feedback endpoint;
  its value comes from the fill level of the computer → mixer ring (target 2 ms).
  The record endpoint uses TinyUSB IN flow control (47/48/49 samples per packet).
* **Configurable format.** Record channels (device → computer) and playback
  channels (computer → device) can each be 0–10, at 24-bit (3-byte) or 16-bit
  samples, 48 kHz. 0 leaves that direction out entirely (record-only or
  playback-only device); both cannot be 0. Every layout that fits Full Speed
  bandwidth is allowed: 122 in total, all checked by `test/test_usb_desc.c`. Set them with `usbcfg <rec> <play> [16|24]` or in the web UI.
  The setting is saved, the device drops off the bus for 0.5 s, rebuilds its
  descriptors and reconnects. Each packet must be ≤ 1023 bytes and both
  directions together ≤ 1200 bytes/ms, which leaves room in a Full Speed frame
  for the feedback endpoint, CDC and protocol overhead. Valid combinations:

  | Bits | Examples that fit (record + playback) |
  |---|---|
  | 24 | 6+2, 4+4, 2+6, 5+3, 6+0, 0+6 |
  | 16 | 10+2, 8+4, 6+6, 4+8, 2+10, 10+0, 0+10 |

  Rule of thumb: at 24-bit, up to 8 channels in total and 6 in one direction; at
  16-bit, up to 12 in total and 10 in one direction. `usbcfg` with no arguments
  lists the largest record count for each playback count.
* Computers cache descriptors per VID/PID/`bcdDevice`. The channel counts are
  encoded in `bcdDevice`, and 16-bit mode uses PID + 0x100, so a computer never
  applies a stale cached layout.
* **Feedback format**: macOS at Full Speed needs 10.14, while Windows and Linux
  accept 16.16. The host OS is guessed from the order of its descriptor
  requests, as in the TinyUSB example.
* **CDC serial console**: same command language, line based.

### 5.2 WiFi

* Station mode. Credentials come from settings, or from CMake (`-DWIFI_SSID=… -DWIFI_PASSWORD=…`) on first boot. They can also be set from the USB console or BLE with `wifi <ssid> <password>`.
* Automatic reconnection with back-off.
* **HTTP server on port 80** (lwIP raw API, no OS):
  * `GET /` → embedded single-page web UI (faders, mutes, pan, meters, routing).
  * `GET /api/state` → JSON state.
  * `GET /api/meters` → JSON meters.
  * `GET /api/cmd?c=<url-encoded command>` → `{"ok":true,"reply":"..."}`.
* **mDNS**: `http://pico-mixer.local/`.

### 5.3 Bluetooth LE

* Advertises as **"Pico Mixer"**.
* Custom GATT service `9f3c0001-5e4b-4b8a-9d6e-6c3a2f1b0a01`:
  * `…0002` **Command**: write / write without response, UTF-8 command text.
  * `…0003` **Reply**: notify + read, command replies (chunked to the MTU).
* Any BLE terminal app (nRF Connect, LightBlue) works; a dedicated app is optional.

### 5.4 Infrared

* NEC protocol (including repeat frames) decoded with GPIO edge timestamps.
* The default key map suits the common 21-key "Car MP3" NEC remote:

| Key | Action |
|---|---|
| VOL+ / VOL− | Master up/down 1 dB (repeats while held) |
| ▶❚❚ | Master mute toggle |
| ⏮ / ⏭ | Select previous/next channel |
| CH+ / CH− | Selected channel gain up/down |
| CH | Selected channel mute toggle |
| 1–9 | Select input 1–9 |
| EQ | Select master |

* Keys can be learned from any NEC remote: `ir learn <action>`, then press the key.

---

## 6. Persistence

* The settings struct (mixer state, names, WiFi credentials, IR map, USB format,
  DAC board count) has a magic
  number, a version and a CRC32.
* It is stored in a 4 KiB sector just below BTstack's two-sector bond store at the
  top of flash.
* Saving happens **3 s after the last change**, or immediately with `save`.
  Writing flash never interrupts audio, because core 1 runs from RAM.
* A bad CRC or version mismatch loads factory defaults.

---

## 7. Source layout

```
CMakeLists.txt            build (Pico 2 W, SDK 2.2)
docs/DESIGN.md            this document
src/board_config.h        pins, line counts, USB limits, constants
src/main.c                boot sequence, core-0 super-loop
src/i2s.c/.h              PIO state machines and DMA rings (8 lines per SM)
src/i2s_programs.c/.h     I2S slave PIO programs (assembled at run time)
src/i2s_pack.h            8-line bit transpose (raw words <-> samples)
src/hw.c/.h               ADC presence detection, DAC count, channel presence
src/audio_engine.c/.h     core-1 mixer (RAM-resident)
src/mixer.c/.h            mixer model, dB/pan maths, defaults, routing
src/spsc.h                inter-core ring buffers
src/usb_audio.c/.h        UAC2 callbacks, feedback, USB <-> engine bridging, usbcfg
src/usb_descriptors.c/.h  run-time built device/config/BOS/string descriptors
src/tusb_config.h         TinyUSB configuration
src/control.c/.h          command language + JSON
src/console.c/.h          USB CDC line console; stdio (printf) goes to it
src/panel.c/.h            ST7789 driver (SPI + DMA), encoder IRQ, key ladder
src/panel_input.h         encoder and key decoding (host-tested)
src/ui/ui.c/.h            front-panel menu (portable C)
src/ui/gfx.c/.h           RGB565 framebuffer, fills, anti-aliased text
src/ui/fonts.c/.h         Noto Sans bitmap fonts (generated)
src/settings.c/.h         flash persistence
src/ir_nec.c/.h           IR decoder + key map
src/net.c/.h              WiFi, HTTP server, mDNS
src/ble.c/.h, mixer_gatt.gatt  BLE GATT control service
src/no_wireless.c         stand-ins for net.c and ble.c on a plain Pico 2
src/lwipopts.h            lwIP configuration
src/btstack_config.h      BTstack configuration
web/index.html            web UI (embedded at build time)
tools/embed.cmake         turns the web UI into a C header
tools/check_core1_ram.py  post-build check: core-1 code never touches flash
tools/make_fonts.py       generates src/ui/fonts.c
tools/make_emulator.py    builds docs/emulator/index.html (WebAssembly)
tools/make_hardware_doc.py builds docs/hardware/ (drawings, BOM)
emu/                      emulator host: libc subset, SDK stand-ins, page template
test/                     host tests: engine, USB descriptors, panel input, PIO simulator
```

---

## 8. Assumptions made

These are the defaults the firmware is built for. Each one can be changed in
`board_config.h`, and each is repeated as a question in section 10.

1. **MCU module**: Raspberry Pi Pico 2 W (RP2350A, 4 MB flash, CYW43439), or a plain Pico 2
   built with `-DPICO_BOARD=pico2` (no WiFi, BLE or web page).
2. **Converters** (confirmed): PCM1808 ADCs for the inputs, PCM5102A DACs for the outputs.
3. **Sample rate**: 48 kHz only, 24-bit, I²S at 64 fs.
4. **Clock master** (confirmed): the Pico, with clk_sys at 153.6 MHz. PIO2 makes SCKI
   at 256 fs on GP21 and BCK/LRCK on GP2/GP3; every PCM1808 is a slave. No oscillator.
5. **Line order**: ADC and DAC boards fill data lines from line 1 upwards.
   Unfitted ADC lines are detected; the DAC count is a setting.
6. **Mix buses**: 4 stereo (Main + 3 aux).
7. **USB**: Full Speed only, 0–10 channels each way (all layouts that fit), 16/24-bit, default 6 record +
   2 playback at 24-bit, plus a CDC console. USB IDs are placeholders (VID 0xCAFE).
8. **Network**: WiFi station only (no access-point fallback), no authentication on
   the web UI/API, no HTTPS.
9. **BLE**: no pairing or bonding required to send commands.
10. **IR**: NEC protocol only.
11. **Front panel** (confirmed): 2.4-inch ST7789 + EC11 module; PUSH = select, KO = back, both
    switches to GND; backlight always on (GP21 became SCKI), screen off when idle; the debug UART is given up (console on USB only).
12. **Output de-pop** (confirmed): PCM5102A XSMT from an RC delay, not a GPIO.
13. **Speakers** (confirmed): TPA3118 stereo board on Out 1/2 in parallel with the line output, single 24 V supply, delayed
    speaker relay. Assumed: 8 Ω speakers (4 Ω also works), board gain set to 20 dB.
14. **Centre extraction**: three bands split at 200 Hz and 2 kHz, 30 ms averaging,
    at most 4 pairs at once; the centre is a mono signal per pair, routable to outputs
    only (not into the buses).

---

## 9. Verification plan

Done already (no hardware needed):

| Check | Result |
|---|---|
| Firmware build | Compiles with no warnings in project code (590 KB flash, 342 KB RAM including the 150 KB framebuffer). |
| Core 1 RAM-only | `tools/check_core1_ram.py` runs after every build: no calls or const data in flash. |
| Bit transpose | 2000 random frames: pack and unpack match a bit-by-bit reference of the I²S word layout. |
| USB descriptors (`test/test_usb_desc.c`) | All 122 valid layouts: descriptor chain walks cleanly, lengths, interface numbering, endpoint sizes and the TinyUSB audio-function length all consistent. |
| Engine (`test/test_engine.c`) | Unity path bit-exact through the raw I²S rings; summing; exact 0.5 gain; mute; clipping; smooth gain change landing exactly on target; click-free source switch; USB playback/record and underruns; meters; USB channel counts (4 play / 10 rec) and the reconfigure pause. |
| Panel input (`test/test_panel.c`) | Encoder decoding both directions, with contact bounce; key ladder decodes all four states with 5 % resistors. |
| Menu | Rendered through the WebAssembly build and inspected screen by screen. |
| PIO (`test/pio_sim.py`) | The firmware's real instruction words, cycle-accurate at 153.6 MHz. Clock generator: SCKI 12.288 MHz from alternating 12/13-cycle periods (pulses ≥ 39 ns, duty 46–50 %), exactly 4 SCKI per BCK at a fixed phase, BCK 50 cycles at 50 %, LRCK changing only with BCK falling, 64 BCK per frame. RX/TX against that generated BCK/LRCK on 8 lines, with the 2-cycle input synchroniser: bit-exact, starting mid-frame, recovering after a lost BCK edge. Margins: RX samples 156 ns from any data transition; TX set-up 137 ns, hold 189 ns. |

Still to do on hardware:

| Stage | Test |
|---|---|
| Bench 1 | ADC 1 + DAC 1 only: sine in → out; `hw` shows ADC 1 detected, clock ok. Scope GP21: 12.288 MHz average, GP2 3.072 MHz, GP3 48.000 kHz. |
| Bench 1b | Clock quality: ADC noise floor and spurs (shorted input, then a −1 dBFS 1 kHz sine, FFT of a USB recording) with the Pico's SCKI, then with a 12.288 MHz crystal oscillator fed into U2 instead. |
| Bench 2 | Loop a DAC output into each ADC input in turn: level and channel order (L/R, line numbering). |
| Presence | Remove an ADC board: `hw scan` marks it absent. |
| USB | macOS, Windows 11, Linux: enumerate without drivers at 6+2/24, then `usbcfg 10 2 16`, `usbcfg 4 4 24`, `usbcfg 6 0 24` and `usbcfg 0 10 16`; check the computer sees each new layout. Then a 1-hour record/playback with no drops (check `status` under/overrun counters). |
| Network | Web UI from phone and desktop; reconnect after router reboot. |
| BLE | nRF Connect: write `master down`, check reply notification. |
| IR | Each mapped key; repeat on hold; learn a new key. |
| Instant-on | Scope from 3V3 rising to first non-zero DAC data (target < 50 ms). |
| Flash | Saving settings during playback causes no audible glitch. |
| Front panel | Orientation and colours (`LCD_MADCTL`, `LCD_INVERT`); one click = one step, clockwise = up; PUSH, KO and long press; brightness steps look even and no PWM whine is audible on the outputs; no audio glitches while the display redraws. |
| De-pop | Scope XSMT and an output at power-up and power-down; listen for clicks. |
| Speakers | K1 closes ≈ 1 s after power-up and opens immediately on unplugging, with no thump at either end; Out 1/2 at full scale stays just below amplifier clipping (scope the speaker terminals); no buck or class-D noise on the line inputs. |

---

## 10. Pico W (RP2040) instead of Pico 2 W

Possible, but it means rewriting the engine and leaves little headroom. The
Pico 2 W has the same size and pinout, so it drops straight in, and it is the
recommended module.

| Area | Pico 2 W (RP2350) | Pico W (RP2040) | Port work |
|---|---|---|---|
| Clock generator | PIO2 (a third PIO) | two PIOs only: the clock programs (24 instructions) must share PIO0/PIO1 with the 17-instruction data programs | Shorten or merge the clock programs to fit two 32-instruction PIOs. |
| CPU | Cortex-M33 153.6 MHz with FPU | Cortex-M0+ 133 MHz (200 MHz supported), no FPU, no 32×32→64 multiply | Engine rewritten in fixed point (24-bit samples × Q15 gains, split multiply). |
| Engine load, worst case (26 sources × 8 bus channels) | well under 50 % | soft float ≈ 4× over budget; fixed point ≈ 75–100 % at 200 MHz | Fewer buses (e.g. 2) or skipping unused sends per bus needed for a safe margin. |
| RAM | 520 KB (≈ 200 KB used) | 264 KB | Fits, with ≈ 60 KB spare. |
| Flash | 4 MB | 2 MB | Fits (≈ 0.5 MB). |
| DMA | endless transfer count | none | Two chained ping-pong channels per direction. |
| PIO | 3 blocks (CYW43 uses PIO2) | 2 blocks | CYW43 shares PIO0/1 (17 + its program ≤ 32 instructions); no cross-PIO synchronous start, which the design does not need because each SM aligns itself to LRCK. |
| USB | Full Speed | Full Speed | None: same layouts. |

---

## 11. Open questions

1. Pico W or Pico 2 W (see section 10)?
2. Is 48 kHz enough? 96 kHz would work from the same 153.6 MHz clock (BCK 25
   cycles, SCKI 24.576 MHz from 6/6/6/7-cycle periods), but the engine budget
   and USB channel counts would halve.
3. WiFi: should there be an access-point fallback for first-time setup? Does the
   web UI need a password?
4. BLE: should control require pairing?
5. IR: which remote? Any protocol besides NEC (RC5, Sony)?
6. Should host volume/mute from the computer's sound settings control anything
   (a UAC2 feature unit)?
7. Do you have a USB vendor/product ID, or should it use pid.codes?

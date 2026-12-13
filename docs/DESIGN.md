# riban AV Amp — Design

An audio-video amplifier that also mixes its line inputs. 5.1 output is supported for Dolby Digital (AC-3). Each output feeds a TPA3116D2 amplifier channel (three stereo modules). Up to four stereo analogue inputs (the number is set when the firmware is built) are converted to 24-bit 48kHz digital audio and summed to a single stereo mix: the first is the TV's analogue sound, the rest are line inputs. A class-compliant USB audio interface (44.1 or 48kHz) provides another audio input and output which mirrors the main stereo output mix. The TV input takes the TV's sound from optical S/PDIF, HDMI ARC (Audio Return Channel) or the analogue input, chosen by the user or automatically (the first with a signal of S/PDIF, HDMI, analogue); digital sound may be PCM or Dolby Digital (AC-3, decoded to the 5.1 outputs). Stereo can be decoded by Dolby Pro Logic to left, centre, right and surround. A HDMI socket allows connection to a TV that provides CEC control (volume and mute) and ARC. Each input has gain and mute. The output has a master level, mute and limit, and each of the six outputs has a trim and a delay (speaker distance). The digital input has a lip-sync delay. It may be controlled from a front panel (2.4-inch display with a dimmable backlight, rotary encoder and button), an IR remote, the TV's remote over HDMI CEC and a USB serial console. If the Pico 2 W is used, WiFi (web UI) and Bluetooth LE may also be used. A 24V d.c. PSU powers everything.

**The Pico makes every clock** (48 kHz). The digital inputs (ARC and optical) each go straight to a GPIO: the Pico recovers the bits with PIO, decodes the frames and converts the audio from the source's clock to its own 48 kHz with an adaptive resampler, so the other inputs and USB never pause. The TV input plays the source chosen for it, or in auto the first with a signal of optical S/PDIF, HDMI ARC and the TV's analogue output (ADC 1).

An **HDMI port with CEC** makes the amplifier the TV's Audio System: the TV's remote sets the master level and mute, and the amplifier starts ARC. The TV's sound arrives over ARC on HDMI pin 14, through a small line receiver (U5). The amplifier has no standby: it is always on.

It can be controlled from a **front panel** (2.4-inch display and rotary encoder), an **infrared remote**, the **TV remote** (HDMI CEC), **WiFi** (web UI + HTTP API), **Bluetooth LE** and a **USB serial console**. It also appears on a computer as a **class-compliant USB Audio 2.0 interface** at 44.1 or 48 kHz (the computer chooses): stereo playback in, stereo record of the mix out.

The number of ADC boards (0–4) is a build setting (`cmake -DAMP_ADCS=n`, default 4); nothing is detected at run time. The TV is input 1 (S/PDIF, HDMI or analogue on ADC 1), the line inputs (ADC 2 up) follow, USB is last.

---

## 1. Requirements and how they are met

| Requirement | Design decision |
|---|---|
| Stereo inputs | Inputs and USB are stereo pairs throughout: one gain and mute per pair, no pan or balance. They mix into the front pair. |
| 6 stereo in, 5.1 out | Up to 4 ADC data lines into **one** PIO state machine (`in pins, 4`), the two digital input lines into two receiver machines, 3 DAC data lines (GP8 front, GP17 centre/LFE, GP12 surround) out of three more (`out pins, 1`, started in the same cycle); USB playback is the fifth input. |
| Dolby Digital | IEC 61937 bursts are found in the digital input's data; an A/52 decoder on core 1 (thread mode, pre-empted by the mix interrupt) decodes 5.1, 32–48 kHz, all channel modes, with dynamic range control (on by default). The TV is told over CEC that the amplifier takes AC-3. |
| Instant-on | No OS; the audio engine starts within a few ms of power-up, before USB, WiFi or BLE. The output fades in from silence. An RC delay holds the DAC's XSMT soft mute for about 120 ms after power-up and mutes it as the supply falls. |
| Level control | Gain (−80…+24 dB) and mute per input; master level (−80…+12 dB), mute and output limit. All changes are smoothed (no zipper noise). |
| One clock for everything | **The Pico is the only master** (clk_sys 153.6 MHz = 3200 fs; PIO makes SCKI 256 fs, BCK 64 fs, LRCK at 48 kHz) for every converter. All converters are slaves. The digital input keeps its own clock and is resampled (§3.8). |
| Speakers | Three TPA3116D2 stereo amplifier modules (front, centre + LFE, surround), each fed from its DAC's output sockets. Their CS pins (the chip's MUTE) are held high until about 1 s after the 24 V supply is good and pulled high as soon as it falls, so no speaker relay is needed. The output limit (default −3 dBFS) keeps them out of clipping. |
| Pro Logic | A matrix decoder on core 1 steers the TV input's stereo to L, C, R and a mono surround (§3.9); the line inputs and USB are never decoded. Auto (default) decodes Dolby Digital 2.0 marked Dolby Surround encoded; on also decodes the TV's PCM and analogue sound; off leaves stereo alone. Discrete multichannel Dolby Digital is never matrixed. |
| Delays | Lip-sync for Dolby Digital from the digital input, 0–250 ms (held while still compressed; PCM is not delayed). Per-output delay 0–20 ms in 0.1 ms steps for speaker distance. |
| Digital input | HDMI ARC (pin 14, through a self-biased 74HCU04 receiver) on GP13 and an optical TOSLINK receiver on GP10. A PIO machine per line recovers the biphase-mark bits; core 1 decodes the frames and an adaptive resampler converts them to 48 kHz. Which plays: see TV input. 32–96 kHz, PCM or Dolby Digital. |
| TV input | Input 1 takes the TV's sound from optical S/PDIF, HDMI ARC or analogue (ADC 1): a setting (`in tv source auto|spdif|hdmi|analogue`, default auto). Auto plays the first with a signal of S/PDIF, HDMI, analogue (analogue has no signal detection: it is the fallback); a chosen source plays only while it has a signal. In auto, analogue keeps playing while a digital input that has just appeared is measured, then the engine cross-fades to it over 20 ms. |
| HDMI | CEC (Audio System, logical address 5) on GP11, bit-banged from GPIO interrupts and a hardware alarm. TV remote volume/mute → master. ARC started over CEC; pin 14 is decoded as the digital input. EDID read over DDC for the physical address. |
| Always on | No standby or power-down mode. The TV going to standby ends system audio and ARC; the amplifier keeps running. |
| Remote control | IR (NEC, learnable keys), WiFi web UI and HTTP API, BLE GATT, USB console: one command language. |
| Front panel | ST7789 320 × 240 display with PWM backlight (brightness setting, dims when idle), EC11 encoder, back key. |
| USB audio | UAC2 Full Speed, asynchronous, 44.1 or 48 kHz as the computer chooses. Stereo playback (the last input, "USB") and stereo record (the mix folded to stereo, before trims and the output limit), either one switchable off; 16 or 24-bit. At 44.1 kHz a fixed 147:160 resampler bridges it to the clocks' 48 kHz; it never pauses. |
| Settings survive power-off | Stored in flash with a CRC, saved a few seconds after the last change. |

---

## 2. Hardware architecture

```
  Pico 2 W, clk_sys 153.6 MHz = 3200 fs, PIO2 (the only clock master):
     GP9 SCKI 256 fs ─► R23 ─┐  GP14 BCK ─► R24 ─┐  GP15 LRCK ─► R25 ─┐   (GP14/15 read back by the I²S machines)
                             ▼                   ▼                    ▼
                              U2, U3 74LVC245A ──► every converter
  TV analogue ─► ADC 1 ─► DOUT ─► GP4 ┐
       Line 1 ─► ADC 2 ─► DOUT ─► GP5 │   (all PCM1808s slave: MD1 = MD0 = 0)
       Line 2 ─► ADC 3 ─► DOUT ─► GP6 ├─► Pico 2 W ──► GP8  ─► DAC 1 (PCM5102A) ─► Front L/R (RCA)  ─► A2 TPA3116D2 ─► speakers
       Line 3 ─► ADC 4 ─► DOUT ─► GP7 ┘      │    ├─► GP17 ─► DAC 2 ─► Centre, LFE (RCA) ─► A3 TPA3116D2 ─► speakers
                                      │    └─► GP12 ─► DAC 3 ─► Surround L/R (RCA) ─► A4 TPA3116D2 ─► speakers
  optical ─► TOSLINK receiver (M7) ─► GP10 ┐  PIO receivers, decoded and resampled to 48 kHz on core 1
  HDMI pin 14 (ARC) ─► U5 74HCU04 ─► GP13 ┘  (PCM, or IEC 61937 Dolby Digital decoded on core 1)
                                      ├─ HDMI: CEC (GP11), DDC/EDID (GP18/19 via level shifter; also detects the TV)
                                      ├─ RC delay ─► XSMT (soft mute, all three DACs)
                                      ├─ IR receiver (GP20)
                                      ├─ Front panel: ST7789 (SPI1) + backlight PWM (GP21) + EC11 + keys
                                      ├─ USB (UAC2 stereo play/record at 44.1/48 kHz + CDC console)
                                      └─ WiFi / BLE (on-module CYW43439)
```

Full wiring diagrams, connector pinouts and the BOM are in
[`docs/hardware/index.html`](hardware/index.html), generated by
`tools/make_hardware_doc.py` (the BOM is also in `docs/hardware/bom.csv`).

### 2.1 Clocking: the Pico is the master

* **Where the clocks come from.** The RP2350's 12 MHz crystal can make exact
  48 kHz-family clocks only with its PLL at 1536 MHz (128 × 12 MHz = 125 ×
  12.288 MHz). The firmware runs clk_sys at 1536 / 5 / 2 = **153.6 MHz = 3200 fs**
  (set in `CMakeLists.txt`; 2.4 % above the 150 MHz default), and two PIO2 state
  machines, started in the same cycle, make:
  * **BCK = 64 fs = 3.072 MHz**: exactly 50 cycles, 25 high and 25 low (GP14);
  * **LRCK = 48 kHz**: changes with BCK falling, low for the left 32 bits (GP15);
  * **SCKI = 256 fs = 12.288 MHz** (GP9): 153.6 / 12.288 = 12.5, so the periods
    alternate 12 and 13 cycles (±3.3 ns of fixed, repeating jitter; high and low
    at least 39 ns, duty 46–54 %).
* **Why the SCKI pattern should be harmless.** The PCM1808 divides SCKI by 4 to
  clock its 64 fs delta-sigma modulator, and every 4 SCKI periods are exactly 50
  cycles, the same as one BCK. So the modulator's own clock is perfectly even;
  the 12/13 pattern sits at 6.144 MHz, far outside the audio band. This is a
  reasoned expectation: compare noise floor and spurs against a crystal
  oscillator on the bench (section 9).
* **PCM1808** ([TI SLES177](https://www.ti.com/lit/ds/symlink/pcm1808.pdf)): all
  four are slaves (MD1 = MD0 = 0), which accepts 256, 384 or 512 fs SCKI and
  detects the ratio itself. A PCM1808 starts 1024 SCKI + 8960/fs (≈ 190 ms)
  after SCKI appears, so the firmware scans for ADC boards 250 ms after starting
  the clocks.
* **PCM5102A** is slave only and needs **no system clock**: with SCK tied low,
  its internal PLL derives one from BCK
  ([TI SLAS859](https://www.ti.com/lit/pdf/slas859)).
* **The digital input is not a clock source.** Its audio is resampled to the
  Pico's 48 kHz (§3.8), so nothing ever switches and the analogue inputs and
  USB carry on whatever the digital input does. (An earlier design let a
  DIR9001 receiver clock everything through a 74AC157 multiplexer; that needed
  six pins, a 300 ms fade-and-switch on every change and paused USB at other
  rates.)
* **Receive and transmit** state machines (PIO0, PIO1) follow BCK and LRCK by
  reading back the clock pins, GP14 and GP15, which PIO2 drives.
* **Clock quality.** The clocks inherit the RP2350 PLL's jitter, which is not
  specified and is surely worse than a dedicated audio oscillator; it may cost a
  little of the PCM1808's ≈ 99 dB dynamic range. The DAC re-derives its clock
  with its own PLL from BCK.
* **Distribution**: the four ADCs need SCKI, BCK and LRCK and the three DACs
  BCK and LRCK: all 16 channels of two 74LVC245A buffers (DIR tied high,
  one-way). GP9 (SCKI) drives U2 A1–A4, GP14 (BCK) U2 A5–A8, U3 A5 and A7,
  GP15 (LRCK) U3 A1–A4, A6 and A8, each through 33 Ω (R23–R25). Every buffer
  output drives one converter through 47 Ω, except U3 B7 (BCK) and B8 (LRCK),
  which each feed DACs 2 and 3, split after the resistor (short leads, 3 MHz
  and 48 kHz: well within the 74LVC245A's drive).
* If clk_sys is not 153.6 MHz the firmware refuses to start the clocks, and
  `hw` reports `clock=MISSING`.

### 2.2 I²S format

| Parameter | Value |
|---|---|
| Sample rate | 48 kHz always (the digital input, 32–96 kHz, is resampled) |
| Frame | 64 BCK: left 32 bits, right 32 bits (from PIO2) |
| Data | 24-bit, MSB first, I²S (1 BCK delay after LRCK edge); PCM1808 FMT = 0; PCM5102A FMT = 0 |
| LRCK | Low = left. The Pico inverts its LRCK input (`gpio_set_inover`) so the PIO frame sync is high during the left slot. |
| Capture | The Pico samples on BCK rising edges. The ADCs change data on falling edges, leaving about 150 ns of margin. |
| Launch | The Pico launches DAC data on BCK falling edges: ≈ 137 ns set-up and ≈ 189 ns hold at the DAC (simulated). |
| Frame check | Every frame the PIO checks LRCK at the last bit and re-synchronises if a BCK edge was lost. |

### 2.3 Pin allocation (Pico 2 W)

| GPIO | Function |
|---|---|
| GP0 / GP1 | Front-panel encoder A / B (10k pull-ups, 10 nF) |
| GP2, GP3 | Free |
| GP4–GP7 | ADC data lines 1–4 (internal pull-ups; consecutive pins are required) |
| GP8 | DAC 1 data line, front L/R (through 33 Ω) |
| GP9 | SCKI out, 12.288 MHz (PIO2), through R23 to U2 A1–A4 |
| GP10 | Optical S/PDIF in: the TOSLINK receiver M7's output through R38 33 Ω (PIO0 SM1) |
| GP11 | HDMI CEC (pin 13), open drain through 100 Ω; 27 kΩ pull-up to 3.3 V through a Schottky |
| GP12 | DAC 3 data line, surround L/R (through 33 Ω) |
| GP13 | HDMI ARC in: the ARC receiver U5's output through R37 33 Ω (PIO0 SM2) |
| GP14 / GP15 | BCK / LRCK out (PIO2 side-set) through R24 / R25 to U2, U3; read back by the I²S machines |
| GP16 | HDMI hot plug (pin 19) through R31 15 kΩ / R32 22 kΩ (5 V → 3.0 V) |
| GP17 | DAC 2 data line, centre (left slot) / LFE (right slot) (through 33 Ω) |
| GP18 / GP19 | I2C1 SDA / SCL: HDMI DDC through a BSS138 level shifter (EDID) |
| GP20 | IR receiver output (active low) |
| GP21 | Display backlight PWM, 25 kHz, through PNP Q1 (low = on) |
| GP22 | Display DC |
| GP26 / GP27 | SPI1 SCK / TX to the display (mode 3; CS tied low) |
| GP28 | ADC2: PUSH (select) and BACK buttons on a resistor ladder |
| GP23–25, GP29 | Used internally by the CYW43439 |

All of these are in `src/board_config.h`. Both converters are configured by
pins; the only I²C is the HDMI DDC bus, used to read the TV's EDID. The debug UART was given up for the encoder; the console and
`printf` output are on USB CDC.

### 2.4 Converter strapping

| Part | Pin | Setting |
|---|---|---|
| all PCM1808 | MD1/MD0 | 0/0: slave (SCKI ratio detected) |
| all PCM1808 | FMT | 0 (I²S) |
| all PCM1808 | SCKI | 256 fs (12.288 MHz) from GP9 through U2 |
| PCM5102A | SCK | GND (internal PLL from BCK) |
| PCM5102A | FMT, FLT, DEMP | 0 (I²S, normal-latency filter, no de-emphasis) |
| PCM5102A | XSMT | R1 100k / C17 1 µF delay from 3V3_A, D2 discharge |

Most PCM1808 and PCM5102A breakout boards have solder jumpers for these pins.

### 2.5 Presence

* **ADCs**: the number fitted is a build setting, `AMP_ADCS` (0–4, default
  4; `cmake -S . -B build -DAMP_ADCS=2`). They fill data lines GP4 upwards,
  and those inputs are always present. Unused data lines keep their pull-ups
  and are ignored. (Earlier firmware detected the boards from their data
  lines; that is gone.)
* **DACs**: a PCM5102A cannot be read back; all three are assumed fitted
  (a missing one just leaves its outputs silent).
* **USB**: the USB input is present while USB playback is enabled.
* **Digital input**: present (and unmuted) only while ARC or optical has a
  signal and the resampler is running (`spdif.c`).

Absent inputs are still processed, since that costs very little. The UI hides
them by default.

### 2.6 Front panel

A 2.4-inch ST7789 module with an EC11 encoder on one 12-way header (GND, VCC,
SCL, SDA, RES, DC, CS, BLK, A, B, PUSH, BACK). PUSH is the encoder's push switch
(select) and BACK a separate button.

* **CS** is tied to GND, so the SPI runs in mode 3 (the ST7789 needs that when
  CS never rises). **RES** has an RC power-on reset; the firmware also sends
  SWRESET, and DISPON once the first frame is in.
* **Backlight**: BLK is driven by PNP Q1 from 3V3_A, switched by 25 kHz PWM on
  GP21 with a gamma-2.2 curve and a short fade. The brightness is a setting
  (5–100 %, default 80 %). Three timers, each 1–240 min or OFF:
  * **Dim when idle** (`display dim`, default 5 min): no touch → 8 %.
  * **Blank when idle** (`display blank`, default OFF): no touch → backlight off.
  * **Blank when silent** (`display silent`, default 10 min): no touch *and*
    no audio (every input and output below −60 dBFS) → off. Audio returning
    lights it again.

  The first touch after dimming or blanking only wakes the display. R13 holds
  BLK low, so the backlight stays dark until the first frame is drawn.
* **Keys**: PUSH and BACK pull one ADC pin down through 10k and 33k against a 10k
  pull-up: 3.30 V idle, 2.53 V BACK, 1.65 V PUSH, 1.43 V both. Sampled every 5 ms,
  accepted after three equal readings.
* **Encoder**: GPIO edge interrupts on both lines, decoded with a transition
  table (bounce cancels itself), 4 transitions per detent.
* **Display**: a 150 KB RGB565 framebuffer, sent by DMA in 16-bit SPI frames.
  The UI redraws only between transfers, at up to 25 fps, so frames never tear.

**Menu** (`src/ui/ui.c`, portable C, no SDK calls). The home screen shows the
master level in large type, six output meters (front, centre/LFE and surround
pairs) and a stereo meter pair for each input, labelled TV, 1–3, USB, spread
evenly across the width. With
meters off (`display meters off`) it shows what the TV input receives and the
labels only, and the other screens drop their meters. Turning the knob there
sets the master level and BACK mutes it. A press opens the menu, which lists
the screens only (their values are inside):

| Screen | Contents |
|---|---|
| Inputs | TV first (always listed, dim with nothing playing), the line inputs, then USB while playback is on, with name, L/R meters, gain and mute. Press opens the input strip: Name, Gain, Mute, and for TV the Source (Auto, S/PDIF, HDMI, Analogue: turn to change) and what is Playing (S/PDIF or HDMI and its rate, analogue, or no signal). Name opens a list: the factory name, Custom..., and common sources (TV, Blu-ray, DVD, CD, Streamer, Turntable, Tuner, Radio, Tape, Games console, PC, Laptop, Phone, Tablet, Satellite, Cable box, Media player, Projector, DAC, Microphone, Aux). Custom dials a name in (up to 15 characters): turn through OK, DEL, space, letters, digits and punctuation; press adds, OK saves, BACK cancels. |
| Output (5.1) | Level, Mute, Limit (off, −1…−40 dBFS), a trim per output (−20…+10 dB), Dolby compression on/off, Pro Logic off/auto/on (", decoding" while it is), with six meters. |
| Delay | Lip-sync for Dolby Digital (0–250 ms, 10 ms steps) and one delay per output (0–20 ms, 0.1 ms steps). |
| TV | What the TV input plays and its source setting ("HDMI (Auto)"); which digital input has a signal (ARC or optical) and its rate, or "no signal"; format (PCM, "Dolby 3/2.1", unsupported); whether USB audio is resampled; TV connection and address, ARC, TV speakers; CEC on/off. |
| USB audio | Playback on/off, record on/off, 16/24-bit, Apply (re-enumerates). |
| Network | WiFi state, network, address, Bluetooth, WiFi on/off. |
| Display | Brightness; dim when idle, blank when idle, blank when silent (OFF, 1 min … 4 h); level meters on/off. |
| Info | Name and firmware version, audio clock, health (peak audio load, Dolby decoder load and errors, dropouts, clipped samples), time running, copyright. |

**Status bar** (right to left, each in a fixed place): WiFi (green when
connected) and Bluetooth (blue with a client connected) on the Pico 2 W; the
Dolby symbol, amber while Pro Logic decodes (Dolby Digital 2.0 included),
cyan while Dolby Digital decodes, white while it starts; ARC or S/PDIF when
that digital input has a signal (green while it plays); TV (HDMI); USB.

Turning faster takes bigger steps (×2, ×4). Press starts and ends editing a
value. BACK, or holding the knob for 0.6 s, goes back. After 30 s untouched the
panel returns home. The menu changes nothing directly: it issues the same text
commands as the web UI, BLE and the console. Settings save themselves 3 s after
the last change (`save` on the console forces it), so the menu has no Save entry.

**Emulator.** `tools/make_emulator.py` compiles `ui.c`, `gfx.c`, the fonts,
`mixer.c` and `control.c` unchanged to WebAssembly with plain clang (a small
libc and stand-ins for flash, USB, WiFi and I²S are in `emu/`). The output is
one page, `docs/emulator/index.html`, with simulated test signals and the
backlight level shown as screen brightness. Its simulated hardware includes a
Dolby Surround encoded programme on the TV's analogue input: with Pro Logic
on, the meters show it steered to the centre and surrounds while the line
inputs stay in the front pair.

### 2.7 Power and speaker outputs

One 24 V supply (9.2 A, 220 W, 4-pin KPPX plug) feeds everything through a
10 A fuse. Three TPA3116D2 stereo amplifier modules (2 × 50 W rated; about
2 × 30 W into 8 Ω on 24 V before clipping) take it directly, each through its
own terminal; an LM2596 buck module makes 5.15 V for the amplifier, filtered by an
LC stage (22 µH, 470 µF) and fused by a 1 A PPTC. The amplifier draws about 0.1 A
from 24 V; each amplifier up to about 2.9 A at full continuous power.

Each DAC feeds its RCA line outputs and, wired in parallel from the back of
those sockets, its amplifier: A2 front, A3 centre (left) and LFE (right, for a
passive subwoofer), A4 surround. Line outputs and amplifiers share the master
level, trims, delays and limit.

**Amplifier mute, no relay.** Each module brings out CS, the TPA3116D2's
MUTE input (high = outputs Hi-Z, low = play; TTL levels, tolerant up to AVCC).
All three share AMP_MUTE, driven without a GPIO: an LM393 (U4) compares the
24 V rail (through a 100k/36k divider, with 240k hysteresis) and a delayed copy
of it (1M/330k with 2.2 µF, about 1 s) against a 5.1 V zener. Its
open-collector outputs, wired together and pulled up to +5V by 10k, make READY,
high about 1 s after power-up and low as soon as the rail falls below about
19.3 V (high again above about 21.4 V), while the modules still have power. Q2
(BC547, 22k base resistor) inverts READY into AMP_MUTE, pulled up to +5V by
2.2k: the modules play only while READY is high, and stay muted whenever U4
isn't running (fail-safe). 2.2k is strong enough to override a pull-down that
a module may fit to MUTE. The TPA3116D2 mutes and un-mutes without a thump,
so the earlier speaker relay (K1 and the speaker terminal pair) is gone; the
speakers connect straight to the modules.

**DAC soft mute stays.** XSMT (RC delay, about 120 ms) still mutes the DACs at
power-up and as the supply falls: it covers the RCA line outputs, which the
amplifier enable does not, and it is three parts.

**Output limit.** The output has a hard ceiling (`out limit <-40..0>`, in dBFS;
`off` = full scale), applied in the engine after the master gain. It defaults
to −3 dBFS: with the amplifier at 20 dB gain, the PCM5102A's 2.1 V rms full
scale would otherwise drive it about 2 dB into clipping on a 24 V supply. It is
a safety ceiling, not a compressor; set levels so it rarely acts. USB record
gets the mix before the limit.

### 2.8 Digital inputs and HDMI

**Why decode in the Pico.** S/PDIF and ARC carry their own clock. Mixing them
with the ADCs needs either one shared clock or sample-rate conversion. An
earlier design shared the clock (a DIR9001 receiver clocked every converter
while it was locked); this one converts: the Pico recovers the bits itself
and an adaptive resampler (§3.8) brings the audio to its 48 kHz. That frees
six GPIOs, removes the receiver module, the clock multiplexer and every clock
switch (with its fade and its 300 ms of silence), keeps USB running at any
source rate, and lets ARC come in on its own pin instead of a patch lead.
The cost: the resampler's own error (about −75 dB at 10 kHz, better at lower
frequencies, §3.8), core-1 time, and the Pico can't make clocks locked to the
source, so there is no bit-perfect path.

**Optical.** A TOSLINK receiver (M7) on a 3-way lead (J18, W14), 3.3 V
supply through L2 47 µH and C24 100 nF, output to GP10 through R38 33 Ω. It
must be a 3.3 V part. Pulse-width distortion matters at 88.2/96 kHz, where the
PIO receiver tolerates only about ±8 ns (±0.1 of a half bit cell); ±25 ns
parts are fine up to 48 kHz.

**ARC receiver.** Single-mode ARC is coax S/PDIF on HDMI pin 14, about 0.5 V
peak to peak. R35 75 Ω terminates it at J19, C23 100 nF couples it into the
first gate of U5 (74HCU04, unbuffered), which R36 100 kΩ from output to input
biases at its own switching threshold, so it works as a linear amplifier with
a gain of several tens; the second gate squares the result, and R37 33 Ω takes
it to GP13. Its unused inputs are grounded. With no ARC signal the first gate
may oscillate or sit at mid-rail: the decoder finds no valid frames either way.

**The PIO receiver** (`i2s_programs.c`, one machine per input on PIO0, 14
instructions shared). Biphase-mark code has a transition at every bit cell
boundary and another in the middle for a 1, so a level change can fall only
on a half-cell (unit interval, UI) boundary. The program samples the line
every few cycles and pushes one bit per UI: after each edge it waits about
1.5 UI for the next one; an edge within that time ends the UI, none means the
level held for a UI. Its polling loop length (P, from the OSR) and clock
divider are set per rate (32 / 44.1 / 48 / 88.2 / 96 kHz). The 44.1 setting
also decodes 48 kHz and the 88.2 setting 96 kHz, which makes the hunt short.
`test/pio_sim.py` runs the real program words at ±1000 ppm with random edge
jitter (±0.15 UI up to 48 kHz, ±0.06 UI at 88.2/96) and pulse-width distortion
(±0.3 UI, ±0.1 UI) and checks every bit. The machines' DMA rings hold 512
words (128 frames) each.

**HDMI electrical.** The port carries no video; only these pins are used:

| HDMI pin | Use |
|---|---|
| 13 CEC | GP11, open drain (output 0, direction toggled), 100 Ω series. 27 kΩ pull-up to 3V3 through a BAT85, so the amplifier doesn't load the bus when it's off; the RP2350's pads are 3.3 V fail-safe unpowered. |
| 14 Utility / HEAC+ | ARC, single-mode: R35 75 Ω to ground, C23 100 nF into the ARC receiver U5, then GP13. |
| 15 / 16 DDC | BSS138 level shifter to I2C1 (GP19/GP18), 2.2 kΩ pull-ups to the HDMI 5 V. 100 kHz. |
| 17 | DDC/CEC ground. |
| 18 +5V | From +5V through a BAT85 and a 0.1 A PPTC. A TV only enables ARC, EDID and hot plug for a device that powers this pin. |
| 19 Hot plug | R31 15 kΩ / R32 22 kΩ divider to GP16 (5 V → 3.0 V); R32 holds it low with no TV. |

**TV detection.** Hot plug is sampled every 20 ms and counts after 5 equal
samples (100 ms). High means the TV is connected, and every rising edge restarts
the EDID read, since the TV may have changed it. Some TVs hold hot plug low in
standby, so while it is low the firmware also probes the EDID EEPROM's address
(0x50) on DDC every 2 s with a one-byte write (about 0.2 ms): the TV counts as
connected while either says so, and gone after hot plug is low and two probes
go unanswered. The EEPROM is powered from pin 18, which the amplifier supplies,
so the probe works with the TV in standby. If the cable doesn't pass DDC, a TV heard on CEC still gets the amplifier
joined at the set address (or 1.0.0.0).

**EDID.** When the TV first answers the firmware waits 300 ms, then reads its EDID
(base block and first extension) 8 bytes per main-loop pass, so USB audio is
never starved, checks both checksums and finds the HDMI vendor block, whose
bytes 4–5 are this port's physical address. If DDC fails it retries 5 times,
then assumes 1.0.0.0. `hdmi pa 2.0.0.0` overrides it.

### 2.9 Board option: Pico 2 without wireless

| | Pico 2 W (default) | Pico 2 (`-DPICO_BOARD=pico2`) |
|---|---|---|
| Control | Front panel, IR, USB console, web page + HTTP API, BLE | Front panel, IR, USB console |
| Status LED | On the CYW43 (solid = WiFi connected) | GP25 (solid = audio clock running, fast blink = missing) |
| Flash / RAM | ≈ 599 KB / 307 KB | ≈ 166 KB / 208 KB |

Both have the same pinout and footprint, so the main board does not change.
`src/no_wireless.c` replaces `net.c` and `ble.c`: `net_present()` is false,
the front panel hides the WiFi indicator and the Network screen, and the state
JSON carries `"wireless": false`. The settings layout is the same on both boards.

---

## 3. Firmware architecture

```
                ┌───────────────────────────── core 1 (RAM only) ─────────────────────────────┐
 SysTick interrupt (mix, 4 per block)  :                                                     │
 PIO0 SM0 ─DMA─► RX raw ring ─► unpack 4 lines ─► Lines, TV L/R┐                                 │
 PIO0 SM1/2 ─DMA─► bit rings ─► decode ─► resample ┬► TV L/R ┼─► × gain ─► Σ FL, Σ FR           │
 USB play ring (SPSC) ─────────────────────────┼► USB L/R ───┘        │ + decoded 5.1 × TV gain
                                   IEC 61937 parser ─► AC-3 frame ─┐  │                         │
                                                │  decoded 5.1 ring ◄┼─────┐ × master × fade     │
                                                ▼                   │  ┌──┴──────────────┐      │
                                 thread mode: A/52 decoder ─────────┘  USB rec  × trim, limit, delay ─► 3 TX rings ─DMA─► PIO1 SM0–2
                                                                       (downmix)                 │
                └─────────────────────────────────────────────────────────────────────────────┘
                ┌──────────────────────────────── core 0 ─────────────────────────────────────┐
                │ super-loop: tud_task (USB audio + CDC) · cyw43/lwIP/BTstack poll ·           │
                │ IR · HDMI/CEC · digital input selection · console · settings save · panel   │
                │          all control paths ─► control.c (one command language)              │
                │                                   └─► mix model  → target gains ──────────►│ core 1
                └─────────────────────────────────────────────────────────────────────────────┘
```

### 3.1 Core 1: audio engine (`audio_engine.c`)

* Runs **only from RAM** (`__not_in_flash_func`, no library calls, no const
  data in flash). Core 0 can therefore write flash at any time without stopping
  audio. `tools/check_core1_ram.py` checks this after every build.
* **Capture**: one PIO state machine takes all four ADC lines with `in pins, 4`
  on each BCK rising edge. A 32-bit word holds 8 bit-times × 4 lines (one
  nibble per bit-time, first in the top nibble), so a frame is 8 words.
  `i2s_pack.h` gathers each line's bits back into samples with a few
  mask-and-shift steps per byte.
* **Digital input**: PIO0 SM1 (optical, GP10) and SM2 (ARC, GP13) push one
  bit per half bit cell into their own rings, at the source's rate. Every
  block the engine decodes the selected input's new words and resamples them
  (§3.8).
* **Playback**: three state machines (PIO1 SM0–2, one program) drive the DAC
  lines with `out pins, 1` on each BCK falling edge, started in the same cycle
  as the receivers. A frame is just two words, left then right: no transposition.
* Each machine uses one *endless* RP2350 DMA channel into a ring of 64 frames
  (2 KiB receive, 512 B transmit) with address wrapping; the digital input
  receivers' rings are 2 KiB each. Nothing ever stops them.
* **Scheduling**: the mix runs in core 1's **SysTick interrupt**, four ticks
  per 48 kHz block, so it pre-empts the Dolby Digital decoder, which runs in
  thread mode (§3.5). Each tick processes every block the RX DMA has completed.
* **Block processing**: 16 frames (333 µs). A block is written two blocks ahead
  of the TX DMA read pointer. Latency from analogue in to analogue out is about
  1 ms plus converter delay.
* **Signal flow per frame** (float, ±1.0 full scale), for each stereo input
  (TV, Line 1–n, USB):
  1. `L, R = in × gain` (gain includes mute); the TV's `in` is the digital
     input and ADC 1 cross-faded by `tv_analog` (20 ms: whichever spdif.c chose);
  2. `FL += L`, `FR += R`.

  While the digital input carries Dolby Digital, its PCM path is muted and
  the decoded channels, × its gain, are added: FL/FR to the front sums, C, LFE, SL,
  SR on their own. Then the record downmix (`L = FL + 0.707 (C + SL)`,
  `R = FR + 0.707 (C + SR)`, × master × fade, LFE dropped) goes to USB record,
  then Pro Logic (§3.9), if it is running, decodes the TV input's share of the
  front pair to FL, FR, C, SL and SR and adds it back to the other inputs' (so
  the lines and USB stay stereo, and the computer records the undecoded
  stereo), and each output ×
  master × its trim × fade goes through the output limit and its delay line to
  its DAC.
* **USB mute** (`usb_mute`, set by core 0 if the clocks were ever at neither 44.1 nor 48 kHz; they no longer are):
  the playback ring is flushed every block and record gets zeros.
* **USB channel counts** (0 or 2 each way) are read once per block. Both are 0
  while USB is being reconfigured; the engine then flushes the playback ring
  and stops writing record data.
* **Smoothing**: every gain has a target written by core 0 and a current value on
  core 1. Once per block, `current += (target − current) × 0.065` (time constant
  about 5 ms), linearly interpolated within the block. Gains snap exactly onto
  their target, so unity gain is bit-exact.
* **Meters**: L/R peak per input (after gain; for Dolby Digital the peak of
  the left-side and right-side channels) and per output (after the limit),
  held until core 0 reads them.
* **Start-up**: fade-in from silence over about 200 ms.
* **CPU budget**: 3200 cycles per frame at 48 kHz (1600 at 96 kHz). The
  unpacking and the six-input mix use a small part of it; Pro Logic adds about
  100 cycles per frame while it runs (an estimate, not yet measured on the board). `status` reports the
  worst block (`cpu=`) relative to the running rate, and the worst AC-3 frame
  (`ac3cpu=`, decode time including mix interrupts, against its 32 ms period).

### 3.2 Inter-core data

* **Parameters**: a struct of float targets. Aligned 32-bit writes are atomic,
  so no locking is needed.
* **USB audio**: two single-producer/single-consumer rings of 32-bit samples
  (1024 samples each), interleaved stereo.
* **Meters and statistics**: written by core 1, read and cleared by core 0.

### 3.3 Core 0: control super-loop (`main.c`)

Boot order (instant-on first):

1. clk_sys 153.6 MHz; clock pins held low, backlight held off.
2. Load settings from flash, or use defaults.
3. Start the PIO2 clocks, then PIO/DMA, and launch core 1 → **audio is running**.
4. CYW43 (WiFi + BLE), about 1 s; audio is already playing.
5. USB stack, with descriptors built from the saved USB configuration.
6. IR decoder, HDMI (CEC, TV detection, EDID), the digital input manager and consoles.
7. Front panel: display reset, first frame, DISPON, then the backlight fades up.

The network stack runs in **poll mode**, so all control code runs in one thread
on core 0 and needs no locks.

### 3.4 HDMI CEC (`cec_bus.c`, `cec.c`, `hdmi.c`)

Three layers, the first two portable C and host-tested:

* **Bit layer** (`cec_bus.c`). Event-driven: the GPIO interrupt passes every
  edge with its time, and one hardware alarm runs the transmitter and releases
  ACKs. It receives frames (start bit 3.7/4.5 ms, bits 2.4 ms, 0 = 1.5 ms low,
  1 = 0.6 ms low, with tolerance for interrupt latency), acknowledges each block
  of a frame addressed to it by holding the ACK bit low to 1.5 ms, and
  transmits with the CEC signal-free times (3/5/7 bit periods), arbitration on
  the initiator bits, ACK checking and up to 5 attempts. It never ACKs its own
  frames, so polling its own address works.
* **Protocol** (`cec.c`): the Audio System role.
  * Claims logical address 5 by polling it once the physical address is known,
    then broadcasts `<Report Physical Address>`. If another audio system has 5,
    it stays silent.
  * **System Audio Mode**: on `<System Audio Mode Request>` it broadcasts
    `<Set System Audio Mode>` on; the TV mutes its speakers and forwards its
    remote's volume and mute keys (`<User Control Pressed>`). Each key steps
    the master level 1 dB or toggles mute, and is answered with
    `<Report Audio Status>` so the TV shows the level. Local changes (knob, web,
    IR) are reported too, at most every 150 ms. CEC volume 0–100 maps linearly
    from −60 dB to 0 dB.
  * **Always on**: `<Standby>` from the TV ends system audio and ARC on the
    amplifier's side, nothing more. The TV remote's power keys are ignored, and
    `<Give Device Power Status>` always answers "on".
  * **ARC**: sends `<Initiate ARC>` after claiming (3 tries, 3 s apart), answers the TV's `<Request ARC Initiation/Termination>`, and stops
    asking if the TV refuses.
  * `<Request Short Audio Descriptor>` gets a descriptor for each supported
    format asked for, in order: 2-channel LPCM (32/44.1/48 kHz, 16/20/24-bit)
    and AC-3 (up to 6 channels, 32/44.1/48 kHz, up to 640 kbit/s). DTS and the
    rest are refused, so the TV converts them to one of those.
  * Mandatory answers: physical address, CEC version (1.4), OSD name
    ("riban AV Amp"), power status, audio status; `<Feature Abort>` for anything
    else addressed to it (never for broadcasts).
* **Glue** (`hdmi.c`): GPIO and alarm interrupts, the transmit queue between
  the protocol and the bus, TV detection over DDC and EDID reading. The CEC callbacks act through the command language
  (`master up`, `master mute`, ...), like every other interface.

### 3.5 Dolby Digital (`iec61937.h`, `ac3.c`)

* **Finding it.** A Dolby Digital stream on S/PDIF or ARC is IEC 61937: 16-bit words in
  the top of each subframe, bursts starting Pa = 0xF872, Pb = 0x4E1F, then Pc
  (data type; AC-3 = 1) and Pd (payload length in bits), one burst every 1536
  frames. The mix interrupt runs a small state machine on every decoded frame.
  From the first Pa/Pb (which share a frame) until 4096 frames after the last
  one, the digital input's PCM path is muted, so the bitstream is never heard,
  even for a frame.
* **Hand-over.** A 27 KB queue of whole syncframes (up to 16, each stored
  contiguously, wrapping to the start when one wouldn't fit at the end). The
  parser publishes a frame by filling in its slot and advancing the write
  count; the decoder releases it when done. If there is no room the frame is
  dropped (counted). When a stream starts (or restarts after an underrun),
  only the newest queued frame is kept, so old frames never add to the delay.
* **Decoder.** A full A/52 (ETSI TS 102 366, bsid ≤ 8) decoder in portable C:
  CRC1/CRC2, all channel modes (1+1, 1/0 … 3/2) with or without LFE, coupling
  and phase flags, rematrixing, exponent strategies, the parametric bit
  allocation with delta bit allocation, grouped and asymmetric mantissas,
  dither, dynamic range control (`ac3 drc on|off`, on by default as A/52
  decoders do; dialogue normalisation is left to the level controls), and the
  512/256-point IMDCT (block switching) with the KBD window, via 128/64-point
  complex FFTs. Mono goes to the centre, a single surround (2/1, 3/1) to both
  surrounds at −3 dB. 1+1 (dual mono) plays channel 1 left and channel 2
  right.
* **Running it.** Core 1 thread mode decodes a whole syncframe (6 blocks of
  256 samples) into a 2048-frame ring of 6 floats whenever one is waiting and
  there is room for 1536 frames; otherwise it sleeps (`wfi`). The mix
  interrupt plays from the ring: it waits until one decoded frame is there,
  plays 256 frames of silence as a cushion for decode-time jitter, then plays
  continuously, through a copy of the PCM path's resampler (same ratio,
  following the source's clock), so 44.1 and 32 kHz streams come out at 48 kHz
  too. If the ring runs dry while bursts still arrive, that counts as
  an underrun and it starts over; when the bursts stop, it simply ends. A
  frame with a CRC or syntax error plays as silence and resets the IMDCT
  overlap (counted in `ac3`). Latency: about 15 ms from the start of a burst
  at 448 kbit/s.
* **Lip-sync.** See §3.7: the decoded output starts later by the delay, and
  the compressed frames wait in the queue meanwhile.
* **RAM only.** Like the mix engine, the decoder and all its tables are in RAM
  (`AC3_RAM`, `AC3_RAM_DATA`); `ac3_tables_init()` builds the rest on core 0
  before core 1 starts.

### 3.6 USB at 44.1 kHz (`usb_audio.c`, `resample.c`)

The UAC2 clock source offers 44.1 and 48 kHz and accepts either. The engine
always runs at 48 kHz. At 44.1 kHz a fixed-ratio polyphase
resampler (147:160, from one Kaiser-windowed prototype at 7.056 MHz: passband
19 kHz, stopband from 24.1 kHz, about 74 dB) runs on core 0 in both directions:
playback packets are resampled before the playback ring, record frames before
packing. The feedback endpoint reports the computer's rate (44.1 or 48
samples/ms nominal), regulated from the playback ring's fill, so the computer
stays locked to the amplifier's clock and the ratio is exact. Measured on the host:
78–93 dB from 100 Hz to 18.5 kHz, gain flat within 0.001 dB. The prototype
filter is a generated constant table in flash (`tools/make_resample_table.py`
→ `src/resample_table.inc`; core 0 only), which freed 25 KB of RAM for the
delays.

### 3.7 Delays (`audio_engine.c`)

* **Per-output delay** (speaker distance): a 1024-frame float delay line per
  output after the limit (21 ms at 48 kHz). Core 0 converts milliseconds to
  frames. About 1 ms per 34 cm: delay the nearer speakers.
* **Lip-sync** (Dolby Digital from the digital input only, 0–250 ms): the
  picture from a TV or player is usually later than its sound. PCM from the
  digital input (beyond the resampler's fixed 0.5 ms), the line inputs and USB
  are never delayed.
  * The stream is delayed while still compressed: the decoded output starts
    (after the first frame) with `256 + delay` frames of silence instead of
    256, and the arriving syncframes wait in the compressed queue (36 KB). The
    worst case, 640 kbit/s at 32 kHz (3840-byte frames) at 250 ms, peaks at
    25 KB in the test, with no drops. The delay is exact (within a 16-frame
    block): tested at 250 ms.
  * PCM plays only once every Dolby Digital buffer has emptied, so the
    delayed end of a stream is never cut off or mixed with PCM.
  * **Changing it** while Dolby Digital plays drops the queued and decoded
    audio and starts again at the new delay: a gap of about the delay plus
    50 ms.

### 3.8 Digital input: decoding and resampling (`spdif_rx.h`, `asrc.h`, `spdif.c`)

* **Decoding** (`spdif_rx.h`, core 1, every block). The receiver's words are
  a stream of half-cells. While searching, the parser looks for a preamble
  (B, M or W: the only patterns that break the biphase rule) at every bit
  position; once aligned it takes 64 half-cells per subframe, turns pairs into
  bits (a transition in mid-cell is a 1), and checks parity. Frames are
  delivered only after 8 good subframes in a row, so noise never plays; after
  that a parity error holds the previous sample (counted) and a missing
  preamble searches again (counted). Validity, user and channel-status bits
  are ignored.
* **Rate.** For 50 ms after it starts decoding, the engine counts frames
  against its own blocks, snaps the result to the nearest standard rate
  (within 0.5 %) and starts the resampler with that ratio. 88.2 and 96 kHz
  first go through a 63-tap halfband decimator (to 44.1 / 48 kHz).
* **Resampler** (`asrc.h`). A 32-tap polyphase filter (Kaiser windowed sinc,
  64 phases with linear interpolation between them; half the table is
  stored, since it is symmetric), stepping through the source frames at a
  32.32 fixed-point position. The step comes from a PI loop that holds the
  buffer 40 frames deep: fast for the first 1.5 s (about 1 Hz) to absorb the
  source's crystal error, then slow (about 0.1 Hz) so the ratio barely moves.
  Measured on the host (`test/test_asrc.c`), sources ±50–400 ppm off at every
  rate: the ratio settles within 0.2 ppm, the buffer within ±1.6 frames,
  and a tone's residual is −89…−100 dB at 1 kHz and −71…−80 dB at 10–15 kHz,
  gain flat within 0.002 dB. At 48 kHz with a perfect source it is
  bit-exact. Latency about 0.5 ms.
* **If it breaks** (the buffer runs dry or over, or the correction passes
  0.5 %), the engine measures the rate again; that takes 50 ms and is
  counted (`restarts` in `spdif`).
* **Choosing the input** (`spdif.c`, core 0, every 20 ms). For each input it
  decodes a snapshot of the newest 40 frames with its own parser. An input
  with no signal for 40 ms tries the next receiver setting (44.1, 88.2,
  32 kHz in turn; between them they decode every rate); one with a signal is
  tuned to the setting for its measured rate. Three good checks make it
  present, five bad ones absent. ARC plays if present, else optical; core 1
  starts over whenever the choice or the playing receiver's setting changes.

### 3.9 Pro Logic (`prologic.h`, `prologic.c`)

* **The matrix.** A Dolby Surround (Lt/Rt) encoder adds the centre to both
  channels at −3 dB and the band-limited surround to both at −3 dB in opposite
  phase. The passive decode, `C = (Lt + Rt)/√2`, `S = (Lt − Rt)/√2`, leaves only
  3 dB between neighbouring channels.
* **Steering.** The decoder follows the rectified envelopes of Lt, Rt, Lt + Rt
  and Lt − Rt and forms two dominance values, `lr` (left +1 … right −1) and `cs`
  (centre +1 … surround −1), each a normalised difference of a pair of
  envelopes. Their positive and negative parts set four cancellation gains:
  `L' = Lt − (gc (Lt+Rt) + gs (Lt−Rt))/2`, `R' = Rt − (gc (Lt+Rt) − gs (Lt−Rt))/2`,
  `C' = (Lt + Rt − gl Lt − gr Rt)/√2`, `S' = (Lt − Rt − gl Lt + gr Rt)/√2`.
  A source from one direction then plays from its own speaker alone (the
  others cancel exactly); uncorrelated stereo gets the passive matrix.
* **Time constants.** Envelopes run at 10 ms and 200 ms. The steering uses the
  fast one in proportion to how strongly it shows a direction, so dialogue and
  effects steer quickly while music and ambience stay steady. Gains are
  computed once per block and interpolated across it.
* **Surround.** 100 Hz first-order high-pass, 7 kHz second-order Butterworth
  low-pass, 20 ms delay (front leakage then arrives after the front sound),
  −3 dB to each surround speaker. The surround's Dolby B-type noise reduction
  is not decoded. The per-output delays add to the 20 ms.
* **What it decodes.** The TV input alone (digital PCM, Dolby Digital 2/0 or
  the analogue input, as the TV source plays them); the line inputs and USB
  are added to the front pair after it, undecoded.
* **When it runs.** Off: never. Auto: Dolby Digital 2/0 whose `dsurmod` is 2
  (Dolby Surround encoded); PCM and analogue carry no such mark. On: whatever
  the TV input plays, PCM, analogue or Dolby Digital 2/0; not while it plays
  nothing. Never when Dolby Digital carries discrete channels (the
  decoder fades out when the mode changes). It fades in and out over 50 ms;
  when out it is skipped and its state cleared, so stereo is bit-exact.
* **LFE** is not fed (Pro Logic has no LFE, and there is no bass management).
* **RAM.** State and coefficients (4.2 KiB, mostly the 1024-frame surround
  delay line) and `pl_frame` live in RAM, checked by `check_core1_ram.py`.
  On the Pico 2 W this needed room: the USB console's reply buffer went from
  12 KiB to 4 KiB (twice the largest reply).

## 4. Mix model

| Object | Count | Parameters |
|---|---|---|
| Input | TV (input 1: S/PDIF, HDMI or analogue) + `AMP_ADCS` − 1 line inputs + USB (last) | name, gain (−80…+24 dB), mute, present; TV: source (auto, S/PDIF, HDMI, analogue) |
| Output | 1 (5.1) | master level (−80…+12 dB), mute, limit (−40…0 dBFS or off), all six channels |
| Output trim | 6: FL, FR, C, LFE, SL, SR | −20…+10 dB each (speaker levels) |
| Output delay | 6 | 0…20 ms each, 0.1 ms steps (speaker distance) |
| Lip-sync | 1 (Dolby Digital from the digital input) | 0…250 ms, 10 ms steps |
| Dolby Digital | — | dynamic range control on/off |
| Pro Logic | 1 (the TV input) | off, auto, on |

* **Defaults**: inputs "TV" (source auto), "Line 1"–"Line n" and "USB" at 0 dB; master
  −10 dB; limit −3 dBFS; trims 0 dB; delays 0; Dolby DRC on; Pro Logic auto; CEC and ARC on.
* The IR volume keys, the TV remote's volume keys and the home screen's knob
  control the master level.

---

## 5. Control interfaces

All interfaces use **one text command language** (`control.c`), so every feature
can be reached from every interface.

```
help | status | state | meters
in <n|tv|usb> gain <dB>|up|down|off   1 = TV (ARC/optical; also "spdif"), 2.. the lines, USB last
in <n|tv|usb> mute on|off|toggle
in <n|tv|usb> name [<text>]           up to 15 characters; no text = the factory name
master <dB>|up|down|mute|unmute|toggle
out gain <dB>|up|down|off             same as master
out mute on|off|toggle
out limit <-40..0>|off                output ceiling in dBFS (speaker protection), all outputs
out trim <fl|fr|c|lfe|sl|sr|all> <-20..10>|up|down   per-output speaker trim
delay                                 show the delays
delay lipsync <0..250>|up|down        Dolby Digital lip-sync delay, ms (10 ms steps)
delay <fl|fr|c|lfe|sl|sr|all> <0..20>|up|down   per-output delay, ms (0.1 ms steps)
ac3 [drc on|off]                      Dolby Digital status (format, mode, errors, CPU), DRC
prologic [off|auto|on]                Pro Logic mode, and whether it is decoding (also "pl")
select <n|spdif|usb>|next|prev|master   what the IR CH+/CH− keys adjust
usbcfg [<rec 0|2> <play 0|2> [16|24]] USB audio (re-enumerates)
hw                                    clock status, number of ADC boards
display [brightness <5-100>] [dim <min>|off] [blank <min>|off] [silent <min>|off] [meters on|off]
                                      dim/blank after no touch; silent: no touch and no audio
wifi <ssid> [password] | wifi on|off|status
ir list | ir learn <action> | ir clear | ir defaults
in tv source auto|spdif|hdmi|analogue   TV input source (also optical, arc, analog); auto: S/PDIF, HDMI, analogue
spdif                                 TV input: source setting, what plays, digital state, input (ARC/optical/none), signal on each, rate, ppm, format (pcm/ac3/other), errors, restarts
hdmi [cec on|off] [arc on|off] [pa auto|a.b.c.d]   CEC, ARC, physical address
save | defaults | reboot
```

Every command returns `ok`, `err <reason>` or a value/JSON line. Input 1 can be
written `1` or `tv` (or `spdif`), the last input its number or `usb`.

### 5.1 USB

* **UAC2 Full Speed, asynchronous.** The device's audio clock is the master and
  the computer follows. The playback endpoint has an explicit feedback endpoint;
  its value comes from the fill level of the computer → amplifier ring (target 2 ms).
  The computer chooses 44.1 or 48 kHz; when that differs from the clocks the
  147:160 resampler bridges them (§3.6). The clocks are always at 48 kHz, so USB
  never pauses. `status` shows the USB rate and whether it is resampled.
* **Format**: stereo playback (the "USB" input) and stereo record (the mix
  folded to stereo, post-master and pre-trim and limit), each switchable off but not both, at 24 or 16-bit.
  That is 6 layouts, all checked by `test/test_usb_desc.c`; even 24-bit both ways
  (2 × 294 bytes/ms) is well inside Full Speed. `usbcfg 2 2 24` is the default;
  `usbcfg 0 2 24` is playback only. The device drops off the bus for 0.5 s,
  rebuilds its descriptors and reconnects. The layout is encoded in `bcdDevice`
  (and 16-bit uses PID + 0x100), so a computer never applies a stale cached
  layout.
* **Feedback format**: macOS at Full Speed needs 10.14, while Windows and Linux
  accept 16.16; the host OS is guessed from its descriptor requests.
* **CDC serial console**: same command language, line based.

### 5.2 WiFi

* Station mode. Credentials come from settings, or from CMake (`-DWIFI_SSID=… -DWIFI_PASSWORD=…`) on first boot, or `wifi <ssid> <password>` over USB or BLE.
* **HTTP server on port 80** (lwIP raw API):
  * `GET /` → embedded web UI: master fader, limit and front meters, a trim
    fader and meter per output (and the Dolby DRC switch), then a row per input with fader, stereo meters and mute (TV shows which digital input plays, its rate and Dolby Digital mode; USB
    shows when it is resampled); a Settings tab for WiFi, the digital inputs
    and TV, IR learning, ADC rescan, USB format, backlight brightness and
    dimming.
  * `GET /api/state`, `GET /api/meters` → JSON (input meters as `[L, R]` dBFS
    pairs, `out` as six values FL, FR, C, LFE, SL, SR; state has `ac3`).
  * `GET /api/cmd?c=<url-encoded command>` → `{"ok":true,"reply":"..."}`.
* **mDNS**: `http://riban-av-amp.local/`.

### 5.3 Bluetooth LE

* Advertises as **"riban AV Amp"**. Custom GATT service
  `9f3c0001-5e4b-4b8a-9d6e-6c3a2f1b0a01`: `…0002` command (write), `…0003`
  reply (notify + read).

### 5.4 Infrared

* NEC protocol (including repeat frames) on GP20, from a TSOP38238.
* The default key map suits the common 21-key "Car MP3" NEC remote:

| Key | Action |
|---|---|
| VOL+ / VOL− | Master up/down 1 dB (repeats while held) |
| ▶❚❚ | Master mute toggle |
| ⏮ / ⏭ | Select previous/next input (fitted ones only, and master) |
| CH+ / CH− | Selected input (or master) up/down 1 dB |
| CH | Selected input (or master) mute toggle |
| 1, 2–4, 5 | Select input 1 (TV), the lines, USB (in input order) |
| EQ | Select master |

* Keys can be learned from any NEC remote: `ir learn <action>`, then press the key.

---

## 6. Persistence

* The settings blob (mix state, names, WiFi credentials, IR map, USB format,
  backlight brightness, dim and blanking times, meters on/off, CEC options and physical address
  override, output trims and delays, lip-sync, Dolby DRC, Pro Logic mode) has a magic number, a
  version (now 14: TV input sources, ADC 1 the TV's analogue input; 13: Pro Logic; 12: blanking, meters, 15-character names) and
  a CRC32, in one 4 KiB flash sector below BTstack's bond store.
* Saving happens **3 s after the last change**, or immediately with `save`.
  While USB audio streams, saving waits (up to 5 minutes) because the flash
  erase stalls core 0 for about 50 ms. Core 1 audio is never affected.
* The blob's length depends on `AMP_ADCS`, so a build with a different ADC
  count also starts from defaults.
* A bad CRC or a different version loads factory defaults: settings from the
  earlier 16-channel firmware are not carried over.

---

## 7. Source layout

```
CMakeLists.txt            build (Pico 2 W or Pico 2, SDK 2.2)
docs/DESIGN.md            this document
src/board_config.h        pins, line counts, USB limits, constants
src/main.c                boot sequence, core-0 super-loop
src/i2s.c/.h              PIO clock generator, PIO state machines and DMA rings, receiver rate settings
src/i2s_programs.c/.h     PIO programs (assembled at run time)
src/i2s_pack.h            4-line receive unpacking (raw words <-> samples)
src/hw.c/.h               input presence (ADC count is a build setting)
src/audio_engine.c/.h     core-1 mix (SysTick interrupt) and AC-3 thread (RAM-resident)
src/iec61937.h            IEC 61937 burst parser (Dolby Digital on the digital input)
src/ac3.c/.h, ac3_tables.inc  A/52 (Dolby Digital) decoder (portable, host-tested)
src/prologic.c/.h         Pro Logic matrix decoder (core 1; portable, host-tested)
src/resample.c/.h, resample_table.inc  44.1 <-> 48 kHz resampler for USB (portable, host-tested)
src/mixer.c/.h            mix model (levels, trims, delays), dB maths, defaults
src/spsc.h                inter-core ring buffers
src/usb_audio.c/.h        UAC2 callbacks, feedback, USB <-> engine bridging, usbcfg
src/usb_descriptors.c/.h  run-time built device/config/BOS/string descriptors
src/control.c/.h          command language + JSON
src/console.c/.h          USB CDC line console
src/panel.c/.h            ST7789 driver (SPI + DMA), backlight PWM, encoder IRQ, key ladder
src/panel_input.h         encoder and key decoding (host-tested)
src/ui/ui.c/.h            front-panel menu (portable C)
src/ui/gfx.c/.h, fonts.c  RGB565 framebuffer, text, Noto Sans bitmap fonts
src/settings.c/.h         flash persistence
src/ir_nec.c/.h           IR decoder + key map
src/cec_bus.c/.h          HDMI CEC bit layer (portable, host-tested)
src/cec.c/.h              CEC Audio System protocol, EDID parsing (portable, host-tested)
src/hdmi.c/.h             CEC line, TV detection and EDID over DDC
src/spdif.c/.h            digital input manager: signal checks, receiver rate hunt, ARC/optical choice
src/spdif_rx.h            S/PDIF frame decoder (half-cells -> samples), core 1
src/asrc.c/.h             adaptive resampler: polyphase table, halfband decimator, PI loop
src/net.c/.h, ble.c/.h    WiFi, HTTP server, mDNS; BLE GATT service
src/no_wireless.c         stand-ins for net.c and ble.c on a plain Pico 2
web/index.html            web UI (embedded at build time)
tools/check_core1_ram.py  post-build check: core-1 code never touches flash
tools/make_emulator.py    builds docs/emulator/index.html (WebAssembly)
tools/make_hardware_doc.py builds docs/hardware/ (drawings, BOM)
tools/make_resample_table.py generates src/resample_table.inc
emu/                      emulator host: libc subset, SDK stand-ins, page template
test/                     host tests: engine (+ Dolby Digital over IEC 61937, Pro Logic), Pro Logic, AC-3 decoder (and
                          against ffmpeg: ac3_ref.py), resampler, CEC, USB descriptors, panel input,
                          PIO simulator
```

---

## 8. Assumptions made

1. **Stereo inputs, 5.1 output**: TV (input 1), the line inputs and USB
   playback (last) mix into the front pair only (confirmed). The only upmix is
   Pro Logic (§3.9), which decodes matrix-encoded surround; there is **no bass
   management** (nothing is redirected to LFE): LFE carries only Dolby
   Digital. No buses, routing, pan, balance or effects.
2. **USB record** carries the mix folded to stereo (FL + 0.707 (C + SL), FR +
   0.707 (C + SR), LFE dropped) after the master level and mute, before the
   trims and the output limit.
3. **Converters**: PCM1808 ADCs, three PCM5102A DACs (front; centre left slot,
   LFE right slot; surround), 24-bit I²S at 64 fs. One XSMT delay mutes all
   three. One TPA3116D2 per DAC.
4. **Clock master**: always the Pico (clk_sys 153.6 MHz, 48 kHz). The digital
   input is resampled (§3.8): no bit-perfect path, about −75 dB at 10 kHz.
5. **Digital input**: HDMI ARC and optical S/PDIF, decoded by the Pico;
   ARC plays when it has a signal, else optical (no setting). No coax input.
   2-channel PCM at 32–96 kHz, or Dolby Digital (AC-3, 32–48 kHz, up to
   640 kbit/s). Not DTS, E-AC-3 or multichannel PCM (not needed); the TV is
   told so over CEC.
6. **USB at 44.1 or 48 kHz**, the computer's choice; resampled at 44.1 kHz.
   It never pauses.
7. **ARC** comes in on HDMI pin 14 through the line receiver U5 to GP13.
8. **Always on**: no standby. The TV's standby doesn't affect the amplifier; the
   amplifier never turns the TV on or off. The amplifier modules are still
   muted at power-up and as the supply falls (AMP_MUTE).
9. **TV remote volume** controls the master level, 1 dB per key.
10. **Pins**: DAC data GP8 (front), GP17 (centre/LFE), GP12 (surround);
    optical in GP10, CEC GP11, ARC in GP13, BCK/LRCK out GP14/GP15 (read back
    by the I²S machines), HDMI hot plug GP16, DDC GP18/GP19; GP2 and GP3 are
    free. Hot plug moved from GP12 (now DAC 3) to GP16 when the DIR9001 went;
    the DDC probe stays as a fallback while it is low. DACs 2 and 3 share one buffered BCK and one LRCK
    (U3's two spare channels and RN4's two spare resistors), split after the
    resistor.
11. **Settings** reset to defaults on first boot of this firmware (version 11).
12. **Network**: WiFi station only, no authentication on the web UI/API, no
    HTTPS; BLE without pairing. **IR**: NEC only. **Speakers**: three TPA3116D2
    modules at 20 dB gain, 8 Ω (4 Ω also works).
13. **HDMI**: single-mode ARC (all ARC TVs), not eARC; the amplifier reports
    2-channel PCM and AC-3 5.1.
14. **Dolby Digital**: DRC on by default (`ac3 drc off` for full range);
    dialogue normalisation not applied; the TV input gain sets its level.
    Decoded audio is about 15 ms behind the bitstream, plus the lip-sync delay.
15. **Trims**: −20…+10 dB per output, 0.5 dB steps; the limit applies after
    them, to every output.
16. **Amplifier CS pin** is the TPA3116D2's MUTE (confirmed from the
    datasheet: high = outputs Hi-Z, low = play). AMP_MUTE swings 0–5 V. A
    module's own MUTE jumper, if any, is set to external control.
17. **Power supply**: 24 V 9.2 A (Mean Well GST220A24, 4-pin KPPX; accepted). Three
    amplifiers at full continuous power on all six channels need about 8.6 A;
    music and film need a fraction of that.
18. **Delays**: per-output delay after the limit, 0–20 ms (1024-frame lines;
    the clocks are always 48 kHz); lip-sync on Dolby Digital from the digital input only
    (confirmed), 0–250 ms. Changing lip-sync during Dolby Digital gives a
    short gap.
19. **ADC count** is fixed at build time (`AMP_ADCS`, default 4); boards fill
    from ADC 1 up. ADC 1 is the TV's analogue input, ADC 2–4 Line 1–3; with
    `AMP_ADCS=0` the TV has no analogue source.
20. **Display**: "audio" for blank-when-silent means any input or output meter
    above −60 dBFS. Defaults: dim 5 min, blank when idle OFF, blank when silent
    10 min, meters on. "TV" replaces "S/P" as the digital input's label, and
    the input's factory name is now "TV". The status bar shows "ARC" or "OPT"
    while that digital input plays ("TV" there already means the HDMI TV).

---

## 9. Verification plan

Done already (no hardware needed):

| Check | Result |
|---|---|
| Firmware build | Both boards compile with no warnings in project code (Pico 2 W: 670 KB flash, 461 KB static RAM including the 150 KB framebuffer, the 48 KB decoded Dolby Digital ring, the 36 KB compressed queue and 24 KB of output delay lines; about 20 KB left for the heap, which BTstack and lwIP don't use). An `AMP_ADCS=2` build also passes; 5 is rejected by CMake. |
| Core 1 RAM-only | `tools/check_core1_ram.py`, from `core1_main` and `engine_tick`: no calls or const data in flash (decoder included). |
| AC-3 decoder (`test/test_ac3.c`) | Band and frame-size tables; IMDCT cores against the transform's definition (≤ 2.2e-6); perfect reconstruction with random block switching against the spec's forward transform (≤ 2e-7). |
| AC-3 against ffmpeg (`test/ac3_ref.py`) | 14 streams from ffmpeg's encoder (5.1 at 48/44.1/32 kHz, 192–640 kbit/s, coupling, 5.0, quad, 3.0, 2.1, stereo with coupling and rematrixing, mono): no errors; with dither off the difference from ffmpeg's decode equals the dither power (within 1.5 dB); LFE matches to 95–123 dB; unused outputs silent. |
| Dolby Digital end to end | ffmpeg's IEC 61937 output of a 5.1 stream (a tone per channel) biphase-mark encoded into the optical receiver's ring: nothing of the bitstream reaches any output; each output carries its own tone at the right level with ≥ 89 dB separation; the record downmix is right; a corrupted syncframe is counted and plays as silence without a dropout; the stream's end returns to PCM without counting an underrun; a stalled decoder drops frames, counts one underrun and restarts. Lip-sync: 250 ms delays the first decoded sound by exactly that (within a block) with no drops, also with 640 kbit/s at 32 kHz (queue peak 25 of 36 KB); changing it while playing restarts cleanly at the new delay. |
| USB resampler (`test/test_resample.c`) | 44.1 → 48 and 48 → 44.1 with tones to 18.5 kHz in uneven packets: 78–93 dB, gain within 0.001 dB, exact length. |
| Receive unpacking | 2000 random frames: pack and unpack match a bit-by-bit reference of the 4-line word layout. |
| USB descriptors | All 6 layouts: descriptor chain walks cleanly; lengths, interface numbering, endpoint sizes and the TinyUSB audio-function length consistent. |
| CEC (`test/test_cec.c`) | Bit layer on a simulated open-drain wire with per-node interrupt latency: directed frames ACKed, unanswered frames retried then NACKed, broadcasts, polls (own address not self-ACKed), 16-byte frames, simultaneous starts resolved by arbitration. Protocol: address claim, every message above, volume and mute keys, rate-limited reports, TV standby (amplifier stays on, power status "on", power keys ignored), ARC start/stop/refusal/retries, address taken, unplug. Full stack over the wire (claim, ARC, system audio, a volume key). EDID parsing with checksums. |
| Engine (`test/test_engine.c`) | Unity L/R bit-exact through the raw rings; per-side summing; master gain; mute; clipping; output limit (and USB record unlimited); smooth gain and master-mute changes; USB playback as the last input and the mix on USB record; underruns and overruns; L/R meters; USB off and reconfigure; the digital input as input 1, biphase-mark encoded into its receiver ring: bit-exact through the resampler at 48 kHz, gain, off, no input selected, switching input; 44.1 kHz at +120 ppm measured as 44100, correction +120 ppm, a 1 kHz tone at its level with 78 dB SNR over 100 ms; the signal stopping and returning; USB mute (playback flushed, record zeros, the digital input still playing); stereo only on the front pair, per-output trims; per-output delay exact per channel; the digital input's PCM latency fixed (24 frames) whatever the lip-sync setting; Pro Logic on decodes a centred tone on the TV's analogue input to the centre while a centred tone on Line 1 stays in L/R and USB record stays undecoded, auto leaves analogue alone, and with the TV input playing nothing a line input is not decoded. |
| S/PDIF decoder (`test/test_spdif.c`) | Frames encoded bit by bit (both polarities, random start, junk before the stream): every sample exact; nothing delivered from noise; a parity error holds the previous sample and is counted; recovery after corrupted words and a stuck line. |
| Resampler (`test/test_asrc.c`) | Tables: every phase sums to 1, mirrored half matches. Sources at 32, 44.1, 48, 88.2 (halfband) and 96 kHz, −400…+150 ppm, arriving in uneven chunks: ratio within 0.2 ppm, buffer within ±1.6 frames, tones at 1, 10 and 15 kHz: residual ≤ −85 / −70 dB, gain within 0.05 dB. |
| Panel input | Encoder decoding with contact bounce; key ladder with 5 % resistors. |
| Menu and web page | Rendered from the real UI and command code (WebAssembly) and inspected screen by screen. |
| PIO (`test/pio_sim.py`) | The firmware's real instruction words, cycle-accurate at 153.6 MHz: clock generator timing; 4-line receive and 1-line transmit bit-exact against it, starting mid-frame and recovering after a lost BCK edge. Margins: RX samples 156 ns from any data transition; TX set-up 137 ns, hold 189 ns. The S/PDIF receiver at every rate (settings read from `i2s.c`), ±1000 ppm, with edge jitter or pulse-width distortion, bit-exact; the 44.1 and 88.2 settings decode 48 and 96 kHz. |

Still to do on hardware:

| Stage | Test |
|---|---|
| Bench 1 | ADC 1 + DAC only (build with `-DAMP_ADCS=1`): sine in → out; `hw` shows `adcs=1`, clock ok. Scope GP9: 12.288 MHz average, GP14 3.072 MHz, GP15 48.000 kHz. |
| Bench 1b | Clock quality: ADC noise floor and spurs with the Pico's SCKI, then with a 12.288 MHz crystal oscillator into U2 instead. |
| Bench 2 | Each ADC position in turn: level, L/R order, line numbering. |
| Delays | `delay fl 10`: a click on FL arrives 10 ms after FR (scope both). Lip-sync with a TV: a clap or a sync test video, adjust `delay lipsync` until it matches with Dolby Digital. |
| USB | macOS, Windows 11, Linux: enumerate without drivers at 2+2/24, then `usbcfg 0 2 16` and `usbcfg 2 0 24`; then a 1-hour record/playback with no drops. Switch the computer to 44.1 kHz: `status` shows `@44100(resampled)`, no drops for an hour, also with a 44.1 kHz source on the digital input. |
| 5.1 outputs | A test tone per channel (`ac3` playing a 5.1 test file through a TV or streamer): each RCA pair carries the right channels; scope the three DAC data lines against BCK. `ac3` shows no errors, and `ac3cpu` (decoder load) for 448 and 640 kbit/s 5.1. |
| Front panel | Orientation and colours; one click = one step; brightness steps look even, no PWM whine on the output; dims after the idle time and wakes on touch. |
| Network, BLE, IR | Web UI from phone and desktop; BLE `master down`; each IR key, repeat on hold, learning. |
| De-pop, speakers | Scope XSMT, AMP_MUTE and a speaker output at power-up and down: AMP_MUTE falls ≈ 1 s after power-up and rises at once on unplugging, before +24V has dropped below about 19 V; no thump on any of the six speakers; full scale stays just below amplifier clipping. Confirm AMP_MUTE high silences each module. |
| Digital input | A CD player or streamer on optical at 32, 44.1, 48, 88.2 and 96 kHz: `spdif` shows `active`, `input=optical`, the rate and a ppm figure within a few hundred; input 1 plays, the analogue inputs and USB carry on throughout. Check `errors` stays at 0 for an hour and the ppm figure stays steady. Measure a 1 kHz and a 10 kHz tone from a test disc at the line output (expect about −90 and −75 dB residual). Try several optical receivers at 96 kHz. Unplug: input 1 goes silent at once, nothing else is disturbed. Scope GP10 and GP13 for clean edges. |
| HDMI | Samsung, LG and Sony TVs if possible: `hdmi` shows the TV connected and the right physical address; the TV lists "riban AV Amp" as a receiver; the TV remote's volume moves the master and the TV shows the level; with the TV set to PCM, TV sound plays on input 1 (`spdif` shows `plays=HDMI`); with source auto, optical takes over from it when it has a signal, and analogue plays when neither has; set to "auto"/"bitstream", the TV sends Dolby Digital and it plays in 5.1; unplugging the HDMI cable shows `tv=none` within 4 s; TV off leaves the amplifier running. Scope CEC timing against the specification. |

---

## 10. Open questions

1. (Answered: the DIR9001 is gone; ARC and optical are separate inputs, ARC
   first.) Should either be selectable by hand, or a coax input be added (a
   third receiver like U5 on GP2 or GP3)?
2. (Answered: USB now runs at 44.1 or 48 kHz.)
3. (Answered: the Pico's clocks always run; USB never pauses.)
4. Are the new pins convenient for the board layout?
5. WiFi access-point fallback, web UI password, BLE pairing?
6. A USB vendor/product ID (currently placeholders)?
7. (Answered: stereo sources stay on the front pair.) Bass management for
   small speakers (low frequencies of every channel to the LFE output, with a
   crossover) is still possible on core 1 if wanted.
8. (Answered: hot plug is back, on GP16.)
9. (Answered: three amplifiers, now TPA3116D2 modules with CS.)
10. (Answered: lip-sync and per-output delays added.) Trim range (−20…+10 dB)
    and DRC default (on) right?
11. (Answered: DTS and DD+ are not needed.)
12. (Answered: CS is the chip's MUTE, high = off; Q2 now inverts READY.)
13. (Answered: the 24 V 9.2 A KPPX supply is fine.)
14. (Answered: lip-sync 0–250 ms, Dolby Digital from the digital input only.)
15. (Answered: passive subwoofer on A3's right channel; every output also has
    its RCA line output, so a powered subwoofer works too.)
16. (Answered: version 0.1.0 and "Copyright 2026 riban" are right.)
17. The status bar shows TV (HDMI TV connected) and ARC or OPT (the digital
    input playing). Are those labels clear?
18. Which optical receiver? It must be a 3.3 V part; at 88.2/96 kHz its
    pulse-width distortion must be within about ±8 ns. A bench test of a few
    parts at 96 kHz would settle it.

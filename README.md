# Pico Mixer

Instant-on mixer firmware for the Raspberry Pi Pico 2 W: up to 16 inputs (8 × PCM1808)
and 16 outputs (8 × PCM5102A) on I²S, mix buses with level control everywhere, a
class-compliant USB Audio 2.0 interface with configurable channel counts, and remote
control over IR, WiFi (web UI), Bluetooth LE and USB serial, plus a front panel with a 2.4-inch
display and rotary encoder, and a 2 × 30 W speaker amplifier fed in parallel with line out 1/2. One 24 V supply
powers everything. The Pico is the clock master: PIO makes SCKI (12.288 MHz), BCK and LRCK
from its own crystal, with clk_sys at 153.6 MHz.

The design, assumptions and open questions are in [docs/DESIGN.md](docs/DESIGN.md). Wiring and
parts are in `docs/hardware/index.html`. A browser emulator of the front panel, running the
firmware's own menu code, is `docs/emulator/index.html`.

## Build

Needs the Pico SDK 2.2 toolchain (as installed by the VS Code Pico extension in `~/.pico-sdk`).

```sh
export PATH=$HOME/.pico-sdk/toolchain/14_2_Rel1/bin:$PATH
export PICO_SDK_PATH=$HOME/.pico-sdk/sdk/2.2.0
cmake -S . -B build -G Ninja -Dpicotool_DIR=$HOME/.pico-sdk/picotool/2.2.0-a4/picotool \
      [-DWIFI_SSID=myssid -DWIFI_PASSWORD=mypassword]
ninja -C build            # -> build/pico_mixer.uf2
```

For a plain **Raspberry Pi Pico 2** (no WiFi or Bluetooth), build into a second directory:

```sh
cmake -S . -B build-pico2 -G Ninja -DPICO_BOARD=pico2 \
      -Dpicotool_DIR=$HOME/.pico-sdk/picotool/2.2.0-a4/picotool
ninja -C build-pico2      # -> build-pico2/pico_mixer.uf2
```

The plain Pico 2 has the same pinout and fits the same socket. It keeps everything except the
web page, the HTTP API and Bluetooth: control is by the front panel, IR and the USB console. Its
LED (GP25) is solid while the audio clock runs and blinks fast if it is missing.

Flash: hold BOOTSEL, plug in USB, copy `pico_mixer.uf2` from the build directory to the RP2350 drive.

## Host tests

```sh
make -C test              # engine, USB descriptor and panel input tests, cycle-level PIO simulation
python3 tools/make_emulator.py   # rebuild the front-panel emulator (needs clang with wasm32)
```

## First use

* Front panel: turn to set the main level, press for the menu, KO (or a long press) to go back.
* Serial console: USB (CDC, "Pico Mixer Console"). Type `help`. Boot messages go there too.
* WiFi: `wifi <ssid> <password>`, then browse to `http://pico-mixer.local/`.
* BLE: connect to "Pico Mixer" and write commands to characteristic `9f3c0002-…`.
* Hardware: strap the converters as in DESIGN.md §2.4. `hw` shows the clock and the detected ADC
  boards; `hw dacs <n>` sets how many DAC boards are fitted.
* USB format: `usbcfg` shows it; for example `usbcfg 10 2 16` gives 10 record + 2 playback channels at 16-bit;
  0 leaves a direction out (`usbcfg 6 0 24` = record-only).
* Centre channel: `centre 1 extract` derives a centre from the stereo pair In 1/2 and
  `out 3 src ctr1/2` sends it to Out 3. `centre 1 remove 100` also takes it out of L and R
  (a left/centre/right split); `centre 1 sum` gives a plain (L+R)/2. Up to 4 pairs at once.
  See DESIGN.md §3.4.

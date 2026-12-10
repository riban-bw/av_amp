# Pico Mixer

Instant-on mixer firmware for the Raspberry Pi Pico 2 W with a 5.1 output. Four stereo line
inputs (4 × PCM1808), USB playback (input 5) and S/PDIF (input 6, optical or coax through a
DIR9001 receiver) are mixed to the front pair of six outputs (3 × PCM5102A: front, centre/LFE,
surround). A Dolby Digital (AC-3) stream on S/PDIF, from a TV over ARC for example, is decoded
on the Pico and plays on all six. Each input has gain and mute; the output has a master level,
mute and limit, and each of the six outputs a trim. There are no buses, routing, pan, balance
or effects.

It is also a class-compliant USB Audio 2.0 interface at 44.1 or 48 kHz: stereo playback in,
the mix (folded to stereo) out. It can
be controlled from a front panel (2.4-inch display with a dimmable backlight and a rotary
encoder), an IR remote, the TV's remote over HDMI CEC (volume and mute), WiFi (web UI),
Bluetooth LE and a USB serial console. A 2 × 30 W speaker amplifier is fed in parallel with
the front line output, and one 24 V supply powers everything. It is always on: there is no standby.

Clocks: the Pico makes SCKI (12.288 MHz), BCK and LRCK at 48 kHz from its own crystal, with
clk_sys at 153.6 MHz. While the DIR9001 is locked to an S/PDIF signal, a multiplexer hands
every converter the receiver's clocks instead, so the S/PDIF audio mixes in step without
sample-rate conversion. USB audio is resampled (147:160) when the computer's rate (44.1 or
48 kHz) differs from the clocks', and pauses only at other rates. The HDMI port's ARC
signal comes out on an RCA socket, to be patched into the receiver's coax input.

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
web page, the HTTP API and Bluetooth. Its LED (GP25) is solid while the audio clock runs and
blinks fast if it is missing.

Flash: hold BOOTSEL, plug in USB, copy `pico_mixer.uf2` from the build directory to the RP2350 drive.

## Host tests

```sh
make -C test                       # engine (incl. Dolby Digital end to end), AC-3 decoder, resampler,
                                   # CEC, USB descriptor and panel input tests, PIO simulation; the
                                   # AC-3 comparison with ffmpeg and the IEC 61937 test stream need
                                   # ffmpeg (and numpy)
python3 tools/make_emulator.py     # rebuild the front-panel emulator (needs clang with wasm32)
python3 tools/make_hardware_doc.py # rebuild the wiring diagrams and BOM
```

## First use

* Front panel: turn to set the master level, press for the menu, KO (or a long press) to go back.
* Serial console: USB (CDC, "Pico Mixer Console"). Type `help`.
* WiFi: `wifi <ssid> <password>`, then browse to `http://pico-mixer.local/`.
* BLE: connect to "Pico Mixer" and write commands to characteristic `9f3c0002-…`.
* Hardware: strap the converters as in DESIGN.md §2.4. `hw` shows the clock and the detected ADC boards.
* Levels: `in 2 gain -6`, `in usb mute on`, `in spdif gain -3`, `master -12`, `out limit -3`.
* Speakers: `out trim c 2`, `out trim lfe -4`, `out trim sl -1.5` (−20…+10 dB per output).
* Dolby Digital: `ac3` shows the stream (mode such as 3/2.1, bit rate, errors, decoder load);
  `ac3 drc off` turns off its dynamic range compression.
* USB: `usbcfg` shows the format; `usbcfg 2 2 24` is stereo record and playback at 24-bit,
  `usbcfg 0 2 16` playback only.
* Display: `display brightness 60`, `display dim 5` (dim after 5 idle minutes; 0 = never).
* S/PDIF: `spdif` shows whether the DIR9001 is locked, which device is the clock master, the
  sample rate, the format (PCM or Dolby Digital) and whether USB audio is running.
* TV: connect the HDMI port to the TV's ARC input and turn on the TV's HDMI control (CEC), with
  sound output to the receiver and digital audio set to auto or bitstream (Dolby Digital 5.1)
  or PCM (stereo). The TV remote's volume and mute
  keys then set the master level. To hear the TV, patch the ARC OUT socket into the DIR9001's
  coax input. `hdmi` shows the connection; `hdmi pa 2.0.0.0` sets the physical address if the
  TV's EDID can't be read.

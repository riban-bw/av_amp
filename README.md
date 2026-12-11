# riban AV Amp

An audio-video amplifier that also mixes its line inputs. 5.1 output is supported for Dolby Digital (AC-3).
Each output feeds a channel of one of three TPA3116D2 amplifiers. Up to four stereo analogue inputs (set when the firmware is built) are converted to 24-bit 48kHz digital audio and summed to a single stereo mix. A class-compliant USB audio interface (44.1 or 48kHz) provides another audio input and output which mirrors the main stereo output mix. There is a S/PDIF (optical and coax) input that may decode a PCM or Dolby Digital (AC-3) signal to the 5.1 outputs. A HDMI socket allows connection to a TV that provides CEC control (volume and mute) and ARC (Audio Return Channel) which is on a flying cable terminated in a RCA plug that may be plugged to the S/PDIF input.

Each input has gain and mute. The output has a master level, mute and limit, and each of the six outputs has a trim and a delay. Dolby Digital from the S/PDIF input (input 1) has a lip-sync delay.

It may be controlled from a front panel (2.4-inch display with a dimmable backlight, rotary
encoder and button), an IR remote, the TV's remote over HDMI CEC and a USB serial console. If the Pico 2 W is used, WiFi (web UI) and Bluetooth LE may also be used.

A 24V d.c. PSU powers everything.

## Clocks
The Pico makes SCKI (12.288 MHz), BCK and LRCK at 48 kHz from its own crystal, with clk_sys at 153.6 MHz. While the DIR9001 is locked to an S/PDIF signal, a multiplexer hands every converter the receiver's clocks instead, so the S/PDIF audio mixes in step without sample-rate conversion. USB audio is resampled when the computer's rate (44.1 or 48 kHz) differs from the clocks', and pauses only at other rates.

The design, assumptions and open questions are in [docs/DESIGN.md](docs/DESIGN.md). Wiring and parts are in `docs/hardware/index.html`. A browser emulator of the front panel, running the firmware's own menu code, is `docs/emulator/index.html`.

## Build

Needs the Pico SDK 2.2 toolchain (e.g. as installed by the VS Code Pico extension in `~/.pico-sdk`).

```sh
export PATH=$HOME/.pico-sdk/toolchain/14_2_Rel1/bin:$PATH
export PICO_SDK_PATH=$HOME/.pico-sdk/sdk/2.2.0
cmake -S . -B build -G Ninja -Dpicotool_DIR=$HOME/.pico-sdk/picotool/2.2.0-a4/picotool \
      [-DWIFI_SSID=myssid -DWIFI_PASSWORD=mypassword] [-DAMP_ADCS=4]
ninja -C build            # -> build/riban_av_amp.uf2
```

`AMP_ADCS` is the number of PCM1808 ADC boards fitted (0–4, default 4), from ADC 1 upwards. It is not detected at run time.

For a plain **Raspberry Pi Pico 2** (no WiFi or Bluetooth), build into a separate directory:

```sh
cmake -S . -B build-pico2 -G Ninja -DPICO_BOARD=pico2 \
      -Dpicotool_DIR=$HOME/.pico-sdk/picotool/2.2.0-a4/picotool
ninja -C build-pico2      # -> build-pico2/riban_av_amp.uf2
```

The plain Pico 2 has the same pinout and fits the same socket. It keeps everything except the web page, the HTTP API and Bluetooth. Its LED (GP25) is solid while the audio clock runs and blinks fast if it is missing.

## Flash
Hold BOOTSEL, plug in USB, copy `riban_av_amp.uf2` from the build directory to the RP2350 drive.

## Host tests

```sh
make -C test                       # engine (incl. Dolby Digital end to end), AC-3 decoder, resampler,
                                   # CEC, USB descriptor and panel input tests, PIO simulation; the
                                   # AC-3 comparison with ffmpeg and the IEC 61937 test stream need
                                   # ffmpeg (and numpy)
python3 tools/make_emulator.py     # rebuild the front-panel emulator (needs clang with wasm32)
python3 tools/make_hardware_doc.py # rebuild the wiring diagrams and BOM
```

## Usage

* Front panel by default shows the main volume, input and output meters and status.
* Rotate encoder knob to set the main output level.
* Press encoder knob to enter a menu and rotate to navigate menu or change value.
* Press the BACK button (or long press the encoder knob) to go back.
* Auto returns to front page after 30s of inactivity.

### Serial console
* USB (CDC, "riban AV Amp Console"). Type `help`.
* Hardware: Strap the converters as in DESIGN.md §2.4. `hw` shows the clock and the number of ADC boards the firmware was built for.
* Levels: `in 2 gain -6` (Line 1; input 1 is TV, the S/PDIF input), `in usb mute on`, `in spdif gain -3`, `master -12`, `out limit -3`.
* Names: `in 1 name Blu-ray` (up to 15 characters; `in 1 name` alone restores the factory name). The front
  panel offers a list of common sources or dials a name in letter by letter.
* Display: `display dim 5 blank off silent 10 meters on` (minutes or `off`; silent = no touch and no audio).
* Speakers: `out trim c 2`, `out trim lfe -4`, `out trim sl -1.5` (−20…+10 dB per output);
  `delay fl 2.5` delays one output (0–20 ms, about 1 ms per 34 cm closer than the farthest speaker).
* Lip-sync: `delay lipsync 80` delays Dolby Digital from S/PDIF (0–250 ms) to match the TV picture; PCM is not delayed. Also on
  the front panel (Menu → Delay) and the web page.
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
### Pico 2 W version only
* WiFi: `wifi <ssid> <password>`, then browse to `http://riban-av-amp.local/`.
* BLE: connect to "riban AV Amp" and write commands to characteristic `9f3c0002-…`.

## Gratitude

If you find this app useful, feel free to make a gesture of your appreciation by [buying me a coffee](https://buymeacoffee.com/riban).

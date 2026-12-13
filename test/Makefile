# Host-side tests. Run: make -C test
SDK ?= $(HOME)/.pico-sdk/sdk/2.2.0
CFLAGS = -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -I host -I ../src
all: run
ENGINE_DEPS = ../src/asrc.c ../src/asrc.h ../src/spdif_rx.h spdif_enc.h ../src/audio_engine.c ../src/audio_engine.h ../src/spsc.h ../src/board_config.h ../src/i2s_pack.h \
	../src/iec61937.h ../src/ac3.c ../src/ac3.h ../src/ac3_tables.inc ../src/prologic.c ../src/prologic.h
# -fno-tree-vectorize: host gcc 12 crashes vectorising the AC-3 decoder.
test_engine: test_engine.c $(ENGINE_DEPS) ac3_51.spdif ac3_32k.spdif ac3_20s.spdif ac3_20.spdif
	$(CC) $(CFLAGS) -fno-tree-vectorize -o $@ test_engine.c -lm
test_ac3: test_ac3.c ../src/ac3.c ../src/ac3.h ../src/ac3_tables.inc
	$(CC) $(CFLAGS) -fno-tree-vectorize -o $@ test_ac3.c -lm
test_resample: test_resample.c ../src/resample.c ../src/resample.h ../src/resample_table.inc
	$(CC) $(CFLAGS) -o $@ test_resample.c -lm
# IEC 61937 test stream: Dolby Digital 5.1, 448 kbit/s, a tone per channel
# (FL 500, FR 700, C 1000, LFE 60, SL 1500, SR 2100 Hz). Needs ffmpeg.
ac3_51.spdif:
	-ffmpeg -hide_banner -loglevel error -y \
	  -f lavfi -i sine=f=500:d=1.5 -f lavfi -i sine=f=700:d=1.5 -f lavfi -i sine=f=1000:d=1.5 \
	  -f lavfi -i sine=f=60:d=1.5 -f lavfi -i sine=f=1500:d=1.5 -f lavfi -i sine=f=2100:d=1.5 \
	  -filter_complex "join=inputs=6:channel_layout=5.1(side):map=0.0-FL|1.0-FR|2.0-FC|3.0-LFE|4.0-SL|5.0-SR" -ar 48000 -c:a ac3 -b:a 448k -f spdif $@
# Worst case for the lip-sync queue: the largest syncframes (640 kbit/s at 32 kHz, 3840 bytes).
ac3_32k.spdif:
	-ffmpeg -hide_banner -loglevel error -y \
	  -f lavfi -i sine=f=500:d=1.5 -f lavfi -i sine=f=700:d=1.5 -f lavfi -i sine=f=1000:d=1.5 \
	  -f lavfi -i sine=f=60:d=1.5 -f lavfi -i sine=f=1500:d=1.5 -f lavfi -i sine=f=2100:d=1.5 \
	  -filter_complex "join=inputs=6:channel_layout=5.1(side):map=0.0-FL|1.0-FR|2.0-FC|3.0-LFE|4.0-SL|5.0-SR" -ar 32000 -c:a ac3 -b:a 640k -f spdif $@
# Dolby Digital 2.0, 192 kbit/s: a 1 kHz centre (both channels at -3 dB of 1/8),
# marked Dolby Surround encoded (dsurmod 2) or not indicated, for Pro Logic auto.
ac3_20s.spdif:
	-ffmpeg -hide_banner -loglevel error -y -f lavfi -i sine=f=1000:d=1.5 \
	  -filter_complex "[0]volume=0.7071,asplit[a][b];[a][b]join=inputs=2:channel_layout=stereo" \
	  -ar 48000 -c:a ac3 -b:a 192k -dsur_mode on -f spdif $@
ac3_20.spdif:
	-ffmpeg -hide_banner -loglevel error -y -f lavfi -i sine=f=1000:d=1.5 \
	  -filter_complex "[0]volume=0.7071,asplit[a][b];[a][b]join=inputs=2:channel_layout=stereo" \
	  -ar 48000 -c:a ac3 -b:a 192k -f spdif $@
test_prologic: test_prologic.c ../src/prologic.c ../src/prologic.h
	$(CC) $(CFLAGS) -o $@ test_prologic.c ../src/prologic.c -lm
test_spdif: test_spdif.c spdif_enc.h ../src/spdif_rx.h
	$(CC) $(CFLAGS) -o $@ test_spdif.c -lm
test_asrc: test_asrc.c ../src/asrc.c ../src/asrc.h
	$(CC) $(CFLAGS) -o $@ test_asrc.c ../src/asrc.c -lm
pio_dump: pio_dump.c ../src/i2s_programs.c ../src/i2s_programs.h
	$(CC) $(CFLAGS) -I $(SDK)/src/rp2_common/hardware_pio/include -o $@ pio_dump.c ../src/i2s_programs.c
test_usb_desc: test_usb_desc.c ../src/usb_descriptors.c ../src/usb_descriptors.h ../src/board_config.h
	$(CC) -O1 -g -Wall -Wno-unused -DCFG_TUSB_MCU=OPT_MCU_NONE -DCFG_TUSB_OS=OPT_OS_NONE -I host -I ../src -I $(SDK)/lib/tinyusb/src -o $@ test_usb_desc.c
test_panel: test_panel.c ../src/panel_input.h
	$(CC) $(CFLAGS) -o $@ test_panel.c
test_cec: test_cec.c ../src/cec_bus.c ../src/cec_bus.h ../src/cec.c ../src/cec.h
	$(CC) $(CFLAGS) -o $@ test_cec.c ../src/cec_bus.c ../src/cec.c

run: test_engine test_prologic test_spdif test_asrc test_ac3 test_resample pio_dump test_usb_desc test_panel test_cec
	./test_engine
	./test_prologic
	./test_spdif
	./test_asrc
	./test_ac3
	./test_resample
	@if command -v ffmpeg >/dev/null; then python3 ac3_ref.py; else echo "ac3_ref.py skipped (no ffmpeg)"; fi
	./test_cec
	./test_panel
	./test_usb_desc
	python3 pio_sim.py
clean:
	rm -f test_engine test_prologic test_spdif test_asrc test_ac3 test_resample pio_dump test_usb_desc test_panel test_cec ac3_51.spdif ac3_32k.spdif ac3_20s.spdif ac3_20.spdif
.PHONY: all run clean

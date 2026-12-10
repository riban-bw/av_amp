# Host-side tests. Run: make -C test
SDK ?= $(HOME)/.pico-sdk/sdk/2.2.0
CFLAGS = -O2 -g -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -I host -I ../src
all: run
test_engine: test_engine.c ../src/audio_engine.c ../src/audio_engine.h ../src/spsc.h ../src/board_config.h ../src/i2s_pack.h
	$(CC) $(CFLAGS) -o $@ test_engine.c -lm
pio_dump: pio_dump.c ../src/i2s_programs.c ../src/i2s_programs.h
	$(CC) $(CFLAGS) -I $(SDK)/src/rp2_common/hardware_pio/include -o $@ pio_dump.c ../src/i2s_programs.c
test_usb_desc: test_usb_desc.c ../src/usb_descriptors.c ../src/usb_descriptors.h ../src/board_config.h
	$(CC) -O1 -g -Wall -Wno-unused -DCFG_TUSB_MCU=OPT_MCU_NONE -DCFG_TUSB_OS=OPT_OS_NONE -I host -I ../src -I $(SDK)/lib/tinyusb/src -o $@ test_usb_desc.c
test_panel: test_panel.c ../src/panel_input.h
	$(CC) $(CFLAGS) -o $@ test_panel.c
test_cec: test_cec.c ../src/cec_bus.c ../src/cec_bus.h ../src/cec.c ../src/cec.h
	$(CC) $(CFLAGS) -o $@ test_cec.c ../src/cec_bus.c ../src/cec.c

run: test_engine pio_dump test_usb_desc test_panel test_cec
	./test_engine
	./test_cec
	./test_panel
	./test_usb_desc
	python3 pio_sim.py
clean:
	rm -f test_engine pio_dump test_usb_desc test_panel test_cec
.PHONY: all run clean

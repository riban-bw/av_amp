cmake_minimum_required(VERSION 3.13)

# ---------------------------------------------------------------------------
# Pico Mixer: stereo 4-in mixer with USB audio, S/PDIF + HDMI ARC/CEC, WiFi, BLE, IR
# ---------------------------------------------------------------------------
# Board: pico2_w (default: WiFi, BLE and the web UI) or pico2 (no wireless chip).
#   cmake -S . -B build-pico2 -DPICO_BOARD=pico2
set(PICO_BOARD pico2_w CACHE STRING "Board type: pico2_w or pico2")
set(PICO_PLATFORM rp2350-arm-s CACHE STRING "Platform")

include(pico_sdk_import.cmake)

project(pico_mixer C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

if(PICO_BOARD STREQUAL "pico2_w")
    set(MIXER_WIRELESS 1)
elseif(PICO_BOARD STREQUAL "pico2")
    set(MIXER_WIRELESS 0)
else()
    message(FATAL_ERROR "PICO_BOARD must be pico2_w or pico2 (RP2350), not ${PICO_BOARD}")
endif()
message(STATUS "Pico Mixer for ${PICO_BOARD}: wireless ${MIXER_WIRELESS}")

# Optional first-boot WiFi credentials (can also be set at run time).
set(WIFI_SSID "" CACHE STRING "Default WiFi SSID")
set(WIFI_PASSWORD "" CACHE STRING "Default WiFi password")

add_executable(pico_mixer
    src/main.c
    src/i2s.c
    src/i2s_programs.c
    src/hw.c
    src/audio_engine.c
    src/ac3.c
    src/resample.c
    src/mixer.c
    src/usb_audio.c
    src/usb_descriptors.c
    src/control.c
    src/console.c
    src/settings.c
    src/ir_nec.c
    src/cec_bus.c
    src/cec.c
    src/hdmi.c
    src/spdif.c
    src/panel.c
    src/ui/ui.c
    src/ui/gfx.c
    src/ui/fonts.c
)

if(MIXER_WIRELESS)
    target_sources(pico_mixer PRIVATE src/net.c src/ble.c)
else()
    target_sources(pico_mixer PRIVATE src/no_wireless.c)
endif()

target_include_directories(pico_mixer PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}
)

if(MIXER_WIRELESS)
# Embed the web UI as a C string.
set(WEB_UI_SRC ${CMAKE_CURRENT_LIST_DIR}/web/index.html)
set(WEB_UI_HDR ${CMAKE_CURRENT_BINARY_DIR}/web_ui.h)
add_custom_command(
    OUTPUT ${WEB_UI_HDR}
    COMMAND ${CMAKE_COMMAND} -DIN=${WEB_UI_SRC} -DOUT=${WEB_UI_HDR}
            -P ${CMAKE_CURRENT_LIST_DIR}/tools/embed.cmake
    DEPENDS ${WEB_UI_SRC} ${CMAKE_CURRENT_LIST_DIR}/tools/embed.cmake
    COMMENT "Embedding web UI")
add_custom_target(web_ui DEPENDS ${WEB_UI_HDR})
add_dependencies(pico_mixer web_ui)

# BLE GATT database.
pico_btstack_make_gatt_header(pico_mixer PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/mixer_gatt.gatt)
target_compile_definitions(pico_mixer PRIVATE CYW43_LWIP=1)
target_link_libraries(pico_mixer
    pico_cyw43_arch_lwip_poll
    pico_lwip_mdns
    pico_btstack_ble
    pico_btstack_cyw43
)
endif()

target_compile_definitions(pico_mixer PRIVATE
    WIFI_SSID_DEFAULT="${WIFI_SSID}"
    WIFI_PASSWORD_DEFAULT="${WIFI_PASSWORD}"
    # Core 1 runs only from RAM, so flash writes on core 0 are safe for it.
    PICO_FLASH_ASSUME_CORE1_SAFE=1
    MIXER_WIRELESS=${MIXER_WIRELESS}
    PICO_STDIO_UART=0
    # Audio clock master: clk_sys = 3200 fs = 153.6 MHz, so PIO2 makes exact
    # SCKI (256 fs), BCK (64 fs) and LRCK. 12 MHz x 128 = 1536 MHz VCO, / 5 / 2.
    SYS_CLK_HZ=153600000
    PLL_SYS_VCO_FREQ_HZ=1536000000
    PLL_SYS_POSTDIV1=5
    PLL_SYS_POSTDIV2=2
    # Core 1 runs the AC-3 decoder in thread mode plus the mixer interrupt.
    PICO_CORE1_STACK_SIZE=0x1000
)

target_compile_options(pico_mixer PRIVATE -Wall -Wextra -Wno-unused-parameter)

# The core-1 engine must not call library code in flash: stop GCC turning
# copy/zero loops into memcpy/memset calls.
set_source_files_properties(src/audio_engine.c src/i2s.c src/ac3.c PROPERTIES
    COMPILE_OPTIONS "-fno-tree-loop-distribute-patterns")

# Fail the build if core-1 code reaches flash (calls or const data).
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_custom_command(TARGET pico_mixer POST_BUILD
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/tools/check_core1_ram.py
            ${CMAKE_OBJDUMP} $<TARGET_FILE:pico_mixer>
    COMMENT "Checking core-1 code is RAM-only")

target_link_libraries(pico_mixer
    pico_stdlib
    pico_multicore
    pico_unique_id
    pico_flash
    hardware_pio
    hardware_dma
    hardware_flash
    hardware_sync
    hardware_exception
    hardware_spi
    hardware_adc
    hardware_pwm
    hardware_i2c
    hardware_timer
    tinyusb_device
    tinyusb_board
)

pico_enable_stdio_uart(pico_mixer 0)
pico_enable_stdio_usb(pico_mixer 0)

pico_set_program_name(pico_mixer "Pico Mixer")
if(MIXER_WIRELESS)
    pico_set_program_description(pico_mixer "Mixer, 5.1 out with Dolby Digital, UAC2 44.1/48k, HDMI ARC/CEC, WiFi, BLE and IR control")
else()
    pico_set_program_description(pico_mixer "Mixer, 5.1 out with Dolby Digital, UAC2 44.1/48k, HDMI ARC/CEC and IR control (no wireless)")
endif()
pico_set_program_version(pico_mixer "0.1.0")

pico_add_extra_outputs(pico_mixer)

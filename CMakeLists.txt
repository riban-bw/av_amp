cmake_minimum_required(VERSION 3.13)

# ---------------------------------------------------------------------------
# riban AV Amp: S/PDIF + up to 4 line inputs, 5.1 out with USB audio, S/PDIF + HDMI ARC/CEC, WiFi, BLE, IR
# ---------------------------------------------------------------------------
# Board: pico2_w (default: WiFi, BLE and the web UI) or pico2 (no wireless chip).
#   cmake -S . -B build-pico2 -DPICO_BOARD=pico2
set(PICO_BOARD pico2_w CACHE STRING "Board type: pico2_w or pico2")
set(PICO_PLATFORM rp2350-arm-s CACHE STRING "Platform")

include(pico_sdk_import.cmake)

project(riban_av_amp VERSION 0.1.0 LANGUAGES C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

if(PICO_BOARD STREQUAL "pico2_w")
    set(AMP_WIRELESS 1)
elseif(PICO_BOARD STREQUAL "pico2")
    set(AMP_WIRELESS 0)
else()
    message(FATAL_ERROR "PICO_BOARD must be pico2_w or pico2 (RP2350), not ${PICO_BOARD}")
endif()
# PCM1808 boards fitted (0-4): they fill data lines GP4 upwards. Not detected.
#   cmake -S . -B build -DAMP_ADCS=2
set(AMP_ADCS 4 CACHE STRING "Number of PCM1808 ADC boards fitted (0-4)")
if(NOT AMP_ADCS MATCHES "^[0-4]$")
    message(FATAL_ERROR "AMP_ADCS must be 0-4, not ${AMP_ADCS}")
endif()
message(STATUS "riban AV Amp for ${PICO_BOARD}: wireless ${AMP_WIRELESS}, ${AMP_ADCS} ADC boards")

# Optional first-boot WiFi credentials (can also be set at run time).
set(WIFI_SSID "" CACHE STRING "Default WiFi SSID")
set(WIFI_PASSWORD "" CACHE STRING "Default WiFi password")

add_executable(riban_av_amp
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
    src/asrc.c
    src/prologic.c
    src/panel.c
    src/ui/ui.c
    src/ui/gfx.c
    src/ui/fonts.c
)

if(AMP_WIRELESS)
    target_sources(riban_av_amp PRIVATE src/net.c src/ble.c)
else()
    target_sources(riban_av_amp PRIVATE src/no_wireless.c)
endif()

target_include_directories(riban_av_amp PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}
)

if(AMP_WIRELESS)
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
add_dependencies(riban_av_amp web_ui)

# BLE GATT database.
pico_btstack_make_gatt_header(riban_av_amp PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src/mixer_gatt.gatt)
target_compile_definitions(riban_av_amp PRIVATE CYW43_LWIP=1)
target_link_libraries(riban_av_amp
    pico_cyw43_arch_lwip_poll
    pico_lwip_mdns
    pico_btstack_ble
    pico_btstack_cyw43
)
endif()

target_compile_definitions(riban_av_amp PRIVATE
    WIFI_SSID_DEFAULT="${WIFI_SSID}"
    WIFI_PASSWORD_DEFAULT="${WIFI_PASSWORD}"
    # Core 1 runs only from RAM, so flash writes on core 0 are safe for it.
    PICO_FLASH_ASSUME_CORE1_SAFE=1
    AMP_WIRELESS=${AMP_WIRELESS}
    AMP_ADCS=${AMP_ADCS}
    AMP_VERSION="${PROJECT_VERSION}"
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

target_compile_options(riban_av_amp PRIVATE -Wall -Wextra -Wno-unused-parameter)

# The core-1 engine must not call library code in flash: stop GCC turning
# copy/zero loops into memcpy/memset calls.
set_source_files_properties(src/audio_engine.c src/i2s.c src/ac3.c PROPERTIES
    COMPILE_OPTIONS "-fno-tree-loop-distribute-patterns")

# Fail the build if core-1 code reaches flash (calls or const data).
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_custom_command(TARGET riban_av_amp POST_BUILD
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_LIST_DIR}/tools/check_core1_ram.py
            ${CMAKE_OBJDUMP} $<TARGET_FILE:riban_av_amp>
    COMMENT "Checking core-1 code is RAM-only")

target_link_libraries(riban_av_amp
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

pico_enable_stdio_uart(riban_av_amp 0)
pico_enable_stdio_usb(riban_av_amp 0)

pico_set_program_name(riban_av_amp "riban AV Amp")
if(AMP_WIRELESS)
    pico_set_program_description(riban_av_amp "AV amplifier, 5.1 with Dolby Digital, UAC2 44.1/48k, HDMI ARC/CEC, WiFi, BLE and IR control")
else()
    pico_set_program_description(riban_av_amp "AV amplifier, 5.1 with Dolby Digital, UAC2 44.1/48k, HDMI ARC/CEC and IR control (no wireless)")
endif()
pico_set_program_version(riban_av_amp "${PROJECT_VERSION}")

pico_add_extra_outputs(riban_av_amp)

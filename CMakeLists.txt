cmake_minimum_required(VERSION 3.18)

option(PIKO_HOST_TESTS "Build platform-independent audio tests without Pico SDK" OFF)
if(PIKO_HOST_TESTS)
	project(piko_audio_tests LANGUAGES CXX)
	set(CMAKE_CXX_STANDARD 17)
	set(CMAKE_CXX_STANDARD_REQUIRED ON)
	enable_testing()
	add_subdirectory(tests)
	return()
endif()

option(PIKO_CLEAN_AUDIO "Use experimental clean PCM16 bank/renderer and PWM DMA output" OFF)
option(PIKO_USB_MIDI_OUT "Send sequencer hits as USB-MIDI notes in clean builds" OFF)
option(PIKO_FIR_2X "Interpolate the final clean PCM mix at the PWM carrier rate" OFF)
if(PIKO_FIR_2X AND NOT PIKO_CLEAN_AUDIO)
	message(FATAL_ERROR "PIKO_FIR_2X requires PIKO_CLEAN_AUDIO")
endif()
option(PIKO_USB_CONTROL "Enable RAM-only CDC parameter control for clean audio tests" OFF)
if(PIKO_USB_CONTROL AND NOT PIKO_CLEAN_AUDIO)
	message(FATAL_ERROR "PIKO_USB_CONTROL requires PIKO_CLEAN_AUDIO")
endif()
set(PIKO_AUDIO_RENDER_GUARD_FRAMES 32 CACHE STRING "Clean audio render deadline margin (0..32 frames); tune on hardware")

if(NOT PICO_SDK_PATH)
	if(DEFINED ENV{PICO_SDK_PATH})
		set(PICO_SDK_PATH "$ENV{PICO_SDK_PATH}")
	elseif(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../pico-sdk/pico_sdk_init.cmake")
		set(PICO_SDK_PATH "${CMAKE_CURRENT_LIST_DIR}/../pico-sdk")
	elseif(EXISTS "${CMAKE_CURRENT_LIST_DIR}/pico-sdk/pico_sdk_init.cmake")
		set(PICO_SDK_PATH "${CMAKE_CURRENT_LIST_DIR}/pico-sdk")
	endif()
endif()

# The target hardware has 16 MiB flash. Keep the SDK linker limit and the
# runtime bank capacity in agreement; pass 2097152 for a 2 MiB Pico build.
if(NOT DEFINED PICO_FLASH_SIZE_BYTES)
	set(PICO_FLASH_SIZE_BYTES 16777216 CACHE STRING "Target flash size in bytes")
endif()

include(pico_sdk_import.cmake)

project(pikocore C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

add_executable(${PROJECT_NAME} 
	${CMAKE_CURRENT_LIST_DIR}/src/main.cpp
	${CMAKE_CURRENT_LIST_DIR}/src/PikoAudioBank.cpp
	${CMAKE_CURRENT_LIST_DIR}/src/PikoAudioOutput.cpp
	${CMAKE_CURRENT_LIST_DIR}/src/PikoSyncOutput.cpp
	${CMAKE_CURRENT_LIST_DIR}/src/PikoSampleManager.cpp
	${CMAKE_CURRENT_LIST_DIR}/doth/WS2812.cpp 
	${CMAKE_CURRENT_LIST_DIR}/doth/usb_descriptors.c
)
pico_generate_pio_header(${PROJECT_NAME} ${CMAKE_CURRENT_LIST_DIR}/doth/WS2812.pio)
pico_generate_pio_header(${PROJECT_NAME} ${CMAKE_CURRENT_LIST_DIR}/doth/onewiremidi.pio)

target_link_libraries(${PROJECT_NAME} 
	pico_stdlib
	pico_multicore
	hardware_adc
	hardware_dma
	hardware_pio
	hardware_timer
	hardware_clocks
	hardware_pwm
	hardware_flash
	hardware_sync
    tinyusb_device
    tinyusb_board
)

set_property(TARGET ${PROJECT_NAME} APPEND_STRING PROPERTY LINK_FLAGS "-Wl,--print-memory-usage")

pico_set_binary_type(${PROJECT_NAME} copy_to_ram)
pico_enable_stdio_usb(${PROJECT_NAME} 0)
pico_enable_stdio_uart(${PROJECT_NAME} 0)

target_include_directories(${PROJECT_NAME} PRIVATE
	${CMAKE_CURRENT_LIST_DIR}
	${CMAKE_CURRENT_LIST_DIR}/src
)

include(target_compile_definitions.cmake)

target_compile_definitions(${PROJECT_NAME} PRIVATE
	PIKO_CLEAN_AUDIO=$<BOOL:${PIKO_CLEAN_AUDIO}>
	PIKO_USB_MIDI_OUT=$<BOOL:${PIKO_USB_MIDI_OUT}>
	PIKO_FIR_2X=$<BOOL:${PIKO_FIR_2X}>
	PIKO_USB_CONTROL=$<BOOL:${PIKO_USB_CONTROL}>
	PIKO_AUDIO_RENDER_GUARD_FRAMES=${PIKO_AUDIO_RENDER_GUARD_FRAMES}
	PIKO_FIRMWARE_RESERVE=524288u
	PICO_STDIO_USB_CONNECTION_WITHOUT_DTR=1
	USBD_MANUFACTURER="infinitedigits"
	USBD_PRODUCT="pikocore"
)

pico_add_extra_outputs(${PROJECT_NAME})

add_custom_command(
	TARGET ${PROJECT_NAME}
	POST_BUILD
	COMMAND ${CMAKE_COMMAND}
		-DBIN_FILE="$<TARGET_FILE_DIR:${PROJECT_NAME}>/${PROJECT_NAME}.bin"
		-DFIRMWARE_RESERVE=524288
		-P "${CMAKE_CURRENT_LIST_DIR}/cmake/check_firmware_reserve.cmake"
)

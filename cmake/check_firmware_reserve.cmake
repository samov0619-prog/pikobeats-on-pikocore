if(NOT DEFINED BIN_FILE)
  message(FATAL_ERROR "BIN_FILE not set")
endif()

if(NOT DEFINED FIRMWARE_RESERVE)
  message(FATAL_ERROR "FIRMWARE_RESERVE not set")
endif()

file(SIZE "${BIN_FILE}" BIN_SIZE)

math(EXPR SETTINGS_RESERVE "4096")
math(EXPR MAX_FIRMWARE_SIZE "${FIRMWARE_RESERVE} - ${SETTINGS_RESERVE}")

if(BIN_SIZE GREATER MAX_FIRMWARE_SIZE)
  message(FATAL_ERROR
    "Firmware binary (${BIN_SIZE} bytes) exceeds the ${MAX_FIRMWARE_SIZE}-byte firmware area. "
    "Increase PIKO_FIRMWARE_RESERVE before flashing.")
endif()

math(EXPR FIRMWARE_HEADROOM "${MAX_FIRMWARE_SIZE} - ${BIN_SIZE}")
message(STATUS
  "Firmware flash check passed: ${BIN_SIZE} bytes used, ${FIRMWARE_HEADROOM} bytes headroom within ${MAX_FIRMWARE_SIZE}-byte firmware area")

cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# read user parameters from .env file
if (NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.env")
    message(FATAL_ERROR ".env file not found.")
endif()
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/.env LINES)
foreach(line ${LINES})
    # Skip empty lines or comments
    if(NOT line MATCHES "^#")
        string(REGEX MATCH "^([^=]+)=(.*)$" match ${line})
        if(match)
            string(REGEX REPLACE "^([^=]+)=(.*)$" "\\1" key ${line})
            string(REGEX REPLACE "^([^=]+)=(.*)$" "\\2" value ${line})
            string(STRIP ${key} key)
            string(STRIP ${value} value)
            set(${key} ${value})
        endif()
    endif()
endforeach()

# Initialise pico_sdk from installed location
# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.2.0)
set(toolchainVersion 14_2_Rel1)
set(picotoolVersion 2.2.0-a4)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================
set(PICO_BOARD pico_w CACHE STRING "Board type") # set pico board type
include(pico_sdk_import.cmake)
project(CryptoTicker C CXX ASM) # set project name
pico_sdk_init()

# Add executable. Default name is the project name, version 0.1
add_executable(CryptoTicker
        CryptoTicker.c
        epd/DEV_Config.c
        epd/EPD_2in9_V2.c
        epd/GUI_Paint.c
        epd/font8.c
        epd/font12.c
        epd/font16.c
        epd/font20.c
        epd/font24.c
        )
pico_set_program_name(CryptoTicker "CryptoTicker")
pico_set_program_version(CryptoTicker "0.1")

# UTC_OFFSET (hours, e.g. -5 or 5.5) is optional; default to UTC
if (NOT DEFINED UTC_OFFSET OR UTC_OFFSET STREQUAL "")
    set(UTC_OFFSET 0)
endif()

# export .env parameters to compiler
target_compile_definitions(CryptoTicker PRIVATE
    WIFI_SSID=${WIFI_SSID}
    WIFI_PASS=${WIFI_PASS}
    TICKER=${TICKER}
    DISP_NAME=${DISP_NAME}
    FRAC_DIGITS=${FRAC_DIGITS}
    UTC_OFFSET=${UTC_OFFSET}
    )

# Modify the below lines to enable/disable output over UART/USB
pico_enable_stdio_uart(CryptoTicker 0)
pico_enable_stdio_usb(CryptoTicker 1)

# Add the standard library to the build
target_link_libraries(CryptoTicker
        pico_stdlib)

# Add the standard include files to the build
target_include_directories(CryptoTicker PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}
        ${CMAKE_CURRENT_LIST_DIR}/epd
)

# Add any user requested libraries
target_link_libraries(CryptoTicker 
        pico_cyw43_arch_lwip_poll
        pico_lwip_mbedtls
        pico_mbedtls
        hardware_spi
        hardware_rtc
        )

pico_add_extra_outputs(CryptoTicker)

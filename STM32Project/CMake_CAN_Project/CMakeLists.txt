cmake_minimum_required(VERSION 3.22)

#
# This file is generated only once,
# and is not re-generated if converter is called multiple times.
#
# User is free to modify the file as much as necessary
#

# Setup compiler settings
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)


# Define the build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug")
endif()

# Set the project name
set(CMAKE_PROJECT_NAME CMake_CAN_Project)

option(BSP_CAN_AUTORUN_LOOPBACK_TEST "Run internal silent-loopback diagnostics at startup" OFF)
option(BSP_SPI_LINK_ENABLE "Enable the validated STM32 SPI1 link hardware" ON)
set(BSP_SPI_LINK_PRESCALER "4" CACHE STRING "SPI1 APB2 clock divider (2,4,8,16,32,64,128,256)")
set(BSP_SPI_LINK_TEST_TRANSACTIONS "0" CACHE STRING "Total deterministic SPI transaction count including final ACK drain; requires measured hardware enable")
option(BSP_SPI_LINK_DUPLEX_DIAGNOSTIC "Validate deterministic ESP-to-STM records during finite SPI test" OFF)

option(BSP_CAN_TX_TEST_ENABLE "Compile the bench-only CAN transmit test source (production stays listen-only)" OFF)
set(BSP_CAN_TX_TEST_MODE "0" CACHE STRING "CAN bench test mode: 0=off, 1=internal silent loopback, 2=bus TX on CAN1 with CAN2 normal, 3=burst TX on CAN2 with CAN1 normal")
set(BSP_CAN_TX_TEST_BITRATE "500000" CACHE STRING "CAN bench test bitrate: 125000, 250000, 500000 or 1000000")
set(BSP_CAN_TX_TEST_INTERVAL_MS "10" CACHE STRING "CAN bench test frame interval in ms")
set(BSP_CAN_TX_TEST_BURST_COUNT "4" CACHE STRING "CAN burst test frames per interval tick (1..32)")

if(NOT BSP_CAN_TX_TEST_MODE MATCHES "^(0|1|2|3)$")
    message(FATAL_ERROR "BSP_CAN_TX_TEST_MODE must be 0, 1, 2 or 3")
endif()
if(NOT BSP_CAN_TX_TEST_BITRATE MATCHES "^(125000|250000|500000|1000000)$")
    message(FATAL_ERROR "BSP_CAN_TX_TEST_BITRATE must be 125000, 250000, 500000 or 1000000")
endif()
if(NOT BSP_CAN_TX_TEST_INTERVAL_MS MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "BSP_CAN_TX_TEST_INTERVAL_MS must be a positive integer")
endif()
if(NOT BSP_CAN_TX_TEST_BURST_COUNT MATCHES "^([1-9]|[12][0-9]|3[0-2])$")
    message(FATAL_ERROR "BSP_CAN_TX_TEST_BURST_COUNT must be 1..32")
endif()
if(BSP_CAN_TX_TEST_ENABLE AND BSP_CAN_TX_TEST_MODE EQUAL 0)
    message(FATAL_ERROR "BSP_CAN_TX_TEST_ENABLE requires BSP_CAN_TX_TEST_MODE 1, 2 or 3")
endif()
if(NOT BSP_CAN_TX_TEST_ENABLE AND NOT BSP_CAN_TX_TEST_MODE EQUAL 0)
    message(FATAL_ERROR "BSP_CAN_TX_TEST_MODE requires BSP_CAN_TX_TEST_ENABLE=ON")
endif()

if(NOT BSP_SPI_LINK_PRESCALER MATCHES "^(2|4|8|16|32|64|128|256)$")
    message(FATAL_ERROR "BSP_SPI_LINK_PRESCALER must be one of 2,4,8,16,32,64,128,256")
endif()

# APB2 is 84 MHz in this design. /4 gives the validated 21 MHz SCLK; /2 would
# be 42 MHz and has not been qualified against the ESP32-S3 slave.
if(BSP_SPI_LINK_ENABLE AND BSP_SPI_LINK_PRESCALER STREQUAL "2")
    message(WARNING "SPI1 /2 at PCLK2=84 MHz yields 42 MHz; not validated")
endif()

if(BSP_SPI_LINK_TEST_TRANSACTIONS GREATER 0 AND NOT BSP_SPI_LINK_ENABLE)
    message(FATAL_ERROR "BSP_SPI_LINK_TEST_TRANSACTIONS requires BSP_SPI_LINK_ENABLE=ON after electrical verification")
endif()
if(BSP_SPI_LINK_TEST_TRANSACTIONS GREATER 0 AND BSP_SPI_LINK_TEST_TRANSACTIONS LESS 3)
    message(FATAL_ERROR "BSP_SPI_LINK_TEST_TRANSACTIONS must be at least 3 to include HELLO, PING and ACK drain")
endif()
if(BSP_SPI_LINK_DUPLEX_DIAGNOSTIC AND BSP_SPI_LINK_TEST_TRANSACTIONS EQUAL 0)
    message(FATAL_ERROR "BSP_SPI_LINK_DUPLEX_DIAGNOSTIC requires finite test transactions")
endif()

# Enable compile command to ease indexing with e.g. clangd
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

# Core project settings
project(${CMAKE_PROJECT_NAME})
message("Build type: " ${CMAKE_BUILD_TYPE})

# Enable CMake support for ASM and C languages
enable_language(C ASM)

# Create an executable object type
add_executable(${CMAKE_PROJECT_NAME})

if(BSP_CAN_AUTORUN_LOOPBACK_TEST)
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE BSP_CAN_AUTORUN_LOOPBACK_TEST=1)
endif()
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE BSP_SPI_LINK_PRESCALER=${BSP_SPI_LINK_PRESCALER})
if(BSP_SPI_LINK_ENABLE)
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE BSP_SPI_LINK_ENABLE=1)
endif()
if(BSP_SPI_LINK_TEST_TRANSACTIONS GREATER 0)
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE BSP_SPI_LINK_TEST_TRANSACTIONS=${BSP_SPI_LINK_TEST_TRANSACTIONS})
endif()
if(BSP_SPI_LINK_DUPLEX_DIAGNOSTIC)
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE BSP_SPI_LINK_DUPLEX_DIAGNOSTIC=1)
endif()
if(BSP_CAN_TX_TEST_ENABLE)
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
        BSP_CAN_TX_TEST_ENABLE=1
        APP_CAN_TEST_MODE=${BSP_CAN_TX_TEST_MODE}
        APP_CAN_TEST_BITRATE=${BSP_CAN_TX_TEST_BITRATE}
        APP_CAN_TEST_INTERVAL_MS=${BSP_CAN_TX_TEST_INTERVAL_MS}
        APP_CAN_TEST_BURST_COUNT=${BSP_CAN_TX_TEST_BURST_COUNT})
endif()

# Add STM32CubeMX generated sources
add_subdirectory(cmake/stm32cubemx)

# Link directories setup
target_link_directories(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user defined library search paths
)

# Add sources to executable
target_sources(${CMAKE_PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/App/Src/app_can_spi.c
    ${CMAKE_CURRENT_SOURCE_DIR}/App/Src/app_can_test.c
    ${CMAKE_CURRENT_SOURCE_DIR}/App/Src/app_led_activity.c
    ${CMAKE_CURRENT_SOURCE_DIR}/BSP/Src/bsp_adc.c
    ${CMAKE_CURRENT_SOURCE_DIR}/BSP/Src/bsp_can.c
    ${CMAKE_CURRENT_SOURCE_DIR}/BSP/Src/bsp_gpio.c
    ${CMAKE_CURRENT_SOURCE_DIR}/BSP/Src/bsp_health.c
    ${CMAKE_CURRENT_SOURCE_DIR}/BSP/Src/bsp_rtc.c
    ${CMAKE_CURRENT_SOURCE_DIR}/BSP/Src/bsp_spi_link.c
    ${CMAKE_CURRENT_SOURCE_DIR}/BSP/Src/bsp_time.c
    ${CMAKE_CURRENT_SOURCE_DIR}/Drivers/STM32F4xx_HAL_Driver/Src/stm32f4xx_hal_rtc.c
    ${CMAKE_CURRENT_SOURCE_DIR}/Drivers/STM32F4xx_HAL_Driver/Src/stm32f4xx_hal_rtc_ex.c
)

# Add include paths
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/App/Inc
    ${CMAKE_CURRENT_SOURCE_DIR}/BSP/Inc
)

# Add project symbols (macros)
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user defined symbols
)

# Remove wrong libob.a library dependency when using cpp files
list(REMOVE_ITEM CMAKE_C_IMPLICIT_LINK_LIBRARIES ob)

# Add linked libraries
target_link_libraries(${CMAKE_PROJECT_NAME}
    stm32cubemx

    # Add user defined libraries
)

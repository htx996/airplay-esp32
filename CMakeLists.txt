# AirPlay 2 Receiver for ESP32
cmake_minimum_required(VERSION 3.16)

# Read firmware version from version.txt
file(READ "${CMAKE_SOURCE_DIR}/version.txt" PROJECT_VER)
string(STRIP "${PROJECT_VER}" PROJECT_VER)

# Add components directory
set(EXTRA_COMPONENT_DIRS "${CMAKE_SOURCE_DIR}/components")

include($ENV{IDF_PATH}/tools/cmake/version.cmake)
if(IDF_VERSION_MAJOR LESS 5 OR (IDF_VERSION_MAJOR EQUAL 5 AND IDF_VERSION_MINOR LESS 5))
    message(WARNING
        "ESP-IDF ${IDF_VERSION_MAJOR}.${IDF_VERSION_MINOR}.${IDF_VERSION_PATCH} detected. "
        "This project is developed and tested against ESP-IDF >= 5.5. "
        "Older versions may require workarounds (e.g. for hosted-WiFi Kconfig symbols on ESP32-P4). "
        "Please upgrade with: cd $ENV{IDF_PATH} && git fetch && git checkout v5.5.2 && ./install.sh")
endif()

# Board configs live in config/, so ESP-IDF no longer finds sdkconfig.defaults
# by itself — it only auto-detects one at the project root. Without this a bare
# "idf.py build" would silently configure with no defaults at all instead of
# failing, so restore the base layer when the caller has not chosen one.
if(NOT SDKCONFIG_DEFAULTS AND NOT DEFINED ENV{SDKCONFIG_DEFAULTS})
    set(SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/config/sdkconfig.defaults")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(airplay2-receiver VERSION ${PROJECT_VER})

include(cmake/fix_usb_device_uac_platformio.cmake)

# Build a SPIFFS image from staged data and flash it alongside the firmware.
# Partition label "storage" matches partitions.csv. Used by:
#   - components/dac_tas57xx/ (HybridFlow DAC firmware)
#   - components/display/     (ST7789 background image)
# Flash firmware + SPIFFS together with: idf.py build flash
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(WEB_ASSET_DIR "${CMAKE_BINARY_DIR}/web-data")
file(GLOB_RECURSE WEB_ASSET_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/data/*")
execute_process(
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/scripts/prepare_web_assets.py"
            "${CMAKE_SOURCE_DIR}/data"
            "${WEB_ASSET_DIR}"
    RESULT_VARIABLE WEB_ASSET_RESULT
    ERROR_VARIABLE WEB_ASSET_ERROR
)
if(NOT WEB_ASSET_RESULT EQUAL 0)
    message(FATAL_ERROR "Failed to prepare web assets: ${WEB_ASSET_ERROR}")
endif()
spiffs_create_partition_image(storage "${WEB_ASSET_DIR}" FLASH_IN_PROJECT)

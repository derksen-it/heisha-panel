# Adapted from the Waveshare LVGL example for the standalone Heisha Panel project.
# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.5)

if(DEFINED IDF_TARGET AND NOT IDF_TARGET STREQUAL "esp32p4")
    message(FATAL_ERROR "This is the P4 project. Use ./build.sh s3 for the S3 profile.")
endif()

set(IDF_TARGET "esp32p4" CACHE STRING "Heisha Panel P4 target")
set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults.hardware")
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")
endif()

# Older checkouts may still contain locally generated Board Manager sources.
set(EXCLUDE_COMPONENTS gen_bmgr_codes)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)

add_compile_options(-Wno-format)
project(heisha_panel_p4)

# An existing sdkconfig overrides hardware defaults. Reject stale clock and
# revision selections before they can produce an unbootable application.
if(NOT CONFIG_ESP32P4_SELECTS_REV_LESS_V3 OR NOT CONFIG_ESP32P4_REV_MIN_100
   OR NOT CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_360)
    message(FATAL_ERROR
        "The P4 profile requires revision 1.x at 360 MHz. "
        "Move ${SDKCONFIG} aside and run ./build.sh p4 again.")
endif()

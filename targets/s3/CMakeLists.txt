cmake_minimum_required(VERSION 3.5)

if(DEFINED IDF_TARGET AND NOT IDF_TARGET STREQUAL "esp32s3")
    message(FATAL_ERROR "This project is for ESP32-S3. Use ./build.sh p4 for the P4.")
endif()
set(IDF_TARGET "esp32s3" CACHE STRING "Heisha Panel S3 target")
set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(heisha_panel_s3)

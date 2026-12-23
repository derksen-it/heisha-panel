cmake_minimum_required(VERSION 3.24)
project(heisha_panel_android LANGUAGES C CXX)
if(NOT ANDROID)
    message(FATAL_ERROR "Use ./build.sh android with the Android NDK toolchain")
endif()
include(FetchContent)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(desktop "${CMAKE_CURRENT_SOURCE_DIR}/../desktop")
set(shared "${CMAKE_CURRENT_SOURCE_DIR}/../../main")

set(LV_BUILD_CONF_PATH "${desktop}/lv_conf.h" CACHE PATH "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(lvgl
    URL https://codeload.github.com/lvgl/lvgl/tar.gz/108e5aff3c90cc4d969331ed61aff2bbd365d430
    URL_HASH SHA256=6a3a9960c544a0339d831fbf7b63d24d048e8f9a606f0b245ad5f1c165bae921)
FetchContent_MakeAvailable(lvgl)
add_subdirectory("${desktop}/mosquitto" mosquitto)
add_subdirectory("${desktop}/client" client)

FetchContent_Declare(panel_cjson
    URL "https://codeload.github.com/DaveGamble/cJSON/tar.gz/c859b25da02955fef659d658b8f324b5cde87be3"
    URL_HASH SHA256=880a86445ad5cf38f877bac31198268d8fac5d2ce996ebf55d3066a4109ddd8d
    SOURCE_SUBDIR unused-panel-subdirectory)
FetchContent_MakeAvailable(panel_cjson)
add_library(heisha_cjson STATIC "${panel_cjson_SOURCE_DIR}/cJSON.c")
target_include_directories(heisha_cjson PUBLIC "${panel_cjson_SOURCE_DIR}")
target_compile_definitions(heisha_cjson PRIVATE CJSON_NESTING_LIMIT=16)

# The shared HTTP adapter only reads plain HTTP from HeishaMon.
foreach(option BUILD_SHARED_LIBS BUILD_CURL_EXE BUILD_TESTING BUILD_EXAMPLES BUILD_LIBCURL_DOCS
        BUILD_MISC_DOCS CURL_USE_LIBPSL CURL_USE_LIBSSH2 CURL_USE_OPENSSL CURL_USE_LIBIDN2
        CURL_BROTLI CURL_ZSTD USE_NGHTTP2 CURL_ZLIB CURL_USE_GSSAPI)
    set(${option} OFF CACHE BOOL "" FORCE)
endforeach()
foreach(protocol DICT FILE FTP GOPHER IMAP IPFS MQTT POP3 RTSP SMTP TELNET TFTP WEBSOCKETS)
    set(CURL_DISABLE_${protocol} ON CACHE BOOL "" FORCE)
endforeach()
set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
FetchContent_Declare(curl
    URL https://curl.se/download/curl-8.24.0.tar.xz
    URL_HASH SHA256=fc2186817a3966cc99567da5d7284bcd5ed0538d654a634f666ebeeeebe4b174)
FetchContent_MakeAvailable(curl)

add_library(panel SHARED panel_android.c
    "${desktop}/panel_settings_desktop.c" "${desktop}/panel_mqtt_desktop.c"
    "${shared}/panel_settings.c" "${shared}/panel_schedule.c" "${shared}/panel_gui.c" "${shared}/panel_control.c"
    "${shared}/panel_heishamon.c" "${shared}/panel_master.c" "${shared}/panel_mqtt_service.c"
    "${shared}/panel_mqtt_broker.c" "${shared}/panel_screenshot.c")
target_include_directories(panel PRIVATE "${desktop}" "${shared}")
target_compile_definitions(panel PRIVATE PANEL_MQTT_EXTERNAL_ONLY)
target_compile_options(panel PRIVATE -Wall -Wextra -Werror)
target_link_libraries(panel PRIVATE lvgl::lvgl heisha_mqtt_client
    heisha_cjson CURL::libcurl jnigraphics log m)

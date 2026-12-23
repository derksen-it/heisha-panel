cmake_minimum_required(VERSION 3.24)
project(heisha_panel_desktop LANGUAGES C CXX)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
include(FetchContent)

find_package(SDL2 QUIET CONFIG)
if(NOT TARGET SDL2::SDL2)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(SDL2 QUIET IMPORTED_TARGET sdl2)
        if(TARGET PkgConfig::SDL2)
            add_library(SDL2::SDL2 ALIAS PkgConfig::SDL2)
        endif()
    endif()
endif()
if(NOT TARGET SDL2::SDL2)
    message(FATAL_ERROR "SDL2 development files not found. Install libsdl2-dev (Debian/Ubuntu), SDL2-devel (Rocky/EPEL), or brew install sdl2 (macOS). SDL2 is never downloaded by this project.")
endif()

set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h" CACHE PATH "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(lvgl
    GIT_REPOSITORY https://github.com/lvgl/lvgl.git
    GIT_TAG 108e5aff3c90cc4d969331ed61aff2bbd365d430)
FetchContent_MakeAvailable(lvgl)
target_link_libraries(lvgl PUBLIC SDL2::SDL2 m)

add_subdirectory(mosquitto)
add_subdirectory(client)

find_package(CURL REQUIRED)
find_package(Threads REQUIRED)
FetchContent_Declare(panel_cjson
    URL "https://codeload.github.com/DaveGamble/cJSON/tar.gz/c859b25da02955fef659d658b8f324b5cde87be3"
    URL_HASH SHA256=880a86445ad5cf38f877bac31198268d8fac5d2ce996ebf55d3066a4109ddd8d
    SOURCE_SUBDIR unused-panel-subdirectory)
FetchContent_MakeAvailable(panel_cjson)
add_library(heisha_cjson STATIC "${panel_cjson_SOURCE_DIR}/cJSON.c")
target_include_directories(heisha_cjson PUBLIC "${panel_cjson_SOURCE_DIR}")
target_compile_definitions(heisha_cjson PRIVATE CJSON_NESTING_LIMIT=16)
add_library(heisha_settings STATIC ../../main/panel_settings.c ../../main/panel_schedule.c panel_settings_desktop.c)
target_include_directories(heisha_settings PUBLIC ../../main)
target_link_libraries(heisha_settings PUBLIC heisha_cjson CURL::libcurl Threads::Threads)
target_compile_options(heisha_settings PRIVATE -Wall -Wextra -Werror)

add_executable(heisha_panel_desktop main.c panel_mqtt_desktop.c
    ../../main/panel_control.c ../../main/panel_gui.c ../../main/panel_mqtt_broker.c ../../main/panel_heishamon.c
    ../../main/panel_mqtt_service.c ../../main/panel_master.c)
target_include_directories(heisha_panel_desktop PRIVATE ../../main)
target_link_libraries(heisha_panel_desktop PRIVATE lvgl::lvgl heisha_mosquitto heisha_settings heisha_mqtt_client)
target_compile_definitions(heisha_panel_desktop PRIVATE PANEL_MQTT_PORT=1884 PANEL_DESKTOP)
target_compile_options(heisha_panel_desktop PRIVATE -Wall -Wextra -Werror)

# Desktop WSS adapter for the shared encrypted remote access manager.
add_subdirectory(relay)
target_link_libraries(heisha_panel_desktop PRIVATE heisha_relay)

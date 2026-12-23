# Use a maintained WebSocket implementation, with verified TLS and bounded RX.
# The pinned libwebsockets uses OpenSSL 3 APIs removed in OpenSSL 4.
if(APPLE AND NOT OPENSSL_ROOT_DIR AND NOT DEFINED ENV{OPENSSL_ROOT_DIR})
    find_program(HEISHA_BREW brew)
    if(HEISHA_BREW)
        execute_process(COMMAND "${HEISHA_BREW}" --prefix openssl@3
            OUTPUT_VARIABLE openssl3 OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(EXISTS "${openssl3}/include/openssl/ssl.h")
            set(OPENSSL_ROOT_DIR "${openssl3}")
        endif()
    endif()
endif()
find_package(OpenSSL REQUIRED)
foreach(option LWS_WITH_SHARED LWS_WITHOUT_TESTAPPS LWS_WITHOUT_TEST_SERVER
        LWS_WITHOUT_TEST_SERVER_EXTPOLL LWS_WITHOUT_TEST_PING LWS_WITHOUT_TEST_CLIENT)
    if(option STREQUAL "LWS_WITH_SHARED")
        set(${option} OFF CACHE BOOL "" FORCE)
    else()
        set(${option} ON CACHE BOOL "" FORCE)
    endif()
endforeach()
foreach(option LWS_WITH_HTTP2 LWS_WITH_SERVER LWS_WITH_EXTENSIONS LWS_WITH_ZLIB
        LWS_WITH_MINIMAL_EXAMPLES LWS_WITH_SECURE_STREAMS LWS_WITH_GIT)
    set(${option} OFF CACHE BOOL "" FORCE)
endforeach()
set(LWS_WITH_STATIC ON CACHE BOOL "" FORCE)
set(LWS_WITH_SSL ON CACHE BOOL "" FORCE)
FetchContent_Declare(panel_websockets
    URL https://codeload.github.com/warmcat/libwebsockets/tar.gz/refs/tags/v4.3.5
    URL_HASH SHA256=87f99ad32803ed325fceac5327aae1f5c1b417d54ee61ad36cffc8df5f5ab276)
# CMake 4 dropped policy compatibility with the older libwebsockets minimum.
if(CMAKE_VERSION VERSION_GREATER_EQUAL 4 AND NOT DEFINED CMAKE_POLICY_VERSION_MINIMUM)
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
endif()
FetchContent_MakeAvailable(panel_websockets)
add_library(heisha_relay STATIC panel_relay.c ../../../main/relay/panel_relay_snapshot.c ../../../main/relay/panel_remote.c)
set_target_properties(heisha_relay PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
target_include_directories(heisha_relay PUBLIC . ../../../main/relay PRIVATE ../../../main)
target_link_libraries(heisha_relay PUBLIC websockets heisha_settings Threads::Threads)
target_compile_options(heisha_relay PRIVATE -Wall -Wextra -Werror)

include("${CMAKE_CURRENT_LIST_DIR}/../../../cmake/noise.cmake")
add_library(heisha_noise_api SHARED ../../../main/relay/heisha_noise.c)
target_include_directories(heisha_noise_api PUBLIC ../../../main/relay)
target_link_libraries(heisha_noise_api PUBLIC noise_c)

target_link_libraries(heisha_relay PUBLIC heisha_noise_api)

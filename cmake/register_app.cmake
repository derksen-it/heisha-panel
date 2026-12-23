# Shared application sources; each board supplies its own IDF project/BSP.
get_filename_component(heisha_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(heisha_main "${heisha_root}/main")
set(heisha_sources "${heisha_main}/main.c" "${heisha_main}/panel_wifi.c" "${heisha_main}/panel_gui.c" "${heisha_main}/panel_mqtt.c" "${heisha_main}/panel_mqtt_broker.c" "${heisha_main}/panel_heishamon.c")
list(APPEND heisha_sources "${heisha_main}/panel_control.c" "${heisha_main}/panel_master.c")
list(APPEND heisha_sources "${heisha_main}/panel_mqtt_service.c" "${heisha_main}/panel_mqtt_client_esp.c")
set(heisha_requires esp_wifi esp_netif esp_event esp_timer nvs_flash esp_system esp_hw_support mosquitto pthread)
list(APPEND heisha_sources "${heisha_main}/panel_settings.c" "${heisha_main}/panel_schedule.c" "${heisha_main}/panel_settings_esp.c")
list(APPEND heisha_requires esp_http_client mqtt)
list(APPEND heisha_sources "${heisha_main}/panel_switchbot.c" "${heisha_main}/panel_ble.c")
list(APPEND heisha_requires bt)
if(IDF_TARGET STREQUAL "esp32p4")
    list(APPEND heisha_requires esp_hosted)
endif()
list(APPEND heisha_sources "${heisha_main}/relay/heisha_noise.c" "${heisha_main}/relay/panel_remote.c"
    "${heisha_main}/relay/panel_remote_esp.c" "${heisha_main}/relay/panel_relay_snapshot.c")
list(APPEND heisha_requires esp_websocket_client noise-c)
set(heisha_embedded "")
if(IDF_TARGET STREQUAL "esp32s3")
    list(APPEND heisha_sources "${heisha_main}/panel_display_diag.c")
    list(APPEND heisha_requires esp_lcd esp_driver_dma)
endif()

if(IDF_TARGET STREQUAL "esp32p4" OR IDF_TARGET STREQUAL "esp32s3")
    list(APPEND heisha_sources "${heisha_main}/panel_ota.c" "${heisha_main}/ota_upload.c" "${heisha_main}/panel_history.c" "${heisha_main}/panel_memory.c" "${heisha_main}/panel_screenshot.c")
    list(APPEND heisha_requires app_update esp_app_format esp_http_server esp_partition esp_rom)
    list(APPEND heisha_embedded "${heisha_main}/ota.html" "${heisha_main}/graphs.html")
else()
    message(FATAL_ERROR "Heisha Panel supports only ESP32-P4 and ESP32-S3.")
endif()

idf_component_register(
    SRCS ${heisha_sources}
    INCLUDE_DIRS "${heisha_main}" "${heisha_main}/relay"
    PRIV_REQUIRES ${heisha_requires}
    EMBED_TXTFILES ${heisha_embedded}
)

if(IDF_TARGET STREQUAL "esp32s3")
    # Only the RGB driver calls through this shim. Other DMA users are unrelated.
    idf_component_get_property(lcd_lib esp_lcd COMPONENT_LIB)
    idf_component_get_property(lcd_dir esp_lcd COMPONENT_DIR)
    set_property(SOURCE "${lcd_dir}/rgb/esp_lcd_panel_rgb.c" TARGET_DIRECTORY ${lcd_lib}
        APPEND PROPERTY COMPILE_DEFINITIONS gdma_reset=panel_display_dma_reset)
    target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_lcd_rgb_panel_register_event_callbacks")
endif()

# Both board Kconfig files include this shared file via rsource. Track it
# explicitly so incremental builds regenerate sdkconfig after shared edits.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${heisha_main}/Kconfig.projbuild")

if(IDF_TARGET STREQUAL "esp32p4")
    # Read the C6 capabilities from the pinned ESP-Hosted transport before starting NimBLE.
    idf_component_get_property(hosted_dir espressif__esp_hosted COMPONENT_DIR)
    target_include_directories(${COMPONENT_LIB} PRIVATE
        "${hosted_dir}/host/mcu/eh_host_mcu_transport/include"
        "${hosted_dir}/common/eh_common/include")
endif()

# Extend the pinned broker port through its existing tick hook, without editing
# generated managed components. All publishing stays on the broker thread.
idf_component_get_property(heisha_mosquitto_lib espressif__mosquitto COMPONENT_LIB)
idf_component_get_property(heisha_mosquitto_dir espressif__mosquitto COMPONENT_DIR)
target_sources(${heisha_mosquitto_lib} PRIVATE
    "${heisha_mosquitto_dir}/mosquitto/src/plugin_public.c"
    "${heisha_main}/panel_mqtt_tick.c")
target_include_directories(${heisha_mosquitto_lib} PRIVATE "${heisha_main}")
target_link_options(${heisha_mosquitto_lib} INTERFACE "-Wl,--wrap=plugin__handle_tick")
# Avoid the accessor also supplied by port/config.c.
set_source_files_properties("${heisha_mosquitto_dir}/mosquitto/src/plugin_public.c"
    TARGET_DIRECTORY ${heisha_mosquitto_lib}
    PROPERTIES COMPILE_DEFINITIONS mosquitto_client_username=heisha_unused_plugin_username)

# Keep the maintained cryptographic sources intact; enable standard identity
# handshakes in addition to the package's smaller PSK-only build configuration.
idf_component_get_property(heisha_noise_lib esphome__noise-c COMPONENT_LIB)
get_target_property(heisha_noise_definitions ${heisha_noise_lib} COMPILE_DEFINITIONS)
list(REMOVE_ITEM heisha_noise_definitions NOISE_USE_PROTOCOL_NAME_TABLE=0)
set_property(TARGET ${heisha_noise_lib} PROPERTY COMPILE_DEFINITIONS ${heisha_noise_definitions} NOISE_USE_PROTOCOL_NAME_TABLE=1 NOISE_USE_CUSTOM_RAND=0)

#pragma once
#include <stdbool.h>
#include <stddef.h>

/* ESP32 startup only. Returns the verified removal count, or -1 on failure. */
int panel_settings_cleanup_nvs(void);

bool panel_settings_storage_load(char *host, size_t capacity);
bool panel_settings_storage_save(const char *host);
bool panel_settings_network_ready(void);
/* GET only, no redirects; return HTTP status or 0 on transport/size/cancel error. */
int panel_settings_http_get(const char *host, const char *path, char *body, size_t capacity);
bool panel_settings_cancelled(void);

bool panel_settings_ble_load(char *value, size_t capacity);
bool panel_settings_ble_save(const char *value);
bool panel_settings_room_load(char *topic, size_t capacity);
bool panel_settings_room_save(const char *topic);

bool panel_settings_target_load(char *value, size_t capacity);
bool panel_settings_target_save(const char *value);

bool panel_settings_listen_load(char *topic, size_t capacity);
bool panel_settings_listen_save(const char *topic);
bool panel_settings_mqtt_load(char *value, size_t capacity);
bool panel_settings_mqtt_save(const char *value);

bool panel_settings_dhw_load(char *value, size_t capacity);
bool panel_settings_dhw_save(const char *value);

bool panel_settings_tank_load(char *value, size_t capacity);
bool panel_settings_tank_save(const char *value);

bool panel_settings_powerful_load(char *value, size_t capacity);
bool panel_settings_powerful_save(const char *value);

bool panel_settings_powerful_stop_load(char *value, size_t capacity);
bool panel_settings_powerful_stop_save(const char *value);
bool panel_settings_cv_step_load(bool up, char *value, size_t capacity);
bool panel_settings_cv_step_save(bool up, const char *value);

bool panel_settings_powerful_start_on_load(char *value, size_t capacity);
bool panel_settings_powerful_start_on_save(const char *value);

bool panel_settings_powerful_stop_on_load(char *value, size_t capacity);
bool panel_settings_powerful_stop_on_save(const char *value);

bool panel_settings_schedule_load(char *value, size_t capacity);
bool panel_settings_schedule_save(const char *value);
bool panel_settings_schedule_slot_load(char *value, size_t capacity);
bool panel_settings_schedule_slot_save(const char *value);
bool panel_settings_tank_schedule_load(char *value, size_t capacity);
bool panel_settings_tank_schedule_save(const char *value);
bool panel_settings_tank_slot_load(char *value, size_t capacity);
bool panel_settings_tank_slot_save(const char *value);
bool panel_settings_curve_auto_load(char *value, size_t capacity);
bool panel_settings_curve_auto_save(const char *value);

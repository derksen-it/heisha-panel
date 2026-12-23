#include "panel_settings_platform.h"
#include "panel_wifi.h"
#include "panel_time.h"
#include "esp_http_client.h"
#include "nvs.h"
#include "nvs_flash.h"
#include <stdio.h>
#include <string.h>

static const char *const obsolete[] = {
    "curve_offsets", "cv_margin", "flow_min", "cv_offsets",
    "cv_max", "cv_step_up", "cv_step_down"
};

static int obsolete_count(void)
{
    nvs_handle_t handle;
    esp_err_t result = nvs_open("panel_settings", NVS_READONLY, &handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) return 0;
    if (result != ESP_OK) return -1;
    int count = 0;
    for (size_t i = 0; i < sizeof(obsolete) / sizeof(*obsolete); ++i) {
        result = nvs_find_key(handle, obsolete[i], NULL);
        if (result == ESP_OK) ++count;
        else if (result != ESP_ERR_NVS_NOT_FOUND) {
            count = -1;
            break;
        }
    }
    nvs_close(handle);
    return count;
}

int panel_settings_cleanup_nvs(void)
{
    if (nvs_flash_init() != ESP_OK) return -1;
    // Never create a namespace or write flash on clean boots.
    int count = obsolete_count();
    if (count <= 0) return count;
    nvs_handle_t handle;
    if (nvs_open("panel_settings", NVS_READWRITE, &handle) != ESP_OK) return -1;
    for (size_t i = 0; i < sizeof(obsolete) / sizeof(*obsolete); ++i) {
        esp_err_t result = nvs_erase_key(handle, obsolete[i]);
        if (result != ESP_OK && result != ESP_ERR_NVS_NOT_FOUND) {
            nvs_close(handle);
            return -1;
        }
    }
    esp_err_t result = nvs_commit(handle);
    nvs_close(handle);
    return result == ESP_OK && obsolete_count() == 0 ? count : -1;
}

static bool storage_load(char *host, size_t capacity, const char *key)
{
    if (!host || !capacity) return false;
    host[0] = 0;
    if (nvs_flash_init() != ESP_OK) return false; // Never erase existing NVS.
    nvs_handle_t handle;
    esp_err_t result = nvs_open("panel_settings", NVS_READONLY, &handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) return true;
    if (result != ESP_OK) return false;
    size_t length = capacity;
    result = nvs_get_str(handle, key, host, &length);
    nvs_close(handle);
    if (result == ESP_ERR_NVS_NOT_FOUND) return true;
    bool valid = result == ESP_OK && length > 0 && length <= capacity &&
                 host[length - 1] == 0 && !memchr(host, 0, length - 1) &&
                 !memchr(host, '\r', length - 1) && !memchr(host, '\n', length - 1);
    if (!valid) host[0] = 0;
    return valid;
}

static bool storage_save(const char *host, const char *key)
{
    if (nvs_flash_init() != ESP_OK) return false;
    nvs_handle_t handle;
    if (nvs_open("panel_settings", NVS_READWRITE, &handle) != ESP_OK) return false;
    esp_err_t result = nvs_set_str(handle, key, host);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result == ESP_OK;
}

bool panel_settings_storage_load(char *host, size_t capacity) { return storage_load(host, capacity, "heishamon"); }
bool panel_settings_storage_save(const char *host) { return storage_save(host, "heishamon"); }
bool panel_settings_ble_load(char *value, size_t capacity) { return storage_load(value, capacity, "ble_share"); }
bool panel_settings_ble_save(const char *value) { return storage_save(value, "ble_share"); }
bool panel_settings_room_load(char *topic, size_t capacity) { return storage_load(topic, capacity, "room_sensor"); }
bool panel_settings_room_save(const char *topic) { return storage_save(topic, "room_sensor"); }

bool panel_settings_target_load(char *value, size_t capacity) { return storage_load(value, capacity, "room_target"); }
bool panel_settings_target_save(const char *value) { return storage_save(value, "room_target"); }

bool panel_settings_listen_load(char *topic, size_t capacity) { return storage_load(topic, capacity, "target_topic"); }
bool panel_settings_listen_save(const char *topic) { return storage_save(topic, "target_topic"); }
bool panel_settings_mqtt_load(char *value, size_t capacity) { return storage_load(value, capacity, "mqtt"); }
bool panel_settings_mqtt_save(const char *value) { return storage_save(value, "mqtt"); }

bool panel_settings_dhw_load(char *value, size_t capacity) { return storage_load(value, capacity, "dhw_delay"); }
bool panel_settings_dhw_save(const char *value) { return storage_save(value, "dhw_delay"); }

bool panel_settings_tank_load(char *value, size_t capacity) { return storage_load(value, capacity, "tank_target"); }
bool panel_settings_tank_save(const char *value) { return storage_save(value, "tank_target"); }

bool panel_settings_powerful_load(char *value, size_t capacity) { return storage_load(value, capacity, "powerful_delta"); }
bool panel_settings_powerful_save(const char *value) { return storage_save(value, "powerful_delta"); }

bool panel_settings_powerful_stop_load(char *value, size_t capacity) { return storage_load(value, capacity, "powerful_stop"); }
bool panel_settings_powerful_stop_save(const char *value) { return storage_save(value, "powerful_stop"); }
bool panel_settings_cv_step_load(bool up, char *value, size_t capacity)
{
    return storage_load(value, capacity, up ? "cv_up_minutes" : "cv_down_minutes");
}
bool panel_settings_cv_step_save(bool up, const char *value)
{
    return storage_save(value, up ? "cv_up_minutes" : "cv_down_minutes");
}

bool panel_settings_powerful_start_on_load(char *value, size_t capacity) { return storage_load(value, capacity, "pwr_start_on"); }
bool panel_settings_powerful_start_on_save(const char *value) { return storage_save(value, "pwr_start_on"); }

bool panel_settings_powerful_stop_on_load(char *value, size_t capacity) { return storage_load(value, capacity, "pwr_stop_on"); }
bool panel_settings_powerful_stop_on_save(const char *value) { return storage_save(value, "pwr_stop_on"); }

bool panel_settings_schedule_load(char *value, size_t capacity) { return storage_load(value, capacity, "schedule"); }
bool panel_settings_schedule_save(const char *value) { return storage_save(value, "schedule"); }
bool panel_settings_schedule_slot_load(char *value, size_t capacity) { return storage_load(value, capacity, "schedule_slot"); }
bool panel_settings_schedule_slot_save(const char *value) { return storage_save(value, "schedule_slot"); }
bool panel_settings_tank_schedule_load(char *value, size_t capacity) { return storage_load(value, capacity, "tank_schedule"); }
bool panel_settings_tank_schedule_save(const char *value) { return storage_save(value, "tank_schedule"); }
bool panel_settings_tank_slot_load(char *value, size_t capacity) { return storage_load(value, capacity, "tank_slot"); }
bool panel_settings_tank_slot_save(const char *value) { return storage_save(value, "tank_slot"); }
bool panel_settings_curve_auto_load(char *value, size_t capacity) { return storage_load(value, capacity, "curve_auto"); }
bool panel_settings_curve_auto_save(const char *value) { return storage_save(value, "curve_auto"); }



bool panel_settings_network_ready(void) { return panel_wifi_state() == PANEL_WIFI_CONNECTED; }

int panel_settings_http_get(const char *host, const char *path, char *body, size_t capacity)
{
    if (!capacity || panel_settings_cancelled()) return 0;
    char url[256];
    snprintf(url, sizeof(url), "http://%s%s", host, path);
    esp_http_client_config_t config = {.url = url, .timeout_ms = 3000,
                                       .disable_auto_redirect = true, .max_redirection_count = 0};
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return 0;
    int status = 0;
    size_t length = 0;
    body[0] = 0;
    uint64_t deadline = panel_now_ms() + 4000;
    if (esp_http_client_open(client, 0) != ESP_OK) goto done;
    int64_t expected = esp_http_client_fetch_headers(client);
    if (expected < 0 || expected >= (int64_t)capacity) goto done;
    while (!panel_settings_cancelled() && panel_now_ms() < deadline) {
        int count = esp_http_client_read(client, body + length, (int)(capacity - length - 1));
        if (count < 0 || (count > 0 && memchr(body + length, 0, (size_t)count))) goto done;
        length += count;
        body[length] = 0;
        if (esp_http_client_is_complete_data_received(client)) {
            status = esp_http_client_get_status_code(client);
            break;
        }
        if (!count || length == capacity - 1) goto done;
    }
done:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return status;
}

/* Private remote access identities are local-only and never MQTT preferences. */
bool panel_settings_relay_load(char *value, size_t capacity) { return storage_load(value, capacity, "relay"); }
bool panel_settings_relay_save(const char *value) { return storage_save(value, "relay"); }

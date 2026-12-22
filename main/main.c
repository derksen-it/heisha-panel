// Shared thermostat interface, MQTT and OTA on both firmware profiles.
#include <stdlib.h>
#include <time.h>
#include "panel_psram.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_err.h"
#include "lvgl.h"
#include "bsp/esp-bsp.h"
#include "bsp/display.h"
#include "panel_gui.h"
#include "panel_heishamon.h"
#include "panel_wifi.h"
#include "panel_switchbot.h"
#include "panel_mqtt.h"
#include "panel_settings.h"
#include "panel_settings_platform.h"
#if CONFIG_HEISHA_OTA_ENABLED
#include "panel_ota.h"

static void gui_heartbeat(lv_timer_t *timer)
{
    (void)timer;
    panel_ota_gui_heartbeat();
}
#endif

void app_main(void)
{
    if (!panel_heishamon_configure(CONFIG_HEISHA_HEISHAMON_PREFIX,
                                   (uint64_t)CONFIG_HEISHA_HEISHAMON_STALE_SECONDS * 1000)) {
        ESP_LOGE("main", "Invalid HeishaMon settings; using default prefix and expiry");
    }
    setenv("TZ", "CET-1CEST,M3.5.0/2,M10.5.0/3", 1);
    tzset();
    int removed = panel_settings_cleanup_nvs();
    if (removed < 0) ESP_LOGW("main", "Could not verify removal of obsolete NVS settings");
    else ESP_LOGI("main", "Removed %d obsolete NVS settings", removed);
    panel_settings_init();
#ifdef CONFIG_HEISHA_S3_EXTERNAL_STACKS
    bsp_display_cfg_t display = {.lvgl_port_cfg = ESP_LVGL_PORT_INIT_CONFIG()};
    display.lvgl_port_cfg.task_stack_caps = PANEL_STACK_CAPS;
    ESP_ERROR_CHECK(bsp_display_start_with_config(&display) != NULL ? ESP_OK : ESP_FAIL);
#else
    ESP_ERROR_CHECK(bsp_display_start() != NULL ? ESP_OK : ESP_FAIL);
#endif
    ESP_ERROR_CHECK(bsp_display_backlight_on());
    ESP_ERROR_CHECK(bsp_display_brightness_set(50));

    ESP_ERROR_CHECK(bsp_display_lock(0) ? ESP_OK : ESP_ERR_TIMEOUT);

    ESP_ERROR_CHECK(panel_wifi_start());
    panel_gui_start();

#if CONFIG_HEISHA_OTA_ENABLED
    ESP_ERROR_CHECK(lv_timer_create(gui_heartbeat, 1000, NULL) != NULL ? ESP_OK : ESP_ERR_NO_MEM);
#endif
    bsp_display_unlock();
    panel_switchbot_start();

    if (!panel_settings_start()) ESP_LOGE("main", "HeishaMon settings worker could not start");
    esp_err_t mqtt_result = panel_mqtt_start();
    if (mqtt_result != ESP_OK) {
        ESP_LOGE("main", "MQTT broker task could not start: %s", esp_err_to_name(mqtt_result));
    }
#if CONFIG_HEISHA_OTA_ENABLED
    ESP_ERROR_CHECK(panel_ota_start(removed));
#endif
    ESP_LOGI("panel_memory", "task=main stack_min_free=%zu bytes",
             uxTaskGetStackHighWaterMark(NULL) * sizeof(StackType_t));
}

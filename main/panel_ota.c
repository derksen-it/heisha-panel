#include "panel_ota.h"
#include "panel_history.h"
#include "panel_screenshot.h"
#include "panel_remote.h"
#include "bsp/esp-bsp.h"
#include "panel_wifi.h"
#include "ota_upload.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "panel_memory.h"
#if CONFIG_IDF_TARGET_ESP32S3
#include "panel_display_diag.h"
#endif

#if CONFIG_IDF_TARGET_ESP32S3
#define PANEL_OTA_CHIP_ID ESP_CHIP_ID_ESP32S3
#define PANEL_OTA_FILENAME "heisha_panel_s3.bin"
#elif CONFIG_IDF_TARGET_ESP32P4
#define PANEL_OTA_CHIP_ID ESP_CHIP_ID_ESP32P4
#define PANEL_OTA_FILENAME "heisha_panel_p4.bin"
#else
#error "OTA is supported only on the ESP32-P4 and ESP32-S3 profiles"
#endif


static const char *TAG = "panel_ota";
static atomic_uint gui_ticks;
static atomic_bool upload_ready;
static atomic_bool reboot_pending;
static atomic_bool supervisor_started;
static int nvs_removed;  // Verified at startup, -1 if cleanup failed.
extern const char graphs_page[] asm("_binary_graphs_html_start");
extern const char ota_page[] asm("_binary_ota_html_start");

typedef struct {
    httpd_req_t *request;
    const esp_partition_t *target;
    esp_ota_handle_t handle;
} upload_context_t;

void panel_ota_gui_heartbeat(void)
{
    atomic_fetch_add(&gui_ticks, 1);
}

static bool pending_verification(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    return running && esp_ota_get_state_partition(running, &state) == ESP_OK &&
           state == ESP_OTA_IMG_PENDING_VERIFY;
}

static void startup_failed(esp_err_t error)
{
    ESP_LOGE(TAG, "Startup checks failed: %s", esp_err_to_name(error));
    if (pending_verification()) {
        // On an OTA boot this reboots into the previous working slot, if available.
        esp_err_t rollback = esp_ota_mark_app_invalid_rollback_and_reboot();
        ESP_LOGE(TAG, "Rollback unavailable: %s; USB recovery required", esp_err_to_name(rollback));
    }
}

static esp_err_t reply(httpd_req_t *request, const char *status, const char *message)
{
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "Connection", "close");
    httpd_resp_sendstr(request, message);
    // Close the socket, including any unread upload body on an error path.
    return ESP_FAIL;
}

static esp_err_t page_get(httpd_req_t *request)
{
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(request, "Content-Security-Policy",
                       "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
                       "connect-src 'self'; base-uri 'none'; form-action 'none'; frame-ancestors 'none'");
    return httpd_resp_sendstr(request, request->user_ctx);
}

static esp_err_t status_get(httpd_req_t *request)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    // Keep compile-time version strings safe in the small JSON status response.
    char version[33] = {0};
    const char *original = esp_app_get_description()->version;
    for (size_t i = 0; i < sizeof(version) - 1 && original[i]; ++i) {
        const unsigned char value = original[i];
        version[i] = value >= 32 && value < 127 && value != '"' && value != '\\' ? value : '_';
    }
    panel_remote_view_t remote;
    panel_remote_view(&remote);
    unsigned paired = 0;
    for (unsigned i = 0; i < PANEL_REMOTE_PHONES; ++i) paired += remote.paired[i];
    char response[384];
    snprintf(response, sizeof(response),
             "{\"version\":\"%s\",\"slot\":\"%s\",\"capacity\":%lu,\"firmware\":\"%s\",\"nvs_removed\":%d,\"ready\":%s,\"remote\":{\"enabled\":%s,\"connected\":%s,\"paired\":%u,\"sessions\":%u}}",
             version, running ? running->label : "unknown",
             (unsigned long)(next ? next->size : 0), PANEL_OTA_FILENAME, nvs_removed,
             atomic_load(&upload_ready) && !atomic_load(&reboot_pending) ? "true" : "false",
             remote.enabled ? "true" : "false", remote.connected ? "true" : "false", paired, remote.sessions);
    httpd_resp_set_type(request, "application/json");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    return httpd_resp_sendstr(request, response);
}

static uint64_t now_ms(void *context)
{
    (void)context;
    return (uint64_t)esp_timer_get_time() / 1000;
}

static int receive_chunk(void *context, void *buffer, size_t size)
{
    return httpd_req_recv(((upload_context_t *)context)->request, buffer, size);
}

static bool validate_header(void *context, const void *buffer)
{
    (void)context;
    esp_image_header_t header;
    esp_app_desc_t description;
    memcpy(&header, buffer, sizeof(header));
    memcpy(&description, (const uint8_t *)buffer + sizeof(header) + sizeof(esp_image_segment_header_t),
           sizeof(description));
    if (header.magic != ESP_IMAGE_HEADER_MAGIC || header.chip_id != PANEL_OTA_CHIP_ID ||
        header.hash_appended != 1 || description.magic_word != ESP_APP_DESC_MAGIC_WORD ||
        strncmp(description.project_name, esp_app_get_description()->project_name,
                sizeof(description.project_name)) != 0) {
        return false;
    }
    ESP_LOGI(TAG, "Received Heisha Panel version: %.32s", description.version);
    return true;
}

static bool begin_image(void *context, size_t size)
{
    upload_context_t *upload = context;
    const esp_err_t result = esp_ota_begin(upload->target, size, &upload->handle);
    if (result != ESP_OK) ESP_LOGE(TAG, "OTA begin: %s", esp_err_to_name(result));
    return result == ESP_OK;
}

static bool write_image(void *context, const void *buffer, size_t size)
{
    upload_context_t *upload = context;
    return esp_ota_write(upload->handle, buffer, size) == ESP_OK;
}

static bool finish_image(void *context)
{
    upload_context_t *upload = context;
    const esp_err_t result = esp_ota_end(upload->handle);
    if (result != ESP_OK) ESP_LOGE(TAG, "OTA verification: %s", esp_err_to_name(result));
    return result == ESP_OK;
}

static void abort_image(void *context)
{
    upload_context_t *upload = context;
    esp_ota_abort(upload->handle);
}

static bool select_image(void *context)
{
    upload_context_t *upload = context;
    return esp_ota_set_boot_partition(upload->target) == ESP_OK;
}

static esp_err_t update_post(httpd_req_t *request)
{
    if (!atomic_load(&upload_ready) || atomic_load(&reboot_pending) || pending_verification()) {
        return reply(request, "409 Conflict", "Startup checks or a restart are still in progress. Try again later.");
    }
    char content_type[40];
    if (httpd_req_get_hdr_value_str(request, "Content-Type", content_type, sizeof(content_type)) != ESP_OK ||
        strcmp(content_type, "application/octet-stream") != 0) {
        return reply(request, "415 Unsupported Media Type", "Upload only the raw application .bin file for this panel.");
    }
    upload_context_t upload = {
        .request = request,
        .target = esp_ota_get_next_update_partition(NULL),
    };
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!upload.target || !running || upload.target->address == running->address) {
        return reply(request, "503 Service Unavailable", "No inactive OTA firmware slot is available.");
    }
    const ota_upload_io_t io = {
        .context = &upload,
        .header_size = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t),
        .deadline_ms = now_ms(NULL) + 120000,
        .now_ms = now_ms, .receive = receive_chunk, .validate = validate_header,
        .begin = begin_image, .write = write_image, .finish = finish_image,
        .abort = abort_image, .select_boot = select_image,
    };
    const ota_upload_result_t result = ota_upload_run(request->content_len, upload.target->size, &io);
    switch (result) {
    case OTA_UPLOAD_OK:
        atomic_store(&reboot_pending, true);
        atomic_store(&upload_ready, false);
        httpd_resp_set_status(request, "202 Accepted");
        httpd_resp_set_type(request, "text/plain; charset=utf-8");
        httpd_resp_set_hdr(request, "Cache-Control", "no-store");
        return httpd_resp_sendstr(request, "Firmware verified and saved. The panel is restarting.");
    case OTA_UPLOAD_SIZE:
        return reply(request, "413 Content Too Large", "Invalid file size; use the capacity reported by /api/status.");
    case OTA_UPLOAD_HEADER:
        return reply(request, "400 Bad Request", "The application must match this panel's chip and project and include SHA-256.");
    case OTA_UPLOAD_RECEIVE:
    case OTA_UPLOAD_EXPIRED:
        return reply(request, "408 Request Timeout", "Upload interrupted or too slow. The active firmware has been preserved.");
    case OTA_UPLOAD_VERIFY:
        return reply(request, "400 Bad Request", "Firmware validation failed. The active firmware has been preserved.");
    default:
        return reply(request, "500 Internal Server Error", "Saving or selecting the firmware failed. Restart the panel and check the logs.");
    }
}

static bool screenshot_send(void *context, const void *data, size_t size)
{
    return httpd_resp_send_chunk(context, data, size) == ESP_OK;
}
static esp_err_t screenshot_get(httpd_req_t *request)
{
    if (!bsp_display_lock(1000))
        return reply(request, "503 Service Unavailable", "Display busy. Try again.");
    panel_screenshot_t image;
    bool captured = panel_screenshot_capture(&image);
    bsp_display_unlock();
    if (!captured)
        return reply(request, "503 Service Unavailable", "Screenshot unavailable or insufficient memory.");
    httpd_resp_set_type(request, "image/bmp");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(request, "Content-Disposition", "inline; filename=heisha-panel.bmp");
    bool sent = panel_screenshot_write(&image, screenshot_send, request);
    panel_screenshot_free(&image);
    return sent ? httpd_resp_send_chunk(request, NULL, 0) : ESP_FAIL;
}

static esp_err_t start_server(httpd_handle_t *server)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 12288;
    config.max_req_hdr_len = 2048;
    config.max_open_sockets = 3;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 15;
    config.send_wait_timeout = 10;
    esp_err_t result = httpd_start(server, &config);
    if (result != ESP_OK) return result;
    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = page_get, .user_ctx = (void *)graphs_page},
        {.uri = "/update", .method = HTTP_GET, .handler = page_get, .user_ctx = (void *)ota_page},
        {.uri = "/api/history", .method = HTTP_GET, .handler = panel_history_get},
        {.uri = "/api/live", .method = HTTP_GET, .handler = panel_live_get},
        {.uri = "/api/screenshot", .method = HTTP_GET, .handler = screenshot_get},
        {.uri = "/api/status", .method = HTTP_GET, .handler = status_get},
        {.uri = "/api/update", .method = HTTP_POST, .handler = update_post},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        result = httpd_register_uri_handler(*server, &routes[i]);
        if (result != ESP_OK) {
            httpd_stop(*server);
            *server = NULL;
            return result;
        }
    }
    return ESP_OK;
}

static void supervisor(void *argument)
{
    (void)argument;
    httpd_handle_t server = NULL;
    esp_err_t result = ESP_OK;
    const uint64_t started = now_ms(NULL);
    uint64_t last_gui = started, next_notice = started + 60000;
    unsigned previous_ticks = atomic_load(&gui_ticks);
    uint64_t next_memory_log = 0;
    panel_history_init();
    bool boot_confirmed = false;
    for (;;) {
        const uint64_t now = now_ms(NULL);
        const panel_wifi_state_t wifi = panel_wifi_state();
        if (atomic_load(&reboot_pending)) {
            vTaskDelay(pdMS_TO_TICKS(1500));
            esp_restart();
        }
        if (wifi == PANEL_WIFI_FAILED) {
            result = ESP_FAIL;
            goto failed;
        }
        if (!server && (wifi == PANEL_WIFI_CONNECTING || wifi == PANEL_WIFI_CONNECTED)) {
            result = start_server(&server);
            if (result != ESP_OK) goto failed;
            if (boot_confirmed) atomic_store(&upload_ready, true);
        }
        const unsigned current_ticks = atomic_load(&gui_ticks);
        if (current_ticks != previous_ticks) {
            last_gui = now;
            previous_ticks = current_ticks;
        }
        if (!boot_confirmed && now - started >= 30000 && current_ticks > 0 && now - last_gui < 5000 &&
            (wifi == PANEL_WIFI_CONNECTED ||
             (wifi == PANEL_WIFI_SETUP && !pending_verification()))) {
            if (pending_verification()) {
                result = esp_ota_mark_app_valid_cancel_rollback();
                if (result != ESP_OK) goto failed;
            }
            boot_confirmed = true;
            atomic_store(&upload_ready, server != NULL);
            ESP_LOGI(TAG, "Startup checks passed; firmware confirmed");
            panel_memory_start();
        }
        if (!boot_confirmed && now - started >= 60000 && (current_ticks == 0 || now - last_gui > 15000)) {
            result = ESP_ERR_TIMEOUT;
            ESP_LOGE(TAG, "No recent GUI heartbeat");
            goto failed;
        }
        if (!boot_confirmed && now >= next_notice) {
            ESP_LOGW(TAG, "Firmware not yet confirmed; waiting for GUI/Wi-Fi. A reset will roll back pending OTA firmware.");
            next_notice = now + 60000;
        }
#if CONFIG_IDF_TARGET_ESP32S3
        panel_display_diag_poll(now);
        panel_memory_poll_stacks();
#endif
        if (boot_confirmed && now >= next_memory_log) {
            panel_memory_log();
            next_memory_log = now + 60000;
        }
        if (boot_confirmed && atomic_load(&upload_ready)) panel_history_tick(now);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

failed:
    atomic_store(&upload_ready, false);
    if (server) httpd_stop(server);
    startup_failed(result);
    atomic_store(&supervisor_started, false);
    vTaskDelete(NULL);
}

esp_err_t panel_ota_start(int removed)
{
    if (atomic_exchange(&supervisor_started, true)) return ESP_ERR_INVALID_STATE;
    nvs_removed = removed;
    if (xTaskCreate(supervisor, "panel_ota", 8192, NULL, 4, NULL) != pdPASS) {
        atomic_store(&supervisor_started, false);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

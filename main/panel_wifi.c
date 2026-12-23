#include "panel_psram.h"
#include "panel_wifi.h"

#include "panel_wifi_setup.h"
#include "nvs.h"
#include <stdio.h>
#include <stdatomic.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "panel_wifi";
static const EventBits_t RECONNECT = BIT0;
static EventGroupHandle_t events;
static atomic_int state = PANEL_WIFI_STARTING;
static atomic_bool started, clock_ready;
static atomic_uint sntp_start_ms;
static atomic_bool sntp_started;
#if CONFIG_IDF_TARGET_ESP32P4
#define SNTP_DELAY_MS 3000
#else
#define SNTP_DELAY_MS 0
#endif

static uint64_t now_ms(void)
{
    return (uint64_t)esp_timer_get_time() / 1000;
}

static void synchronized_time(struct timeval *now)
{
    (void)now;
    if (!atomic_exchange(&clock_ready, true)) {
        ESP_LOGI(TAG, "First NTP sync after %lu ms from IP acquisition",
                 (unsigned long)((uint32_t)now_ms() - sntp_start_ms));
    } else {
        ESP_LOGI(TAG, "NTP clock refreshed");
    }
}

bool panel_time_synchronized(void)
{
    return atomic_load(&clock_ready);
}

panel_wifi_state_t panel_wifi_state(void)
{
    return atomic_load(&state);
}

typedef struct {
    char ssid[33], password[65];
} credentials_t;

static credentials_t saved, request;
static panel_wifi_view_t view;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static const EventBits_t GOT_IP = BIT1, STOPPED = BIT2, LOST_IP = BIT3;

static bool valid_credentials(const char *ssid, const char *password)
{
    size_t length = strlen(password);
    if (!*ssid || strlen(ssid) > 32 || strpbrk(ssid, "\r\n") ||
        length < 8 || length > 64 || strpbrk(password, "\r\n")) return false;
    return length < 64 || strspn(password, "0123456789abcdefABCDEF") == 64;
}

static bool storage(credentials_t *credentials, bool write)
{
    nvs_handle_t handle;
    if (nvs_open("panel_settings", write ? NVS_READWRITE : NVS_READONLY, &handle) != ESP_OK)
        return false;
    size_t length = sizeof(*credentials);
    esp_err_t result;
    if (write) {
        result = nvs_set_blob(handle, "wifi", credentials, length);
        if (result == ESP_OK) result = nvs_commit(handle);
    } else {
        result = nvs_get_blob(handle, "wifi", credentials, &length);
    }
    nvs_close(handle);
    return result == ESP_OK && length == sizeof(*credentials) &&
           !credentials->ssid[32] && !credentials->password[64] &&
           valid_credentials(credentials->ssid, credentials->password);
}

void panel_wifi_snapshot(panel_wifi_view_t *out)
{
    portENTER_CRITICAL(&lock);
    *out = view;
    portEXIT_CRITICAL(&lock);
    out->unavailable = panel_wifi_state() == PANEL_WIFI_FAILED;
}

void panel_wifi_scan(void)
{
    portENTER_CRITICAL(&lock);
    if (!view.testing) view.scanning = true;
    portEXIT_CRITICAL(&lock);
}

bool panel_wifi_connect(const char *ssid, const char *password)
{
    if (!valid_credentials(ssid, password)) return false;
    portENTER_CRITICAL(&lock);
    bool ready = !view.testing && !view.scanning;
    if (ready) {
        strcpy(request.ssid, ssid);
        strcpy(request.password, password);
        view.testing = true;
        view.failed = view.save_failed = false;
    }
    portEXIT_CRITICAL(&lock);
    return ready;
}

static void scan_networks(void)
{
    static PANEL_EXTERNAL_BSS wifi_ap_record_t records[32];
    uint16_t count = sizeof(records) / sizeof(records[0]);
    esp_err_t result = esp_wifi_scan_start(NULL, true);
    if (result == ESP_OK) {
        result = esp_wifi_scan_get_ap_records(&count, records);
        if (result != ESP_OK) esp_wifi_clear_ap_list();
    }
    panel_wifi_network_t networks[PANEL_WIFI_NETWORKS] = {0};
    unsigned used = 0;
    // IDF returns strongest first. Show one row per supported network.
    for (unsigned i = 0; result == ESP_OK && i < count && used < PANEL_WIFI_NETWORKS; ++i) {
        const wifi_ap_record_t *ap = &records[i];
        const char *name = (const char *)ap->ssid;
        if (!*name || ap->ssid[32] || strpbrk(name, "\r\n")) continue;
        if (ap->authmode != WIFI_AUTH_WPA2_PSK && ap->authmode != WIFI_AUTH_WPA_WPA2_PSK &&
            ap->authmode != WIFI_AUTH_WPA3_PSK && ap->authmode != WIFI_AUTH_WPA2_WPA3_PSK) continue;
        unsigned j = 0;
        while (j < used && strcmp(networks[j].ssid, name)) ++j;
        if (j != used) continue;
        strcpy(networks[used].ssid, name);
        networks[used++].rssi = ap->rssi;
    }
    portENTER_CRITICAL(&lock);
    memcpy(view.networks, networks, sizeof(networks));
    view.count = used;
    view.scan_failed = result != ESP_OK;
    view.scanning = false;
    ++view.scan_id;
    portEXIT_CRITICAL(&lock);
}

static void start_sntp(void)
{
    // The S3 event handler and the retry worker must never initialize twice.
    if (atomic_exchange(&sntp_started, true)) return;
#if CONFIG_IDF_TARGET_ESP32P4 && CONFIG_LWIP_SNTP_MAX_SERVERS >= 3
    // Try Cloudflare and Google by address even when DNS is unavailable.
    static const char server[] = "162.159.200.1";
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(
        3, ESP_SNTP_SERVER_LIST(server, "216.239.35.0", "pool.ntp.org"));
#else
    static const char server[] = "pool.ntp.org";
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(server);
#endif
    config.sync_cb = synchronized_time;
    ESP_LOGI(TAG, "Starting SNTP client for %s", server);
    esp_err_t result = esp_netif_sntp_init(&config);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "SNTP init failed (%d), retrying while connected", result);
        atomic_store(&sntp_started, false);
    }
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_STOP) {
        xEventGroupSetBits(events, STOPPED);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        xEventGroupSetBits(events, RECONNECT);
    } else if ((base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) ||
               (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP && panel_wifi_state() == PANEL_WIFI_CONNECTED)) {
        xEventGroupClearBits(events, GOT_IP);
        portENTER_CRITICAL(&lock);
        view.ip[0] = 0;
        portEXIT_CRITICAL(&lock);
        atomic_store(&state, PANEL_WIFI_CONNECTING);
        if (base == IP_EVENT) {
            xEventGroupSetBits(events, LOST_IP);
        } else {
            xEventGroupClearBits(events, LOST_IP);
            xEventGroupSetBits(events, RECONNECT);
        }
        ESP_LOGW(TAG, "Wi-Fi connection or IP address lost, reconnecting");
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = data;
        if (!sntp_started) sntp_start_ms = (uint32_t)now_ms();
        ESP_LOGI(TAG, "IP address: " IPSTR, IP2STR(&event->ip_info.ip));
        esp_netif_dns_info_t dns;
        if (esp_netif_get_dns_info(event->esp_netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK &&
            dns.ip.type == ESP_IPADDR_TYPE_V4 && dns.ip.u_addr.ip4.addr) {
            ESP_LOGI(TAG, "Primary DNS server: " IPSTR, IP2STR(&dns.ip.u_addr.ip4));
        } else {
            ESP_LOGW(TAG, "No primary IPv4 DNS server reported at IP acquisition");
        }
        if (!sntp_started) {
#if SNTP_DELAY_MS
            ESP_LOGI(TAG, "Waiting %d ms before starting SNTP", SNTP_DELAY_MS);
#else
            start_sntp();
#endif
        } else {
            ESP_LOGI(TAG, "SNTP already running, clock %s", panel_time_synchronized() ? "synchronized" : "pending");
        }
        char ip[16];
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&event->ip_info.ip));
        portENTER_CRITICAL(&lock);
        strcpy(view.ip, ip);
        portEXIT_CRITICAL(&lock);
        xEventGroupClearBits(events, RECONNECT | LOST_IP);
        xEventGroupSetBits(events, GOT_IP);
        atomic_store(&state, PANEL_WIFI_CONNECTED);
#if CONFIG_HEISHA_OTA_ENABLED
        ESP_LOGI(TAG, "Update page: http://" IPSTR "/update", IP2STR(&event->ip_info.ip));
#endif
    }
}

static void reject_trial(void)
{
    portENTER_CRITICAL(&lock);
    view.failed = true;
    view.testing = false;
    portEXIT_CRITICAL(&lock);
}

static void wifi_task(void *argument)
{
    (void)argument;
    esp_netif_t *netif = NULL;
    esp_event_handler_instance_t wifi_handler = NULL, ip_handler = NULL;
    bool wifi_initialized = false, event_loop_created = false;
    esp_err_t result = esp_netif_init();
    if (result != ESP_OK) goto failed;
    result = esp_event_loop_create_default();
    if (result == ESP_OK) event_loop_created = true;
    else if (result != ESP_ERR_INVALID_STATE) goto failed;
    netif = esp_netif_create_default_wifi_sta();
    if (!netif) {result = ESP_ERR_NO_MEM; goto failed;}
    events = xEventGroupCreate();
    if (!events) {result = ESP_ERR_NO_MEM; goto failed;}
    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    result = esp_wifi_init(&init_config);
    if (result != ESP_OK) goto failed;
    wifi_initialized = true;
    result = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (result != ESP_OK) goto failed;
    result = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL, &wifi_handler);
    if (result != ESP_OK) goto failed;
    result = esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL, &ip_handler);
    if (result != ESP_OK) goto failed;
    result = esp_wifi_set_mode(WIFI_MODE_STA);
    if (result != ESP_OK) goto failed;

    credentials_t active = saved;
    bool running = false, apply = true, trial = false;
    uint64_t next_connect = 0, deadline = 0;
    uint64_t retry_sntp = 0;
    unsigned backoff_seconds = 5;
    for (;;) {
        portENTER_CRITICAL(&lock);
        bool scan = view.scanning;
        if (request.ssid[0]) {
            active = request;
            memset(&request, 0, sizeof(request));
            apply = trial = true;
        }
        portEXIT_CRITICAL(&lock);

        // An associated station without an IP needs a fresh DHCP cycle.
        if (xEventGroupGetBits(events) & LOST_IP) apply = true;
        if (apply) {
            // Drain the old station's events before trusting IP feedback for a new password.
            atomic_store(&state, PANEL_WIFI_STARTING);
            if (running) {
                xEventGroupClearBits(events, STOPPED);
                result = esp_wifi_stop();
                if (result != ESP_OK) goto failed;
                if (!(xEventGroupWaitBits(events, STOPPED, pdTRUE, pdFALSE, pdMS_TO_TICKS(5000)) & STOPPED)) {
                    result = ESP_ERR_TIMEOUT;
                    goto failed;
                }
            }
            running = false;
            xEventGroupClearBits(events, GOT_IP | RECONNECT | LOST_IP);
            portENTER_CRITICAL(&lock);
            view.ip[0] = 0;
            strcpy(view.ssid, active.ssid);
            portEXIT_CRITICAL(&lock);
            if (active.ssid[0]) {
                wifi_config_t config = {0};
                memcpy(config.sta.ssid, active.ssid, strlen(active.ssid));
                memcpy(config.sta.password, active.password, strlen(active.password));
                config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
                config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
                result = esp_wifi_set_config(WIFI_IF_STA, &config);
                if (result != ESP_OK) {
                    if (!trial) goto failed;
                    active = saved;
                    trial = false;
                    reject_trial();
                    continue;
                }
            }
            result = esp_wifi_start();
            if (result != ESP_OK) goto failed;
            running = true;
            apply = false;
            next_connect = 0;
            backoff_seconds = 5;
            if (trial) deadline = now_ms() + 30000;
            atomic_store(&state, active.ssid[0] ? PANEL_WIFI_CONNECTING : PANEL_WIFI_SETUP);
        }
        if (scan) {
            if (panel_wifi_state() == PANEL_WIFI_CONNECTING) {
                esp_wifi_disconnect();
                xEventGroupSetBits(events, RECONNECT);
            }
            scan_networks();
        }
        const uint64_t now = now_ms();
        EventBits_t bits = xEventGroupGetBits(events);
        if (bits & GOT_IP) {
            // The S3 tries immediately in the IP callback. Only failed
            // initialization needs a retry here. lwIP handles packet loss.
            const uint32_t delay = SNTP_DELAY_MS ? SNTP_DELAY_MS : 5000;
            if (!sntp_started && now >= retry_sntp) {
                uint32_t acquired = atomic_load(&sntp_start_ms);
                if ((uint32_t)now_ms() - acquired >= delay && panel_wifi_state() == PANEL_WIFI_CONNECTED) {
                    start_sntp();
                    retry_sntp = now + 5000;
                }
            }
            if (trial) {
                bool stored = storage(&active, true);
                if (stored) saved = active;
                portENTER_CRITICAL(&lock);
                view.save_failed = !stored;
                view.testing = false;
                portEXIT_CRITICAL(&lock);
                trial = false;
            }
            backoff_seconds = 5;
            next_connect = now;
        } else if (trial && now >= deadline) {
            active = saved;
            trial = false;
            apply = true;
            reject_trial();
            continue;
        } else if (active.ssid[0] && (bits & RECONNECT) && now >= next_connect) {
            xEventGroupClearBits(events, RECONNECT);
            result = esp_wifi_connect();
            if (result != ESP_OK) {
                ESP_LOGW(TAG, "Wi-Fi connection: %s", esp_err_to_name(result));
                xEventGroupSetBits(events, RECONNECT);
            }
            next_connect = now + backoff_seconds * 1000;
            if (backoff_seconds < 60) backoff_seconds = backoff_seconds * 2 > 60 ? 60 : backoff_seconds * 2;
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }

failed:
    // Publish failure only after network cleanup, so an OTA rollback cannot race it.
    if (wifi_handler) esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_handler);
    if (ip_handler) esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID, ip_handler);
    if (wifi_initialized) {esp_wifi_stop(); esp_wifi_deinit();}
    if (netif) esp_netif_destroy_default_wifi(netif);
    if (events) {vEventGroupDelete(events); events = NULL;}
    if (event_loop_created) esp_event_loop_delete_default();
    ESP_LOGE(TAG, "Wi-Fi initialization failed: %s", esp_err_to_name(result));
    atomic_store(&state, PANEL_WIFI_FAILED);
    atomic_store(&started, false);
    vTaskDelete(NULL);
}

esp_err_t panel_wifi_start(void)
{
    if (atomic_exchange(&started, true)) return ESP_ERR_INVALID_STATE;
    esp_err_t result = nvs_flash_init();
    if (result != ESP_OK) {
        atomic_store(&state, PANEL_WIFI_FAILED);
        atomic_store(&started, false);
        return result;
    }
    if (!storage(&saved, false)) memset(&saved, 0, sizeof(saved));
    strcpy(view.ssid, saved.ssid);
    atomic_store(&state, PANEL_WIFI_STARTING);
    if (xTaskCreate(wifi_task, "panel_wifi", 6144, NULL, 4, NULL) != pdPASS) {
        atomic_store(&state, PANEL_WIFI_FAILED);
        atomic_store(&started, false);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

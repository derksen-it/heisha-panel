#include <assert.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>

typedef int esp_err_t, nvs_handle_t, esp_event_base_t, esp_netif_t, wifi_init_config_t;
typedef int EventBits_t, portMUX_TYPE;
typedef void *EventGroupHandle_t;
typedef void *esp_event_handler_instance_t;
typedef struct { const char *servers[3]; unsigned count; void (*sync_cb)(struct timeval *); } esp_sntp_config_t;
typedef struct { unsigned addr; } ip4_t;
typedef struct { struct { unsigned type; struct { ip4_t ip4; } u_addr; } ip; } esp_netif_dns_info_t;
enum { ESP_NETIF_DNS_MAIN, ESP_IPADDR_TYPE_V4 = 0 };
static char logs[4096];
static unsigned starts, failures;
static esp_sntp_config_t clock_config;
typedef struct { struct { ip4_t ip; } ip_info; esp_netif_t *esp_netif; } ip_event_got_ip_t;
typedef struct { unsigned char ssid[33]; int rssi, authmode; } wifi_ap_record_t;
typedef struct {
    struct {
        unsigned char ssid[32], password[64];
        struct { int authmode; } threshold;
        int sae_pwe_h2e;
    } sta;
} wifi_config_t;
enum { ESP_OK, ESP_FAIL, ESP_ERR_INVALID_STATE, ESP_ERR_NO_MEM, ESP_ERR_TIMEOUT,
       WIFI_EVENT, WIFI_EVENT_STA_START, WIFI_EVENT_STA_STOP, WIFI_EVENT_STA_DISCONNECTED,
       IP_EVENT, IP_EVENT_STA_GOT_IP, IP_EVENT_STA_LOST_IP, WIFI_AUTH_WPA2_PSK, WIFI_AUTH_WPA_WPA2_PSK,
       WIFI_AUTH_WPA3_PSK, WIFI_AUTH_WPA2_WPA3_PSK, WPA3_SAE_PWE_BOTH,
       NVS_READONLY, NVS_READWRITE };
#define BIT0 1
#define BIT1 2
#define BIT2 4
#define BIT3 8
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(p) assert(!*(p))
#define portEXIT_CRITICAL(p) assert(!*(p))
#define pdPASS 1
#define pdMS_TO_TICKS(t) (t)
#define IPSTR "192.0.2.%u"
#define IP2STR(p) ((p)->addr)
#define ESP_LOGE(tag, fmt, ...) ((void)(tag), (void)snprintf(logs+strlen(logs),sizeof(logs)-strlen(logs),fmt "\n", ##__VA_ARGS__))
#define esp_err_to_name(err) ((void)(err), "mock error")
#define ESP_LOGW ESP_LOGE
#define ESP_LOGI ESP_LOGE
#define CONFIG_LWIP_SNTP_MAX_SERVERS 3
#define ESP_SNTP_SERVER_LIST(...) {__VA_ARGS__}
#define ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(n,list) {.servers=list, .count=(n)}
#define ESP_NETIF_SNTP_DEFAULT_CONFIG(s) {.servers={(s)}, .count=1}
#define esp_netif_sntp_init(p) (++starts, clock_config=*(p), starts <= failures ? ESP_FAIL : ESP_OK)
static esp_err_t esp_netif_get_dns_info(esp_netif_t *netif, int which, esp_netif_dns_info_t *dns)
{
    assert(netif && which == ESP_NETIF_DNS_MAIN);
    if (starts) return ESP_FAIL;
    *dns = (esp_netif_dns_info_t){.ip.u_addr.ip4.addr=1};
    return ESP_OK;
}
#define nvs_flash_init() ESP_OK
#define nvs_open(name,mode,h) (*(h)=1, ESP_OK)
#define nvs_close(h) ((void)(h))
#define nvs_commit(h) ESP_OK
#define esp_netif_init() ESP_OK
#define esp_event_loop_create_default() ESP_OK
#define esp_event_loop_delete_default() ((void)0)
#define esp_netif_create_default_wifi_sta() (&netif_stub)
#define esp_netif_destroy_default_wifi(n) ((void)(n))
#define esp_event_handler_instance_register(base,id,cb,arg,h) (*(h)=&netif_stub, ESP_OK)
#define esp_event_handler_instance_unregister(...) ((void)0)
#define WIFI_INIT_CONFIG_DEFAULT() 0
#define esp_wifi_init(p) ((void)(p), ESP_OK)
#define esp_wifi_deinit() ((void)0)
#define esp_wifi_set_storage(x) ESP_OK
#define esp_wifi_set_mode(x) ESP_OK
#define esp_wifi_set_config(iface,c) (config_stub=*(c), config_stub.sta.ssid[0] == '!' ? ESP_FAIL : ESP_OK)
#define esp_wifi_start() (wifi_event(NULL,WIFI_EVENT,WIFI_EVENT_STA_START,NULL), ESP_OK)
#define esp_wifi_stop() do_stop()
#define esp_wifi_disconnect() ((void)0)
#define esp_wifi_connect() (++attempts, ESP_OK)
#define esp_wifi_scan_start(...) ESP_OK
#define esp_wifi_clear_ap_list() ((void)0)
#define xTaskCreate(fn,...) (task=fn, pdPASS)
#define vTaskDelete(h) assert(0)
#define xEventGroupCreate() (&bits_stub)
#define vEventGroupDelete(h) ((void)0)
#define xEventGroupSetBits(h,b) (bits_stub |= (b))
#define xEventGroupClearBits(h,b) (bits_stub &= ~(b))
#define xEventGroupGetBits(h) bits_stub
#define xEventGroupWaitBits(h,b,...) (bits_stub & (b))
#define esp_timer_get_time() (ms * 1000)
static unsigned ms, attempts, writes;
static int netif_stub, bits_stub;
static wifi_config_t config_stub;
static void (*task)(void *);
static unsigned char blob[98];
static int nvs_get_blob(int h, const char *key, void *out, size_t *length)
{
    assert(h && !strcmp(key, "wifi") && *length == sizeof(blob));
    memcpy(out, blob, *length);
    return ESP_OK;
}
static int nvs_set_blob(int h, const char *key, const void *value, size_t length)
{
    assert(h && !strcmp(key, "wifi") && length == sizeof(blob));
    memcpy(blob, value, length);
    ++writes;
    return ESP_OK;
}
static int esp_wifi_scan_get_ap_records(uint16_t *count, wifi_ap_record_t *records)
{
    assert(*count >= 3);
    records[0] = (wifi_ap_record_t){"Example", -44, WIFI_AUTH_WPA2_PSK};
    records[1] = (wifi_ap_record_t){"Example", -74, WIFI_AUTH_WPA2_PSK};
    records[2] = (wifi_ap_record_t){"Open", -75, 0};
    *count = 3;
    return ESP_OK;
}
static void vTaskDelay(unsigned ticks);
static int do_stop(void);
#include "panel_wifi.c"

static int do_stop(void)
{
    wifi_event(NULL, WIFI_EVENT, WIFI_EVENT_STA_STOP, NULL);
    return ESP_OK;
}

static jmp_buf done;
static void vTaskDelay(unsigned ticks)
{
    static unsigned step;
    static ip_event_got_ip_t ip = {.ip_info.ip.addr=5, .esp_netif=&netif_stub};
    panel_wifi_view_t screen;
    panel_wifi_snapshot(&screen);
    ms += ticks;
    assert(ms < 180000);
    switch (step) {
    case 0:
        assert(panel_wifi_state() == PANEL_WIFI_SETUP && !attempts);
        assert(screen.count == 1 && screen.networks[0].rssi == -44);
        if (ms < 90000) return;
        assert(panel_wifi_connect("!Rejected", "test-only"));
        break;
    case 1:
        assert(panel_wifi_state() == PANEL_WIFI_SETUP && screen.failed && !writes);
        assert(panel_wifi_connect("Example", "test-only"));
        break;
    case 2:
        assert(!starts && !panel_time_synchronized());
        assert(screen.testing && attempts == 1 && writes == 0);
        assert(!strcmp((char *)config_stub.sta.ssid, "Example"));
        wifi_event(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &ip);
        break;
    case 3:
#if CONFIG_IDF_TARGET_ESP32P4
        {
            static bool interrupted;
            unsigned elapsed = ms - sntp_start_ms;
            if (!interrupted && elapsed >= 2800) {
                assert(!starts && writes == 1 && panel_wifi_state() == PANEL_WIFI_CONNECTED);
                wifi_event(NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, NULL);
                interrupted = true;
                return;
            }
            if (panel_wifi_state() == PANEL_WIFI_CONNECTING) {
                assert(!starts && elapsed >= 3000);
                wifi_event(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &ip);
                return;
            }
            // The worker runs before vTaskDelay advances the simulated clock.
            if (elapsed <= 3000) {
                assert(!starts);
                return;
            }
            assert(elapsed >= 3200 && interrupted);
            assert(strstr(logs, "Waiting 3000 ms before starting SNTP"));
        }
#else
        assert(strstr(logs, "IP address: 192.0.2.5\nPrimary DNS server: 192.0.2.1\nStarting SNTP client"));
#endif
        if (failures && starts == 1) {
            assert(!panel_time_synchronized() && ms - sntp_start_ms <= SNTP_DELAY_MS + 5000);
            return;
        }
        if (failures) assert(ms - sntp_start_ms == SNTP_DELAY_MS + 5200);
        assert(starts == failures + 1);
#if CONFIG_IDF_TARGET_ESP32P4
        assert(clock_config.count == 3);
        assert(!strcmp(clock_config.servers[0], "162.159.200.1"));
        assert(!strcmp(clock_config.servers[1], "216.239.35.0"));
#else
        assert(clock_config.count == 1);
#endif
        assert(!strcmp(clock_config.servers[clock_config.count - 1], "pool.ntp.org"));
        assert(!panel_time_synchronized());
        ms = sntp_start_ms + 12345;
        clock_config.sync_cb(NULL);
        assert(panel_time_synchronized() && strstr(logs, "First NTP sync after 12345 ms"));
        clock_config.sync_cb(NULL);
        assert(strstr(logs, "NTP clock refreshed"));
        assert(!screen.testing && writes == 1 && !strcmp(screen.ip, "192.0.2.5"));
        assert(panel_wifi_connect("Other", "mistyped"));
        break;
    case 4:
        if (screen.testing) {
            assert(!screen.ip[0] && writes == 1);
            wifi_event(NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, NULL);
            return;
        }
        assert(screen.failed && !strcmp(screen.ssid, "Example") && writes == 1);
        assert(!strcmp((char *)config_stub.sta.password, "test-only"));
        wifi_event(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &ip);
        break;
    case 5:
        assert(panel_wifi_state() == PANEL_WIFI_CONNECTED);
        wifi_event(NULL, IP_EVENT, IP_EVENT_STA_LOST_IP, NULL);
        panel_wifi_snapshot(&screen);
        assert(!screen.ip[0] && panel_wifi_state() == PANEL_WIFI_CONNECTING);
        attempts = 0;
        break;
    case 6:
        logs[0] = 0;
        assert(attempts == 1 && writes == 1);
        wifi_event(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &ip);
        break;
    case 7:
        assert(starts == failures + 1 && strstr(logs, "No primary IPv4 DNS server"));
        assert(strstr(logs, "SNTP already running, clock synchronized"));
        assert(panel_wifi_state() == PANEL_WIFI_CONNECTED);
        wifi_event(NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, NULL);
        attempts = 0;
        break;
    case 8:
        assert(attempts == 1 && writes == 1);
        longjmp(done, 1);
    }
    ++step;
}

int main(int argc, char **argv)
{
    (void)argv;
    failures = argc > 1;
    assert(!panel_wifi_connect("", "test-only"));
    assert(!panel_wifi_connect("Example", "short"));
    assert(!panel_wifi_connect("Example", "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"));
    assert(panel_wifi_start() == ESP_OK);
    panel_wifi_scan();
    if (!setjmp(done)) task(NULL);
    atomic_store(&started, false);
    memset(&saved, 0, sizeof(saved));
    assert(panel_wifi_start() == ESP_OK);
    assert(!strcmp(saved.ssid, "Example") && !strcmp(saved.password, "test-only"));
    puts("PASS: setup, scan, delayed input, DHCP, fallback, reconnect and restart");
}

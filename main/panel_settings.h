#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PANEL_SETTINGS_HOST_MAX 127
typedef struct {
    char host[PANEL_SETTINGS_HOST_MAX + 1];
    char status[128];
    int powerful_threshold_tenths, powerful_stop_tenths;
    bool powerful_start_enabled, powerful_stop_enabled;
    bool mqtt_external, broker_configured;
    char mqtt_address[PANEL_SETTINGS_HOST_MAX + 1];
    unsigned mqtt_revision;
} panel_settings_snapshot_t;

/* Initialize before GUI/network startup. Saved configuration contains preferences;
 * HTTP and MQTT values share panel_heishamon; no parameter cache lives here. */
void panel_settings_init(void);
bool panel_settings_start(void);
/* Retained preferences on the same connection as pump telemetry. */
void panel_settings_sync_begin(void);
void panel_settings_sync_receive(const char *topic, const void *payload, size_t length, bool replay);
void panel_settings_sync_tick(bool master, bool (*publish)(const char *, const char *));
void panel_settings_stop(void);
bool panel_settings_save_host(const char *host);
/* First-run connection check before the board starts its MQTT service. */
bool panel_settings_setup_connect(const char *host);
#if defined(ESP_PLATFORM) || defined(PANEL_WIFI_UI_TEST)
#define PANEL_SETUP_HOST "heishamon.local"
void panel_settings_discover_host(void);
/* Returns false while resolving, then an IPv4 address or an empty string. */
bool panel_settings_discovery_result(char ip[16]);
#endif
/* Wizard-only lookup. A completed lookup returns an empty address on failure. */
void panel_settings_request_broker(void);
bool panel_settings_broker_result(char *address, size_t capacity);
void panel_settings_reload(void);
void panel_settings_snapshot(panel_settings_snapshot_t *snapshot);
bool panel_settings_normalize_host(const char *input, char *output, size_t capacity);
/* Plain MQTT TCP. External addresses accept a hostname/IP and optional port. */
bool panel_settings_mqtt_address(const char *input, char *host, size_t capacity, int *port);
bool panel_settings_save_mqtt(bool external, const char *address);

/* Local permission per Bluetooth address, independent of the shared CV selection. */
bool panel_settings_share_meter(const char *id, bool enabled);
/* Empty topic disables the external room temperature. */
bool panel_settings_save_room_sensor(const char *topic);

/* Saved room target for automatic CV control. Integer tenths, 5 to 35 °C. */
#define PANEL_ROOM_TARGET_MIN 50
#define PANEL_ROOM_TARGET_MAX 350
#define PANEL_ROOM_TARGET_STEP 5
bool panel_settings_save_room_target(int tenths);

/* Strict threshold in tenths of a degree, adjustable in 0.5 °C steps. */
#define PANEL_POWERFUL_STOP_STEP 1
#define PANEL_POWERFUL_THRESHOLD_MAX (PANEL_ROOM_TARGET_MAX - PANEL_ROOM_TARGET_MIN)
bool panel_settings_save_powerful_threshold(int tenths);
bool panel_settings_save_powerful_stop(int tenths);
bool panel_settings_cv_step_valid(const char *minutes);
bool panel_settings_save_cv_step(bool up, const char *minutes);
bool panel_settings_save_curve_auto(bool enabled);
bool panel_settings_save_powerful_enabled(bool stop, bool enabled);

/* Empty selects the shared panel setpoint instead of an external sensor topic. */
bool panel_settings_save_target_topic(const char *topic);

/* Independent tank target regulation; default disabled. */
bool panel_settings_save_independent_tank_control(bool enabled);

bool panel_settings_save_tank_target(int value);
bool panel_settings_adjust_tank_target(int step);

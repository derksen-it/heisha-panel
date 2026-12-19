#ifndef ESP_PLATFORM
#define _POSIX_C_SOURCE 200809L
#endif
#include "panel_mqtt_broker.h"
#include "panel_heishamon.h"
#include "panel_time.h"
#include "panel_control.h"
#include "panel_settings.h"
#include "panel_mqtt_tick.h"
#include "panel_master.h"
#include <string.h>
#include <math.h>
#ifndef PANEL_MQTT_EXTERNAL_ONLY
#include "mosq_broker.h"
#endif
#include <stdio.h>
#include <sys/time.h>
#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "panel_wifi.h"
#define MQTT_LOG(...) ESP_LOGI("panel_mqtt", __VA_ARGS__)
#else
#define MQTT_LOG(...) do { fprintf(stderr, "MQTT "); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
#endif

#define PAYLOAD_LOG_LIMIT 128
#define TOPIC_LOG_LIMIT 128
#define CLIENT_LOG_LIMIT 64

/* Keep logs on one line, including binary data and untrusted client/topic text. */
static void escape(const char *data, size_t length, size_t limit, char *output)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t written = 0;
    for (size_t i = 0; data && i < length && i < limit; ++i) {
        unsigned char value = (unsigned char)data[i];
        if (value >= 32 && value < 127 && value != '"' && value != '\\') output[written++] = (char)value;
        else if (value == '"' || value == '\\') { output[written++] = '\\'; output[written++] = (char)value; }
        else {
            output[written++] = '\\'; output[written++] = 'x';
            output[written++] = hex[value >> 4]; output[written++] = hex[value & 15];
        }
    }
    output[written] = '\0';
}

static size_t limited_length(const char *text, size_t limit)
{
    size_t length = 0;
    while (text && length <= limit && text[length]) ++length;
    return length;
}

void panel_mqtt_received(const char *client, const char *topic, const void *data, int length, int qos, int retain, bool external)
{
    char escaped_payload[4 * PAYLOAD_LOG_LIMIT + 1];
    char escaped_topic[4 * TOPIC_LOG_LIMIT + 1];
    char escaped_client[4 * CLIENT_LOG_LIMIT + 1];
    size_t topic_length = limited_length(topic, TOPIC_LOG_LIMIT);
    size_t client_length = limited_length(client, CLIENT_LOG_LIMIT);
    escape(topic, topic_length, TOPIC_LOG_LIMIT, escaped_topic);
    escape(client, client_length, CLIENT_LOG_LIMIT, escaped_client);
    escape(data, length > 0 ? (size_t)length : 0, PAYLOAD_LOG_LIMIT, escaped_payload);
    MQTT_LOG("RX PUBLISH client=\"%s\" topic=\"%s\" qos=%d retain=%d bytes=%d payload=\"%s\"%s%s%s",
             escaped_client, escaped_topic, qos, retain, length, escaped_payload,
             length > PAYLOAD_LOG_LIMIT ? " [payload truncated]" : "",
             topic_length > TOPIC_LOG_LIMIT ? " [topic truncated]" : "",
             client_length > CLIENT_LOG_LIMIT ? " [client truncated]" : "");
    if (length >= 0) {
        panel_master_receive(topic, data, (size_t)length, external && retain);
        panel_settings_sync_receive(topic, data, (size_t)length, external && retain);
        /* Internal publishers set retain on live messages too. */
        bool replay = external && retain;
        // A delayed echo of our own retained state must not cancel a newer return.
        if (!replay && topic && !strncmp(topic, "heisha_panel/", 13) &&
            !strcmp(strrchr(topic, '/'), "/cv_before_brake") && panel_master_can_heat()) return;
        panel_heishamon_receive_mqtt(topic, data, (size_t)length, panel_now_ms(), replay);
    }
}

typedef struct {
    uint64_t generation, retry_after;
    char last[16];
    bool sent;
} room_publication_t;

// Refresh each retained value independently when the master changes.
static void publish_room_value(room_publication_t *cache, uint64_t generation,
                               const char *key, const char *value)
{
    uint64_t now = panel_now_ms();
    if (cache->generation == generation &&
        ((cache->sent && !strcmp(cache->last, value)) || now < cache->retry_after)) return;
    if (cache->generation != generation) {
        cache->generation = generation;
        cache->sent = false;
    }
    char prefix[PANEL_HEISHAMON_PREFIX_MAX + 1], topic[PANEL_HEISHAMON_PREFIX_MAX + 48];
    if (!panel_heishamon_prefix(prefix, sizeof(prefix))) return;
    snprintf(topic, sizeof(topic), "heisha_panel/%s/%s", prefix, key);
    if (panel_master_can_heat() && panel_mqtt_publish_target(topic, value)) {
        strcpy(cache->last, value);
        cache->sent = true;
        cache->retry_after = 0;
    } else cache->retry_after = now + 5000;
}

static void publish_room_state(void)
{
    static room_publication_t temperature, brake;
    panel_master_snapshot_t owner;
    panel_master_snapshot(&owner);
    if (!owner.master) return;
    panel_room_control_input_t room;
    panel_room_control_input(&room);
    if (room.curve_sync_pending) return;
    char value[sizeof(temperature.last)] = "";
    if (room.temperature.known)
        snprintf(value, sizeof(value), "%.1f", (double)room.temperature.value);
    publish_room_value(&temperature, owner.generation, "room_temperature", value);
    value[0] = 0;
    if (room.brake_saved)
        snprintf(value, sizeof(value), "%d,%d%s", (int)lroundf(room.target.value * 10),
                 room.before_brake, room.return_pending ? ",r" : "");
    publish_room_value(&brake, owner.generation, "cv_before_brake", value);
}

static uint64_t utc_now_ms(void)
{
#ifdef ESP_PLATFORM
    if (!panel_time_synchronized()) return 0;
#endif
    struct timeval tv;
    if (gettimeofday(&tv, NULL) || tv.tv_sec < 1704067200) return 0;
    return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static void sync_cv_warmup(void)
{
    static uint64_t generation, last, retry_after;
    uint64_t now = panel_now_ms(), deadline;
    if (!panel_cv_warmup_sync(now, utc_now_ms(), &deadline)) return;
    panel_master_snapshot_t owner;
    panel_master_snapshot(&owner);
    if (!owner.master || (generation == owner.generation && last == deadline) || now < retry_after) return;

    char prefix[PANEL_HEISHAMON_PREFIX_MAX + 1], topic[PANEL_HEISHAMON_PREFIX_MAX + 48];
    if (!panel_heishamon_prefix(prefix, sizeof(prefix))) return;
    snprintf(topic, sizeof(topic), "heisha_panel/%s/cv_warmup_until", prefix);
    char value[24] = "";
    if (deadline) snprintf(value, sizeof(value), "%llu", (unsigned long long)deadline);
    if (panel_master_can_heat() && panel_mqtt_publish_target(topic, value)) {
        generation = owner.generation;
        last = deadline;
        retry_after = 0;
    } else retry_after = now + 2000;
}

void panel_mqtt_broker_tick(void)
{
    panel_settings_sync_tick(panel_master_can_heat(), panel_mqtt_publish_target);
    sync_cv_warmup();
    publish_room_state();
    panel_room_meter_publish(panel_now_ms(), panel_mqtt_publish_target);
    panel_control_broker_tick();
}

#ifndef PANEL_MQTT_EXTERNAL_ONLY
static int client_connected(const char *client, const char *username, const char *password, int length)
{
    (void)username; (void)password; (void)length;
    char escaped[4 * CLIENT_LOG_LIMIT + 1];
    size_t size = limited_length(client, CLIENT_LOG_LIMIT);
    escape(client, size, CLIENT_LOG_LIMIT, escaped);
    MQTT_LOG("CONNECT client=\"%s\"%s; authentication disabled", escaped,
             size > CLIENT_LOG_LIMIT ? " [client truncated]" : "");
    return 0;
}

static void received_message(char *client, char *topic, char *data, int length, int qos, int retain)
{
    panel_mqtt_received(client, topic, data, length, qos, retain, false);
}

int panel_mqtt_broker_run(void)
{
    struct mosq_broker_config config = {
        .host = "0.0.0.0",
        .port = PANEL_MQTT_PORT,
        .tls_cfg = NULL,
        .handle_connect_cb = client_connected,
        .handle_message_cb = received_message,
    };
    panel_mqtt_set_tick(panel_mqtt_broker_tick);
    int result = mosq_broker_run(&config);
    panel_mqtt_set_tick(NULL);
    panel_control_broker_stopped();
    panel_heishamon_transport_lost();
    return result;
}

void panel_mqtt_broker_stop(void)
{
    mosq_broker_stop();
}
#endif

static bool publish_command(const char *topic, const char *payload,
                            uint64_t deadline_ms, uint64_t mqtt_generation, bool owned, bool manual_tank)
{
    const char *suffix = "/commands/SetOperationMode";
    size_t length = strlen(topic), ending = strlen(suffix);
    bool cv = length > ending && !strcmp(topic + length - ending, suffix);
    bool success = panel_now_ms() < deadline_ms &&
        ((owned || (cv && !manual_tank)) ? panel_master_queue_cv(topic, payload, deadline_ms, mqtt_generation) : panel_mqtt_publish(topic, payload));
    char escaped_topic[4 * TOPIC_LOG_LIMIT + 1], escaped_payload[4 * PAYLOAD_LOG_LIMIT + 1];
    size_t topic_length = limited_length(topic, TOPIC_LOG_LIMIT);
    size_t payload_length = limited_length(payload, PAYLOAD_LOG_LIMIT);
    escape(topic, topic_length, TOPIC_LOG_LIMIT, escaped_topic);
    escape(payload, payload_length, PAYLOAD_LOG_LIMIT, escaped_payload);
    MQTT_LOG("TX COMMAND topic=\"%s\" payload=\"%s\" qos=0 retain=0 result=%s%s%s",
             escaped_topic, escaped_payload, success ? "queued" : "failed",
             topic_length > TOPIC_LOG_LIMIT ? " [topic truncated]" : "",
             payload_length > PAYLOAD_LOG_LIMIT ? " [payload truncated]" : "");
    return success;
}

bool panel_mqtt_broker_publish_command(const char *topic, const char *payload,
                                       uint64_t deadline_ms, uint64_t mqtt_generation)
{
    return publish_command(topic, payload, deadline_ms, mqtt_generation, false, false);
}
bool panel_mqtt_broker_publish_owned_command(const char *topic, const char *payload,
                                             uint64_t deadline_ms, uint64_t mqtt_generation)
{
    return publish_command(topic, payload, deadline_ms, mqtt_generation, true, false);
}

bool panel_mqtt_broker_publish_tank_function_command(const char *topic, const char *payload,
                                                     uint64_t deadline_ms, uint64_t mqtt_generation)
{
    return publish_command(topic, payload, deadline_ms, mqtt_generation, false, true);
}

bool panel_mqtt_broker_publish_target(const char *topic, int tenths)
{
    if (!panel_target_topic_valid(topic) || tenths < 50 || tenths > 350) return false;
    char payload[16], escaped_topic[4 * TOPIC_LOG_LIMIT + 1];
    snprintf(payload, sizeof(payload), "%d.%d", tenths / 10, tenths % 10);
    bool success = panel_mqtt_publish_target(topic, payload);
    size_t length = limited_length(topic, TOPIC_LOG_LIMIT);
    escape(topic, length, TOPIC_LOG_LIMIT, escaped_topic);
    MQTT_LOG("TX TARGET topic=\"%s\" payload=\"%s\" qos=0 retain=1 result=%s%s",
             escaped_topic, payload, success ? "queued" : "failed",
             length > TOPIC_LOG_LIMIT ? " [topic truncated]" : "");
    return success;
}

bool panel_mqtt_broker_publish_prevention(bool enabled)
{
    char prefix[PANEL_HEISHAMON_PREFIX_MAX + 1], topic[PANEL_HEISHAMON_PREFIX_MAX + 48];
    if (!panel_heishamon_prefix(prefix, sizeof(prefix))) return false;
    snprintf(topic, sizeof(topic), "heisha_panel/%s/prevent_tank_heating", prefix);
    return panel_mqtt_publish_target(topic, enabled ? "1" : "0");
}

bool panel_mqtt_broker_publish_tank_goal(int value)
{
    char topic[PANEL_HEISHAMON_PREFIX_MAX + 48], payload[8];
    if (value < PANEL_TANK_TARGET_MIN || value > PANEL_TANK_TARGET_MAX ||
        !panel_tank_goal_topic(topic, sizeof(topic))) return false;
    snprintf(payload, sizeof(payload), "%d", value);
    bool success = panel_mqtt_publish_target(topic, payload);
    char escaped_topic[4 * TOPIC_LOG_LIMIT + 1];
    size_t length = limited_length(topic, TOPIC_LOG_LIMIT);
    escape(topic, length, TOPIC_LOG_LIMIT, escaped_topic);
    MQTT_LOG("TX TANK GOAL topic=\"%s\" payload=\"%s\" qos=0 retain=1 result=%s",
             escaped_topic, payload, success ? "queued" : "failed");
    return success;
}

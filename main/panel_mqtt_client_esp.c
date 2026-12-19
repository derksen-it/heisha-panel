#define _POSIX_C_SOURCE 200809L
#include "panel_mqtt_client.h"
#include "panel_schedule.h"
#include "panel_mqtt_lease.h"
#include "mqtt_client.h"
#include "panel_time.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static esp_mqtt_client_handle_t client;
static atomic_bool connected, failed;
static unsigned subscriptions;
static char pump_prefix[97], message_topic[256], message_payload[PANEL_SCHEDULE_SIZE];
static int expected, received, message_qos, message_retain;
static panel_mqtt_receive_fn receiver;
static panel_mqtt_disconnect_fn disconnected;

static bool start_client(esp_mqtt_client_handle_t *handle, const esp_mqtt_client_config_t *config,
                         esp_event_handler_t handler)
{
    *handle = esp_mqtt_client_init(config);
    if (!*handle) return false;
    if (esp_mqtt_client_register_event(*handle, ESP_EVENT_ANY_ID, handler, NULL) == ESP_OK &&
        esp_mqtt_client_start(*handle) == ESP_OK) return true;
    // No task was started. Release the handle before normal shutdown runs.
    esp_mqtt_client_destroy(*handle);
    *handle = NULL;
    return false;
}

static void event_received(void *argument, esp_event_base_t base, int32_t event_id, void *data)
{
    (void)argument; (void)base;
    esp_mqtt_event_handle_t event = data;
    switch (event_id) {
    case MQTT_EVENT_CONNECTED: {
        char coordination[128];
        snprintf(coordination, sizeof(coordination), "heisha_panel/%s/#", pump_prefix);
        if (esp_mqtt_client_subscribe(client, coordination, 0) < 0) atomic_store(&failed, true);
        const char *suffixes[] = {"main/#", "extra/#", "LWT"};
        for (unsigned i = 0; i < 3; ++i) {
            char topic[128];
            snprintf(topic, sizeof(topic), "%s/%s", pump_prefix, suffixes[i]);
            if (esp_mqtt_client_subscribe(client, topic, 0) < 0) atomic_store(&failed, true);
        }
        if (esp_mqtt_client_subscribe(client, "sensors/+/temperature", 0) < 0 ||
            esp_mqtt_client_subscribe(client, "sensors/+/target_temperature", 0) < 0)
            atomic_store(&failed, true);
        break;
    }
    case MQTT_EVENT_SUBSCRIBED:
        if (event->error_handle && event->error_handle->error_type == MQTT_ERROR_TYPE_SUBSCRIBE_FAILED)
            atomic_store(&failed, true);
        else if (++subscriptions == 6) atomic_store(&connected, true);
        break;
    case MQTT_EVENT_DISCONNECTED:
    case MQTT_EVENT_ERROR:
        atomic_store(&connected, false);
        atomic_store(&failed, true);
        disconnected();
        break;
    case MQTT_EVENT_DATA:
        if (!event->current_data_offset) {
            expected = event->total_data_len;
            received = 0;
            message_qos = event->qos;
            message_retain = event->retain;
            message_topic[0] = 0;
            if (event->topic_len > 0 && (size_t)event->topic_len < sizeof(message_topic)) {
                memcpy(message_topic, event->topic, event->topic_len);
                message_topic[event->topic_len] = 0;
            }
            if (expected < 0 || (size_t)expected >= sizeof(message_payload)) {
                if (*message_topic) receiver(message_topic, NULL, 0, event->qos, event->retain);
                expected = -1;
            }
        }
        if (expected >= 0 && event->data_len >= 0 && event->current_data_offset == received &&
            event->data_len <= expected - received) {
            if (event->data_len) memcpy(message_payload + received, event->data, event->data_len);
            received += event->data_len;
            if (received == expected && *message_topic) {
                receiver(message_topic, message_payload, received, message_qos, message_retain);
                expected = -1;
            }
        } else {
            expected = -1;
        }
        break;
    default: break;
    }
}

bool panel_mqtt_client_start(const char *host, int port, const char *prefix,
                            panel_mqtt_receive_fn receive, panel_mqtt_disconnect_fn disconnect)
{
    if (client || strlen(prefix) >= sizeof(pump_prefix)) return false;
    atomic_store(&connected, false);
    atomic_store(&failed, false);
    subscriptions = 0;
    expected = -1;
    strcpy(pump_prefix, prefix);
    receiver = receive;
    disconnected = disconnect;
    esp_mqtt_client_config_t config = {
        .broker.address = {.hostname = host, .port = port, .transport = MQTT_TRANSPORT_OVER_TCP},
        .session = {.protocol_ver = MQTT_PROTOCOL_V_3_1_1, .keepalive = 30},
        .network = {.timeout_ms = 3000, .disable_auto_reconnect = true},
        .task = {.stack_size = 6144, .priority = 3},
        .buffer = {.size = 1024, .out_size = 1024},
    };
    return start_client(&client, &config, event_received);
}

bool panel_mqtt_client_poll(void)
{
    if (!client || atomic_load(&failed)) return false;
    /* ESP-MQTT receives on its own task; yield this service worker while idle. */
    panel_sleep_ms(50);
    return client && !atomic_load(&failed);
}
bool panel_mqtt_client_ready(void) { return client && atomic_load(&connected) && !atomic_load(&failed); }

bool panel_mqtt_client_publish(const char *topic, const char *value, bool retain)
{
    return panel_mqtt_client_ready() &&
        esp_mqtt_client_publish(client, topic, value, (int)strlen(value), 0, retain) >= 0;
}

void panel_mqtt_client_stop(void)
{
    if (!client) return;
    atomic_store(&connected, false);
    esp_mqtt_client_stop(client);
    esp_mqtt_client_destroy(client);
    client = NULL;
}

/* A separate fixed-ID client is the broker's exclusive CV ownership token. */
static esp_mqtt_client_handle_t lease;
static atomic_bool lease_ready, lease_failed;
static atomic_int lease_announcement;
static atomic_int lease_acknowledged;
static atomic_bool lease_claimed, lease_awaiting_ack;
static atomic_uint lease_sent_ms;
static char lease_topic[160], lease_online[48], lease_offline[48];

bool panel_mqtt_lease_announce(void)
{
    if (!lease || atomic_load(&lease_failed)) return false;
    if (atomic_load(&lease_awaiting_ack)) return true;
    // Packet IDs may repeat. Clear the previous ACK before publish can fire a new one.
    atomic_store(&lease_acknowledged, -1);
    atomic_store(&lease_announcement, -1);
    atomic_store(&lease_sent_ms, (unsigned)panel_now_ms());
    atomic_store(&lease_awaiting_ack, true);
    int mid = esp_mqtt_client_publish(lease, lease_topic, lease_online, (int)strlen(lease_online), 1, true);
    atomic_store(&lease_announcement, mid);
    if (mid < 0) atomic_store(&lease_failed, true);
    return mid >= 0;
}

static void lease_event(void *argument, esp_event_base_t base, int32_t event_id, void *data)
{
    (void)argument; (void)base;
    esp_mqtt_event_handle_t event = data;
    if (event_id == MQTT_EVENT_CONNECTED) {
        atomic_store(&lease_claimed, true);
        if (!panel_mqtt_lease_announce()) atomic_store(&lease_failed, true);
    } else if (event_id == MQTT_EVENT_PUBLISHED) {
        /* PUBACK may race publish() returning its message ID on another task.
         * Record it independently; poll reconciles the two IDs afterwards. */
        atomic_store(&lease_acknowledged, event->msg_id);
    } else if (event_id == MQTT_EVENT_DISCONNECTED || event_id == MQTT_EVENT_ERROR) {
        atomic_store(&lease_ready, false);
        atomic_store(&lease_failed, true);
    }
}

bool panel_mqtt_lease_start(const char *host, int port, const char *id,
                           const char *topic, const char *online, const char *offline)
{
    if (lease || strlen(topic) >= sizeof(lease_topic) || strlen(online) >= sizeof(lease_online) ||
        strlen(offline) >= sizeof(lease_offline)) return false;
    strcpy(lease_topic, topic); strcpy(lease_online, online); strcpy(lease_offline, offline);
    atomic_store(&lease_ready, false); atomic_store(&lease_failed, false);
    atomic_store(&lease_claimed, false);
    atomic_store(&lease_awaiting_ack, false);
    esp_mqtt_client_config_t config = {
        .broker.address = {.hostname = host, .port = port, .transport = MQTT_TRANSPORT_OVER_TCP},
        .credentials.client_id = id,
        .session = {.protocol_ver = MQTT_PROTOCOL_V_3_1_1, .keepalive = 10,
            .last_will = {.topic = lease_topic, .msg = lease_offline, .msg_len = (int)strlen(lease_offline),
                          .qos = 1, .retain = true}},
        .network = {.timeout_ms = 3000, .disable_auto_reconnect = true},
        .task = {.stack_size = 4096, .priority = 3},
        .buffer = {.size = 512, .out_size = 512},
        .outbox.limit = 512,
    };
    return start_client(&lease, &config, lease_event);
}

bool panel_mqtt_lease_poll(void)
{
    if (!lease || atomic_load(&lease_failed)) return false;
    if (atomic_load(&lease_awaiting_ack)) {
        int mid = atomic_load(&lease_announcement);
        if (mid >= 0 && mid == atomic_load(&lease_acknowledged)) {
            atomic_store(&lease_awaiting_ack, false);
            atomic_store(&lease_ready, true);
        } else if ((unsigned)panel_now_ms() - atomic_load(&lease_sent_ms) >= 5000) {
            atomic_store(&lease_ready, false);
            atomic_store(&lease_failed, true);
            return false;
        }
    }
    return true;
}
bool panel_mqtt_lease_ready(void) { return lease && atomic_load(&lease_ready) && !atomic_load(&lease_failed); }
bool panel_mqtt_lease_claimed(void) { return atomic_load(&lease_claimed); }

bool panel_mqtt_lease_cv(const char *topic, const char *payload)
{
    return panel_mqtt_lease_ready() && esp_mqtt_client_publish(lease, topic, payload, (int)strlen(payload), 0, false) >= 0;
}

void panel_mqtt_lease_stop(void)
{
    atomic_store(&lease_ready, false);
    if (!lease) return;
    if (atomic_load(&lease_claimed) && !atomic_load(&lease_failed))
        esp_mqtt_client_publish(lease, lease_topic, lease_offline, (int)strlen(lease_offline), 0, true);
    esp_mqtt_client_stop(lease);
    esp_mqtt_client_destroy(lease);
    lease = NULL;
}

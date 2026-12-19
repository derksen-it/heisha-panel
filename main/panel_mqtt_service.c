#define _POSIX_C_SOURCE 200809L
#include "panel_psram.h"
#include "panel_mqtt_service.h"
#include "panel_mqtt_broker.h"
#include "panel_mqtt_client.h"
#include "panel_mqtt_tick.h"
#include "panel_settings.h"
#include "panel_settings_platform.h"
#include "panel_control.h"
#include "panel_heishamon.h"
#include "panel_time.h"
#include "panel_master.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#ifdef ESP_PLATFORM
#include "esp_pthread.h"
#endif

static atomic_bool stopping, received_data;
static atomic_uint active_revision;
#ifndef PANEL_MQTT_EXTERNAL_ONLY
static atomic_bool broker_exited, broker_failed;
#endif

static void pause_worker(void)
{
    panel_sleep_ms(50);
}

static bool current(void)
{
    panel_settings_snapshot_t settings;
    panel_settings_snapshot(&settings);
    return !atomic_load(&stopping) && settings.mqtt_revision == active_revision;
}

static void invalidate_transport(void)
{
    panel_master_stop();
    panel_control_broker_stopped();
    panel_heishamon_transport_lost();
}

static void client_received(const char *topic, const void *data, int length, int qos, int retain)
{
    if (!current()) return;
    atomic_store(&received_data, true);
    panel_mqtt_received("external", topic, data, length, qos, retain, true);
}

static void client_disconnected(void)
{
    /* No control mutex or GUI call from the ESP-MQTT event task. Invalidate
     * immediately, before retained feedback from a future connection arrives. */
    panel_heishamon_transport_lost();
}

static bool publish_external(const char *topic, const char *payload, bool retain)
{
    return current() && panel_mqtt_client_ready() && panel_mqtt_client_publish(topic, payload, retain);
}

#ifdef PANEL_MQTT_EXTERNAL_ONLY
/* No broker tick adapter or local publish fallback is linked on Android. */
bool panel_mqtt_publish(const char *topic, const char *payload)
{
    return publish_external(topic, payload, false);
}

bool panel_mqtt_publish_target(const char *topic, const char *payload)
{
    return publish_external(topic, payload, true);
}
#else
static bool publish_internal(const char *topic, const char *payload, bool retain)
{
    return current() && panel_mqtt_publish_local(topic, payload, retain);
}

static void *broker_worker(void *argument)
{
    (void)argument;
    int result = panel_mqtt_broker_run();
    if (result) atomic_store(&broker_failed, true);
    fprintf(stderr, "Internal MQTT broker stopped (result %d)\n", result);
    atomic_store(&broker_exited, true);
    return NULL;
}

static void run_internal(void)
{
    if (atomic_load(&broker_failed)) {
        fprintf(stderr, "Internal MQTT broker previously failed; restart the panel to retry\n");
        return;
    }
    pthread_t broker;
    atomic_store(&broker_exited, false);
#ifdef ESP_PLATFORM
    esp_pthread_cfg_t config = esp_pthread_get_default_config();
    config.stack_size = 12288;
#ifdef CONFIG_HEISHA_S3_EXTERNAL_STACKS
    config.stack_alloc_caps = PANEL_STACK_CAPS;
#endif
    config.prio = 3;
    config.thread_name = "panel_broker";
    if (esp_pthread_set_cfg(&config) != ESP_OK) return;
#endif
    panel_settings_sync_begin();
    panel_mqtt_set_publisher(publish_internal);
    fprintf(stderr, "Starting internal MQTT broker on TCP port %d; authentication disabled\n", PANEL_MQTT_PORT);
    if (pthread_create(&broker, NULL, broker_worker, NULL)) {
        fprintf(stderr, "Cannot start internal MQTT broker worker\n");
        return;
    }
    while (current() && !atomic_load(&broker_exited)) {
        panel_cv_command_snapshot_t control;
        panel_control_snapshot(&control);
        if (control.available) panel_master_tick("127.0.0.1", PANEL_MQTT_PORT);
        pause_worker();
    }
    panel_master_stop();
    while (!atomic_load(&broker_exited)) {
        /* Covers stop arriving before upstream sets its run flag. */
        panel_mqtt_broker_stop();
        pause_worker();
    }
    pthread_join(broker, NULL);
    panel_mqtt_set_publisher(NULL);
    /* A failed broker initialization requires an application restart because
     * upstream can retain resources. Normal stops permit later mode changes. */
}

#endif

static void run_external(const panel_settings_snapshot_t *settings)
{
    char host[PANEL_SETTINGS_HOST_MAX + 1], topic[PANEL_HEISHAMON_PREFIX_MAX + 64];
    int port;
    if (!panel_settings_mqtt_address(settings->mqtt_address, host, sizeof(host), &port) ||
        !panel_heishamon_prefix(topic, sizeof(topic))) return;
    unsigned backoff = 1;
#ifndef PANEL_MQTT_EXTERNAL_ONLY
    panel_mqtt_set_publisher(publish_external);
#endif
    while (current()) {
        if (!panel_settings_network_ready()) { pause_worker(); continue; }
        fprintf(stderr, "Connecting to external MQTT broker %s:%d\n", host, port);
        panel_settings_sync_begin();
        atomic_store(&received_data, false);
        bool started = panel_mqtt_client_start(host, port, topic, client_received, client_disconnected);
        uint64_t start = panel_now_ms(), idle_since = start;
        while (started && current() && panel_settings_network_ready() && panel_mqtt_client_poll()) {
            if (panel_mqtt_client_ready()) {
                backoff = 1;
                panel_master_tick(host, port);
                panel_mqtt_broker_tick();
            } else {
                // A slow retained replay can precede the final subscription ACK.
                // Keep the idle timeout, and bound a continuous stream with no ACK.
                uint64_t now = panel_now_ms();
                if (atomic_exchange(&received_data, false)) idle_since = now;
                if (now - idle_since >= 5000 || now - start >= 30000) break;
            }
        }
        panel_mqtt_client_stop();
        invalidate_transport();
        uint64_t retry_at = panel_now_ms() + backoff * 1000;
        while (current() && panel_now_ms() < retry_at) pause_worker();
        if (backoff < 30) backoff = backoff < 16 ? backoff * 2 : 30;
    }
#ifndef PANEL_MQTT_EXTERNAL_ONLY
    panel_mqtt_set_publisher(NULL);
#endif
}

void panel_mqtt_service_prepare(void)
{
    atomic_store(&stopping, false);
}

void panel_mqtt_service_run(void)
{
    if (!panel_master_init()) fprintf(stderr, "Cannot initialize CV master identity; CV switching disabled\n");
    while (!atomic_load(&stopping)) {
        panel_settings_snapshot_t settings;
        panel_settings_snapshot(&settings);
        active_revision = settings.mqtt_revision;
        panel_master_join();
        panel_control_broker_stopped();
        panel_heishamon_transport_lost();
        if (settings.mqtt_external) run_external(&settings);
#ifndef PANEL_MQTT_EXTERNAL_ONLY
        else run_internal();
#endif
        invalidate_transport();
        while (current()) pause_worker();
    }
}

void panel_mqtt_service_stop(void)
{
    atomic_store(&stopping, true);
#ifndef PANEL_MQTT_EXTERNAL_ONLY
    panel_mqtt_broker_stop();
#endif
}

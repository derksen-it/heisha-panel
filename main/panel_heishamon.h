#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "panel_switchbot.h"

#define PANEL_HEISHAMON_DEFAULT_PREFIX "panasonic_heat_pump"
#define PANEL_HEISHAMON_DEFAULT_STALE_MS 360000
#define PANEL_HEISHAMON_PREFIX_MAX 96

typedef enum {
    PANEL_HM_FLOW_TEMP, PANEL_HM_RETURN_TEMP, PANEL_HM_FLOW_TARGET,
    PANEL_HM_ZONE_TARGET, PANEL_HM_TANK_TEMP, PANEL_HM_TANK_TARGET,
    PANEL_HM_OUTDOOR_TEMP, PANEL_HM_FLOW_RATE, PANEL_HM_COMPRESSOR,
    PANEL_HM_POWER_STATE, PANEL_HM_VALVE, PANEL_HM_MODE, PANEL_HM_DEFROST,
    PANEL_HM_HEAT_IN, PANEL_HM_HEAT_OUT, PANEL_HM_DHW_IN, PANEL_HM_DHW_OUT,
    PANEL_HM_COOL_IN, PANEL_HM_COOL_OUT,
    PANEL_HM_EXTRA_HEAT_IN, PANEL_HM_EXTRA_HEAT_OUT,
    PANEL_HM_EXTRA_DHW_IN, PANEL_HM_EXTRA_DHW_OUT,
    PANEL_HM_EXTRA_COOL_IN, PANEL_HM_EXTRA_COOL_OUT,
    PANEL_HM_WATER_PRESSURE, PANEL_HM_CONTROLLER_TEMP,
    PANEL_HM_HEATING_MODE, PANEL_HM_ZONE_REQUEST,
    PANEL_HM_ZONE_SENSOR,
    PANEL_HM_HEATING_CONTROL, PANEL_HM_QUIET, PANEL_HM_POWERFUL, PANEL_HM_TANK_DELTA, PANEL_HM_FORCE_DHW,
    PANEL_HM_STERILIZATION, PANEL_HM_PUMP_SPEED,
    PANEL_HM_FIELD_COUNT,
} panel_hm_field_t;

typedef enum {
    PANEL_HM_OPERATING_HOURS, PANEL_HM_STARTS,
    PANEL_HM_CV_HEATER_HOURS, PANEL_HM_TANK_HEATER_HOURS,
    PANEL_HM_COUNTER_COUNT,
} panel_hm_counter_t;

#define PANEL_HM_PARAMETER_COUNT (PANEL_HM_FIELD_COUNT + PANEL_HM_COUNTER_COUNT + 1)
#define PANEL_HM_ERROR_PARAMETER (PANEL_HM_PARAMETER_COUNT - 1)
typedef struct {
    const char *topic, *http_topic;
    float minimum, maximum;
    bool integer;
} panel_hm_definition_t;

/* Temporary HTTP input, consumed atomically into the same model as MQTT. */
typedef struct {
    unsigned parameter;
    size_t length;
    char payload[64];
} panel_hm_http_update_t;

const panel_hm_definition_t *panel_heishamon_definition(unsigned parameter);
uint64_t panel_heishamon_http_plan(uint64_t now_ms, bool force,
                                 bool wanted[PANEL_HM_PARAMETER_COUNT]);
bool panel_heishamon_http_apply(const panel_hm_http_update_t *updates, size_t count,
                               uint64_t request_revision, uint64_t now_ms);
void panel_heishamon_http_missing(unsigned parameter, uint64_t request_revision, uint64_t now_ms);
void panel_heishamon_clear_http(void);
/* Result of a completed HTTP refresh; transport metadata only, no value cache. */
void panel_heishamon_http_result(bool success, uint64_t now_ms);

typedef enum {
    PANEL_HM_POWER_UNKNOWN, PANEL_HM_POWER_LEGACY, PANEL_HM_POWER_EXTRA,
} panel_hm_power_source_t;

typedef enum {
    PANEL_HM_WAITING, PANEL_HM_LIVE, PANEL_HM_OFFLINE,
    PANEL_HM_STALE, PANEL_HM_UNAVAILABLE,
} panel_hm_status_t;

typedef struct {
    bool known;
    float value;
    uint64_t updated_ms;
} panel_hm_reading_t;

typedef struct {
    bool known;
    uint32_t value;
    uint64_t updated_ms;
} panel_hm_counter_reading_t;

typedef struct {
    panel_hm_status_t status;
    panel_hm_status_t mqtt_status, http_status;
    /* MQTT command lifetime: configure, explicit Offline or broker loss.
     * Repeated Online and HTTP resets do not change this generation. */
    uint64_t mqtt_generation, function_revision;
    bool cv_warming_up;
    panel_hm_reading_t fields[PANEL_HM_FIELD_COUNT];
    panel_hm_counter_reading_t counters[PANEL_HM_COUNTER_COUNT];
    panel_hm_power_source_t power_source;
    panel_hm_reading_t delta_t, curve_correction;
    bool error_known, error_replay, fault_blocked, live_mqtt_feedback;
    bool room_target_pending;
    uint64_t sterilization_revision;
    uint64_t fault_id, fault_since_utc;
    char error[12];
    bool cop_known;
    float cop;
    panel_hm_reading_t electrical_power, thermal_power;
} panel_hm_snapshot_t;

/* The retained timestamp is metadata only. It never asserts or clears a pump fault. */
bool panel_fault_sync(uint64_t now_ms, uint64_t utc_ms, char value[16]);

/* Configure before starting the broker; resets the bounded current-value model. */
bool panel_heishamon_configure(const char *prefix, uint64_t stale_ms);
/* Payloads are length-delimited, not necessarily strings. No GUI calls here. */
bool panel_heishamon_receive_mqtt(const char *topic, const void *payload, size_t length,
                                 uint64_t now_ms, bool replay);
static inline bool panel_heishamon_receive(const char *topic, const void *payload, size_t length, uint64_t now_ms)
{
    return panel_heishamon_receive_mqtt(topic, payload, length, now_ms, false);
}
void panel_heishamon_snapshot(uint64_t now_ms, panel_hm_snapshot_t *snapshot);
void panel_heishamon_transport_lost(void);
/* Resolve retained UTC time to a local monotonic deadline on every panel.
 * A zero output clears the retained timer. Only the master publishes it. */
bool panel_cv_warmup_sync(uint64_t now_ms, uint64_t utc_ms, uint64_t *deadline);

/* External room sensors: one topic level, bounded latest values, no history.
 * Ordinary MQTT sensors may report only changes. Meter Plus broadcasts expire. */
#define PANEL_ROOM_SENSOR_MAX 16
/* Reserve a separate quota for periodic Meter Plus readings. */
#define PANEL_ROOM_DISCOVERY_MAX (2 * PANEL_ROOM_SENSOR_MAX)
#define PANEL_ROOM_TOPIC_MAX 127
typedef struct {
    char topic[PANEL_ROOM_TOPIC_MAX + 1];
    panel_hm_reading_t temperature;
    panel_meter_t meter;
    uint64_t radio_ms, published_ms;
    /* Discovery lifetime is independent of control and local target edits. */
    uint64_t visible_until_ms;
    bool local_meter, cached_meter;
} panel_room_sensor_t;
typedef struct {
    panel_room_sensor_t sensors[PANEL_ROOM_DISCOVERY_MAX];
    size_t count;
    char selected[PANEL_ROOM_TOPIC_MAX + 1];
    panel_hm_reading_t temperature;
} panel_room_snapshot_t;
typedef struct {
    char ids[PANEL_ROOM_SENSOR_MAX][13];
    size_t count;
} panel_meter_sharing_t;

void panel_room_meter_sharing(panel_meter_sharing_t *out);
void panel_room_set_meter_sharing(const panel_meter_sharing_t *sharing);
const char *panel_room_meter_id(const char *topic);
bool panel_room_meter_receive(const char *topic, const panel_meter_t *meter, uint64_t now);
void panel_room_meter_publish(uint64_t now, bool (*publish)(const char *, const char *));
bool panel_room_topic_valid(const char *topic);
bool panel_room_select(const char *topic);
void panel_room_snapshot(uint64_t now_ms, panel_room_snapshot_t *snapshot);
typedef struct {
    panel_hm_reading_t temperature, target;
    bool curve_auto, local_meter;
    panel_meter_t meter;
} panel_room_history_t;
void panel_room_history_snapshot(uint64_t now_ms, panel_room_history_t *out);

/* Shared room target topics, independent of pump feedback. */
bool panel_target_topic_valid(const char *topic);
bool panel_target_select(const char *topic);
bool panel_room_topic_visible(const panel_room_snapshot_t *view, size_t index, uint64_t now);
void panel_target_snapshot(panel_room_snapshot_t *snapshot);
void panel_target_apply(int tenths, bool live_edit);
void panel_target_restore_shared(int tenths);
void panel_target_receive_local(int tenths, bool replay);
/* Keep the latest edit pending until the transport accepts it. Only the master seeds. */
bool panel_target_publication(char topic[PANEL_ROOM_TOPIC_MAX + 1], int *tenths, bool seed);
void panel_target_published(const char *topic, int tenths);
bool panel_tank_goal_seed(int *value, uint64_t *revision);
int panel_target_preference(char topic[PANEL_ROOM_TOPIC_MAX + 1]);

/* Shared retained preference. Only explicit edits override a retained snapshot. */
void panel_prevention_set(bool enabled, bool edited);
bool panel_prevention_get(bool *enabled, bool *publish, bool seed);
void panel_prevention_published(bool enabled);

#define PANEL_POWERFUL_THRESHOLD_DEFAULT 10
#define PANEL_POWERFUL_STOP_DEFAULT 2
#define PANEL_CV_STEP_UP_DEFAULT 30
#define PANEL_CV_STEP_DOWN_DEFAULT 15
#define PANEL_CV_STEP_MAX_MINUTES 1440
void panel_room_set_cv_step(bool up, int minutes);
void panel_room_set_powerful_enabled(bool start, bool stop);
void panel_room_set_curve_auto(bool enabled);
void panel_curve_wait_for_sync(bool waiting);
void panel_room_set_powerful_stop(int tenths);
void panel_room_set_powerful_threshold(int tenths);
/* Restore a saved preference without overriding a selected MQTT target. */
void panel_target_restore_local(int tenths, bool known);
typedef struct {
    panel_hm_reading_t temperature, target;
    uint64_t configuration_revision;
    uint64_t fell_to_target;  // Revision of a live drop to exactly the target.
    bool brake_saved, return_pending;
    int before_brake;
    /* Nonzero only for a qualifying target edit, never a room reading alone. */
    uint64_t powerful_edit;
    int cv_step_up_minutes, cv_step_down_minutes;
    int powerful_stop_tenths;
    bool powerful_stop_enabled, curve_auto, curve_sync_pending;
} panel_room_control_input_t;
/* Atomic, compact view of the same selected room and effective UI target. */
void panel_room_control_input(panel_room_control_input_t *input);
void panel_room_clear_drop(uint64_t drop);
void panel_brake_sent(int previous, bool returning, uint64_t configuration, uint64_t session, uint64_t feedback);
void panel_brake_clear(uint64_t configuration);
/* Only live MQTT feedback can confirm a command. HTTP and retained replay return revision zero. */
uint64_t panel_heishamon_mqtt_revision(panel_hm_field_t field, int expected, bool *matches);

/* Configured local command topic; no broker/proxy address belongs in the model. */
bool panel_heishamon_command_topic(const char *command, char *topic, size_t capacity);
bool panel_heishamon_prefix(char *output, size_t capacity);

/* User tank goal: independent of the pump's operational DHW target. */
typedef struct { bool known; int value; uint64_t revision; } panel_tank_goal_t;
void panel_tank_goal_snapshot(panel_tank_goal_t *goal);
void panel_tank_goal_restore(int value, bool known);
bool panel_tank_goal_set(int value);
bool panel_tank_goal_schedule(int value);
void panel_tank_goal_cancel_schedule(void);
bool panel_tank_goal_topic(char *topic, size_t capacity);
bool panel_tank_goal_publication(int *value, uint64_t *revision);
void panel_tank_goal_published(uint64_t revision);
bool panel_tank_goal_save(int *value, uint64_t *revision);
void panel_tank_goal_saved(uint64_t revision);

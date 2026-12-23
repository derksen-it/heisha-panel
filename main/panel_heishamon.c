#ifndef ESP_PLATFORM
#define _POSIX_C_SOURCE 200809L
#endif
#include "panel_psram.h"
#include "panel_time.h"
#include "panel_heishamon.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* One fixed-size model, protected across the MQTT worker and the LVGL thread. */
static uint64_t revision, powerful_edit, fell_to_target;
static struct { bool configured, enabled, pending, synced; } prevention;
static int shared_target_tenths;
static bool shared_target_received;
static int powerful_threshold = PANEL_POWERFUL_THRESHOLD_DEFAULT;
static bool curve_auto, curve_sync_pending;
static bool powerful_start_enabled = true, powerful_stop_enabled = true;
static int cv_up_minutes = PANEL_CV_STEP_UP_DEFAULT;
static int cv_down_minutes = PANEL_CV_STEP_DOWN_DEFAULT;
static int powerful_stop = PANEL_POWERFUL_STOP_DEFAULT;
static struct { panel_tank_goal_t value; bool publish, dirty, published_this_session, scheduled; } tank_goal;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static char prefix[PANEL_HEISHAMON_PREFIX_MAX + 1] = PANEL_HEISHAMON_DEFAULT_PREFIX;
static uint64_t stale_ms = PANEL_HEISHAMON_DEFAULT_STALE_MS;
static PANEL_EXTERNAL_BSS struct {
    panel_hm_reading_t fields[PANEL_HM_FIELD_COUNT];
    panel_hm_counter_reading_t counters[PANEL_HM_COUNTER_COUNT];
    bool offline, unavailable, extra_seen, legacy_seen, error_known, power_epoch_known;
    uint64_t function_revision, sterilization_revision;
    bool cv_was_off;
    uint64_t cv_warmup_until, cv_warmup_utc, pending_warmup_utc;
    uint64_t pending_warmup_since;
    struct {
        uint64_t sent_ms;
        int target_tenths, previous;
        bool confirmed, returning;
    } brake;
    uint64_t power_epoch_ms;
    uint64_t error_ms;
    struct {
        char code[4], peer_code[4];
        uint64_t id, first_ms, utc, peer_utc;
        uint64_t boundary_ms;
        bool has_boundary;
    } fault;
    bool mqtt_received, mqtt_offline, mqtt_unavailable, http_received, http_failed;
    uint64_t mqtt_ms, http_ms, live_mqtt_ms;
    bool live_mqtt_received;
    char error[12];
    struct {
        uint64_t revision, http_attempt_ms;
        enum { SOURCE_NONE, SOURCE_MQTT, SOURCE_HTTP } source;
        bool http_attempted, replay;
    } tracking[PANEL_HM_PARAMETER_COUNT];
    uint64_t availability_revision, mqtt_generation;
} model;

static const panel_hm_definition_t definitions[PANEL_HM_PARAMETER_COUNT] = {
    [PANEL_HM_FLOW_TEMP] = {"main/Main_Outlet_Temp", "TOP6", -40, 120, false},
    [PANEL_HM_RETURN_TEMP] = {"main/Main_Inlet_Temp", "TOP5", -40, 120, false},
    [PANEL_HM_FLOW_TARGET] = {"main/Main_Target_Temp", "TOP7", 5, 80, false},
    [PANEL_HM_ZONE_TARGET] = {"main/Z1_Water_Target_Temp", "TOP42", 5, 80, false},
    [PANEL_HM_TANK_TEMP] = {"main/DHW_Temp", "TOP10", -20, 90, false},
    [PANEL_HM_TANK_TARGET] = {"main/DHW_Target_Temp", "TOP9", 20, 75, false},
    [PANEL_HM_OUTDOOR_TEMP] = {"main/Outside_Temp", "TOP14", -60, 65, false},
    [PANEL_HM_FLOW_RATE] = {"main/Pump_Flow", "TOP1", 0, 200, false},
    [PANEL_HM_PUMP_SPEED] = {"main/Pump_Speed", "TOP65", 0, 20000, true},
    [PANEL_HM_COMPRESSOR] = {"main/Compressor_Freq", "TOP8", 0, 200, true},
    [PANEL_HM_POWER_STATE] = {"main/Heatpump_State", "TOP0", 0, 1, true},
    [PANEL_HM_VALVE] = {"main/ThreeWay_Valve_State", "TOP20", 0, 1, true},
    [PANEL_HM_MODE] = {"main/Operating_Mode_State", "TOP4", 0, 8, true},
    [PANEL_HM_DEFROST] = {"main/Defrosting_State", "TOP26", 0, 1, true},
    [PANEL_HM_HEAT_IN] = {"main/Heat_Power_Consumption", "TOP16", 0, 60000, false},
    [PANEL_HM_HEAT_OUT] = {"main/Heat_Power_Production", "TOP15", 0, 60000, false},
    [PANEL_HM_DHW_IN] = {"main/DHW_Power_Consumption", "TOP41", 0, 60000, false},
    [PANEL_HM_DHW_OUT] = {"main/DHW_Power_Production", "TOP40", 0, 60000, false},
    [PANEL_HM_COOL_IN] = {"main/Cool_Power_Consumption", "TOP39", 0, 60000, false},
    [PANEL_HM_COOL_OUT] = {"main/Cool_Power_Production", "TOP38", 0, 60000, false},
    [PANEL_HM_EXTRA_HEAT_IN] = {"extra/Heat_Power_Consumption_Extra", "XTOP0", 0, 60000, false},
    [PANEL_HM_EXTRA_HEAT_OUT] = {"extra/Heat_Power_Production_Extra", "XTOP3", 0, 60000, false},
    [PANEL_HM_EXTRA_DHW_IN] = {"extra/DHW_Power_Consumption_Extra", "XTOP2", 0, 60000, false},
    [PANEL_HM_EXTRA_DHW_OUT] = {"extra/DHW_Power_Production_Extra", "XTOP5", 0, 60000, false},
    [PANEL_HM_EXTRA_COOL_IN] = {"extra/Cool_Power_Consumption_Extra", "XTOP1", 0, 60000, false},
    [PANEL_HM_EXTRA_COOL_OUT] = {"extra/Cool_Power_Production_Extra", "XTOP4", 0, 60000, false},
    [PANEL_HM_WATER_PRESSURE] = {"main/Water_Pressure", "TOP115", 0, 10, false},
    [PANEL_HM_CONTROLLER_TEMP] = {"main/Room_Thermostat_Temp", "TOP33", -20, 50, false},
    [PANEL_HM_HEATING_MODE] = {"main/Heating_Mode", "TOP76", 0, 1, true},
    [PANEL_HM_ZONE_REQUEST] = {"main/Z1_Heat_Request_Temp", "TOP27", -5, 80, true},
    [PANEL_HM_ZONE_SENSOR] = {"main/Z1_Sensor_Settings", "TOP111", 0, 3, true},
    [PANEL_HM_HEATING_CONTROL] = {"main/Heating_Control", "TOP139", 0, 1, true},
    [PANEL_HM_QUIET] = {"main/Quiet_Mode_Level", "TOP18", 0, 3, true},
    [PANEL_HM_POWERFUL] = {"main/Powerful_Mode_Time", "TOP17", 0, 3, true},
    [PANEL_HM_STERILIZATION] = {"main/Sterilization_State", "TOP69", 0, 1, true},
    [PANEL_HM_FORCE_DHW] = {"main/Force_DHW_State", "TOP2", 0, 1, true},
    [PANEL_HM_TANK_DELTA] = {"main/DHW_Heat_Delta", "TOP22", -12, -2, true},
    [PANEL_HM_FIELD_COUNT + 0] = {"main/Operations_Hours", "TOP11", 0, 0, true},
    [PANEL_HM_FIELD_COUNT + 1] = {"main/Operations_Counter", "TOP12", 0, 0, true},
    [PANEL_HM_FIELD_COUNT + 2] = {"main/Room_Heater_Operations_Hours", "TOP90", 0, 0, true},
    [PANEL_HM_FIELD_COUNT + 3] = {"main/DHW_Heater_Operations_Hours", "TOP91", 0, 0, true},
    [PANEL_HM_ERROR_PARAMETER] = {"main/Error", "TOP44", 0, 0, false},
};

/* Counters remain exact throughout uint32_t range; never round through float. */
static bool counter_number(const char *text, uint32_t *value)
{
    if (!*text) return false;
    uint32_t result = 0;
    for (; *text; ++text) {
        if (*text < '0' || *text > '9') return false;
        unsigned digit = (unsigned)(*text - '0');
        if (result > (UINT32_MAX - digit) / 10) return false;
        result = result * 10 + digit;
    }
    *value = result;
    return true;
}

static void clear_readings(void)
{
    memset(model.fields, 0, sizeof(model.fields));
    memset(model.counters, 0, sizeof(model.counters));
    model.error_known = false;
    for (unsigned i = 0; i < PANEL_HM_PARAMETER_COUNT; ++i) {
        memset(&model.tracking[i], 0, sizeof(model.tracking[i]));
        model.tracking[i].revision = ++revision;
    }
}

bool panel_heishamon_configure(const char *value, uint64_t expiry)
{
    if (!value || expiry < 1000) return false;
    size_t length = 0;
    while (value[length] && length <= PANEL_HEISHAMON_PREFIX_MAX) ++length;
    if (!length || length > PANEL_HEISHAMON_PREFIX_MAX || value[0] == '/' || value[length - 1] == '/') return false;
    if (strchr(value, '+') || strchr(value, '#')) return false;
    if (pthread_mutex_lock(&mutex) != 0) return false;
    memcpy(prefix, value, length + 1);
    stale_ms = expiry;
    fell_to_target = 0;
    memset(&model, 0, sizeof(model));
    powerful_edit = 0;
    memset(&tank_goal, 0, sizeof(tank_goal));
    memset(&prevention, 0, sizeof(prevention));
    shared_target_tenths = 0;
    shared_target_received = false;
    model.availability_revision = ++revision;
    model.mqtt_generation = model.availability_revision;
    pthread_mutex_unlock(&mutex);
    return true;
}

static bool number(const char *text, float minimum, float maximum, bool integer, float *value)
{
    /* strtof alone also accepts hex, NaN and infinity; accept decimal data only. */
    const char *cursor = text;
    if (*cursor == '-' || *cursor == '+') ++cursor;
    bool digit = false, dot = false;
    for (; *cursor; ++cursor) {
        if (*cursor >= '0' && *cursor <= '9') digit = true;
        else if (*cursor == '.' && !dot) dot = true;
        else return false;
    }
    if (!digit) return false;
    errno = 0;
    char *end;
    double parsed = strtod(text, &end);
    if (errno || *end || !isfinite(parsed) || parsed < minimum || parsed > maximum) return false;
    if (integer && trunc(parsed) != parsed) return false;
    *value = (float)parsed;
    return true;
}

static PANEL_EXTERNAL_BSS panel_room_snapshot_t room_model, target_model;
static panel_hm_reading_t local_room_target;
static uint64_t room_control_revision;
static bool target_pending;

static panel_hm_reading_t effective_room_target(void)
{
    return *target_model.selected ? target_model.temperature : local_room_target;
}

static void clear_brake(void)
{
    memset(&model.brake, 0, sizeof(model.brake));
}

// Keep the offset through a CV stop, even when TOP27 beats the send callback.
// Only a return before an automatic restart needs an explicit confirmation gate.
void panel_brake_sent(int previous, bool returning, uint64_t configuration, uint64_t session, uint64_t feedback)
{
    pthread_mutex_lock(&mutex);
    panel_hm_reading_t target = effective_room_target();
    if (curve_auto && target.known && configuration == room_control_revision &&
        session == model.mqtt_generation && previous > -5 && previous <= 5) {
        // The receive thread may already have processed the reply.
        bool replied = model.tracking[PANEL_HM_ZONE_REQUEST].revision > feedback &&
            model.tracking[PANEL_HM_ZONE_REQUEST].source == SOURCE_MQTT &&
            !model.tracking[PANEL_HM_ZONE_REQUEST].replay && model.fields[PANEL_HM_ZONE_REQUEST].known;
        int offset = (int)model.fields[PANEL_HM_ZONE_REQUEST].value;
        if (returning && replied && offset == previous - 1) {
            clear_brake();
        } else if (returning || !model.brake.confirmed) {
            model.brake.target_tenths = (int)lroundf(target.value * 10);
            model.brake.previous = previous;
            model.brake.sent_ms = panel_now_ms();
            model.brake.returning = returning;
            model.brake.confirmed = returning || (replied && offset == -5);
        }
    }
    pthread_mutex_unlock(&mutex);
}

void panel_brake_clear(uint64_t configuration)
{
    pthread_mutex_lock(&mutex);
    if (configuration == room_control_revision) clear_brake();
    pthread_mutex_unlock(&mutex);
}

void panel_room_set_powerful_enabled(bool start, bool stop)
{
    pthread_mutex_lock(&mutex);
    powerful_start_enabled = start;
    powerful_stop_enabled = stop;
    if (!start) powerful_edit = 0;
    pthread_mutex_unlock(&mutex);
}

void panel_curve_wait_for_sync(bool waiting)
{
    pthread_mutex_lock(&mutex);
    if (waiting) clear_brake();
    curve_sync_pending = waiting;
    pthread_mutex_unlock(&mutex);
}

void panel_room_set_curve_auto(bool enabled)
{
    pthread_mutex_lock(&mutex);
    if (enabled != curve_auto) {
        if (!enabled) clear_brake();
        fell_to_target = 0;
        ++model.function_revision;
        ++room_control_revision;
    }
    curve_auto = enabled;
    pthread_mutex_unlock(&mutex);
}

void panel_room_set_cv_step(bool up, int minutes)
{
    if (minutes < 1 || minutes > PANEL_CV_STEP_MAX_MINUTES) return;
    pthread_mutex_lock(&mutex);
    if (up) cv_up_minutes = minutes;
    else cv_down_minutes = minutes;
    pthread_mutex_unlock(&mutex);
}

void panel_room_set_powerful_stop(int tenths)
{
    pthread_mutex_lock(&mutex);
    powerful_stop = tenths;
    pthread_mutex_unlock(&mutex);
}

void panel_room_set_powerful_threshold(int tenths)
{
    pthread_mutex_lock(&mutex);
    powerful_threshold = tenths;
    powerful_edit = 0;
    pthread_mutex_unlock(&mutex);
}

const char *panel_room_meter_id(const char *topic)
{
    static const char root[] = "sensors/switchbot_";
    if (!topic || strncmp(topic, root, sizeof(root) - 1)) return NULL;
    const char *id = topic + sizeof(root) - 1;
    return strspn(id, "0123456789ABCDEF") == 12 && !strcmp(id + 12, "/temperature") ? id : NULL;
}

static void expire_meters(uint64_t now)
{
    for (size_t i = 0; i < room_model.count; ++i) {
        panel_room_sensor_t *sensor = &room_model.sensors[i];
        if (sensor->local_meter && now >= sensor->radio_ms + 60000) sensor->local_meter = false;
        if (sensor->temperature.known && now >= sensor->temperature.updated_ms + 60000 &&
            panel_room_meter_id(sensor->topic)) sensor->temperature.known = false;
    }
    if (room_model.temperature.known && now >= room_model.temperature.updated_ms + 60000 &&
        panel_room_meter_id(room_model.selected)) {
        room_model.temperature.known = false;
        fell_to_target = 0;
        powerful_edit = 0;
    }
}

/* Compare the measured temperature without rounding it to display precision.
 * Subtract in integer tenths so equality is stable for decimal MQTT targets. */
static bool exceeds_powerful_threshold(panel_hm_reading_t target)
{
    if (!room_model.temperature.known || !target.known) return false;
    int boundary = (int)lroundf(target.value * 10) - powerful_threshold;
    return room_model.temperature.value < boundary / 10.0f;
}

static void target_changed(panel_hm_reading_t target, bool live_edit)
{
    if (!curve_sync_pending) clear_brake();
    expire_meters(panel_now_ms());
    fell_to_target = 0;
    ++room_control_revision;
    powerful_edit = powerful_start_enabled && live_edit && exceeds_powerful_threshold(target) ? room_control_revision : 0;
}

static bool external_topic_valid(const char *topic, const char *root, const char *suffix)
{
    if (!topic) return false;
    size_t length = 0, root_length = strlen(root);
    while (length <= PANEL_ROOM_TOPIC_MAX && topic[length]) ++length;
    if (length > PANEL_ROOM_TOPIC_MAX || length <= root_length || strncmp(topic, root, root_length)) return false;
    const char *end = strchr(topic + root_length, '/');
    if (!end || end == topic + root_length || strcmp(end, suffix)) return false;
    for (const unsigned char *p = (const unsigned char *)topic; *p; ++p)
        if (*p < 33 || *p > 126 || *p == '+' || *p == '#') return false;
    return true;
}

bool panel_room_topic_valid(const char *topic)
{
    return external_topic_valid(topic, "sensors/", "/temperature");
}

bool panel_target_topic_valid(const char *topic)
{
    return external_topic_valid(topic, "sensors/", "/target_temperature");
}

static bool external_select(panel_room_snapshot_t *source, const char *topic, bool target)
{
    if (!topic || (*topic && !(target ? panel_target_topic_valid(topic) : panel_room_topic_valid(topic)))) return false;
    pthread_mutex_lock(&mutex);
    if (strcmp(source->selected, topic)) {
        if (!curve_sync_pending) clear_brake();
        if (target) target_pending = false;
        powerful_edit = 0;
        ++room_control_revision;
        fell_to_target = 0;
        strcpy(source->selected, topic);
        memset(&source->temperature, 0, sizeof(source->temperature));
        for (size_t i = 0; i < source->count; ++i)
            if (!source->sensors[i].cached_meter && !strcmp(source->sensors[i].topic, topic))
                source->temperature = source->sensors[i].temperature;
        if (target) {
            shared_target_received = source->temperature.known;
            shared_target_tenths = source->temperature.known ? (int)lroundf(source->temperature.value * 10) : 0;
        }
    }
    pthread_mutex_unlock(&mutex);
    return true;
}

bool panel_room_select(const char *topic) { return external_select(&room_model, topic, false); }
bool panel_target_select(const char *topic) { return external_select(&target_model, topic, true); }

static panel_meter_sharing_t shared_meters;

void panel_room_meter_sharing(panel_meter_sharing_t *out)
{
    pthread_mutex_lock(&mutex);
    *out = shared_meters;
    pthread_mutex_unlock(&mutex);
}

void panel_room_set_meter_sharing(const panel_meter_sharing_t *sharing)
{
    pthread_mutex_lock(&mutex);
    shared_meters = sharing && sharing->count <= PANEL_ROOM_SENSOR_MAX ? *sharing : (panel_meter_sharing_t){0};
    pthread_mutex_unlock(&mutex);
}

static bool meter_shared(const char *topic)
{
    const char *id = panel_room_meter_id(topic);
    if (!id) return false;
    for (size_t i = 0; i < shared_meters.count; ++i)
        if (!strncmp(id, shared_meters.ids[i], 12)) return true;
    return false;
}

bool panel_room_topic_visible(const panel_room_snapshot_t *view, size_t index, uint64_t now)
{
    if (!view || index >= view->count) return false;
    const panel_room_sensor_t *entry = &view->sensors[index];
    return (entry->visible_until_ms && now <= entry->visible_until_ms) ||
           !strcmp(entry->topic, view->selected);
}

/* Keep the ordinary MQTT and Meter Plus quotas independent. When the meter
 * quota fills, make room for a saved publisher before an incidental reading. */
static size_t discovery_slot(const panel_room_snapshot_t *source, const char *topic, uint64_t now, bool cached)
{
    bool meter = panel_room_meter_id(topic) != NULL;
    size_t count = 0, expired = SIZE_MAX, oldest = SIZE_MAX, selected = SIZE_MAX, preview = SIZE_MAX;
    for (size_t i = 0; i < source->count; ++i) {
        const panel_room_sensor_t *entry = &source->sensors[i];
        if ((panel_room_meter_id(entry->topic) != NULL) != meter) continue;
        ++count;
        if (!meter) {
            if (!panel_room_topic_visible(source, i, now)) expired = i;
            continue;
        }
        if (!entry->temperature.known && !entry->local_meter) expired = i;
        if (meter_shared(entry->topic)) continue;
        if (!strcmp(entry->topic, source->selected)) {
            selected = i;
            continue;
        }
        if (entry->cached_meter) preview = i;
        if (oldest == SIZE_MAX || entry->temperature.updated_ms < source->sensors[oldest].temperature.updated_ms)
            oldest = i;
    }
    if (count < PANEL_ROOM_SENSOR_MAX) return source->count;
    if (expired != SIZE_MAX) return expired;
    if (!meter) return SIZE_MAX;
    if (cached) return !strcmp(source->selected, topic) ? preview : SIZE_MAX;
    if (preview != SIZE_MAX) return preview;
    if (meter_shared(topic) && oldest == SIZE_MAX) {
        /* All remaining slots are shared except the selected, unshared meter.
         * Its current value is held separately for room control. */
        return selected;
    }
    return meter_shared(topic) || !strcmp(topic, source->selected) ? oldest : SIZE_MAX;
}

#define CV_WARMUP_MS (30ULL * 60 * 1000)

static bool cv_warming_up(uint64_t now_ms)
{
    return now_ms < model.cv_warmup_until ||
        (model.pending_warmup_utc && now_ms < model.pending_warmup_since + CV_WARMUP_MS);
}

static bool external_receive_locked(panel_room_snapshot_t *source, const char *topic,
                                    const void *payload, size_t length, uint64_t now, bool target, bool replay)
{
    if (!(target ? panel_target_topic_valid(topic) : panel_room_topic_valid(topic))) return false;
    char text[32];
    float value = 0;
    bool valid = payload && length && length < sizeof(text) && !memchr(payload, 0, length);
    if (valid) {
        memcpy(text, payload, length); text[length] = 0;
        valid = number(text, target ? 5 : -50, target ? 35 : 60, false, &value);
        if (valid && target) {
            double tenths = strtod(text, NULL) * 10;
            valid = fabs(tenths - round(tenths)) < 1e-8;
        }
    }
    panel_hm_reading_t reading = {.known = valid, .value = value, .updated_ms = now};
    bool cached = replay && !target && panel_room_meter_id(topic);
    if (cached && !valid) return true;
    if (!cached && !strcmp(source->selected, topic)) {
        /* A retained subscription snapshot may arrive before or after our first
         * publish. Only live feedback can supersede an explicit pending edit. */
        if (target && replay && (target_pending || shared_target_received ||
                                 (!valid && shared_target_tenths))) return true;
        if (target && valid) shared_target_received = true;
        if (target) target_pending = false;
        if (target && (source->temperature.known != valid ||
            (valid && source->temperature.value != value)))
            target_changed(reading, source->temperature.known && !replay);
        if (!target) {
            panel_hm_reading_t goal = effective_room_target();
            bool drop = valid && !replay && curve_auto && !curve_sync_pending && !cv_warming_up(now) &&
                source->temperature.known && goal.known &&
                source->temperature.value > goal.value && value == goal.value;
            fell_to_target = drop ? ++revision : 0;
        }
        source->temperature = reading;
        if (target && valid) shared_target_tenths = (int)lroundf(value * 10);
        if (!target && powerful_edit &&
            !exceeds_powerful_threshold(effective_room_target()))
            powerful_edit = 0;
    }
    size_t index = 0;
    while (index < source->count && strcmp(source->sensors[index].topic, topic)) ++index;
    /* Invalid new publications do not fill the discovery list. */
    if (index == source->count) {
        if (!valid) return true;
        index = discovery_slot(source, topic, now, cached);
        if (index == SIZE_MAX) return true;
        if (index == source->count) ++source->count;
        memset(&source->sensors[index], 0, sizeof(source->sensors[index]));
        strcpy(source->sensors[index].topic, topic);
    }
    source->sensors[index].temperature = reading;
    source->sensors[index].cached_meter = cached;
    if (valid) source->sensors[index].visible_until_ms = now + 15 * 60 * 1000;
    return true;
}

static panel_room_sensor_t *room_sensor(const char *topic)
{
    for (size_t i = 0; i < room_model.count; ++i)
        if (!strcmp(room_model.sensors[i].topic, topic)) return &room_model.sensors[i];
    return NULL;
}

bool panel_room_meter_receive(const char *topic, const panel_meter_t *meter, uint64_t now)
{
    if (!panel_room_meter_id(topic) || !meter || meter->tenths < -500 || meter->tenths > 600 ||
        meter->humidity > 100 || (meter->battery > 100 && meter->battery != PANEL_BATTERY_UNKNOWN)) return false;
    char text[16];
    snprintf(text, sizeof(text), "%.1f", meter->tenths / 10.0);
    pthread_mutex_lock(&mutex);
    // A manufacturer frame alone has no model identifier. Only trust it
    // for a configured meter, never for discovering new devices.
    if (meter->battery == PANEL_BATTERY_UNKNOWN && strcmp(topic, room_model.selected) && !meter_shared(topic)) {
        pthread_mutex_unlock(&mutex);
        return false;
    }
    expire_meters(now);
    external_receive_locked(&room_model, topic, text, strlen(text), now, false, false);
    panel_room_sensor_t *sensor = room_sensor(topic);
    if (sensor) {
        sensor->meter = *meter;
        sensor->radio_ms = now;
        sensor->local_meter = true;
    }
    pthread_mutex_unlock(&mutex);
    return sensor != NULL;
}

/* Forward only new direct observations, independently of the CV selection.
 * MQTT callbacks can re-enter the model, so publish outside its mutex. */
void panel_room_meter_publish(uint64_t now, bool (*publish)(const char *, const char *))
{
    pthread_mutex_lock(&mutex);
    for (size_t i = 0; i < room_model.count; ++i) {
        panel_room_sensor_t *sensor = &room_model.sensors[i];
        if (!sensor->local_meter || !meter_shared(sensor->topic) || now < sensor->radio_ms || now - sensor->radio_ms > 5000 ||
            (sensor->published_ms && (now < sensor->published_ms + 10000 ||
                                      sensor->radio_ms <= sensor->published_ms))) continue;
        char topic[PANEL_ROOM_TOPIC_MAX + 1], payload[16];
        strcpy(topic, sensor->topic);
        int tenths = sensor->meter.tenths;
        pthread_mutex_unlock(&mutex);
        snprintf(payload, sizeof(payload), "%.1f", tenths / 10.0);
        bool sent = publish(topic, payload);
        pthread_mutex_lock(&mutex);
        if (sent && !strcmp(topic, sensor->topic)) sensor->published_ms = now;
    }
    pthread_mutex_unlock(&mutex);
}

void panel_room_snapshot(uint64_t now, panel_room_snapshot_t *snapshot)
{
    if (!snapshot) return;
    pthread_mutex_lock(&mutex);
    expire_meters(now);
    *snapshot = room_model;
    /* A retained value has no measurement timestamp. Expose it only in
     * the display snapshot, never to CV, Powerful or the master output. */
    if (!snapshot->temperature.known && panel_room_meter_id(snapshot->selected)) {
        const panel_room_sensor_t *sensor = room_sensor(snapshot->selected);
        if (sensor && sensor->cached_meter && sensor->temperature.known)
            snapshot->temperature = sensor->temperature;
    }
    pthread_mutex_unlock(&mutex);
}

void panel_target_snapshot(panel_room_snapshot_t *snapshot)
{
    if (!snapshot) return;
    pthread_mutex_lock(&mutex);
    *snapshot = target_model;
    pthread_mutex_unlock(&mutex);
}

void panel_target_apply(int tenths, bool live_edit)
{
    if (tenths < 50 || tenths > 350) return;
    pthread_mutex_lock(&mutex);
    panel_hm_reading_t previous = effective_room_target();
    local_room_target = (panel_hm_reading_t){.known = true, .value = tenths / 10.0f};
    if (!previous.known || previous.value != local_room_target.value)
        target_changed(local_room_target, live_edit);
    target_model.temperature = local_room_target;
    target_pending = *target_model.selected != 0;
    if (*target_model.selected) {
        shared_target_tenths = tenths;
        shared_target_received = true;
        size_t index = 0;
        while (index < target_model.count && strcmp(target_model.sensors[index].topic, target_model.selected)) ++index;
        if (index == target_model.count && index < PANEL_ROOM_SENSOR_MAX) {
            strcpy(target_model.sensors[index].topic, target_model.selected);
            ++target_model.count;
        }
        if (index < target_model.count) target_model.sensors[index].temperature = local_room_target;
    }
    pthread_mutex_unlock(&mutex);
}

void panel_target_receive_local(int tenths, bool replay)
{
    if (tenths < 50 || tenths > 350) return;
    pthread_mutex_lock(&mutex);
    bool known = local_room_target.known;
    if (!known || local_room_target.value != tenths / 10.0f) {
        local_room_target = (panel_hm_reading_t){.known = true, .value = tenths / 10.0f};
        if (!*target_model.selected) target_changed(local_room_target, known && !replay);
    }
    pthread_mutex_unlock(&mutex);
}

// Caller holds the model mutex.
static bool target_ready_to_publish(bool seed)
{
    return (target_pending || (seed && !shared_target_received)) &&
           *target_model.selected && shared_target_tenths && target_model.temperature.known;
}

bool panel_target_publication(char topic[PANEL_ROOM_TOPIC_MAX + 1], int *tenths, bool seed)
{
    pthread_mutex_lock(&mutex);
    bool ready = target_ready_to_publish(seed);
    if (ready) {
        strcpy(topic, target_model.selected);
        *tenths = shared_target_tenths;
    }
    pthread_mutex_unlock(&mutex);
    return ready;
}

void panel_target_published(const char *topic, int tenths)
{
    pthread_mutex_lock(&mutex);
    if (!strcmp(topic, target_model.selected) && tenths == shared_target_tenths) {
        target_pending = false;
        shared_target_received = true;
    }
    pthread_mutex_unlock(&mutex);
}

void panel_target_restore_shared(int tenths)
{
    if (tenths < 50 || tenths > 350) return;
    pthread_mutex_lock(&mutex);
    if (*target_model.selected && !target_model.temperature.known) {
        shared_target_tenths = tenths;
        target_model.temperature = (panel_hm_reading_t){.known = true, .value = tenths / 10.0f};
        target_changed(target_model.temperature, false);
    }
    pthread_mutex_unlock(&mutex);
}

int panel_target_preference(char topic[PANEL_ROOM_TOPIC_MAX + 1])
{
    pthread_mutex_lock(&mutex);
    strcpy(topic, target_model.selected);
    int tenths = shared_target_tenths;
    pthread_mutex_unlock(&mutex);
    return tenths;
}

void panel_target_restore_local(int tenths, bool known)
{
    known &= tenths >= 50 && tenths <= 350;
    pthread_mutex_lock(&mutex);
    panel_hm_reading_t restored = {.known = known, .value = known ? tenths / 10.0f : 0};
    if (!*target_model.selected &&
        (restored.known != local_room_target.known || restored.value != local_room_target.value)) {
        if (!curve_sync_pending) clear_brake();
        fell_to_target = 0;
        ++room_control_revision;
    }
    powerful_edit = 0;
    local_room_target = restored;
    pthread_mutex_unlock(&mutex);
}

void panel_room_history_snapshot(uint64_t now_ms, panel_room_history_t *out)
{
    pthread_mutex_lock(&mutex);
    expire_meters(now_ms);
    *out = (panel_room_history_t){
        .temperature = room_model.temperature,
        .target = effective_room_target(),
        .curve_auto = curve_auto,
    };
    const panel_room_sensor_t *sensor = room_sensor(room_model.selected);
    if (sensor && sensor->local_meter) {
        out->local_meter = true;
        out->meter = sensor->meter;
    }
    pthread_mutex_unlock(&mutex);
}

void panel_room_control_input(panel_room_control_input_t *input)
{
    pthread_mutex_lock(&mutex);
    expire_meters(panel_now_ms());
    input->temperature = room_model.temperature;
    input->target = effective_room_target();
    input->configuration_revision = room_control_revision;
    input->brake_saved = curve_auto && model.brake.confirmed && input->target.known &&
        model.brake.target_tenths == lroundf(input->target.value * 10);
    input->before_brake = model.brake.previous;
    input->return_pending = model.brake.returning;
    input->fell_to_target = fell_to_target;
    input->powerful_edit = powerful_edit;
    input->powerful_stop_tenths = powerful_stop;
    input->cv_step_up_minutes = cv_up_minutes;
    input->cv_step_down_minutes = cv_down_minutes;
    input->curve_auto = curve_auto;
    input->curve_sync_pending = curve_sync_pending;
    input->powerful_stop_enabled = powerful_stop_enabled;
    pthread_mutex_unlock(&mutex);
}

void panel_room_clear_drop(uint64_t drop)
{
    if (!drop) return;
    pthread_mutex_lock(&mutex);
    if (fell_to_target == drop) fell_to_target = 0;
    pthread_mutex_unlock(&mutex);
}

void panel_prevention_set(bool enabled, bool edited)
{
    pthread_mutex_lock(&mutex);
    prevention.configured = true;
    prevention.enabled = enabled;
    prevention.pending = edited;
    pthread_mutex_unlock(&mutex);
}

bool panel_prevention_get(bool *enabled, bool *publish, bool seed)
{
    pthread_mutex_lock(&mutex);
    bool configured = prevention.configured;
    *enabled = prevention.enabled;
    if (publish) *publish = prevention.pending || (seed && !prevention.synced);
    pthread_mutex_unlock(&mutex);
    return configured;
}

void panel_prevention_published(bool enabled)
{
    pthread_mutex_lock(&mutex);
    if (enabled == prevention.enabled) {
        prevention.pending = false;
        prevention.synced = true;
    }
    pthread_mutex_unlock(&mutex);
}

void panel_tank_goal_snapshot(panel_tank_goal_t *goal)
{
    pthread_mutex_lock(&mutex); *goal = tank_goal.value; pthread_mutex_unlock(&mutex);
}
void panel_tank_goal_restore(int value, bool known)
{
    pthread_mutex_lock(&mutex);
    tank_goal.value.known = known && value >= 40 && value <= 75;
    tank_goal.value.value = tank_goal.value.known ? value : 0;
    tank_goal.value.revision = ++revision;
    tank_goal.publish = tank_goal.dirty = tank_goal.published_this_session = tank_goal.scheduled = false;
    pthread_mutex_unlock(&mutex);
}
static bool set_tank_goal(int value, bool scheduled)
{
    if (value < 40 || value > 75) return false;
    pthread_mutex_lock(&mutex);
    if (scheduled && tank_goal.publish) {
        pthread_mutex_unlock(&mutex);
        return false;
    }
    tank_goal.scheduled = scheduled;
    if (!tank_goal.value.known || tank_goal.value.value != value) {
        tank_goal.value.known = true; tank_goal.value.value = value;
        tank_goal.value.revision = ++revision;
        tank_goal.publish = true; tank_goal.dirty = true;
    }
    pthread_mutex_unlock(&mutex); return true;
}
bool panel_tank_goal_set(int value) { return set_tank_goal(value, false); }
bool panel_tank_goal_schedule(int value) { return set_tank_goal(value, true); }
void panel_tank_goal_cancel_schedule(void)
{
    pthread_mutex_lock(&mutex);
    if (tank_goal.scheduled) tank_goal.publish = tank_goal.scheduled = false;
    pthread_mutex_unlock(&mutex);
}
bool panel_tank_goal_topic(char *topic, size_t capacity)
{
    if (!topic || !capacity) return false;
    pthread_mutex_lock(&mutex);
    int length = snprintf(topic, capacity, "heisha_panel/%s/tank_target", prefix);
    pthread_mutex_unlock(&mutex);
    return length > 0 && (size_t)length < capacity;
}
bool panel_tank_goal_publication(int *value, uint64_t *version)
{
    pthread_mutex_lock(&mutex);
    bool pending = tank_goal.publish;
    *value = tank_goal.value.value; *version = tank_goal.value.revision;
    pthread_mutex_unlock(&mutex); return pending;
}
bool panel_tank_goal_seed(int *value, uint64_t *version)
{
    pthread_mutex_lock(&mutex);
    bool seed = tank_goal.value.known && !tank_goal.published_this_session && !tank_goal.publish;
    *value = tank_goal.value.value;
    *version = tank_goal.value.revision;
    pthread_mutex_unlock(&mutex);
    return seed;
}
void panel_tank_goal_published(uint64_t version)
{
    pthread_mutex_lock(&mutex);
    if (version == tank_goal.value.revision) {
        tank_goal.publish = false;
        tank_goal.published_this_session = true;
    }
    pthread_mutex_unlock(&mutex);
}
bool panel_tank_goal_save(int *value, uint64_t *version)
{
    pthread_mutex_lock(&mutex);
    bool dirty = tank_goal.dirty;
    *value = tank_goal.value.value; *version = tank_goal.value.revision;
    pthread_mutex_unlock(&mutex); return dirty;
}
void panel_tank_goal_saved(uint64_t version)
{
    pthread_mutex_lock(&mutex);
    if (version == tank_goal.value.revision) tank_goal.dirty = false;
    pthread_mutex_unlock(&mutex);
}

static void start_cv_warmup(uint64_t now_ms)
{
    model.cv_warmup_until = now_ms + CV_WARMUP_MS;
    model.cv_warmup_utc = model.pending_warmup_utc = 0;
}

/* Track actual CV starts even between control ticks and while Auto is off.
 * A panel joining an already running system has not observed a start. */
static void track_cv_start(uint64_t now_ms, bool replay)
{
    const panel_hm_reading_t *power = &model.fields[PANEL_HM_POWER_STATE];
    const panel_hm_reading_t *mode = &model.fields[PANEL_HM_MODE];
    if ((power->known && power->value == 0) ||
        (mode->known && mode->value != 0 && mode->value != 4)) {
        model.cv_was_off = true;
        model.cv_warmup_until = model.cv_warmup_utc = model.pending_warmup_utc = 0;
    } else if (model.cv_was_off && power->known && mode->known) {
        model.cv_was_off = false;
        // A retained on state after reconnect cannot date the transition.
        if (!replay) start_cv_warmup(now_ms);
    }
}

/* A replay can arrive before pump state or before the ESP clock is set.
 * Never restart a local countdown from its own echo or a delayed replay. */
static void receive_warmup(const unsigned char *data, size_t length, uint64_t now_ms)
{
    if (!length) {
        model.pending_warmup_utc = 0;
        return;
    }
    if (length != 13 || data[0] == '0') return;
    uint64_t deadline = 0;
    for (size_t i = 0; i < length; ++i) {
        if (data[i] < '0' || data[i] > '9') return;
        deadline = deadline * 10 + data[i] - '0';
    }
    // A disconnected panel may have missed both a stop and a new start.
    // Accept a newer deadline even while the preceding timer is running.
    if (deadline == model.pending_warmup_utc || deadline <= model.cv_warmup_utc) return;
    model.pending_warmup_utc = deadline;
    model.pending_warmup_since = now_ms;
}

bool panel_cv_warmup_sync(uint64_t now_ms, uint64_t utc_ms, uint64_t *deadline)
{
    pthread_mutex_lock(&mutex);
    bool known = model.fields[PANEL_HM_POWER_STATE].known && model.fields[PANEL_HM_MODE].known;
    if (model.pending_warmup_utc) {
        if ((known && model.cv_was_off) || now_ms >= model.pending_warmup_since + CV_WARMUP_MS) {
            model.pending_warmup_utc = 0;
        } else if (utc_ms) {
            uint64_t end = model.pending_warmup_utc;
            model.pending_warmup_utc = 0;
            if (end > utc_ms && end <= utc_ms + CV_WARMUP_MS &&
                now_ms + (end - utc_ms) > model.cv_warmup_until) {
                model.cv_warmup_utc = end;
                model.cv_warmup_until = now_ms + (end - utc_ms);
            }
        }
    }
    bool ready = known && !curve_sync_pending && !model.pending_warmup_utc;
    if (now_ms < model.cv_warmup_until) {
        if (!model.cv_warmup_utc && utc_ms)
            model.cv_warmup_utc = utc_ms + (model.cv_warmup_until - now_ms);
        *deadline = model.cv_warmup_utc;
        if (!*deadline) ready = false;
    } else {
        *deadline = 0;
    }
    pthread_mutex_unlock(&mutex);
    return ready;
}

static void observe_fault(const char *code, uint64_t now_ms)
{
    if (!strcmp(code, "No error")) {
        memset(&model.fault, 0, sizeof(model.fault));
        model.fault.has_boundary = true;
        model.fault.boundary_ms = now_ms;
    } else if (strcmp(model.fault.code, code)) {
        if (model.fault.id) {
            model.fault.has_boundary = true;
            model.fault.boundary_ms = now_ms;
        }
        memcpy(model.fault.code, code, 4);
        model.fault.id = revision;
        model.fault.first_ms = now_ms;
        model.fault.utc = 0;
    }
}

static void receive_fault_time(const char *data, size_t length)
{
    if (!length) {
        model.fault.peer_utc = 0;
        return;
    }
    if (length != 14 || data[3] != ',' ||
        (data[0] != 'H' && data[0] != 'F') ||
        !isxdigit((unsigned char)data[1]) || !isxdigit((unsigned char)data[2])) return;
    uint64_t utc = 0;
    for (size_t i = 4; i < length; ++i) {
        if (data[i] < '0' || data[i] > '9') return;
        utc = utc * 10 + data[i] - '0';
    }
    if (utc < 1704067200) return;
    memcpy(model.fault.peer_code, data, 3);
    model.fault.peer_utc = utc;
}

// Use elapsed time if the clock synchronized after the first observation.
// Never attach an old retained timestamp to a recurrence after a known clear.
static void resolve_fault_time(uint64_t now_ms, uint64_t utc_ms)
{
    if (!utc_ms || now_ms < model.fault.first_ms) return;
    uint64_t elapsed = now_ms - model.fault.first_ms;
    if (!model.fault.utc && utc_ms > elapsed) model.fault.utc = (utc_ms - elapsed) / 1000;
    uint64_t peer = model.fault.peer_utc;
    if (!peer || peer >= model.fault.utc || strcmp(model.fault.peer_code, model.fault.code)) return;
    if (model.fault.has_boundary && now_ms >= model.fault.boundary_ms &&
        peer * 1000 + (now_ms - model.fault.boundary_ms) + 999 < utc_ms) return;
    model.fault.utc = peer;
}

bool panel_fault_sync(uint64_t now_ms, uint64_t utc_ms, char value[16])
{
    pthread_mutex_lock(&mutex);
    bool ready = model.error_known && !model.tracking[PANEL_HM_ERROR_PARAMETER].replay &&
                 now_ms >= model.error_ms && now_ms - model.error_ms <= stale_ms;
    value[0] = 0;
    if (model.fault.id) {
        resolve_fault_time(now_ms, utc_ms);
        if (!model.fault.utc || model.fault.utc > UINT32_MAX) ready = false;
        else snprintf(value, 16, "%.3s,%u", model.fault.code, (unsigned)model.fault.utc);
    }
    pthread_mutex_unlock(&mutex);
    return ready;
}

static bool receive_locked(const char *name, const void *payload, size_t length, uint64_t now_ms, bool http, bool replay)
{
    int field = -1, counter = -1;
    for (int i = 0; i < PANEL_HM_FIELD_COUNT; ++i)
        if (!strcmp(name, definitions[i].topic)) { field = i; break; }
    for (int i = 0; i < PANEL_HM_COUNTER_COUNT; ++i)
        if (!strcmp(name, definitions[PANEL_HM_FIELD_COUNT + i].topic)) { counter = i; break; }
    bool availability = !strcmp(name, "LWT");
    bool error = !strcmp(name, "main/Error");
    if (field < 0 && counter < 0 && !availability && !error) return false;
    char text[64] = {0};
    bool text_valid = length > 0 && length < sizeof(text);
    if (text_valid) {
        memcpy(text, payload, length);
        text_valid = memchr(text, '\0', length) == NULL;
        if (text_valid) {
            while (length && isspace((unsigned char)text[length - 1])) text[--length] = '\0';
            size_t start = 0;
            while (isspace((unsigned char)text[start])) ++start;
            memmove(text, text + start, strlen(text + start) + 1);
        }
    }
    if (availability) {
        if (text_valid && !strcmp(text, "Offline")) {
            model.availability_revision = ++revision;
            model.mqtt_generation = model.availability_revision;
            model.offline = true;
            model.mqtt_offline = true;
            if (!model.brake.confirmed) clear_brake();
            model.mqtt_received = model.live_mqtt_received = false;
            powerful_edit = 0;
            clear_readings();
        } else if (text_valid && !strcmp(text, "Online")) {
            model.availability_revision = ++revision;
            model.offline = false;
            model.mqtt_offline = false;
            model.mqtt_unavailable = false;
            model.unavailable = false;
        }
        goto done;
    }
    if (model.mqtt_offline && !http) goto done;  // Require a new Online after an explicit Offline.
    // A retained TOP69 cannot establish whether a cycle is running now.
    // Leave the field due for HTTP refresh until current feedback arrives.
    if (replay && field == PANEL_HM_STERILIZATION) goto done;
    // A subscription replay must never replace a newer live error or a confirmed clear.
    if (error && replay && model.tracking[PANEL_HM_ERROR_PARAMETER].source != SOURCE_NONE &&
        !model.tracking[PANEL_HM_ERROR_PARAMETER].replay) goto done;
    unsigned parameter = error ? PANEL_HM_ERROR_PARAMETER :
        counter >= 0 ? PANEL_HM_FIELD_COUNT + (unsigned)counter : (unsigned)field;
    model.tracking[parameter].revision = ++revision;
    model.tracking[parameter].source = http ? SOURCE_HTTP : SOURCE_MQTT;
    model.tracking[parameter].replay = replay;
    model.tracking[parameter].http_attempted = false;
    if (http) model.offline = false;
    else {
        model.mqtt_received = true;
        model.mqtt_unavailable = false;
        model.mqtt_ms = now_ms;
    }
    model.unavailable = false;
    if (counter >= 0) {
        panel_hm_counter_reading_t *reading = &model.counters[counter];
        reading->known = text_valid && counter_number(text, &reading->value);
        reading->updated_ms = now_ms;
    } else if (error) {
        model.error_ms = now_ms;
        model.error_known = text_valid && (!strcmp(text, "No error") ||
            (strlen(text) == 3 && (text[0] == 'H' || text[0] == 'F') &&
             isxdigit((unsigned char)text[1]) && isxdigit((unsigned char)text[2])));
        if (model.error_known) {
            memcpy(model.error, text, strlen(text) + 1);
            if (!replay) observe_fault(text, now_ms);
        }
    } else {
        panel_hm_reading_t *reading = &model.fields[field];
        bool legacy_power = field >= PANEL_HM_HEAT_IN && field <= PANEL_HM_COOL_OUT;
        bool extra_power = field >= PANEL_HM_EXTRA_HEAT_IN && field <= PANEL_HM_EXTRA_COOL_OUT;
        // A missing legacy sensor (-200) alone does not prove that the model
        // supports extra data. Switch only after an actual extra topic arrives.
        if (extra_power) model.extra_seen = true;
        if (legacy_power) model.legacy_seen = true;
        float value = 0;
        bool known = text_valid && number(text, definitions[field].minimum,
            definitions[field].maximum, definitions[field].integer, &value);
        if ((field == PANEL_HM_MODE || field == PANEL_HM_POWER_STATE) &&
            (!known || !reading->known || reading->value != value)) ++model.function_revision;
        if ((field == PANEL_HM_MODE || field == PANEL_HM_VALVE) && known && reading->known && reading->value != value) {
            model.power_epoch_ms = now_ms;
            model.power_epoch_known = true;
        }
        if (field == PANEL_HM_STERILIZATION && known && value == 1)
            model.sterilization_revision = revision;
        reading->known = known;
        reading->value = value;
        reading->updated_ms = now_ms;
        if (field == PANEL_HM_ZONE_REQUEST && known && !http && !replay && model.brake.target_tenths) {
            if (model.brake.returning) {
                // A different reading cannot release a pending restart.
                if (value == model.brake.previous - 1) clear_brake();
            } else if (!model.brake.confirmed && now_ms >= model.brake.sent_ms &&
                       now_ms - model.brake.sent_ms > stale_ms) clear_brake();
            else if (value == -5) model.brake.confirmed = true;
            else if (model.brake.confirmed || value != model.brake.previous) clear_brake();
        }
        if (field == PANEL_HM_MODE || field == PANEL_HM_POWER_STATE) track_cv_start(now_ms, replay);
    }
    if (!http && !replay && (error ? model.error_known :
        counter >= 0 ? model.counters[counter].known : model.fields[field].known)) {
        model.live_mqtt_received = true;
        model.live_mqtt_ms = now_ms;
    }
done:
    return true;
}

static void receive_brake(const void *payload, size_t length, bool replay)
{
    if (!curve_sync_pending && (replay || !curve_auto)) return;
    if (!length) {
        if (model.brake.confirmed) clear_brake();
        return;
    }
    bool returning = length >= 2 && !memcmp((const char *)payload + length - 2, ",r", 2);
    if (returning) length -= 2;
    if (length < 4 || length > 6) return;
    const unsigned char *text = payload;
    size_t i = 0;
    int target = 0;
    while (i < length && isdigit(text[i])) target = target * 10 + text[i++] - '0';
    if (target < 50 || target > 350 || i >= length || text[i++] != ',') return;
    bool negative = i < length && text[i] == '-';
    if (negative) ++i;
    if (i + 1 != length || !isdigit(text[i])) return;
    int previous = (text[i] - '0') * (negative ? -1 : 1);
    if (previous < (returning ? -3 : -4) || previous > 5) return;
    // A newer live offset takes precedence over a delayed retained value.
    if (model.tracking[PANEL_HM_ZONE_REQUEST].source == SOURCE_MQTT &&
        !model.tracking[PANEL_HM_ZONE_REQUEST].replay && model.fields[PANEL_HM_ZONE_REQUEST].known &&
        (returning ? model.fields[PANEL_HM_ZONE_REQUEST].value == previous - 1 :
                     model.fields[PANEL_HM_ZONE_REQUEST].value != -5)) return;
    model.brake.returning = returning;
    model.brake.target_tenths = target;
    model.brake.previous = previous;
    model.brake.confirmed = true;
}

bool panel_heishamon_receive_mqtt(const char *topic, const void *payload, size_t length,
                                 uint64_t now_ms, bool replay)
{
    if (!topic || (!payload && length)) return false;
    if (pthread_mutex_lock(&mutex) != 0) return false;
    char goal_topic[PANEL_HEISHAMON_PREFIX_MAX + 48];
    snprintf(goal_topic, sizeof(goal_topic), "heisha_panel/%s/fault_since", prefix);
    if (!strcmp(topic, goal_topic)) {
        receive_fault_time(payload, length);
        pthread_mutex_unlock(&mutex);
        return true;
    }
    snprintf(goal_topic, sizeof(goal_topic), "heisha_panel/%s/cv_before_brake", prefix);
    if (!strcmp(topic, goal_topic)) {
        receive_brake(payload, length, replay);
        pthread_mutex_unlock(&mutex);
        return true;
    }
    snprintf(goal_topic, sizeof(goal_topic), "heisha_panel/%s/cv_warmup_until", prefix);
    if (!strcmp(topic, goal_topic)) {
        receive_warmup(payload, length, now_ms);
        pthread_mutex_unlock(&mutex);
        return true;
    }
    snprintf(goal_topic, sizeof(goal_topic), "heisha_panel/%s/prevent_tank_heating", prefix);
    if (!strcmp(topic, goal_topic)) {
        const char *text = payload;
        if (length == 1 && (text[0] == '0' || text[0] == '1') &&
            !prevention.pending && !(replay && prevention.synced)) {
            prevention.enabled = text[0] == '1';
            prevention.configured = prevention.synced = true;
        }
        pthread_mutex_unlock(&mutex);
        return true;
    }
    snprintf(goal_topic, sizeof(goal_topic), "heisha_panel/%s/tank_target", prefix);
    if (!strcmp(topic, goal_topic)) {
        const unsigned char *text = payload;
        /* A retained subscription snapshot may arrive even after the last SUBACK.
         * Keep an offline edit until published, then accept live peer changes. */
        if (!tank_goal.publish && !(replay && tank_goal.published_this_session) &&
            length == 2 && text[0] >= '4' && text[0] <= '7' && text[1] >= '0' && text[1] <= '9') {
            int value = (text[0] - '0') * 10 + text[1] - '0';
            if (value <= 75) tank_goal.published_this_session = true;
            if (value <= 75 && (!tank_goal.value.known || tank_goal.value.value != value)) {
                tank_goal.value.known = true; tank_goal.value.value = value;
                tank_goal.value.revision = ++revision;
                tank_goal.dirty = true;
            }
        }
        pthread_mutex_unlock(&mutex); return true;
    }
    if (panel_room_meter_id(topic)) {
        expire_meters(now_ms);
        panel_room_sensor_t *sensor = room_sensor(topic);
        /* Never replace fresh data or extend the preview with a delayed replay. */
        if (sensor && ((replay && (sensor->temperature.known || sensor->cached_meter || sensor->local_meter)) ||
                       (sensor->local_meter && now_ms < sensor->radio_ms + 10000))) {
            pthread_mutex_unlock(&mutex);
            return true;
        }
    }
    bool handled = external_receive_locked(&room_model, topic, payload, length, now_ms, false, replay);
    handled |= external_receive_locked(&target_model, topic, payload, length, now_ms, true, replay);
    size_t prefix_length = strlen(prefix);
    if (!strncmp(topic, prefix, prefix_length) && topic[prefix_length] == '/') {
        const char *name = topic + prefix_length + 1;
        handled = receive_locked(name, payload, length, now_ms, false, replay);
    }
    pthread_mutex_unlock(&mutex);
    return handled;
}

const panel_hm_definition_t *panel_heishamon_definition(unsigned parameter)
{
    return parameter < PANEL_HM_PARAMETER_COUNT ? &definitions[parameter] : NULL;
}

static uint64_t updated(unsigned parameter)
{
    if (parameter < PANEL_HM_FIELD_COUNT) return model.fields[parameter].updated_ms;
    if (parameter < PANEL_HM_ERROR_PARAMETER) return model.counters[parameter - PANEL_HM_FIELD_COUNT].updated_ms;
    return model.error_ms;
}

uint64_t panel_heishamon_http_plan(uint64_t now_ms, bool force, bool wanted[PANEL_HM_PARAMETER_COUNT])
{
    pthread_mutex_lock(&mutex);
    for (unsigned i = 0; i < PANEL_HM_PARAMETER_COUNT; ++i) {
        // TOP111 can be HTTP-only. Start its refresh before expiry so a
        // normal round trip cannot reset the automatic curve timer.
        uint64_t refresh_ms = stale_ms;
        if (i == PANEL_HM_ZONE_SENSOR && model.tracking[i].source == SOURCE_HTTP &&
            model.fields[i].known && stale_ms >= 60000) refresh_ms -= 5000;
        bool recent = model.tracking[i].source != SOURCE_NONE && now_ms >= updated(i) &&
                      now_ms - updated(i) < refresh_ms;
        if (i == PANEL_HM_ERROR_PARAMETER && model.tracking[i].replay) recent = false;
        bool attempted = model.tracking[i].http_attempted && now_ms >= model.tracking[i].http_attempt_ms &&
                         now_ms - model.tracking[i].http_attempt_ms < stale_ms;
        wanted[i] = force || (!recent && !attempted);
        if (model.extra_seen && i >= PANEL_HM_HEAT_IN && i <= PANEL_HM_COOL_OUT) wanted[i] = false;
        if (!force && !model.extra_seen && i >= PANEL_HM_EXTRA_HEAT_IN && i <= PANEL_HM_EXTRA_COOL_OUT) wanted[i] = false;
    }
    uint64_t ticket = revision;
    pthread_mutex_unlock(&mutex);
    return ticket;
}

bool panel_heishamon_http_apply(const panel_hm_http_update_t *updates, size_t count,
                               uint64_t ticket, uint64_t now_ms)
{
    pthread_mutex_lock(&mutex);
    bool applied = false;
    bool cycle_changed = (model.tracking[PANEL_HM_MODE].source == SOURCE_MQTT &&
                          model.tracking[PANEL_HM_MODE].revision > ticket) ||
                         (model.tracking[PANEL_HM_VALVE].source == SOURCE_MQTT &&
                          model.tracking[PANEL_HM_VALVE].revision > ticket);
    if (model.availability_revision <= ticket) {
        for (size_t i = 0; i < count; ++i) {
            unsigned parameter = updates[i].parameter;
            if (parameter >= PANEL_HM_PARAMETER_COUNT || updates[i].length > sizeof(updates[i].payload) ||
                model.tracking[parameter].revision > ticket) continue;
            if (cycle_changed && parameter >= PANEL_HM_HEAT_IN && parameter <= PANEL_HM_EXTRA_COOL_OUT) continue;
            receive_locked(definitions[parameter].topic, updates[i].payload, updates[i].length, now_ms, true, false);
            applied = true;
        }
    }
    pthread_mutex_unlock(&mutex);
    return applied;
}

void panel_heishamon_http_missing(unsigned parameter, uint64_t ticket, uint64_t now_ms)
{
    pthread_mutex_lock(&mutex);
    if (parameter < PANEL_HM_PARAMETER_COUNT && model.availability_revision <= ticket &&
        model.tracking[parameter].revision <= ticket) {
        model.tracking[parameter].http_attempted = true;
        model.tracking[parameter].http_attempt_ms = now_ms;
    }
    pthread_mutex_unlock(&mutex);
}

static void invalidate(unsigned parameter)
{
    if (parameter < PANEL_HM_FIELD_COUNT) memset(&model.fields[parameter], 0, sizeof(model.fields[parameter]));
    else if (parameter < PANEL_HM_ERROR_PARAMETER) memset(&model.counters[parameter - PANEL_HM_FIELD_COUNT], 0, sizeof(model.counters[0]));
    else { model.error_known = false; model.error_ms = 0; }
    model.tracking[parameter].source = SOURCE_NONE;
    model.tracking[parameter].revision = ++revision;
}

void panel_heishamon_clear_http(void)
{
    pthread_mutex_lock(&mutex);
    model.http_received = model.http_failed = false;
    model.http_ms = 0;
    model.availability_revision = ++revision;
    for (unsigned i = 0; i < PANEL_HM_PARAMETER_COUNT; ++i) {
        if (model.tracking[i].source == SOURCE_HTTP) invalidate(i);
        model.tracking[i].http_attempted = false;
    }
    pthread_mutex_unlock(&mutex);
}

void panel_heishamon_http_result(bool success, uint64_t now_ms)
{
    pthread_mutex_lock(&mutex);
    model.http_failed = !success;
    if (success) {
        model.http_received = true;
        model.http_ms = now_ms;
    }
    pthread_mutex_unlock(&mutex);
}

static bool fresh(uint64_t now, uint64_t then)
{
    return now >= then && now - then <= stale_ms;
}

void panel_heishamon_snapshot(uint64_t now_ms, panel_hm_snapshot_t *snapshot)
{
    if (!snapshot) return;
    memset(snapshot, 0, sizeof(*snapshot));
    if (pthread_mutex_lock(&mutex) != 0) return;
    snapshot->mqtt_generation = model.mqtt_generation;
    snapshot->function_revision = model.function_revision;
    snapshot->sterilization_revision = model.sterilization_revision;
    snapshot->live_mqtt_feedback = model.live_mqtt_received && fresh(now_ms, model.live_mqtt_ms);
    // Expiry, malformed telemetry and retained clears cannot end an incident.
    snapshot->fault_blocked = model.fault.id != 0;
    snapshot->room_target_pending = target_ready_to_publish(false);
    snapshot->cv_warming_up = cv_warming_up(now_ms);
    snapshot->mqtt_status = model.mqtt_unavailable ? PANEL_HM_UNAVAILABLE :
        model.mqtt_offline ? PANEL_HM_OFFLINE : !model.mqtt_received ? PANEL_HM_WAITING :
        fresh(now_ms, model.mqtt_ms) ? PANEL_HM_LIVE : PANEL_HM_STALE;
    snapshot->http_status = model.http_failed ? PANEL_HM_UNAVAILABLE :
        !model.http_received ? PANEL_HM_WAITING : fresh(now_ms, model.http_ms) ? PANEL_HM_LIVE : PANEL_HM_STALE;
    // Derive model availability from readings that survived transport invalidation.
    bool received = false, live = false;
    for (unsigned i = 0; i < PANEL_HM_PARAMETER_COUNT; ++i) {
        if (model.tracking[i].source == SOURCE_NONE) continue;
        received = true;
        if (fresh(now_ms, updated(i))) { live = true; break; }
    }
    snapshot->status = model.unavailable && !live ? PANEL_HM_UNAVAILABLE : model.offline ? PANEL_HM_OFFLINE :
        !received ? PANEL_HM_WAITING : live ? PANEL_HM_LIVE : PANEL_HM_STALE;
    snapshot->power_source = model.extra_seen ? PANEL_HM_POWER_EXTRA :
        model.legacy_seen ? PANEL_HM_POWER_LEGACY : PANEL_HM_POWER_UNKNOWN;
    if (snapshot->status != PANEL_HM_LIVE) goto done;
    for (int i = 0; i < PANEL_HM_FIELD_COUNT; ++i) {
        snapshot->fields[i] = model.fields[i];
        snapshot->fields[i].known &= fresh(now_ms, model.fields[i].updated_ms);
    }
    for (int i = 0; i < PANEL_HM_COUNTER_COUNT; ++i) {
        snapshot->counters[i] = model.counters[i];
        snapshot->counters[i].known &= fresh(now_ms, model.counters[i].updated_ms);
    }
    if (model.extra_seen) {
        for (int i = PANEL_HM_HEAT_IN; i <= PANEL_HM_COOL_OUT; ++i) snapshot->fields[i].known = false;
    }
    snapshot->error_known = model.error_known && fresh(now_ms, model.error_ms);
    if (snapshot->error_known) {
        snapshot->fault_blocked |= strcmp(model.error, "No error") != 0;
        memcpy(snapshot->error, model.error, sizeof(snapshot->error));
        snapshot->error_replay = model.tracking[PANEL_HM_ERROR_PARAMETER].replay;
        if (!snapshot->error_replay) {
            if (model.fault.id && !model.fault.utc) resolve_fault_time(now_ms, panel_utc_now_ms());
            snapshot->fault_id = model.fault.id;
            snapshot->fault_since_utc = model.fault.utc;
        }
    }
    panel_hm_reading_t *fields = snapshot->fields;
    if (fields[PANEL_HM_FLOW_TEMP].known && fields[PANEL_HM_RETURN_TEMP].known) {
        snapshot->delta_t = fields[PANEL_HM_FLOW_TEMP];
        snapshot->delta_t.value -= fields[PANEL_HM_RETURN_TEMP].value;
    }
    if (fields[PANEL_HM_HEATING_MODE].known && fields[PANEL_HM_HEATING_MODE].value == 0 &&
        fields[PANEL_HM_ZONE_REQUEST].known && fields[PANEL_HM_ZONE_REQUEST].value >= -5 &&
        fields[PANEL_HM_ZONE_REQUEST].value <= 5) snapshot->curve_correction = fields[PANEL_HM_ZONE_REQUEST];
    if (!fields[PANEL_HM_VALVE].known || !fields[PANEL_HM_MODE].known) goto done;
    int mode = (int)fields[PANEL_HM_MODE].value;
    if (mode == 3 && fields[PANEL_HM_VALVE].value == 0) goto done;
    bool cooling = mode == 1 || mode == 5 || mode == 7 || mode == 8;
    int input = fields[PANEL_HM_VALVE].value == 1 ? PANEL_HM_DHW_IN : cooling ? PANEL_HM_COOL_IN : PANEL_HM_HEAT_IN;
    if (model.extra_seen) input += PANEL_HM_EXTRA_HEAT_IN - PANEL_HM_HEAT_IN;
    if (model.power_epoch_known) {
        // HeishaMon publishes on change: an unchanged power value can be older
        // than its counterpart. Keep it until expiry, but never carry it across
        // a real mode/valve change. Allow two seconds for one decoded data burst.
        for (int i = input; i <= input + 1; ++i) {
            if (model.power_epoch_ms > fields[i].updated_ms && model.power_epoch_ms - fields[i].updated_ms > 2000)
                fields[i].known = false;
        }
    }
    snapshot->electrical_power = fields[input];
    snapshot->thermal_power = fields[input + 1];
    if (!fields[input].known || !fields[input + 1].known || fields[input].value <= 0 ||
        !fields[PANEL_HM_COMPRESSOR].known || fields[PANEL_HM_COMPRESSOR].value <= 0 ||
        !fields[PANEL_HM_POWER_STATE].known || fields[PANEL_HM_POWER_STATE].value == 0 ||
        !fields[PANEL_HM_DEFROST].known || fields[PANEL_HM_DEFROST].value != 0) goto done;
    snapshot->cop = fields[input + 1].value / fields[input].value;
    snapshot->cop_known = isfinite(snapshot->cop) && snapshot->cop > 0 && snapshot->cop <= 20;
done:
    pthread_mutex_unlock(&mutex);
}

void panel_heishamon_transport_lost(void)
{
    if (pthread_mutex_lock(&mutex) != 0) return;
    powerful_edit = 0;
    fell_to_target = 0;
    tank_goal.published_this_session = false;
    /* Keep the unsent room preference across failed reconnect attempts.
     * Changing the selected topic still cancels it. */
    prevention.synced = false;
    shared_target_received = false;
    /* Losing MQTT does not disconnect the local BLE scanner. Discard only
     * MQTT observations, retaining the original radio timestamp on fallback. */
    expire_meters(panel_now_ms());
    room_model.temperature.known = false;
    for (size_t i = 0; i < room_model.count; ++i) {
        panel_room_sensor_t *sensor = &room_model.sensors[i];
        sensor->cached_meter = false;
        if (!sensor->local_meter) {
            sensor->temperature.known = false;
            continue;
        }
        sensor->temperature = (panel_hm_reading_t){
            .known = true, .value = sensor->meter.tenths / 10.0f, .updated_ms = sensor->radio_ms
        };
        if (!strcmp(sensor->topic, room_model.selected)) room_model.temperature = sensor->temperature;
    }
    for (size_t i = 0; i < target_model.count; ++i) target_model.sensors[i].temperature.known = false;
    model.unavailable = true;
    model.mqtt_unavailable = true;
    model.mqtt_received = model.live_mqtt_received = false;
    model.availability_revision = ++revision;
    model.mqtt_generation = model.availability_revision;
    for (unsigned i = 0; i < PANEL_HM_PARAMETER_COUNT; ++i)
        if (model.tracking[i].source == SOURCE_MQTT) invalidate(i);
    pthread_mutex_unlock(&mutex);
}

uint64_t panel_heishamon_mqtt_revision(panel_hm_field_t field, int expected, bool *matches)
{
    *matches = false;
    if ((unsigned)field >= PANEL_HM_FIELD_COUNT) return 0;
    pthread_mutex_lock(&mutex);
    uint64_t result = model.tracking[field].source == SOURCE_MQTT && !model.tracking[field].replay ?
        model.tracking[field].revision : 0;
    *matches = model.fields[field].known && model.fields[field].value == expected;
    pthread_mutex_unlock(&mutex);
    return result;
}

bool panel_heishamon_command_topic(const char *command, char *topic, size_t capacity)
{
    if (!command || !*command || !topic || !capacity || strchr(command, '/') ||
        strchr(command, '+') || strchr(command, '#')) return false;
    pthread_mutex_lock(&mutex);
    int length = snprintf(topic, capacity, "%s/commands/%s", prefix, command);
    pthread_mutex_unlock(&mutex);
    return length > 0 && (size_t)length < capacity;
}

bool panel_heishamon_prefix(char *output, size_t capacity)
{
    if (!output || !capacity) return false;
    pthread_mutex_lock(&mutex);
    bool fits = strlen(prefix) < capacity;
    if (fits) strcpy(output, prefix);
    pthread_mutex_unlock(&mutex);
    return fits;
}

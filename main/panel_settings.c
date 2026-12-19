#define _POSIX_C_SOURCE 200809L
#include "panel_psram.h"
#include "panel_settings.h"
#include "panel_schedule.h"
#include "panel_control.h"
#include "panel_settings_platform.h"
#include "panel_time.h"
#include "panel_heishamon.h"
#include "cJSON.h"
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#ifdef ESP_PLATFORM
#include "esp_pthread.h"
#include <netdb.h>
#endif

#define RESPONSE_CAPACITY (64 * 1024)
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
/* Serialize storage with the revision check, without holding the model lock during I/O. */
static pthread_mutex_t tank_storage_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t preference_mutex = PTHREAD_MUTEX_INITIALIZER;
static int saved_shared_target;
static bool saved_prevention;
static pthread_t worker;
static atomic_bool stopping;
static bool started, requested, awaiting_host;
static unsigned generation;
static struct {
    unsigned id, generation;
    bool pending;
    char address[PANEL_SETTINGS_HOST_MAX + 1];
} broker_lookup;
static panel_settings_snapshot_t state;

bool panel_settings_cancelled(void) { return atomic_load(&stopping); }

bool panel_settings_normalize_host(const char *input, char *output, size_t capacity)
{
    if (!input || !output || !capacity) return false;
    while (isspace((unsigned char)*input)) ++input;
    if (!*input) { output[0] = 0; return true; }
    if (!strncmp(input, "http://", 7)) input += 7;
    size_t length = strlen(input);
    while (length && isspace((unsigned char)input[length - 1])) --length;
    if (length && input[length - 1] == '/') --length;
    if (!length || length > PANEL_SETTINGS_HOST_MAX || length >= capacity) return false;
    char host[PANEL_SETTINGS_HOST_MAX + 1];
    memcpy(host, input, length); host[length] = 0;
    const char *port = NULL;
    if (host[0] == '[') {
        char *end = strchr(host, ']');
        if (!end || (end[1] && end[1] != ':')) return false;
        *end = 0;
        struct in6_addr ipv6;
        if (inet_pton(AF_INET6, host + 1, &ipv6) != 1) return false;
        *end = ']';
        if (end[1]) port = end + 2;
    } else {
        char *colon = strchr(host, ':');
        size_t hostname_length = colon ? (size_t)(colon - host) : length;
        size_t label = 0;
        unsigned dots = 0;
        bool numeric = true;
        for (size_t i = 0; i <= hostname_length; ++i) {
            if (i == hostname_length || host[i] == '.') {
                if (i == label || i - label > 63 || host[label] == '-' || host[i - 1] == '-') return false;
                label = i + 1;
                if (i < hostname_length) ++dots;
            } else if (!isdigit((unsigned char)host[i])) {
                if (!isalpha((unsigned char)host[i]) && host[i] != '-') return false;
                numeric = false;
            }
        }
        if (numeric && dots == 3) {
            struct in_addr ipv4;
            if (colon) *colon = 0;
            if (inet_pton(AF_INET, host, &ipv4) != 1) return false;
            if (colon) *colon = ':';
        }
        if (colon) port = colon + 1;
    }
    if (port) {
        unsigned value = 0;
        if (!*port) return false;
        for (; *port; ++port) {
            if (*port < '0' || *port > '9' || value > 65535) return false;
            value = value * 10 + (unsigned)(*port - '0');
        }
        if (!value || value > 65535) return false;
    }
    memcpy(output, host, length + 1);
    return true;
}

/* The broker connection itself must always remain a local preference. */
enum preference { HOST, SENSOR, TARGET_TOPIC, ROOM_TARGET, POWERFUL, POWERFUL_STOP,
                  POWERFUL_START_ON, POWERFUL_STOP_ON, CURVE_AUTO,
                  CV_STEP_UP, CV_STEP_DOWN, SCHEDULE, SCHEDULE_SLOT, TANK_SCHEDULE, TANK_SLOT, PREF_COUNT };

static bool threshold_valid(enum preference key, int tenths)
{
    int step = key == POWERFUL_STOP ? PANEL_POWERFUL_STOP_STEP : PANEL_ROOM_TARGET_STEP;
    return tenths >= 0 && tenths <= PANEL_POWERFUL_THRESHOLD_MAX && tenths % step == 0;
}

static int load_threshold(enum preference key, bool (*load)(char *, size_t), int fallback)
{
    char text[4] = "";
    if (!load(text, sizeof(text)) || !*text) return fallback;
    int tenths = 0;
    for (const char *p = text; *p; ++p) {
        if (*p < '0' || *p > '9') return fallback;
        tenths = tenths * 10 + *p - '0';
    }
    return threshold_valid(key, tenths) ? tenths : fallback;
}

static const char *const keys[PREF_COUNT] = {
    "heishamon", "room_sensor", "target_topic", "room_target", "powerful_delta", "powerful_stop",
    "powerful_start_on", "powerful_stop_on", "curve_auto", "cv_up_minutes", "cv_down_minutes",
    "schedule", "schedule_slot", "tank_schedule", "tank_slot"
};
static pthread_mutex_t sync_mutex = PTHREAD_MUTEX_INITIALIZER;
static char sync_root[PANEL_HEISHAMON_PREFIX_MAX + 20];
static uint64_t seed_after, retry_after;
static bool waiting_for_replay;
static PANEL_EXTERNAL_BSS panel_schedule_t schedules[PANEL_PLAN_COUNT];
static int checked_minute[PANEL_PLAN_COUNT];
static const enum preference plan_key[PANEL_PLAN_COUNT] = {SCHEDULE, TANK_SCHEDULE};
static const enum preference slot_key[PANEL_PLAN_COUNT] = {SCHEDULE_SLOT, TANK_SLOT};
static bool scheduled_target_pending;
static PANEL_EXTERNAL_BSS struct preference_state {
    char value[PANEL_SCHEDULE_SIZE]; /* Normalized storage format, integer tenths for temperatures. */
    bool received, pending, dirty;
} prefs[PREF_COUNT];

static bool store_preference(enum preference key, const char *value)
{
    switch (key) {
    case TANK_SCHEDULE: return panel_settings_tank_schedule_save(value);
    case TANK_SLOT: return panel_settings_tank_slot_save(value);
    case SCHEDULE: return panel_settings_schedule_save(value);
    case SCHEDULE_SLOT: return panel_settings_schedule_slot_save(value);
    case HOST: return panel_settings_storage_save(value);
    case SENSOR: return panel_settings_room_save(value);
    case TARGET_TOPIC: return panel_settings_listen_save(value);
    case ROOM_TARGET: return panel_settings_target_save(value);
    case CV_STEP_UP:
    case CV_STEP_DOWN: return panel_settings_cv_step_save(key == CV_STEP_UP, value);
    case POWERFUL: return panel_settings_powerful_save(value);
    case POWERFUL_STOP: return panel_settings_powerful_stop_save(value);
    case POWERFUL_START_ON: return panel_settings_powerful_start_on_save(value);
    case CURVE_AUTO: return panel_settings_curve_auto_save(value);
    case POWERFUL_STOP_ON: return panel_settings_powerful_stop_on_save(value);
    default: return false;
    }
}

/* Called with sync_mutex held. Incoming updates never enqueue a local edit. */
static void apply_preference(enum preference key, const char *value, bool local, bool replay)
{
    struct preference_state *pref = &prefs[key];
    bool changed = strcmp(pref->value, value) != 0;
    if (!local) {
        pref->received = true;
        if (!changed) return;
    } else {
        pref->pending = true;
    }
    strcpy(pref->value, value);
    pref->dirty = !local;
    switch (key) {
    case HOST:
        pthread_mutex_lock(&mutex);
        awaiting_host = false;
        strcpy(state.host, value);
        ++generation;
        panel_heishamon_clear_http();
        requested = *value != 0;
        snprintf(state.status, sizeof(state.status), "%s", *value ?
                 "Saved; waiting to load settings" : "Saved; automatic reading disabled");
        pthread_mutex_unlock(&mutex);
        break;
    case SCHEDULE:
    case TANK_SCHEDULE: {
        panel_schedule_kind_t kind = key == TANK_SCHEDULE ? PANEL_PLAN_TANK : PANEL_PLAN_CV;
        panel_schedule_decode(kind, value, &schedules[kind]);
        checked_minute[kind] = 0;
        panel_control_schedule(kind, 0);
        break;
    }
    case TANK_SLOT:
    case SCHEDULE_SLOT: break;
    case SENSOR: panel_room_select(value); break;
    case TARGET_TOPIC: panel_target_select(value); break;
    case ROOM_TARGET:
        scheduled_target_pending = false;
        if (local) panel_target_apply(atoi(value), !replay);
        else panel_target_receive_local(atoi(value), replay);
        break;
    case CV_STEP_UP:
    case CV_STEP_DOWN: panel_room_set_cv_step(key == CV_STEP_UP, atoi(value)); break;
    case CURVE_AUTO: panel_room_set_curve_auto(*value == '1'); break;
    case POWERFUL_START_ON:
    case POWERFUL_STOP_ON:
        pthread_mutex_lock(&mutex);
        if (key == POWERFUL_START_ON) state.powerful_start_enabled = *value == '1';
        else state.powerful_stop_enabled = *value == '1';
        panel_room_set_powerful_enabled(state.powerful_start_enabled, state.powerful_stop_enabled);
        pthread_mutex_unlock(&mutex);
        break;
    case POWERFUL_STOP:
        pthread_mutex_lock(&mutex);
        state.powerful_stop_tenths = atoi(value);
        pthread_mutex_unlock(&mutex);
        panel_room_set_powerful_stop(atoi(value));
        break;
    case POWERFUL:
        pthread_mutex_lock(&mutex);
        state.powerful_threshold_tenths = atoi(value);
        pthread_mutex_unlock(&mutex);
        panel_room_set_powerful_threshold(atoi(value));
        break;
    default: break;
    }
}

static bool save_preference(enum preference key, const char *value)
{
    pthread_mutex_lock(&preference_mutex);
    pthread_mutex_lock(&sync_mutex);
    bool changed = strcmp(prefs[key].value, value) || prefs[key].dirty;
    pthread_mutex_unlock(&sync_mutex);
    bool ok = !changed || store_preference(key, value);
    // Explicit startup arguments override replay even when equal to local storage.
    if (ok && (changed || key == ROOM_TARGET || key == CV_STEP_UP || key == CV_STEP_DOWN)) {
        pthread_mutex_lock(&sync_mutex);
        apply_preference(key, value, true, false);
        if (key == TARGET_TOPIC) saved_shared_target = 0;
        pthread_mutex_unlock(&sync_mutex);
    }
    pthread_mutex_unlock(&preference_mutex);
    return ok;
}

static bool save_threshold(enum preference key, int tenths)
{
    if (!threshold_valid(key, tenths)) return false;
    char text[16];
    snprintf(text, sizeof(text), "%d", tenths);
    return save_preference(key, text);
}

bool panel_settings_save_powerful_threshold(int tenths)
{
    return save_threshold(POWERFUL, tenths);
}

bool panel_settings_save_powerful_stop(int tenths)
{
    return save_threshold(POWERFUL_STOP, tenths);
}

bool panel_settings_cv_step_valid(const char *minutes)
{
    return minutes && *minutes && *minutes != '0' && strlen(minutes) <= 4 &&
           !minutes[strspn(minutes, "0123456789")] && atoi(minutes) <= PANEL_CV_STEP_MAX_MINUTES;
}

bool panel_settings_save_cv_step(bool up, const char *minutes)
{
    return panel_settings_cv_step_valid(minutes) && save_preference(up ? CV_STEP_UP : CV_STEP_DOWN, minutes);
}

bool panel_settings_save_curve_auto(bool enabled)
{
    return save_preference(CURVE_AUTO, enabled ? "1" : "0");
}

bool panel_settings_save_powerful_enabled(bool stop, bool enabled)
{
    return save_preference(stop ? POWERFUL_STOP_ON : POWERFUL_START_ON, enabled ? "1" : "0");
}

void panel_settings_schedule(panel_schedule_kind_t kind, panel_schedule_t *week)
{
    if ((unsigned)kind >= PANEL_PLAN_COUNT) return;
    pthread_mutex_lock(&sync_mutex);
    *week = schedules[kind];
    pthread_mutex_unlock(&sync_mutex);
}

bool panel_settings_save_schedule(panel_schedule_kind_t kind, const panel_schedule_t *week)
{
    char text[PANEL_SCHEDULE_SIZE];
    return panel_schedule_encode(kind, week, text) && save_preference(plan_key[kind], text);
}

static bool valid_cursor(panel_schedule_kind_t kind, const char *text)
{
    if (!strcmp(text, "0")) return true;
    size_t n = strlen(text);
    if (n < 10 || n > 12 || strspn(text, "0123456789") != n) return false;
    int target = atoi(text + n - 3);
    return !target || panel_schedule_target_valid(kind, target);
}

// A mode-only slot must not hide a missed temperature during downtime.
// Search at most one week and never undo a manual edit after the last occurrence.
static int missed_target(const panel_schedule_t *week, int start, long long previous)
{
    panel_schedule_event_t event;
    int before = start - 1;
    while (before > previous && panel_schedule_find(week, before, false, &event)) {
        int minute = before + event.delta;
        if (minute <= previous || minute <= start - 7 * 1440) break;
        if (event.slot.tenths) return event.slot.tenths;
        before = minute - 1;
    }
    return 0;
}

// Called under sync_mutex after retained replay. The last occurrence follows the
// master so a manual temperature survives both a reconnect and a takeover.
static void schedule_tick(panel_schedule_kind_t kind, int now)
{
    const panel_schedule_t *schedule = &schedules[kind];
    struct preference_state *cursor = &prefs[slot_key[kind]];
    if (prefs[plan_key[kind]].pending || (kind == PANEL_PLAN_CV && prefs[ROOM_TARGET].pending)) return;
    panel_schedule_event_t event;
    if (!schedule->enabled) now = 0;
    if (schedule->enabled && (!now || now == checked_minute[kind])) return;
    int last = checked_minute[kind];
    checked_minute[kind] = now;
    char stamp[24] = "0";
    if (schedule->enabled && panel_schedule_find(schedule, now, false, &event)) {
        int start = now + event.delta;
        snprintf(stamp, sizeof(stamp), "%d%03u", start, (unsigned)event.slot.tenths);
        if (!strcmp(cursor->value, stamp)) return;
        // The second occurrence of the autumn hour must not replay earlier slots.
        long long previous = strtoll(cursor->value, NULL, 10) / 1000;
        if (previous > now && previous <= now + 60) return;
        bool live = last && start == now;
        int target = event.slot.tenths;
        if (!target && previous && start > previous + 5)
            target = missed_target(schedule, start, previous);
        uint16_t options = live ? event.slot.options : 0;
        if (kind == PANEL_PLAN_TANK) {
            if (target && !panel_tank_goal_schedule(target / 10)) {
                checked_minute[kind] = last;
                return;
            }
        } else if (target) {
            char value[8];
            snprintf(value, sizeof(value), "%d", target);
            // Explicit mode choices take precedence over the automatic 90-minute start.
            bool automatic = live && event.slot.tenths && !panel_option(options, PLAN_BOOST) &&
                             panel_option(options, PLAN_QUIET) <= PLAN_OFF;
            apply_preference(ROOM_TARGET, value, true, !automatic);
            scheduled_target_pending = true;
            prefs[ROOM_TARGET].dirty = true;
        }
        if (options) panel_control_schedule(kind, options);
    }
    if (strcmp(cursor->value, stamp)) {
        apply_preference(slot_key[kind], stamp, true, false);
        cursor->dirty = true;
    }
}

// Do not let unsent automatic writes block retained replay or follow a lost lease.
// Manual edits and edits to the week itself must still be sent by followers.
static void discard_pending_schedule_writes(void)
{
    prefs[SCHEDULE_SLOT].pending = false;
    if (prefs[TANK_SLOT].pending) panel_tank_goal_cancel_schedule();
    prefs[TANK_SLOT].pending = false;
    if (scheduled_target_pending) prefs[ROOM_TARGET].pending = false;
    scheduled_target_pending = false;
}

void panel_settings_sync_begin(void)
{
    pthread_mutex_lock(&sync_mutex);
    discard_pending_schedule_writes();
    for (int i = 0; i < PANEL_PLAN_COUNT; ++i) panel_control_schedule(i, 0);
    seed_after = retry_after = 0;
    waiting_for_replay = true;
    memset(checked_minute, 0, sizeof(checked_minute));
    panel_curve_wait_for_sync(true);
    for (unsigned i = 0; i < PREF_COUNT; ++i) prefs[i].received = false;
    pthread_mutex_unlock(&sync_mutex);
}

/* Wire temperatures are decimal Celsius with at most one fractional digit. */
static bool normalize_preference(enum preference key, const char *text, char *out)
{
    if (key == SCHEDULE_SLOT || key == TANK_SLOT) {
        if (!valid_cursor(key == TANK_SLOT ? PANEL_PLAN_TANK : PANEL_PLAN_CV, text)) return false;
        strcpy(out, text);
        return true;
    }
    if (key == CV_STEP_UP || key == CV_STEP_DOWN) {
        if (!panel_settings_cv_step_valid(text)) return false;
        strcpy(out, text);
        return true;
    }
    if (key == POWERFUL_START_ON || key == POWERFUL_STOP_ON || key == CURVE_AUTO) {
        if (strcmp(text, "0") && strcmp(text, "1")) return false;
        strcpy(out, text);
        return true;
    }
    if (key == HOST || key == SENSOR || key == TARGET_TOPIC) {
        if (!strcmp(text, "None")) { *out = 0; return true; }
        if (key == HOST) return panel_settings_normalize_host(text, out, PANEL_SETTINGS_HOST_MAX + 1) && *out;
        if (!(key == SENSOR ? panel_room_topic_valid(text) : panel_target_topic_valid(text))) return false;
        strcpy(out, text);
        return true;
    }
    size_t digits = strspn(text, "0123456789");
    if (!digits || digits > 2) return false;
    int tenths = atoi(text) * 10;
    if (text[digits]) {
        if (text[digits] != '.' || !isdigit((unsigned char)text[digits + 1]) || text[digits + 2]) return false;
        tenths += text[digits + 1] - '0';
    }
    if (key != ROOM_TARGET ? !threshold_valid(key, tenths) :
        (tenths < PANEL_ROOM_TARGET_MIN || tenths > PANEL_ROOM_TARGET_MAX)) return false;
    snprintf(out, PANEL_ROOM_TOPIC_MAX + 1, "%d", tenths);
    return true;
}

void panel_settings_sync_receive(const char *topic, const void *payload, size_t length, bool replay)
{
    if (!topic || !payload || !length || length >= PANEL_SCHEDULE_SIZE || memchr(payload, 0, length)) return;
    size_t root = strlen(sync_root);
    if (!root || strncmp(topic, sync_root, root)) return;
    for (unsigned i = 0; i < PREF_COUNT; ++i) {
        if (strcmp(topic + root, keys[i])) continue;
        bool plan = i == SCHEDULE || i == TANK_SCHEDULE;
        if (!plan && length > PANEL_ROOM_TOPIC_MAX) return;
        char text[PANEL_SCHEDULE_SIZE], normalized[PANEL_ROOM_TOPIC_MAX + 1];
        memcpy(text, payload, length);
        text[length] = 0;
        if (plan) {
            if (!panel_schedule_decode(i == TANK_SCHEDULE ? PANEL_PLAN_TANK : PANEL_PLAN_CV, text, NULL)) return;
        } else if (!normalize_preference(i, text, normalized)) return;
        pthread_mutex_lock(&sync_mutex);
        /* A delayed live echo can arrive between a second edit and its
         * publication. Only a successful send may clear a pending edit. */
        if (!prefs[i].pending && (!replay || !prefs[i].received))
            apply_preference(i, plan ? text : normalized, false, replay);
        pthread_mutex_unlock(&sync_mutex);
        return;
    }
}

void panel_settings_sync_tick(bool master, bool (*publish)(const char *, const char *))
{
    uint64_t now = panel_now_ms();
    if (!seed_after) {
        seed_after = now + 2000;
        pthread_mutex_lock(&mutex);
        awaiting_host = false;
        pthread_mutex_unlock(&mutex);
    }
    if (waiting_for_replay && now >= seed_after) {
        waiting_for_replay = false;
        panel_curve_wait_for_sync(false);
    }
    pthread_mutex_lock(&sync_mutex);
    if (!master) {
        if (checked_minute[PANEL_PLAN_CV] || checked_minute[PANEL_PLAN_TANK])
            for (int i = 0; i < PANEL_PLAN_COUNT; ++i) panel_control_schedule(i, 0);
        memset(checked_minute, 0, sizeof(checked_minute));
        discard_pending_schedule_writes();
    }
    if (now < retry_after) {
        pthread_mutex_unlock(&sync_mutex);
        return;
    }
    if (master && !waiting_for_replay) {
        int minute = schedules[PANEL_PLAN_CV].enabled || schedules[PANEL_PLAN_TANK].enabled ? panel_schedule_now() : 0;
        schedule_tick(PANEL_PLAN_CV, minute);
        schedule_tick(PANEL_PLAN_TANK, minute);
    }
    for (unsigned i = 0; i < PREF_COUNT; ++i) {
        struct preference_state *pref = &prefs[i];
        if (!pref->pending && (!master || now < seed_after || pref->received)) continue;
        if (i == ROOM_TARGET && !*pref->value) continue;
        if (i == SCHEDULE_SLOT || i == TANK_SLOT) {
            if (!master || (!strcmp(pref->value, "0") && !pref->pending)) continue;
            // Publish the occurrence only after tank_target has reached the broker.
            int goal;
            uint64_t revision;
            if (i == TANK_SLOT && panel_tank_goal_publication(&goal, &revision)) continue;
        }
        char topic[sizeof(sync_root) + 32], value[sizeof(pref->value)], decimal[16];
        const char *payload = *pref->value ? value : "None";
        snprintf(topic, sizeof(topic), "%s%s", sync_root, keys[i]);
        strcpy(value, pref->value);
        if (i == POWERFUL || i == POWERFUL_STOP || i == ROOM_TARGET) {
            int tenths = atoi(value);
            snprintf(decimal, sizeof(decimal), "%d.%d", tenths / 10, tenths % 10);
            payload = decimal;
        }
        pthread_mutex_unlock(&sync_mutex);
        bool sent = publish(topic, payload);
        pthread_mutex_lock(&sync_mutex);
        if (!sent) { retry_after = now + 5000; break; }
        if (!strcmp(pref->value, value)) {
            pref->received = true;
            pref->pending = false;
            if (i == ROOM_TARGET) scheduled_target_pending = false;
        }
    }
    pthread_mutex_unlock(&sync_mutex);
}

/* Local opt-in only. A damaged or incomplete list must never enable sharing. */
static bool valid_meter_id(const char *id)
{
    return id && strlen(id) == 12 && strspn(id, "0123456789ABCDEF") == 12;
}

static void load_meter_sharing(void)
{
    char text[PANEL_ROOM_SENSOR_MAX * 13] = "";
    panel_meter_sharing_t sharing = {0};
    if (panel_settings_ble_load(text, sizeof(text)) && *text) {
        char *id = text;
        for (;;) {
            char *next = strchr(id, ',');
            if (next) *next++ = 0;
            if (!valid_meter_id(id) || sharing.count == PANEL_ROOM_SENSOR_MAX) {
                sharing.count = 0;
                break;
            }
            size_t i = 0;
            while (i < sharing.count && strcmp(sharing.ids[i], id)) ++i;
            if (i != sharing.count) { sharing.count = 0; break; }
            strcpy(sharing.ids[sharing.count++], id);
            if (!next) break;
            id = next;
        }
    }
    panel_room_set_meter_sharing(&sharing);
}

bool panel_settings_share_meter(const char *id, bool enabled)
{
    if (!valid_meter_id(id)) return false;
    pthread_mutex_lock(&preference_mutex);
    panel_meter_sharing_t sharing;
    panel_room_meter_sharing(&sharing);
    size_t i = 0;
    while (i < sharing.count && strcmp(sharing.ids[i], id)) ++i;
    bool ok = true;
    if ((i < sharing.count) != enabled) {
        if (enabled && sharing.count == PANEL_ROOM_SENSOR_MAX) {
            pthread_mutex_unlock(&preference_mutex);
            return false;
        }
        if (enabled) strcpy(sharing.ids[sharing.count++], id);
        else {
            --sharing.count;
            if (i != sharing.count) strcpy(sharing.ids[i], sharing.ids[sharing.count]);
        }
        char text[PANEL_ROOM_SENSOR_MAX * 13] = "";
        for (size_t j = 0; j < sharing.count; ++j) {
            if (j) strcat(text, ",");
            strcat(text, sharing.ids[j]);
        }
        ok = panel_settings_ble_save(text);
        if (ok) panel_room_set_meter_sharing(&sharing);
    }
    pthread_mutex_unlock(&preference_mutex);
    return ok;
}

void panel_settings_init(void)
{
    load_meter_sharing();
    int threshold = load_threshold(POWERFUL, panel_settings_powerful_load, PANEL_POWERFUL_THRESHOLD_DEFAULT);
    int stop = load_threshold(POWERFUL_STOP, panel_settings_powerful_stop_load, PANEL_POWERFUL_STOP_DEFAULT);
    char step_up[16], step_down[16];
    bool saved_up = panel_settings_cv_step_load(true, step_up, sizeof(step_up)) && panel_settings_cv_step_valid(step_up);
    bool saved_down = panel_settings_cv_step_load(false, step_down, sizeof(step_down)) && panel_settings_cv_step_valid(step_down);
    if (!saved_up) snprintf(step_up, sizeof(step_up), "%d", PANEL_CV_STEP_UP_DEFAULT);
    if (!saved_down) snprintf(step_down, sizeof(step_down), "%d", PANEL_CV_STEP_DOWN_DEFAULT);
    panel_room_set_cv_step(true, atoi(step_up));
    panel_room_set_cv_step(false, atoi(step_down));
    char flag[2];
    bool start_on = !panel_settings_powerful_start_on_load(flag, sizeof(flag)) || strcmp(flag, "0") != 0;
    bool stop_on = !panel_settings_powerful_stop_on_load(flag, sizeof(flag)) || strcmp(flag, "0") != 0;
    bool curve_auto = panel_settings_curve_auto_load(flag, sizeof(flag)) && !strcmp(flag, "1");
    panel_room_set_curve_auto(curve_auto);
    panel_room_set_powerful_enabled(start_on, stop_on);
    panel_room_set_powerful_stop(stop);
    panel_room_set_powerful_threshold(threshold);
    char tank[8] = "";
    bool tank_known = panel_settings_tank_load(tank, sizeof(tank)) && strlen(tank) == 2 &&
        tank[0] >= '4' && tank[0] <= '7' && tank[1] >= '0' && tank[1] <= '9';
    int tank_value = tank_known ? (tank[0] - '0') * 10 + tank[1] - '0' : 0;
    panel_tank_goal_restore(tank_known && tank_value <= PANEL_TANK_TARGET_MAX ? tank_value : PANEL_TANK_TARGET_DEFAULT, true);
    char dhw[8] = "";
    bool dhw_enabled = panel_settings_dhw_load(dhw, sizeof(dhw)) && !strcmp(dhw, "1");
    saved_prevention = dhw_enabled;
    panel_prevention_set(dhw_enabled, false);
    panel_control_set_tank_control(dhw_enabled);
    char mqtt[144] = "", mqtt_host[PANEL_SETTINGS_HOST_MAX + 1];
    int mqtt_port;
    bool mqtt_loaded = panel_settings_mqtt_load(mqtt, sizeof(mqtt));
    bool setup_pending = mqtt_loaded && !strcmp(mqtt, "setup");
    if (setup_pending) mqtt[0] = 0;
    bool mqtt_external = !strncmp(mqtt, "external ", 9);
    const char *mqtt_address = mqtt_external ? mqtt + 9 :
        !strncmp(mqtt, "internal ", 9) ? mqtt + 9 : "";
    // Validate the stored bytes too. Parsing can strip whitespace or a scheme.
    bool mqtt_valid = mqtt_loaded && strlen(mqtt_address) < sizeof(state.mqtt_address) &&
        (!*mqtt || !strncmp(mqtt, "internal ", 9) || mqtt_external) &&
        ((!*mqtt_address && !mqtt_external) ||
         panel_settings_mqtt_address(mqtt_address, mqtt_host, sizeof(mqtt_host), &mqtt_port));
    char target_text[16] = "";
    int target = 0;
    bool target_valid = panel_settings_target_load(target_text, sizeof(target_text)) && *target_text;
    for (size_t i = 0; target_valid && target_text[i]; ++i) {
        if (target_text[i] < '0' || target_text[i] > '9' || target > PANEL_ROOM_TARGET_MAX) target_valid = false;
        else target = target * 10 + target_text[i] - '0';
    }
    target_valid &= target >= PANEL_ROOM_TARGET_MIN && target <= PANEL_ROOM_TARGET_MAX;
    panel_target_restore_local(target, target_valid);
    /* Keep the topic and its last valid target together in one atomic entry.
     * Older entries contain only the topic. Topic names cannot contain spaces. */
    char listen[PANEL_ROOM_TOPIC_MAX + 5] = "";
    bool listen_loaded = panel_settings_listen_load(listen, sizeof(listen));
    /* Preserve the selected room from older firmware without publishing on startup. */
    const char old_root[] = "thermostat/";
    const char new_root[] = "sensors/";
    if (listen_loaded && !strncmp(listen, old_root, sizeof(old_root) - 1)) {
        const char *suffix = listen + sizeof(old_root) - 1;
        memmove(listen + sizeof(new_root) - 1, suffix, strlen(suffix) + 1);
        memcpy(listen, new_root, sizeof(new_root) - 1);
    }
    saved_shared_target = 0;
    char *value = listen_loaded ? strchr(listen, ' ') : NULL;
    if (value) {
        *value++ = 0;
        if (strlen(value) <= 3 && strspn(value, "0123456789") == strlen(value)) {
            int tenths = atoi(value);
            if (tenths >= PANEL_ROOM_TARGET_MIN && tenths <= PANEL_ROOM_TARGET_MAX)
                saved_shared_target = tenths;
        }
    }
    if (!listen_loaded || !panel_target_topic_valid(listen)) {
        listen[0] = 0;
        saved_shared_target = 0;
    }
    panel_target_select(listen);
    panel_target_restore_shared(saved_shared_target);
    char topic[PANEL_ROOM_TOPIC_MAX + 1] = "";
    bool room_loaded = panel_settings_room_load(topic, sizeof(topic));
    bool room_valid = room_loaded && (!*topic || panel_room_topic_valid(topic));
    panel_room_select(room_valid ? topic : "");
    char stored[PANEL_SETTINGS_HOST_MAX + 1] = "", normalized[sizeof(stored)] = "";
    bool loaded = panel_settings_storage_load(stored, sizeof(stored));
    bool valid = panel_settings_normalize_host(stored, normalized, sizeof(normalized));
    pthread_mutex_lock(&mutex);
    memset(&state, 0, sizeof(state));
    broker_lookup.pending = false;
#ifdef PANEL_MQTT_EXTERNAL_ONLY
    /* An old internal profile may remember an inactive address. Never connect
     * to it without an explicit selection on the tablet. */
    state.mqtt_external = true;
    if (mqtt_valid && mqtt_external) strcpy(state.mqtt_address, mqtt_address);
#else
    /* A corrupt external configuration must not silently enable a listener. */
    state.mqtt_external = !mqtt_valid || mqtt_external;
    if (mqtt_valid) strcpy(state.mqtt_address, mqtt_address);
#endif
    // Older panels using the default internal broker only saved the host.
    state.broker_configured = mqtt_valid && !setup_pending &&
                              (*mqtt || (loaded && valid && *normalized));
    state.mqtt_revision = 1;
    state.powerful_threshold_tenths = threshold;
    state.powerful_stop_tenths = stop;
    state.powerful_start_enabled = start_on;
    state.powerful_stop_enabled = stop_on;
    panel_heishamon_clear_http();
    if (loaded && valid) strcpy(state.host, normalized);
    snprintf(state.status, sizeof(state.status), "%s", !loaded || !valid ?
        "Cannot read saved address; enter and save it again" :
        *state.host ? "Waiting to load HeishaMon settings" : "Set a HeishaMon address to read settings");
    char prefix[PANEL_HEISHAMON_PREFIX_MAX + 1];
    panel_heishamon_prefix(prefix, sizeof(prefix));
    snprintf(sync_root, sizeof(sync_root), "heisha_panel/%s/", prefix);
    memset(prefs, 0, sizeof(prefs));
    memset(checked_minute, 0, sizeof(checked_minute));
    scheduled_target_pending = false;
    for (panel_schedule_kind_t kind = PANEL_PLAN_CV; kind < PANEL_PLAN_COUNT; ++kind) {
        char *plan = prefs[plan_key[kind]].value, *cursor = prefs[slot_key[kind]].value;
        bool tank = kind == PANEL_PLAN_TANK;
        bool loaded_plan = tank ? panel_settings_tank_schedule_load(plan, PANEL_SCHEDULE_SIZE)
                                : panel_settings_schedule_load(plan, PANEL_SCHEDULE_SIZE);
        if (!loaded_plan || !panel_schedule_decode(kind, plan, &schedules[kind])) {
            schedules[kind] = (panel_schedule_t){0};
            strcpy(plan, PANEL_SCHEDULE_EMPTY);
        }
        bool loaded_slot = tank ? panel_settings_tank_slot_load(cursor, 16) : panel_settings_schedule_slot_load(cursor, 16);
        if (!loaded_slot || !valid_cursor(kind, cursor)) strcpy(cursor, "0");
    }
    strcpy(prefs[HOST].value, state.host);
    if (room_valid) strcpy(prefs[SENSOR].value, topic);
    strcpy(prefs[TARGET_TOPIC].value, listen);
    if (target_valid) snprintf(prefs[ROOM_TARGET].value, sizeof(prefs[ROOM_TARGET].value), "%d", target);
    snprintf(prefs[POWERFUL].value, sizeof(prefs[POWERFUL].value), "%d", threshold);
    snprintf(prefs[POWERFUL_STOP].value, sizeof(prefs[POWERFUL_STOP].value), "%d", stop);
    strcpy(prefs[CV_STEP_UP].value, step_up);
    strcpy(prefs[CV_STEP_DOWN].value, step_down);
    prefs[CV_STEP_UP].dirty = !saved_up;
    prefs[CV_STEP_DOWN].dirty = !saved_down;
    strcpy(prefs[CURVE_AUTO].value, curve_auto ? "1" : "0");
    strcpy(prefs[POWERFUL_START_ON].value, start_on ? "1" : "0");
    strcpy(prefs[POWERFUL_STOP_ON].value, stop_on ? "1" : "0");
    requested = *state.host != 0;
    awaiting_host = requested && state.mqtt_external;
    ++generation;
    pthread_mutex_unlock(&mutex);
}

bool panel_settings_mqtt_address(const char *input, char *host, size_t capacity, int *port)
{
    if (!input || !host || !capacity || !port) return false;
    while (isspace((unsigned char)*input)) ++input;
    if (!strncmp(input, "mqtt://", 7)) input += 7;
    if (strstr(input, "://") || strchr(input, '/') || strchr(input, '@')) return false;
    char normalized[PANEL_SETTINGS_HOST_MAX + 1];
    if (!panel_settings_normalize_host(input, normalized, sizeof(normalized)) || !*normalized) return false;
    char *start = normalized, *separator;
    if (*start == '[') {
        char *end = strchr(start, ']');
        separator = end[1] ? end + 1 : NULL;
        *end = 0;
        ++start;
    } else separator = strchr(start, ':');
    *port = separator ? atoi(separator + 1) : 1883;
    if (separator) *separator = 0;
    if (strlen(start) >= capacity) return false;
    strcpy(host, start);
    return true;
}

bool panel_settings_save_mqtt(bool external, const char *address)
{
#ifdef PANEL_MQTT_EXTERNAL_ONLY
    if (!external) return false;
#else
    if (external && address && !*address) return false;
#endif
    if (!address) return false;
    char host[PANEL_SETTINGS_HOST_MAX + 1], normalized[PANEL_SETTINGS_HOST_MAX + 1] = "";
    int port;
    if (*address) {
        if (!panel_settings_mqtt_address(address, host, sizeof(host), &port)) return false;
        int length = snprintf(normalized, sizeof(normalized), strchr(host, ':') ? "[%s]:%d" : "%s:%d", host, port);
        if (length <= 0 || (size_t)length >= sizeof(normalized)) return false;
    }
    char stored[144];
    snprintf(stored, sizeof(stored), "%s %s", external ? "external" : "internal", normalized);
    if (!panel_settings_mqtt_save(external && !*normalized ? "" : stored)) return false;
    pthread_mutex_lock(&mutex);
    bool changed = state.mqtt_external != external || (external && strcmp(state.mqtt_address, normalized));
    state.broker_configured = true;
    state.mqtt_external = external;
    if (!external) awaiting_host = false;
    strcpy(state.mqtt_address, normalized);
    if (changed) {
        ++state.mqtt_revision;
        panel_heishamon_transport_lost();
    }
    pthread_mutex_unlock(&mutex);
    return true;
}

bool panel_settings_save_tank_target(int value)
{
    if (value < PANEL_TANK_TARGET_MIN || value > PANEL_TANK_TARGET_MAX) return false;
    char text[8]; snprintf(text, sizeof(text), "%d", value);
    pthread_mutex_lock(&tank_storage_mutex);
    bool saved = panel_settings_tank_save(text) && panel_tank_goal_set(value);
    if (saved) {
        panel_tank_goal_t goal;
        panel_tank_goal_snapshot(&goal);
        if (goal.known && goal.value == value) panel_tank_goal_saved(goal.revision);
    }
    pthread_mutex_unlock(&tank_storage_mutex);
    return saved;
}

bool panel_settings_adjust_tank_target(int step)
{
    if (step != -1 && step != 1) return false;
    panel_tank_goal_t goal;
    panel_tank_goal_snapshot(&goal);
    return panel_settings_save_tank_target((goal.known ? goal.value : PANEL_TANK_TARGET_DEFAULT) + step);
}

bool panel_settings_save_independent_tank_control(bool enabled)
{
    if (enabled) {
        panel_tank_goal_t goal; panel_tank_goal_snapshot(&goal);
        if (!goal.known && !panel_settings_save_tank_target(PANEL_TANK_TARGET_DEFAULT)) return false;
    }
    pthread_mutex_lock(&preference_mutex);
    bool current;
    bool changed = !panel_prevention_get(&current, NULL, false) || current != enabled;
    bool ok = saved_prevention == enabled || panel_settings_dhw_save(enabled ? "1" : "0");
    if (ok) {
        saved_prevention = enabled;
        if (changed) panel_prevention_set(enabled, true);
        panel_control_set_tank_control(enabled);
    }
    pthread_mutex_unlock(&preference_mutex);
    return ok;
}

bool panel_settings_save_target_topic(const char *topic)
{
    if (!topic || (*topic && !panel_target_topic_valid(topic))) return false;
    return save_preference(TARGET_TOPIC, topic);
}

bool panel_settings_save_room_target(int tenths)
{
    if (tenths < PANEL_ROOM_TARGET_MIN || tenths > PANEL_ROOM_TARGET_MAX) return false;
    char text[16];
    snprintf(text, sizeof(text), "%d", tenths);
    return save_preference(ROOM_TARGET, text);
}

bool panel_settings_save_room_sensor(const char *topic)
{
    if (!topic || (*topic && !panel_room_topic_valid(topic))) return false;
    return save_preference(SENSOR, topic);
}

bool panel_settings_save_host(const char *input)
{
    char host[PANEL_SETTINGS_HOST_MAX + 1];
    return panel_settings_normalize_host(input, host, sizeof(host)) && save_preference(HOST, host);
}

bool panel_settings_setup_connect(const char *host)
{
    char normalized[PANEL_SETTINGS_HOST_MAX + 1];
    if (!panel_settings_normalize_host(host, normalized, sizeof(normalized)) || !*normalized) return false;
    pthread_mutex_lock(&mutex);
    bool configured = state.broker_configured;
    bool same = !strcmp(state.host, normalized);
    pthread_mutex_unlock(&mutex);
    // Mark the local broker choice as unfinished before saving the first host.
    // A restart between steps must not look like a legacy internal broker.
    if (configured || !panel_settings_mqtt_save("setup")) return false;
    if (!same) return panel_settings_save_host(normalized);

    // Invalidate a previous read and request a new check under the same lock.
    pthread_mutex_lock(&mutex);
    ++generation;
    panel_heishamon_clear_http();
    requested = true;
    snprintf(state.status, sizeof(state.status), "Connecting to HeishaMon...");
    pthread_mutex_unlock(&mutex);
    return true;
}

void panel_settings_reload(void)
{
    pthread_mutex_lock(&mutex);
    if (*state.host) {
        ++generation;
        requested = true;
        snprintf(state.status, sizeof(state.status), "Waiting to reload settings");
    }
    pthread_mutex_unlock(&mutex);
}

void panel_settings_snapshot(panel_settings_snapshot_t *snapshot)
{
    pthread_mutex_lock(&mutex);
    *snapshot = state;
    pthread_mutex_unlock(&mutex);
}

/* Bound recursion before entering cJSON, including IDF's default build. */
static cJSON *parse_json(const char *text)
{
    unsigned depth = 0;
    bool string = false, escape = false;
    for (const char *p = text; *p; ++p) {
        if (string) {
            if (escape) escape = false;
            else if (*p == '\\') {
                if (!strncmp(p, "\\u0000", 6)) return NULL;
                escape = true;
            }
            else if (*p == '"') string = false;
        } else if (*p == '"') string = true;
        else if (*p == '{' || *p == '[') { if (++depth > 16) return NULL; }
        else if (*p == '}' || *p == ']') { if (!depth--) return NULL; }
    }
    if (string || depth) return NULL;
    return cJSON_ParseWithOpts(text, NULL, true);
}

static bool current(unsigned version)
{
    pthread_mutex_lock(&mutex);
    bool same = version == generation;
    pthread_mutex_unlock(&mutex);
    return same && !panel_settings_cancelled();
}

/* Temporary request buffers only. Parameter definitions and live values belong
 * exclusively to panel_heishamon, shared with the MQTT receiver. */
static int parse_entry(const cJSON *entry, const bool *wanted, panel_hm_http_update_t *updates,
                       bool *seen, bool extra)
{
    const cJSON *topic = cJSON_GetObjectItemCaseSensitive(entry, "Topic");
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(entry, "Name");
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(entry, "Value");
    if (!cJSON_IsString(topic) || !cJSON_IsString(name)) return -1;
    for (unsigned i = 0; i < PANEL_HM_PARAMETER_COUNT; ++i) {
        const panel_hm_definition_t *definition = panel_heishamon_definition(i);
        if (!wanted[i] || strcmp(topic->valuestring, definition->http_topic) ||
            strcmp(name->valuestring, strchr(definition->topic, '/') + 1) ||
            (!strncmp(definition->topic, "extra/", 6)) != extra) continue;
        updates[i].parameter = i;
        updates[i].length = 0;
        if (seen[i]) return (int)i; // Duplicate values invalidate instead of picking one.
        seen[i] = true;
        if (cJSON_IsString(value)) {
            size_t length = strlen(value->valuestring);
            if (length < sizeof(updates[i].payload)) {
                memcpy(updates[i].payload, value->valuestring, length);
                updates[i].length = length;
            }
        } else if (cJSON_IsNumber(value) && isfinite(value->valuedouble) &&
                   (i >= PANEL_HM_FIELD_COUNT || (value->valuedouble >= definition->minimum &&
                                                value->valuedouble <= definition->maximum)) &&
                   (!definition->integer || trunc(value->valuedouble) == value->valuedouble)) {
            // Decimal notation keeps exact uint32 counters and uses the same
            // strict scalar parser as MQTT, without locale/exponent surprises.
            int count = snprintf(updates[i].payload, sizeof(updates[i].payload), "%.10f", value->valuedouble);
            if (count > 0 && (size_t)count < sizeof(updates[i].payload)) {
                while (count && updates[i].payload[count - 1] == '0') --count;
                if (count && updates[i].payload[count - 1] == '.') --count;
                updates[i].length = (size_t)count;
            }
        }
        return (int)i;
    }
    return -1;
}

static bool apply(unsigned version, const panel_hm_http_update_t *updates, const bool *seen,
                  uint64_t ticket)
{
    panel_hm_http_update_t batch[PANEL_HM_PARAMETER_COUNT];
    unsigned count = 0;
    for (unsigned i = 0; i < PANEL_HM_PARAMETER_COUNT; ++i)
        if (seen[i]) batch[count++] = updates[i];
    pthread_mutex_lock(&mutex);
    bool same = version == generation && !panel_settings_cancelled();
    if (same) panel_heishamon_http_apply(batch, count, ticket, panel_now_ms());
    pthread_mutex_unlock(&mutex);
    return same;
}

static void missing(unsigned version, unsigned parameter, uint64_t ticket)
{
    pthread_mutex_lock(&mutex);
    if (version == generation && !panel_settings_cancelled())
        panel_heishamon_http_missing(parameter, ticket, panel_now_ms());
    pthread_mutex_unlock(&mutex);
}

static int http_get(const char *host, const char *path, char *body, size_t capacity)
{
    uint64_t started_ms = panel_now_ms();
    fprintf(stderr, "HeishaMon HTTP: GET http://%s%s\n", host, path);
    int status = panel_settings_http_get(host, path, body, capacity);
    if (status)
        fprintf(stderr, "HeishaMon HTTP: GET http://%s%s -> HTTP %d (%llu ms)\n",
                host, path, status, (unsigned long long)(panel_now_ms() - started_ms));
    else
        fprintf(stderr, "HeishaMon HTTP: GET http://%s%s -> failed or cancelled (%llu ms)\n",
                host, path, (unsigned long long)(panel_now_ms() - started_ms));
    return status;
}

typedef struct { bool success, attempted, readable; } fetch_result_t;

static fetch_result_t fetch(const char *host, unsigned version, bool force, const bool *wanted, uint64_t ticket)
{
    fetch_result_t result = {0};
    char *body = malloc(RESPONSE_CAPACITY);
    if (!body) return result;
    panel_hm_http_update_t updates[PANEL_HM_PARAMETER_COUNT] = {0};
    bool seen[PANEL_HM_PARAMETER_COUNT] = {false};
    unsigned count = 0;
    for (unsigned i = 0; i < PANEL_HM_PARAMETER_COUNT; ++i) count += wanted[i];
    bool success = true, extra_available = true;
    if (force || count > 1) {
        result.attempted = true;
        int status = http_get(host, "/json", body, RESPONSE_CAPACITY);
        cJSON *document = status == 200 ? parse_json(body) : NULL;
        const cJSON *main_values = cJSON_GetObjectItemCaseSensitive(document, "heatpump");
        if (status != 404 && !cJSON_IsArray(main_values)) success = false;
        if (cJSON_IsArray(main_values)) {
            result.readable = true;
            const cJSON *extra_values = cJSON_GetObjectItemCaseSensitive(document, "heatpump extra");
            extra_available = cJSON_IsArray(extra_values) && cJSON_GetArraySize(extra_values) > 0;
            const cJSON *entry;
            cJSON_ArrayForEach(entry, main_values) parse_entry(entry, wanted, updates, seen, false);
            if (cJSON_IsArray(extra_values)) {
                cJSON_ArrayForEach(entry, extra_values) parse_entry(entry, wanted, updates, seen, true);
            }
        }
        cJSON_Delete(document);
        if (success) success = apply(version, updates, seen, ticket);
    }
    // Query only missing parameters used by this app. An absent extra block is
    // unsupported, not a reason to probe six nonexistent power channels.
    for (unsigned i = 0; success && i < PANEL_HM_PARAMETER_COUNT && current(version); ++i) {
        if (!wanted[i] || seen[i]) continue;
        const panel_hm_definition_t *definition = panel_heishamon_definition(i);
        if (!extra_available && !strncmp(definition->topic, "extra/", 6)) {
            missing(version, i, ticket);
            continue;
        }
        // A newly arrived MQTT publication makes a formerly stale HTTP query
        // unnecessary. Force/reload still reads all originally requested values.
        bool due[PANEL_HM_PARAMETER_COUNT];
        panel_heishamon_http_plan(panel_now_ms(), force, due);
        if (!force && !due[i]) continue;
        char path[40]; snprintf(path, sizeof(path), "/json?topic=%s", definition->http_topic);
        result.attempted = true;
        int status = http_get(host, path, body, RESPONSE_CAPACITY);
        if (status == 404) { missing(version, i, ticket); continue; }
        if (status != 200) { success = false; break; }
        cJSON *document = parse_json(body);
        if (!document) { success = false; break; }
        int parsed = parse_entry(document, wanted, updates, seen, !strncmp(definition->topic, "extra/", 6));
        cJSON_Delete(document);
        if (parsed != (int)i) { success = false; break; }
        result.readable = true;
        // Commit just this response, using the cycle's original revision so an
        // intervening MQTT update is never replaced by an older HTTP result.
        bool single[PANEL_HM_PARAMETER_COUNT] = {false}; single[i] = true;
        success = apply(version, updates, single, ticket);
    }
    free(body);
    result.success = success;
    return result;
}

/* MQTT callbacks only update the model. The settings worker serializes
 * writes with local edits and retries failed saves without blocking MQTT. */
static bool save_received_preferences(void)
{
    pthread_mutex_lock(&preference_mutex);
    bool ok = true, enabled;
    if (panel_prevention_get(&enabled, NULL, false) && enabled != saved_prevention) {
        if (panel_settings_dhw_save(enabled ? "1" : "0")) saved_prevention = enabled;
        else ok = false;
    }
    for (unsigned i = 0; i < PREF_COUNT; ++i) {
        char value[PANEL_SCHEDULE_SIZE];
        pthread_mutex_lock(&sync_mutex);
        bool dirty = prefs[i].dirty;
        int tenths = 0;
        if (i == TARGET_TOPIC) {
            char topic[PANEL_ROOM_TOPIC_MAX + 1];
            tenths = panel_target_preference(topic);
            dirty |= tenths && tenths != saved_shared_target;
            if (tenths) snprintf(value, sizeof(value), "%s %d", topic, tenths);
            else strcpy(value, topic);
        } else strcpy(value, prefs[i].value);
        prefs[i].dirty = false;
        pthread_mutex_unlock(&sync_mutex);
        if (!dirty) continue;
        if (!store_preference(i, value)) {
            pthread_mutex_lock(&sync_mutex);
            prefs[i].dirty = true;
            pthread_mutex_unlock(&sync_mutex);
            ok = false;
        } else if (i == TARGET_TOPIC) saved_shared_target = tenths;
    }
    pthread_mutex_unlock(&preference_mutex);
    return ok;
}

void panel_settings_request_broker(void)
{
    pthread_mutex_lock(&mutex);
    ++broker_lookup.id;
    broker_lookup.generation = generation;
    broker_lookup.address[0] = 0;
    broker_lookup.pending = *state.host && !state.broker_configured;
    pthread_mutex_unlock(&mutex);
}

bool panel_settings_broker_result(char *address, size_t capacity)
{
    pthread_mutex_lock(&mutex);
    bool ready = !broker_lookup.pending || broker_lookup.generation != generation;
    if (ready && capacity) {
        address[0] = 0;
        if (broker_lookup.generation == generation && strlen(broker_lookup.address) < capacity)
            strcpy(address, broker_lookup.address);
    }
    pthread_mutex_unlock(&mutex);
    return ready;
}

static void read_broker_address(const cJSON *document, char *address, size_t capacity)
{
    const cJSON *server = cJSON_GetObjectItemCaseSensitive(document, "mqtt_server");
    const cJSON *port = cJSON_GetObjectItemCaseSensitive(document, "mqtt_port");
    const cJSON *tls = cJSON_GetObjectItemCaseSensitive(document, "mqtt_tls_enabled");
    if (tls && !cJSON_IsFalse(tls) && !(cJSON_IsString(tls) && !strcmp(tls->valuestring, "disabled"))) return;
    if (!cJSON_IsString(server) || !*server->valuestring) return;

    char candidate[PANEL_SETTINGS_HOST_MAX + 1], host[sizeof(candidate)];
    int length, number;
    if (!port) {
        length = snprintf(candidate, sizeof(candidate), "%s", server->valuestring);
    } else if (cJSON_IsString(port)) {
        length = snprintf(candidate, sizeof(candidate), "%s:%s", server->valuestring, port->valuestring);
    } else if (cJSON_IsNumber(port) && port->valuedouble == port->valueint) {
        length = snprintf(candidate, sizeof(candidate), "%s:%d", server->valuestring, port->valueint);
    } else return;
    if (length <= 0 || (size_t)length >= sizeof(candidate) ||
        !panel_settings_mqtt_address(candidate, host, sizeof(host), &number)) return;
    length = snprintf(address, capacity, strchr(host, ':') ? "[%s]:%d" : "%s:%d", host, number);
    if (length < 0 || (size_t)length >= capacity) address[0] = 0;
}

static void process_broker_lookup(void)
{
    pthread_mutex_lock(&mutex);
    if (!broker_lookup.pending || broker_lookup.generation != generation || state.broker_configured) {
        broker_lookup.pending = false;
        pthread_mutex_unlock(&mutex);
        return;
    }
    unsigned id = broker_lookup.id;
    char host[sizeof(state.host)];
    strcpy(host, state.host);
    pthread_mutex_unlock(&mutex);

    char address[sizeof(broker_lookup.address)] = "";
    char *body = malloc(RESPONSE_CAPACITY);
    if (body && panel_settings_network_ready() && http_get(host, "/getsettings", body, RESPONSE_CAPACITY) == 200) {
        cJSON *document = parse_json(body);
        if (document) read_broker_address(document, address, sizeof(address));
        cJSON_Delete(document);
    }
    free(body);
    pthread_mutex_lock(&mutex);
    if (id == broker_lookup.id) {
        if (broker_lookup.generation == generation && !state.broker_configured)
            strcpy(broker_lookup.address, address);
        broker_lookup.pending = false;
    }
    pthread_mutex_unlock(&mutex);
}

#ifdef ESP_PLATFORM
static struct {
    unsigned id;
    bool pending;
    char ip[INET_ADDRSTRLEN];
} discovery;

void panel_settings_discover_host(void)
{
    pthread_mutex_lock(&mutex);
    ++discovery.id;
    discovery.pending = true;
    pthread_mutex_unlock(&mutex);
}

bool panel_settings_discovery_result(char ip[16])
{
    pthread_mutex_lock(&mutex);
    bool ready = !discovery.pending;
    if (ready) strcpy(ip, discovery.ip);
    pthread_mutex_unlock(&mutex);
    return ready;
}

static void process_discovery(void)
{
    pthread_mutex_lock(&mutex);
    bool pending = discovery.pending;
    unsigned id = discovery.id;
    pthread_mutex_unlock(&mutex);
    if (!pending) return;

    // lwIP sends .local queries over mDNS. Keep DNS waits off the GUI thread.
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM };
    struct addrinfo *result = NULL;
    char ip[INET_ADDRSTRLEN] = "";
    if (getaddrinfo(PANEL_SETUP_HOST, NULL, &hints, &result) == 0 && result) {
        const struct sockaddr_in *address = (const struct sockaddr_in *)result->ai_addr;
        if (address->sin_addr.s_addr != INADDR_ANY && address->sin_addr.s_addr != INADDR_BROADCAST)
            inet_ntop(AF_INET, &address->sin_addr, ip, sizeof(ip));
        freeaddrinfo(result);
    }

    pthread_mutex_lock(&mutex);
    if (id == discovery.id) {
        strcpy(discovery.ip, ip);
        discovery.pending = false;
    }
    pthread_mutex_unlock(&mutex);
}
#endif

static void *settings_worker(void *argument)
{
    (void)argument;
    unsigned retry_seconds = 5, retry_version = 0;
    uint64_t retry_at = 0, tank_save_retry = 0, preference_retry = 0, host_deadline = 0;
    while (!panel_settings_cancelled()) {
#ifdef ESP_PLATFORM
        process_discovery();
#endif
        process_broker_lookup();
        if (panel_now_ms() >= preference_retry && !save_received_preferences()) {
            fprintf(stderr, "Cannot save received preferences, retrying in 5 seconds\n");
            preference_retry = panel_now_ms() + 5000;
        }
        if (panel_now_ms() >= tank_save_retry) {
            int goal;
            uint64_t goal_revision;
            pthread_mutex_lock(&tank_storage_mutex);
            if (panel_tank_goal_save(&goal, &goal_revision)) {
                char text[8];
                snprintf(text, sizeof(text), "%d", goal);
                if (panel_settings_tank_save(text)) panel_tank_goal_saved(goal_revision);
                else {
                    fprintf(stderr, "Cannot save received tank target, retrying in 5 seconds\n");
                    tank_save_retry = panel_now_ms() + 5000;
                }
            }
            pthread_mutex_unlock(&tank_storage_mutex);
        }
        char host[PANEL_SETTINGS_HOST_MAX + 1];
        bool wanted[PANEL_HM_PARAMETER_COUNT];
        pthread_mutex_lock(&mutex);
        unsigned version = generation;
        bool force = requested;
        bool run = *state.host && (force || version != retry_version || panel_now_ms() >= retry_at);
        uint64_t ticket = 0;
        if (run) {
            ticket = panel_heishamon_http_plan(panel_now_ms(), force, wanted);
            run = false;
            for (unsigned i = 0; i < PANEL_HM_PARAMETER_COUNT; ++i) run |= wanted[i];
        }
        if (run && !panel_settings_network_ready()) {
            snprintf(state.status, sizeof(state.status), "Waiting for network to read HeishaMon data");
            run = false;
        }
        /* Let the external broker supply its retained address before querying
         * a saved host. HTTP still works if MQTT is unavailable. */
        if (run && awaiting_host) {
            if (!host_deadline) host_deadline = panel_now_ms() + 2000;
            if (panel_now_ms() < host_deadline) run = false;
            else awaiting_host = false;
        }
        if (run) {
            strcpy(host, state.host);
            snprintf(state.status, sizeof(state.status), "Reading HeishaMon data...");
            requested = false;
        }
        pthread_mutex_unlock(&mutex);
        if (!run) { panel_sleep_ms(100); continue; }
        if (version != retry_version) retry_seconds = 5;
        fetch_result_t result = fetch(host, version, force, wanted, ticket);
        pthread_mutex_lock(&mutex);
        if (version == generation && !panel_settings_cancelled()) {
            if (result.attempted)
                panel_heishamon_http_result(result.success && result.readable, panel_now_ms());
            retry_version = version;
            if (result.success) {
                snprintf(state.status, sizeof(state.status), "%s", result.readable ? "HeishaMon data refreshed" :
                    result.attempted ? "Used HeishaMon JSON parameters are unavailable" : "HeishaMon data already current via MQTT");
                retry_at = 0;
                retry_seconds = 5;
            } else {
                snprintf(state.status, sizeof(state.status), "Cannot read HeishaMon data; retrying in %u s", retry_seconds);
                retry_at = panel_now_ms() + retry_seconds * 1000;
                retry_seconds = retry_seconds < 20 ? retry_seconds * 2 : 30;
            }
            fprintf(stderr, "HeishaMon HTTP: %s\n", state.status);
        }
        pthread_mutex_unlock(&mutex);
    }
    return NULL;
}

bool panel_settings_start(void)
{
    if (started) return false;
    atomic_store(&stopping, false);
#ifdef ESP_PLATFORM
    esp_pthread_cfg_t config = esp_pthread_get_default_config();
    config.stack_size = 16384;
#ifdef CONFIG_HEISHA_S3_EXTERNAL_STACKS
    config.stack_alloc_caps = PANEL_STACK_CAPS;
#endif
    config.prio = 3;
    config.thread_name = "panel_settings";
    if (esp_pthread_set_cfg(&config) != ESP_OK) return false;
#endif
    started = pthread_create(&worker, NULL, settings_worker, NULL) == 0;
    return started;
}

void panel_settings_stop(void)
{
    if (!started) return;
    atomic_store(&stopping, true);
    pthread_join(worker, NULL);
    if (!save_received_preferences()) fprintf(stderr, "Cannot save received preferences on shutdown\n");
    started = false;
}

#define _POSIX_C_SOURCE 200809L
#include "panel_control.h"
#include <stdatomic.h>
#ifdef ESP_PLATFORM
#include "panel_wifi.h"
#endif
#include "panel_tank.h"
#include "panel_room.h"
#include "panel_mqtt_broker.h"
#include "panel_time.h"
#include "panel_master.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static struct {
    uint64_t feedback, master, session;
    int target;
} thermostat_sent;

static bool tank_control_enabled;
static struct {
    panel_reset_status_t status;
    uint64_t id, session, deadline;
} fault_reset;
typedef enum { CYCLE_NONE, CYCLE_STOP, CYCLE_RETURN, CYCLE_START } cycle_action_t;
typedef enum { STEP_NORMAL, STEP_MAXIMUM, STEP_RETURN } curve_step_t;
#define CV_RETRY_MS 30000
#define CURVE_MAX_ATTEMPTS 3
static struct {
    uint64_t master, session, retry_ms;
    cycle_action_t attempted;
    int attempted_value;
} cycle;
static struct {
    enum { CV_IDLE, CV_QUEUED, CV_WAITING } phase;
    bool available;
    panel_cv_action_t action;
    int value, source_mode;
    bool owned, function_command, tank_function, cycle_sent, scheduled;
    bool startup_offset, braking, return_before_start;
    uint64_t zone_configuration, source_revision, fell_to_target;
    cycle_action_t cycle_action;
    curve_step_t curve_step;
    int source_offset;
    panel_hm_field_t field;
    const char *command;
    uint64_t revision, deadline, mqtt_generation, master_generation, goal_revision;
    char message[128];
} request;

static struct {
    bool active, tank;
    int mode, power, source_mode, source_power;
    uint64_t mqtt_generation, master_generation;
} function_change;
static void prepare_function_change(const panel_hm_snapshot_t *view);
static int mode_class(int mode) { return mode == 7 ? 2 : mode == 8 ? 6 : mode; }

/* One latest user edit, never a queue of intermediate curve commands. */
#define CURVE_SETTLE_MS 400
static struct {
    bool known, pending;
    int desired;
    uint64_t mqtt_generation, edited_ms;
} curve_edit;
// Display state only. The retry policy remains independent of late feedback.
static struct {
    bool active;
    int target;
    uint64_t revision, goal_revision;
} tank_warning;

static void mark_tank_unconfirmed(void)
{
    if (request.action != PANEL_CV_TANK_TARGET) return;
    tank_warning.active = true;
    tank_warning.target = request.value;
    tank_warning.goal_revision = request.goal_revision;
    bool matches;
    tank_warning.revision = request.phase == CV_WAITING ? request.revision :
        panel_heishamon_mqtt_revision(PANEL_HM_TANK_TARGET, request.value, &matches);
}
#ifndef CURVE_MINUTE_MS
#define CURVE_MINUTE_MS 60000ULL
#endif
static struct {
    uint64_t configuration, master_generation, mqtt_generation;
    uint64_t step_since;
    unsigned brake_attempts;
} auto_curve;

// Local to one master. Keep the saved offset across temporary defrost or DHW.
static struct {
    enum { COLD_IDLE, COLD_PENDING, COLD_HOLD, COLD_RETURN } phase;
    uint64_t master, session, configuration, due, feedback;
    int previous;
    unsigned attempts;
} cold;

static struct {
    uint64_t seen, deadline, master_generation, mqtt_generation;
    int stop_attempted_mode;
} powerful;

static void discard_powerful_edit(void)
{
    panel_room_control_input_t input;
    panel_room_control_input(&input);
    powerful.seen = input.powerful_edit;
    powerful.deadline = 0;
    powerful.stop_attempted_mode = 0;
}

// A timed edit uses the same pump commands and confirmations as the detail page.
// Do not carry outstanding actions across a lease change or broker reconnect.
static struct timed_plan {
    atomic_uint options;
    uint64_t deadline, owner, session, sterilization_revision;
} timed[PANEL_PLAN_COUNT];

void panel_control_schedule(panel_schedule_kind_t kind, uint16_t options)
{
    if (!panel_options_valid(kind, options)) return;
    struct timed_plan *plan = &timed[kind];
    // MQTT callbacks can invalidate a pending plan without taking the control lock.
    if (!options) {
        atomic_store(&plan->options, 0);
        return;
    }
    pthread_mutex_lock(&mutex);
    panel_master_snapshot_t master;
    panel_master_snapshot(&master);
    panel_hm_snapshot_t view;
    panel_heishamon_snapshot(panel_now_ms(), &view);
    if (master.master && view.mqtt_status == PANEL_HM_LIVE &&
        !(kind == PANEL_PLAN_TANK && panel_sterilizing(&view))) {
        if (kind == PANEL_PLAN_CV &&
            (panel_option(options, PLAN_BOOST) || panel_option(options, PLAN_QUIET) > PLAN_OFF))
            discard_powerful_edit();
        plan->deadline = panel_now_ms() + 60000;
        plan->owner = master.generation;
        plan->session = view.mqtt_generation;
        plan->sterilization_revision = view.sterilization_revision;
        atomic_store(&plan->options, options);
    } else atomic_store(&plan->options, 0);
    pthread_mutex_unlock(&mutex);
}

static void clear_timed_option(panel_schedule_kind_t kind, panel_option_t field)
{
    atomic_fetch_and(&timed[kind].options, ~(15u << field));
}

/* Pump target and persistent UI goal are deliberately independent. */
static struct {
    bool initialized, heating, attempted;
    int attempted_target;
    uint64_t mqtt_generation, master_generation, goal_revision;
} tank_control;
static uint64_t last_goal_revision, goal_retry_ms, observed_goal_revision, goal_edited_ms;
static bool restore_goal;
static struct {
    bool known; int target;
    uint64_t mqtt_generation, master_generation, goal_revision;
} failed_tank;

static void remember_tank_failure(void)
{
    if (!request.owned || request.action != PANEL_CV_TANK_TARGET) return;
    failed_tank.known = true; failed_tank.target = request.value;
    failed_tank.mqtt_generation = request.mqtt_generation;
    failed_tank.master_generation = request.master_generation;
    failed_tank.goal_revision = request.goal_revision;
}

static void apply_tank_control(bool enabled)
{
    bool changed = tank_control_enabled != enabled;
    tank_control_enabled = enabled;
    if (changed) {
        if (request.phase != CV_IDLE && request.owned && request.action == PANEL_CV_TANK_TARGET) panel_master_cancel_cv();
        tank_control.initialized = tank_control.heating = false;
        failed_tank.known = false;
        tank_warning.active = false;
        if (request.phase != CV_IDLE && request.owned && request.action == PANEL_CV_TANK_TARGET) request.phase = CV_IDLE;
        if (!enabled) restore_goal = true;
    }
}

void panel_control_set_tank_control(bool enabled)
{
    pthread_mutex_lock(&mutex);
    apply_tank_control(enabled);
    pthread_mutex_unlock(&mutex);
}

static bool tank_ready(const panel_hm_snapshot_t *view)
{
    return panel_tank_write_allowed(view) && view->fields[PANEL_HM_TANK_TEMP].known &&
           view->fields[PANEL_HM_TANK_DELTA].known;
}

static int idle_tank_target(const panel_hm_snapshot_t *view, int goal)
{
    int target = goal + (int)view->fields[PANEL_HM_TANK_DELTA].value;
    if (target < PANEL_TANK_TARGET_MIN) return PANEL_TANK_TARGET_MIN;
    return target;
}

static bool cv_command_parameters(panel_cv_action_t action, int value,
                                  panel_hm_field_t *field, const char **command)
{
    switch (action) {
    case PANEL_CV_COMFORT: case PANEL_CV_EFFICIENCY:
        *field = PANEL_HM_HEATING_CONTROL; *command = "SetHeatingControl";
        return value == (action == PANEL_CV_EFFICIENCY ? 1 : 0);
    case PANEL_CV_QUIET:
        *field = PANEL_HM_QUIET; *command = "SetQuietMode"; return value >= 0 && value <= 3;
    case PANEL_CV_POWERFUL:
        *field = PANEL_HM_POWERFUL; *command = "SetPowerfulMode"; return value >= 0 && value <= 3;
    case PANEL_CV_THERMOSTAT:
    case PANEL_CV_SHIFT:
        *field = PANEL_HM_ZONE_REQUEST; *command = "SetZ1HeatRequestTemperature";
        return action == PANEL_CV_THERMOSTAT ? panel_room_setpoint_valid(value) : value >= -5 && value <= 5;
    case PANEL_CV_FORCE_DHW:
        *field = PANEL_HM_FORCE_DHW; *command = "SetForceDHW";
        return value == 0 || value == 1;
    case PANEL_CV_TANK_TARGET:
        *field = PANEL_HM_TANK_TARGET; *command = "SetDHWTemp";
        return value >= PANEL_TANK_TARGET_MIN && value <= PANEL_TANK_TARGET_MAX;
    case PANEL_CV_HEATING:
        *field = PANEL_HM_MODE; *command = "SetOperationMode"; return value >= 0 && value <= 8;
    case PANEL_CV_POWER:
        *field = PANEL_HM_POWER_STATE; *command = "SetHeatpump"; return value == 0 || value == 1;
    }
    return false;
}

static bool cv_supported(panel_cv_action_t action, panel_hm_field_t field, int value,
                         const panel_hm_snapshot_t *view)
{
    if (view->mqtt_status != PANEL_HM_LIVE || !view->fields[field].known) return false;
    if (action == PANEL_CV_THERMOSTAT) return panel_internal_thermostat(view);
    if (action == PANEL_CV_FORCE_DHW) return panel_force_dhw_allowed(view, value != 0);
    if (action == PANEL_CV_SHIFT)
        return view->fields[PANEL_HM_ZONE_SENSOR].known && view->fields[PANEL_HM_ZONE_SENSOR].value == 0 &&
               view->fields[PANEL_HM_HEATING_MODE].known && view->fields[PANEL_HM_HEATING_MODE].value == 0;
    if (action == PANEL_CV_HEATING)
        return view->fields[PANEL_HM_MODE].value == 0 || view->fields[PANEL_HM_MODE].value == 3 ||
            view->fields[PANEL_HM_MODE].value == 4 || (function_change.active && function_change.tank);
    return true;
}

static bool automatic_switch(void)
{
    return request.cycle_action == CYCLE_STOP || request.cycle_action == CYCLE_START;
}

static bool cycle_request_valid(const panel_hm_snapshot_t *view);
bool panel_control_validate_cv_switch(const panel_hm_snapshot_t *view)
{
    pthread_mutex_lock(&mutex);
    bool valid = request.phase == CV_WAITING &&
        ((request.function_command && function_change.active && !function_change.tank &&
          view->mqtt_generation == function_change.mqtt_generation) ||
         (automatic_switch() && cycle_request_valid(view)));
    if (!valid && request.phase == CV_WAITING && automatic_switch()) {
        cycle.attempted = CYCLE_NONE;
        request.phase = CV_IDLE;
    }
    pthread_mutex_unlock(&mutex);
    return valid;
}

/* Only the master knows whether a queued command reached the MQTT client. */
void panel_control_cv_sent(uint64_t deadline, uint64_t session)
{
    pthread_mutex_lock(&mutex);
    if (request.phase == CV_WAITING && request.deadline == deadline &&
        request.mqtt_generation == session) {
        if (request.action == PANEL_CV_THERMOSTAT) {
            thermostat_sent.feedback = request.revision;
            thermostat_sent.target = request.value;
            thermostat_sent.master = request.master_generation;
            thermostat_sent.session = session;
        }
        if (request.cycle_action != CYCLE_NONE) request.cycle_sent = true;
        if (request.owned && request.action == PANEL_CV_SHIFT) {
            if (request.curve_step == STEP_MAXIMUM) {
                cold.previous = request.source_offset;
                cold.phase = COLD_PENDING;
                cold.feedback = request.revision;
                cold.due = panel_now_ms() + CV_RETRY_MS;
                ++cold.attempts;
            } else if (request.curve_step == STEP_RETURN) {
                cold.due = panel_now_ms() + 5 * CURVE_MINUTE_MS;
            } else if (request.value == -5 || request.return_before_start)
                panel_brake_sent(request.source_offset, request.return_before_start,
                                 request.zone_configuration, session, request.revision);
            // Only a published step starts the next interval, even if feedback is lost.
            auto_curve.step_since = panel_now_ms();
            if (request.braking) ++auto_curve.brake_attempts;
            panel_room_clear_drop(request.fell_to_target);
        }
    }
    pthread_mutex_unlock(&mutex);
}

/* Caller holds mutex; the broker thread is the only publisher. */
static bool queue_request(panel_cv_action_t action, int value, const panel_hm_snapshot_t *view,
                          bool force_publish, bool owned)
{
    panel_hm_field_t field;
    const char *command;
    if (action == PANEL_CV_THERMOSTAT && !owned) return false;
    if (!cv_command_parameters(action, value, &field, &command) || !request.available ||
        !cv_supported(action, field, value, view)) return false;
    panel_master_snapshot_t master;
    panel_master_snapshot(&master);
    if (action == PANEL_CV_HEATING && !(function_change.active && function_change.tank) && !master.master) return false;
    if (owned && !master.master) return false;
    if (request.phase != CV_IDLE) return false;
    if (action == PANEL_CV_TANK_TARGET) tank_warning.active = false;
    if (!force_publish && view->fields[field].value == value) {
        snprintf(request.message, sizeof(request.message), "Already set; no command sent");
        return true;
    }
    panel_tank_goal_t current_goal; panel_tank_goal_snapshot(&current_goal);
    request.goal_revision = current_goal.revision;
    request.mqtt_generation = view->mqtt_generation;
    request.master_generation = master.generation;
    request.source_mode = (int)view->fields[PANEL_HM_MODE].value;
    request.phase = CV_QUEUED;
    request.cycle_action = CYCLE_NONE;
    request.cycle_sent = false;
    request.action = action;
    request.value = value;
    request.owned = owned;
    request.scheduled = false;
    request.startup_offset = false;
    request.braking = false;
    request.curve_step = STEP_NORMAL;
    request.return_before_start = false;
    request.function_command = function_change.active;
    request.tank_function = function_change.active && function_change.tank;
    request.field = field;
    request.command = command;
    request.deadline = panel_now_ms() + 15000;
    snprintf(request.message, sizeof(request.message), "Sending request...");
    return true;
}

static bool start_function(bool tank, bool enabled, const panel_hm_snapshot_t *view)
{
    const panel_hm_reading_t *f = view->fields;
    panel_master_snapshot_t master; panel_master_snapshot(&master);
    if (!request.available || function_change.active || curve_edit.pending ||
        view->mqtt_status != PANEL_HM_LIVE || !f[PANEL_HM_MODE].known || !f[PANEL_HM_POWER_STATE].known ||
        (!tank && !master.master)) return false;
    int mode = (int)f[PANEL_HM_MODE].value, power = (int)f[PANEL_HM_POWER_STATE].value;
    if (!tank && mode != 0 && mode != 3 && mode != 4) return false;
    if (request.phase != CV_IDLE) {
        if (!request.owned || (request.action != PANEL_CV_TANK_TARGET &&
            request.action != PANEL_CV_SHIFT && request.action != PANEL_CV_POWERFUL)) return false;
        panel_master_cancel_cv();
        if (request.action == PANEL_CV_TANK_TARGET) tank_control.attempted = false;
        request.phase = CV_IDLE;
    }
    bool actual = power && (tank ? panel_mode_has_tank(mode) : mode == 0 || mode == 4);
    if (!tank) {
        discard_powerful_edit();
    }
    if (actual == enabled) {
        snprintf(request.message, sizeof(request.message), "Already set; no command sent"); return true;
    }
    int desired_mode = mode, desired_power = power;
    if (tank) {
        if (enabled) {
            desired_mode = !power || mode == 3 ? 3 : mode == 0 ? 4 : mode == 1 ? 5 : mode == 2 ? 6 : mode == 7 ? 8 : mode;
            desired_power = 1;
        } else if (mode == 3) desired_power = 0;
        else desired_mode = mode == 4 ? 0 : mode == 5 ? 1 : mode == 6 ? 2 : mode == 8 ? 7 : mode;
    } else {
        bool dhw = power && panel_mode_has_tank(mode);
        desired_mode = enabled ? (dhw ? 4 : 0) : (dhw ? 3 : mode);
        desired_power = enabled || dhw ? 1 : 0;
    }
    function_change.active = true; function_change.tank = tank;
    function_change.mode = desired_mode; function_change.power = desired_power;
    function_change.source_mode = mode; function_change.source_power = power;
    function_change.mqtt_generation = view->mqtt_generation; function_change.master_generation = master.generation;
    prepare_function_change(view);
    return function_change.active || request.phase != CV_IDLE;
}

static void prepare_function_change(const panel_hm_snapshot_t *view)
{
    if (!function_change.active) return;
    panel_master_snapshot_t master; panel_master_snapshot(&master);
    const panel_hm_reading_t *f = view->fields;
    bool valid = view->mqtt_status == PANEL_HM_LIVE && view->mqtt_generation == function_change.mqtt_generation &&
        f[PANEL_HM_MODE].known && f[PANEL_HM_POWER_STATE].known &&
        (function_change.tank || (master.master && master.generation == function_change.master_generation));
    bool waiting_mode = request.phase != CV_IDLE && request.function_command && request.action == PANEL_CV_HEATING;
    bool waiting_power = request.phase != CV_IDLE && request.function_command && request.action == PANEL_CV_POWER;
    if (valid) valid = (mode_class((int)f[PANEL_HM_MODE].value) == mode_class(function_change.source_mode) ||
        (waiting_mode && mode_class((int)f[PANEL_HM_MODE].value) == mode_class(function_change.mode))) &&
        ((int)f[PANEL_HM_POWER_STATE].value == function_change.source_power ||
         (waiting_power && (int)f[PANEL_HM_POWER_STATE].value == function_change.power));
    if (!valid) {
        if (!function_change.tank) panel_master_cancel_cv();
        if (request.function_command) request.phase = CV_IDLE;
        function_change.active = false;
        snprintf(request.message, sizeof(request.message), "Request cancelled; function state changed"); return;
    }
    if (request.phase != CV_IDLE) return;
    panel_cv_action_t action;
    int value;
    if (mode_class((int)f[PANEL_HM_MODE].value) != mode_class(function_change.mode)) {
        action = PANEL_CV_HEATING; value = function_change.mode;
    } else if ((int)f[PANEL_HM_POWER_STATE].value != function_change.power) {
        action = PANEL_CV_POWER; value = function_change.power;
    } else {
        function_change.active = false;
        return;
    }
    if (!queue_request(action, value, view, false, !function_change.tank)) function_change.active = false;
}

bool panel_control_set_function(bool tank, bool enabled)
{
    pthread_mutex_lock(&mutex);
    panel_hm_snapshot_t view; panel_heishamon_snapshot(panel_now_ms(), &view);
    bool accepted = start_function(tank, enabled, &view);
    pthread_mutex_unlock(&mutex); return accepted;
}

static bool curve_active(const panel_hm_snapshot_t *view)
{
    return curve_edit.known && curve_edit.mqtt_generation == view->mqtt_generation &&
        (curve_edit.pending || (request.phase != CV_IDLE && request.action == PANEL_CV_SHIFT));
}

static void remember_curve_edit(int value, const panel_hm_snapshot_t *view)
{
    curve_edit.known = true;
    curve_edit.desired = value;
    curve_edit.mqtt_generation = view->mqtt_generation;
    curve_edit.edited_ms = panel_now_ms();
}

static void finish_startup_offset(const char *message)
{
    if (!request.startup_offset) return;
    fprintf(stderr, "Startup offset %+d K: %s\n", request.value, message);
    request.startup_offset = false;
}

static bool edit_curve(int value, const panel_hm_snapshot_t *view)
{
    panel_room_control_input_t room;
    panel_room_control_input(&room);
    if (room.curve_auto || !request.available || value < -5 || value > 5 || !view->curve_correction.known ||
        !cv_supported(PANEL_CV_SHIFT, PANEL_HM_ZONE_REQUEST, value, view)) return false;
    bool immediate = !function_change.active && request.phase == CV_IDLE && !curve_edit.pending;
    remember_curve_edit(value, view);
    if (immediate) {
        bool accepted = queue_request(PANEL_CV_SHIFT, value, view, false, false);
        if (request.phase == CV_IDLE) curve_edit.known = false;
        return accepted;
    }
    curve_edit.pending = true;
    return true;
}

bool panel_control_request(panel_cv_action_t action, int value)
{
    pthread_mutex_lock(&mutex);
    panel_hm_snapshot_t view;
    panel_heishamon_snapshot(panel_now_ms(), &view);
    bool allowed = action == PANEL_CV_HEATING ?
        ((value == 3 || value == 4) && start_function(false, value == 4, &view)) :
        action == PANEL_CV_SHIFT ? edit_curve(value, &view) :
        (!function_change.active && !curve_edit.pending && action != PANEL_CV_POWER &&
         queue_request(action, value, &view, false, false));
    if (allowed && action == PANEL_CV_POWERFUL) {
        discard_powerful_edit();
        clear_timed_option(PANEL_PLAN_CV, PLAN_BOOST);
    }
    if (allowed && action == PANEL_CV_FORCE_DHW)
        clear_timed_option(PANEL_PLAN_TANK, PLAN_FORCE);
    if (allowed && action == PANEL_CV_QUIET)
        clear_timed_option(PANEL_PLAN_CV, PLAN_QUIET);
    if (allowed && (action == PANEL_CV_COMFORT || action == PANEL_CV_EFFICIENCY))
        clear_timed_option(PANEL_PLAN_CV, PLAN_HEATING);
    pthread_mutex_unlock(&mutex);
    return allowed;
}

#ifdef PANEL_DESKTOP
bool panel_control_startup_offset(int value)
{
    pthread_mutex_lock(&mutex);
    panel_hm_snapshot_t view;
    panel_heishamon_snapshot(panel_now_ms(), &view);
    bool accepted = !function_change.active && !curve_edit.pending && view.curve_correction.known &&
        queue_request(PANEL_CV_SHIFT, value, &view, false, false);
    if (accepted) {
        request.startup_offset = request.phase == CV_QUEUED;
        if (request.startup_offset) remember_curve_edit(value, &view);
        fprintf(stderr, "Startup offset %+d K: %s\n", value, request.message);
    }
    pthread_mutex_unlock(&mutex);
    return accepted;
}
#endif

bool panel_control_adjust_curve(int step)
{
    if (step != -1 && step != 1) return false;
    pthread_mutex_lock(&mutex);
    panel_hm_snapshot_t view;
    panel_heishamon_snapshot(panel_now_ms(), &view);
    int base = curve_active(&view) ? curve_edit.desired : (int)view.curve_correction.value;
    bool allowed = edit_curve(base + step, &view);
    pthread_mutex_unlock(&mutex);
    return allowed;
}

static bool reset_pending(void)
{
    return fault_reset.status == RESET_QUEUED || fault_reset.status == RESET_WAITING;
}

static bool reset_matches(const panel_hm_snapshot_t *view, uint64_t id, uint64_t session)
{
    return id && view->fault_id == id && view->mqtt_generation == session &&
           view->live_mqtt_feedback && request.available;
}

bool panel_control_reset_fault(uint64_t fault_id, uint64_t session)
{
    pthread_mutex_lock(&mutex);
    panel_hm_snapshot_t view;
    panel_heishamon_snapshot(panel_now_ms(), &view);
    bool allowed = !reset_pending() && request.phase == CV_IDLE && !function_change.active &&
                   !curve_edit.pending && reset_matches(&view, fault_id, session);
    if (allowed) {
        fault_reset.status = RESET_QUEUED;
        fault_reset.id = fault_id;
        fault_reset.session = session;
        fault_reset.deadline = panel_now_ms() + 3000;
    }
    pthread_mutex_unlock(&mutex);
    return allowed;
}

// One confirmed user action permits one non-retained trigger, never a retry.
static void process_fault_reset(const panel_hm_snapshot_t *view)
{
    if (!reset_pending()) return;
    if (view->error_known && !view->error_replay && view->fault_id != fault_reset.id) {
        fault_reset.status = RESET_IDLE;
        return;
    }
    if (!reset_matches(view, fault_reset.id, fault_reset.session) || panel_now_ms() >= fault_reset.deadline) {
        fault_reset.status = RESET_UNCONFIRMED;
        return;
    }
    if (fault_reset.status == RESET_WAITING) return;
    char topic[PANEL_HEISHAMON_PREFIX_MAX + 32];
    if (request.phase == CV_IDLE && !function_change.active && !curve_edit.pending &&
        panel_heishamon_command_topic("SetReset", topic, sizeof(topic)) &&
        panel_mqtt_broker_publish_command(topic, "1", fault_reset.deadline, fault_reset.session)) {
        fault_reset.status = RESET_WAITING;
        fault_reset.deadline = panel_now_ms() + 30000;
    } else fault_reset.status = RESET_UNCONFIRMED;
}

void panel_control_snapshot(panel_cv_command_snapshot_t *snapshot)
{
    pthread_mutex_lock(&mutex);
    snapshot->available = request.available;
    snapshot->tank_control = tank_control_enabled;
    snapshot->tank_heating = tank_control.initialized && tank_control.heating;
    snapshot->busy = request.phase != CV_IDLE || curve_edit.pending || function_change.active;
    snapshot->cv_busy = function_change.active || curve_edit.pending ||
        (request.phase != CV_IDLE && (!request.owned || automatic_switch()));
    strcpy(snapshot->message, request.message);
    panel_hm_snapshot_t view;
    panel_heishamon_snapshot(panel_now_ms(), &view);
    snapshot->reset_status = fault_reset.id == view.fault_id ? fault_reset.status : RESET_IDLE;
    int pending_goal; uint64_t pending_version;
    snapshot->tank_pending = (request.phase != CV_IDLE && request.action == PANEL_CV_TANK_TARGET) ||
        (!tank_control_enabled && panel_tank_goal_publication(&pending_goal, &pending_version));
    snapshot->tank_failed = tank_warning.active;
    // Report only work that is actually queued or waiting for feedback.
    // A purely local room setpoint has no pump acknowledgement.
    bool active = request.phase != CV_IDLE;
    bool tank_action = active && (request.tank_function || request.action == PANEL_CV_FORCE_DHW);
    snapshot->cv_target_pending = (active && request.action == PANEL_CV_THERMOSTAT) ||
        view.room_target_pending;
    snapshot->tank_setting_pending = tank_action || (function_change.active && function_change.tank);
    snapshot->cv_setting_pending = curve_edit.pending || (function_change.active && !function_change.tank) ||
        (active && !tank_action && request.action != PANEL_CV_TANK_TARGET && request.action != PANEL_CV_THERMOSTAT);
    panel_tank_goal_t goal; panel_tank_goal_snapshot(&goal);
    snapshot->functions_known = view.fields[PANEL_HM_MODE].known && view.fields[PANEL_HM_POWER_STATE].known;
    snapshot->cv_on = snapshot->functions_known && view.fields[PANEL_HM_POWER_STATE].value == 1 &&
        (view.fields[PANEL_HM_MODE].value == 0 || view.fields[PANEL_HM_MODE].value == 4);
    snapshot->tank_on = panel_tank_on(&view);
    snapshot->tank_target = goal.known ? goal.value : PANEL_TANK_TARGET_DEFAULT;
    bool automatic_shift = request.phase != CV_IDLE && request.owned && request.action == PANEL_CV_SHIFT;
    snapshot->curve_pending = automatic_shift || curve_active(&view);
    snapshot->curve_target = automatic_shift ? request.value : snapshot->curve_pending ? curve_edit.desired : (int)view.curve_correction.value;
    pthread_mutex_unlock(&mutex);
}

void panel_control_broker_stopped(void)
{
    panel_presence_reset();
    pthread_mutex_lock(&mutex);
    request.available = false;
    if (reset_pending()) fault_reset.status = RESET_UNCONFIRMED;
    for (int i = 0; i < PANEL_PLAN_COUNT; ++i) atomic_store(&timed[i].options, 0);
    memset(&cycle, 0, sizeof(cycle));
    memset(&auto_curve, 0, sizeof(auto_curve));
    memset(&cold, 0, sizeof(cold));
    discard_powerful_edit();
    memset(&curve_edit, 0, sizeof(curve_edit));
    tank_warning.active = false;
    function_change.active = false;
    if (request.phase != CV_IDLE) {
        snprintf(request.message, sizeof(request.message), "Request cancelled; broker stopped");
        finish_startup_offset(request.message);
    }
    request.phase = CV_IDLE;
    pthread_mutex_unlock(&mutex);
}

static void prepare_curve_request(const panel_hm_snapshot_t *view)
{
    panel_room_control_input_t room;
    panel_room_control_input(&room);
    if (room.curve_auto) {
        curve_edit.pending = false;
        return;
    }
    if (!curve_edit.pending || function_change.active) return;
    if (curve_edit.mqtt_generation != view->mqtt_generation || !view->curve_correction.known ||
        !cv_supported(PANEL_CV_SHIFT, PANEL_HM_ZONE_REQUEST, curve_edit.desired, view)) {
        memset(&curve_edit, 0, sizeof(curve_edit));
        return;
    }
    if (panel_now_ms() - curve_edit.edited_ms < CURVE_SETTLE_MS ||
        (request.phase != CV_IDLE && request.action != PANEL_CV_SHIFT)) return;
    /* A settled new user edit supersedes an older curve request. Do not wait
     * for old feedback or let it replace the final requested value. */
    finish_startup_offset("Superseded by a manual curve edit");
    request.phase = CV_IDLE;
    if (queue_request(PANEL_CV_SHIFT, curve_edit.desired, view, true, false))
        curve_edit.pending = false;
}

static uint64_t live_zone_revision(int observed)
{
    bool matches;
    uint64_t revision = panel_heishamon_mqtt_revision(PANEL_HM_ZONE_REQUEST, observed, &matches);
    return matches ? revision : 0;
}

static void prepare_thermostat(const panel_hm_snapshot_t *view)
{
    if (!panel_internal_thermostat(view) || function_change.active || curve_edit.pending ||
        request.phase != CV_IDLE) return;
    panel_master_snapshot_t owner;
    panel_master_snapshot(&owner);
    if (!owner.master) return;
    panel_room_control_input_t room;
    panel_room_control_input(&room);
    int target = panel_thermostat_target(view, &room);
    if (!target) return;
    uint64_t feedback = live_zone_revision((int)view->fields[PANEL_HM_ZONE_REQUEST].value);
    if (!feedback) return;
    // A timeout alone does not justify sending again against the same TOP27 report.
    if (thermostat_sent.feedback == feedback && thermostat_sent.target == target &&
        thermostat_sent.master == owner.generation && thermostat_sent.session == view->mqtt_generation) return;
    if (queue_request(PANEL_CV_THERMOSTAT, target, view, false, true))
        request.zone_configuration = room.configuration_revision;
}

static cycle_action_t cycle_demand(const panel_hm_snapshot_t *view,
                                   const panel_room_control_input_t *room, int *value)
{
    if (!panel_cv_inputs(view, room)) return CYCLE_NONE;
    bool heat_only = view->fields[PANEL_HM_MODE].value == 0;
    if (panel_cv_active(view, room) && panel_room_too_warm(room)) {
        *value = heat_only ? 0 : 3;
        return CYCLE_STOP;
    }
    if (!panel_room_restart(room)) return CYCLE_NONE;
    bool off = panel_cv_off(view);
    if (off) {
        bool matches;
        panel_hm_field_t field = heat_only ? PANEL_HM_POWER_STATE : PANEL_HM_MODE;
        if (!panel_heishamon_mqtt_revision(field, heat_only ? 0 : 3, &matches) || !matches)
            return CYCLE_NONE;
    }
    if (panel_brake_return_due(view, room) && room->before_brake > -4) {
        *value = room->before_brake - 1;
        return panel_curve_allowed(view, room, *value) &&
            live_zone_revision((int)view->curve_correction.value) ?
            CYCLE_RETURN : CYCLE_NONE;
    }
    if (!off) return CYCLE_NONE;
    *value = heat_only ? 1 : 4;
    return CYCLE_START;
}

static bool cycle_request_valid(const panel_hm_snapshot_t *view)
{
    panel_room_control_input_t room;
    panel_room_control_input(&room);
    int value = 0;
    return request.cycle_action != CYCLE_NONE && view->mqtt_generation == request.mqtt_generation &&
        view->function_revision == request.source_revision &&
        room.configuration_revision == request.zone_configuration &&
        cycle_demand(view, &room, &value) == request.cycle_action && value == request.value;
}

static void prepare_cycle(const panel_hm_snapshot_t *view)
{
    panel_room_control_input_t room;
    panel_room_control_input(&room);
    panel_master_snapshot_t owner;
    panel_master_snapshot(&owner);
    bool enabled = owner.master && room.curve_auto && !room.curve_sync_pending &&
        view->mqtt_status == PANEL_HM_LIVE;
    if (!enabled || cycle.session != view->mqtt_generation || cycle.master != owner.generation) {
        memset(&cycle, 0, sizeof(cycle));
        cycle.session = view->mqtt_generation;
        cycle.master = owner.generation;
        if (!enabled) return;
    }
    if (function_change.active || request.phase != CV_IDLE || curve_edit.pending) return;
    int value = 0;
    cycle_action_t action = cycle_demand(view, &room, &value);
    // From -4 the return value is already -5. Consume the drop without a write.
    if (room.brake_saved && room.before_brake == -4 && panel_room_restart(&room) &&
        (action == CYCLE_START || panel_cv_active(view, &room))) {
        panel_brake_clear(room.configuration_revision);
        panel_room_clear_drop(room.fell_to_target);
        auto_curve.step_since = panel_now_ms();
    }
    if (action == CYCLE_NONE) {
        // Missing telemetry during a return must not shorten the retry interval.
        if (!room.return_pending || cycle.attempted != CYCLE_RETURN) cycle.attempted = CYCLE_NONE;
        return;
    }
    if (cycle.attempted == action && cycle.attempted_value == value &&
        panel_now_ms() < cycle.retry_ms) return;
    panel_cv_action_t command = action == CYCLE_RETURN ? PANEL_CV_SHIFT :
        view->fields[PANEL_HM_MODE].value == 0 ? PANEL_CV_POWER : PANEL_CV_HEATING;
    if (!queue_request(command, value, view, false, true)) return;
    request.cycle_action = action;
    if (action == CYCLE_RETURN) {
        request.fell_to_target = room.fell_to_target;
        request.return_before_start = panel_cv_off(view);
        request.source_offset = room.before_brake;
    }
    request.zone_configuration = room.configuration_revision;
    request.source_revision = view->function_revision;
    cycle.attempted = action;
    cycle.attempted_value = value;
    cycle.retry_ms = panel_now_ms() + CV_RETRY_MS;
}

static bool curve_due(const panel_room_control_input_t *room, bool up)
{
    if (room->temperature.value == panel_room_brake_at(room)) {
        return !auto_curve.brake_attempts || (auto_curve.brake_attempts < CURVE_MAX_ATTEMPTS &&
            panel_now_ms() - auto_curve.step_since >= CV_RETRY_MS);
    }
    uint64_t minutes = up ? room->cv_step_up_minutes : room->cv_step_down_minutes;
    // A drop to T qualifies at measurement time, even if the command queue is busy.
    uint64_t when = up && room->fell_to_target ? room->temperature.updated_ms : panel_now_ms();
    return when >= auto_curve.step_since && when - auto_curve.step_since >= minutes * CURVE_MINUTE_MS;
}

// A dip observed only during dispatch must also cancel the remaining steps.
static void observe_recovery_temperature(const panel_room_control_input_t *room)
{
    if (!room->temperature.known || !room->target.known) return;
    if (room->temperature.value >= panel_room_brake_at(room) ||
        (cold.phase == COLD_RETURN && !panel_room_recovered(room)))
        cold.phase = COLD_IDLE;
}

// Called with the control mutex held, both when queuing and before dispatch.
static int next_curve_step(const panel_hm_snapshot_t *view, const panel_room_control_input_t *room,
                           uint64_t feedback, curve_step_t *step)
{
    int current = (int)view->curve_correction.value;
    uint64_t now = panel_now_ms();
    *step = STEP_NORMAL;
    if ((cold.phase == COLD_RETURN && current <= cold.previous) ||
        (cold.phase == COLD_HOLD && current != 5))
        cold.phase = COLD_IDLE;
    if (cold.phase == COLD_PENDING) {
        if (current == 5) cold.phase = COLD_HOLD;
        else if (current != cold.previous) cold.phase = COLD_IDLE;
        else if (!panel_room_cold(room)) {
            // The retry deadline says nothing about the actual offset. Wait
            // for a new report before abandoning a potentially successful +5.
            if (feedback <= cold.feedback) return current;
            cold.phase = COLD_IDLE;
        } else if (now < cold.due || cold.attempts >= CURVE_MAX_ATTEMPTS) return current;
    }
    if (cold.phase == COLD_HOLD) {
        if (!panel_room_recovered(room)) return current;
        cold.phase = COLD_RETURN;
        cold.due = now;
    }
    if (cold.phase == COLD_RETURN) {
        *step = STEP_RETURN;
        return now >= cold.due ? current - 1 : current;
    }
    if (cold.phase == COLD_IDLE) cold.attempts = 0;
    int desired = panel_curve_desired(view, room);
    if (panel_room_cold(room)) {
        *step = STEP_MAXIMUM;
        return desired;
    }
    return desired != current && curve_due(room, desired > current) ? desired : current;
}

static void prepare_auto_curve(const panel_hm_snapshot_t *view)
{
    panel_room_control_input_t room;
    panel_room_control_input(&room);
    panel_master_snapshot_t owner;
    panel_master_snapshot(&owner);
    if (!owner.master || cold.master != owner.generation || cold.session != view->mqtt_generation ||
        cold.configuration != room.configuration_revision || !room.curve_auto || panel_cv_off(view)) {
        memset(&cold, 0, sizeof(cold));
        cold.master = owner.generation;
        cold.session = view->mqtt_generation;
        cold.configuration = room.configuration_revision;
    }
    observe_recovery_temperature(&room);
    if (!owner.master || !panel_cv_active(view, &room) || panel_room_too_warm(&room)) {
        panel_room_clear_drop(room.fell_to_target);
        memset(&auto_curve, 0, sizeof(auto_curve));
        return;
    }
    uint64_t now = panel_now_ms();
    if (auto_curve.master_generation != owner.generation || auto_curve.mqtt_generation != view->mqtt_generation ||
        auto_curve.configuration != room.configuration_revision) {
        memset(&auto_curve, 0, sizeof(auto_curve));
        panel_room_clear_drop(room.fell_to_target);
        room.fell_to_target = 0;
        auto_curve.master_generation = owner.generation;
        auto_curve.mqtt_generation = view->mqtt_generation;
        auto_curve.configuration = room.configuration_revision;
        auto_curve.step_since = now;
    }
    bool braking = room.temperature.value == panel_room_brake_at(&room);
    if (!braking) auto_curve.brake_attempts = 0;
    int observed = (int)view->curve_correction.value;
    uint64_t feedback = view->curve_correction.known ? live_zone_revision(observed) : 0;
    if (!feedback) {
        panel_room_clear_drop(room.fell_to_target);
        return;
    }
    // An external CV start may have overtaken the pre-start return. Only
    // confirmed live +5 from this master's cycle supersedes that pending write.
    if (room.return_pending && cold.phase == COLD_PENDING && observed == 5 &&
        feedback > cold.feedback) {
        panel_brake_clear(room.configuration_revision);
    } else if (panel_brake_return_due(view, &room)) return;
    curve_step_t step;
    int desired = next_curve_step(view, &room, feedback, &step);
    if (braking && observed == -5) auto_curve.brake_attempts = 0;
    if (desired == observed) {
        // A drop to T is a single opportunity. Never defer it until a timer expires.
        panel_room_clear_drop(room.fell_to_target);
        return;
    }
    if (function_change.active || request.phase != CV_IDLE) return;
    if (queue_request(PANEL_CV_SHIFT, desired, view, false, true)) {
        request.curve_step = step;
        request.braking = braking;
        request.zone_configuration = room.configuration_revision;
        request.fell_to_target = room.fell_to_target;
        request.source_offset = observed;
    }
}

bool panel_control_validate_zone_request(const panel_hm_snapshot_t *view, int value)
{
    pthread_mutex_lock(&mutex);
    bool active = request.phase == CV_WAITING &&
        (request.action == PANEL_CV_SHIFT || request.action == PANEL_CV_THERMOSTAT) &&
        request.owned && request.value == value;
    if (!active) {
        pthread_mutex_unlock(&mutex);
        return false;
    }
    if (request.action == PANEL_CV_THERMOSTAT) {
        panel_room_control_input_t room;
        panel_room_control_input(&room);
        active = room.configuration_revision == request.zone_configuration &&
            panel_thermostat_target(view, &room) == value &&
            live_zone_revision((int)view->fields[PANEL_HM_ZONE_REQUEST].value);
    } else if (request.cycle_action == CYCLE_RETURN) {
        active = cycle_request_valid(view);
        if (!active) cycle.attempted = CYCLE_NONE;
    } else {
        panel_room_control_input_t room;
        panel_room_control_input(&room);
        curve_step_t step;
        panel_master_snapshot_t owner;
        panel_master_snapshot(&owner);
        observe_recovery_temperature(&room);
        uint64_t feedback = live_zone_revision(request.source_offset);
        active = owner.master && owner.generation == request.master_generation &&
            view->mqtt_generation == request.mqtt_generation &&
            view->curve_correction.value == request.source_offset &&
            room.configuration_revision == request.zone_configuration &&
            view->curve_correction.known && feedback && panel_cv_active(view, &room) &&
            !panel_room_too_warm(&room) &&
            !panel_brake_return_due(view, &room) &&
            next_curve_step(view, &room, feedback, &step) == value && step == request.curve_step;
        if (active) {
            request.fell_to_target = room.fell_to_target;
            request.braking = room.temperature.value == panel_room_brake_at(&room);
        }
    }
    if (!active) {
        request.phase = CV_IDLE;
        snprintf(request.message, sizeof(request.message), "Request cancelled; zone conditions changed");
    }
    pthread_mutex_unlock(&mutex);
    return active;
}

static void prepare_goal_change(void)
{
    panel_tank_goal_t goal; panel_tank_goal_snapshot(&goal);
    if (tank_warning.active) {
        bool matches;
        uint64_t feedback = panel_heishamon_mqtt_revision(PANEL_HM_TANK_TARGET, tank_warning.target, &matches);
        if (goal.revision != tank_warning.goal_revision || (matches && feedback > tank_warning.revision))
            tank_warning.active = false;
    }
    if (goal.revision != observed_goal_revision) {
        observed_goal_revision = goal.revision;
        goal_edited_ms = panel_now_ms();
    }
    if (goal.known && request.phase != CV_IDLE && request.owned &&
        request.action == PANEL_CV_TANK_TARGET && request.goal_revision != goal.revision &&
        panel_now_ms() - goal_edited_ms >= CURVE_SETTLE_MS) {
        panel_master_cancel_cv();
        request.phase = CV_IDLE;
        tank_control.attempted = false;
    }
}

static void prepare_tank_control(const panel_hm_snapshot_t *view)
{
    panel_tank_goal_t goal; panel_tank_goal_snapshot(&goal);
    panel_master_snapshot_t master; panel_master_snapshot(&master);
    if (!goal.known) return;
    if (!tank_control_enabled) {
        if (function_change.active || request.phase != CV_IDLE || curve_edit.pending ||
            !master.master || !panel_tank_write_allowed(view)) return;
        if (restore_goal || last_goal_revision != goal.revision) {
            if (queue_request(PANEL_CV_TANK_TARGET, goal.value, view, false, true)) {
                restore_goal = false; last_goal_revision = goal.revision;
            }
        }
        return;
    }
    /* Followers and busy panels must observe the end of the cycle too. */
    if (view->mqtt_status != PANEL_HM_LIVE || !view->fields[PANEL_HM_TANK_TEMP].known ||
        !view->fields[PANEL_HM_TANK_DELTA].known) return;
    float measured = view->fields[PANEL_HM_TANK_TEMP].value;
    float threshold = goal.value + view->fields[PANEL_HM_TANK_DELTA].value;
    bool previous_heating = tank_control.heating;
    bool changed = !tank_control.initialized || tank_control.mqtt_generation != view->mqtt_generation ||
        tank_control.master_generation != master.generation;
    const panel_hm_reading_t *fields = view->fields;
    bool activity_known = fields[PANEL_HM_VALVE].known && fields[PANEL_HM_COMPRESSOR].known;
    /* The compressor may continue running for space heating after DHW ends.
     * A space valve reading alone is inconclusive in tank-only mode. */
    bool stopped = activity_known && tank_ready(view) &&
        (fields[PANEL_HM_COMPRESSOR].value == 0 ||
         (fields[PANEL_HM_VALVE].value == 0 && fields[PANEL_HM_MODE].value != 3));
    /* A cycle may have started while disconnected. Re-evaluate an idle tank
     * from fresh activity readings, but keep a known cycle until completion. */
    if (!tank_control.initialized ||
        (!tank_control.heating && tank_control.mqtt_generation != view->mqtt_generation)) {
        if (measured > threshold && !stopped &&
            (!activity_known || !tank_ready(view) || fields[PANEL_HM_VALVE].value != 1 ||
             fields[PANEL_HM_TANK_TARGET].value != goal.value)) return;
        tank_control.initialized = true;
        tank_control.heating = !stopped;
    }
    if (measured <= threshold) tank_control.heating = true;
    else if (measured >= goal.value && stopped) tank_control.heating = false;
    bool phase_changed = tank_control.heating != previous_heating;
    if (changed || phase_changed || tank_control.goal_revision != goal.revision) tank_control.attempted = false;
    tank_control.goal_revision = goal.revision;
    tank_control.mqtt_generation = view->mqtt_generation;
    tank_control.master_generation = master.generation;
    if (!master.master || !tank_ready(view)) return;
    bool forced = fields[PANEL_HM_FORCE_DHW].known && fields[PANEL_HM_FORCE_DHW].value == 1;
    int target = (tank_control.heating || forced) ? goal.value : idle_tank_target(view, goal.value);
    if (request.phase != CV_IDLE && request.owned && request.action == PANEL_CV_TANK_TARGET &&
        request.value != target && (phase_changed || request.goal_revision == goal.revision ||
        panel_now_ms() - goal_edited_ms >= CURVE_SETTLE_MS)) {
        panel_master_cancel_cv(); request.phase = CV_IDLE; tank_control.attempted = false;
    }
    if (function_change.active || request.phase != CV_IDLE || curve_edit.pending) return;
    if (failed_tank.known && failed_tank.target == target &&
        failed_tank.mqtt_generation == view->mqtt_generation && failed_tank.master_generation == master.generation &&
        failed_tank.goal_revision == goal.revision) return;
    if (view->fields[PANEL_HM_TANK_TARGET].value != target &&
        (!tank_control.attempted || tank_control.attempted_target != target)) {
        tank_control.attempted = true; tank_control.attempted_target = target;
        queue_request(PANEL_CV_TANK_TARGET, target, view, false, true);
    }
    last_goal_revision = goal.revision;
}

static void prepare_powerful(const panel_hm_snapshot_t *view)
{
    panel_room_control_input_t input;
    panel_room_control_input(&input);
    panel_master_snapshot_t master;
    panel_master_snapshot(&master);
    bool at_stop = panel_powerful_at_stop(&input);
    bool can_stop = at_stop && master.master && panel_powerful_ready(view, true);
    if (!can_stop ||
        powerful.mqtt_generation != view->mqtt_generation || powerful.master_generation != master.generation)
        powerful.stop_attempted_mode = 0;
    if (at_stop) {
        /* Stop takes priority when the configured thresholds overlap. */
        powerful.seen = input.powerful_edit;
        powerful.deadline = 0;
        if (!can_stop || function_change.active ||
            request.phase != CV_IDLE || curve_edit.pending) return;
        int mode = (int)view->fields[PANEL_HM_POWERFUL].value;
        if (mode != powerful.stop_attempted_mode &&
            queue_request(PANEL_CV_POWERFUL, 0, view, false, true)) {
            powerful.stop_attempted_mode = mode;
            powerful.master_generation = master.generation;
            powerful.mqtt_generation = view->mqtt_generation;
        }
        return;
    }
    if (!input.powerful_edit) {
        powerful.deadline = 0;
        return;
    }
    if (input.powerful_edit == powerful.seen && !powerful.deadline) return;
    uint64_t now = panel_now_ms();
    if (input.powerful_edit != powerful.seen) {
        powerful.seen = input.powerful_edit;
        powerful.master_generation = master.generation;
        powerful.mqtt_generation = view->mqtt_generation;
        powerful.deadline = now + 20000;
    }
    if (!master.master || master.generation != powerful.master_generation ||
        !input.temperature.known || !input.target.known ||
        view->mqtt_generation != powerful.mqtt_generation || now >= powerful.deadline) {
        powerful.deadline = 0;
        return;
    }
    if (!panel_powerful_ready(view, false)) {
        /* Keep the original deadline while enabling CV. */
        if (!panel_cv_inputs(view, &input) || !panel_cv_off(view) || !panel_room_restart(&input))
            powerful.deadline = 0;
        return;
    }
    if (function_change.active || request.phase != CV_IDLE || curve_edit.pending) return;
    powerful.deadline = 0;
    queue_request(PANEL_CV_POWERFUL, 3, view, false, true);
}

// Keep manual function switches and the Powerful stop sequence intact.
// A pending acknowledgement for an unrelated setting must not delay a CV stop.
static void prioritize_cv(const panel_hm_snapshot_t *view)
{
    if (request.phase == CV_IDLE || (request.phase == CV_QUEUED && !request.owned) ||
        request.function_command || automatic_switch() ||
        (request.action == PANEL_CV_POWERFUL && request.value == 0) || !panel_master_can_heat()) return;
    panel_room_control_input_t room;
    panel_room_control_input(&room);
    if (!panel_cv_active(view, &room)) return;
    bool stop = panel_room_too_warm(&room);
    if (stop && cycle.attempted == CYCLE_STOP && panel_now_ms() < cycle.retry_ms) return;
    bool brake = room.temperature.value == panel_room_brake_at(&room) &&
        view->curve_correction.known && view->curve_correction.value != -5 &&
        live_zone_revision((int)view->curve_correction.value) && curve_due(&room, false);
    if (!stop && (!brake || (request.action == PANEL_CV_SHIFT && request.value == -5))) return;
    if (request.owned) panel_master_cancel_cv();
    if (request.owned && request.action == PANEL_CV_TANK_TARGET) {
        tank_control.attempted = false;
        if (!tank_control_enabled) restore_goal = true;
    }
    finish_startup_offset("Superseded by automatic heating control");
    request.phase = CV_IDLE;
}

static bool timed_ready(const panel_hm_snapshot_t *view, panel_cv_action_t action, int value)
{
    const panel_hm_reading_t *fields = view->fields;
    if (action == PANEL_CV_FORCE_DHW) return panel_force_dhw_allowed(view, value != 0);
    if (view->mqtt_status != PANEL_HM_LIVE || !fields[PANEL_HM_DEFROST].known ||
        fields[PANEL_HM_DEFROST].value || view->fault_blocked) return false;
    if (value && action == PANEL_CV_POWERFUL) {
        panel_room_control_input_t room;
        panel_room_control_input(&room);
        return !panel_powerful_at_stop(&room) && fields[PANEL_HM_QUIET].known && !fields[PANEL_HM_QUIET].value &&
               fields[PANEL_HM_POWER_STATE].known && fields[PANEL_HM_POWER_STATE].value == 1 &&
               fields[PANEL_HM_MODE].known && (fields[PANEL_HM_MODE].value == 0 || fields[PANEL_HM_MODE].value == 4);
    }
    if (value && action == PANEL_CV_QUIET)
        return fields[PANEL_HM_POWERFUL].known && !fields[PANEL_HM_POWERFUL].value;
    return true;
}

static void prepare_timed(panel_schedule_kind_t kind, const panel_hm_snapshot_t *view)
{
    struct timed_plan *plan = &timed[kind];
    uint16_t options = atomic_load(&plan->options);
    if (!options) return;
    panel_master_snapshot_t master;
    panel_master_snapshot(&master);
    if (!master.master || plan->owner != master.generation || plan->session != view->mqtt_generation ||
        panel_now_ms() >= plan->deadline) {
        atomic_store(&plan->options, 0);
        return;
    }
    bool tank = kind == PANEL_PLAN_TANK;
    // A Force DHW timer that overlaps sterilization must not start later.
    if (tank && plan->sterilization_revision != view->sterilization_revision) {
        clear_timed_option(kind, PLAN_FORCE);
        return;
    }
    if (!tank && panel_option(options, PLAN_BOOST) > PLAN_OFF) {
        panel_room_control_input_t room;
        panel_room_control_input(&room);
        if (panel_powerful_at_stop(&room)) clear_timed_option(kind, PLAN_BOOST);
    }
    if (function_change.active || request.phase != CV_IDLE || curve_edit.pending) return;
    // Stop the opposing mode first, then wait for feedback before starting the other.
    bool quiet_off = panel_option(options, PLAN_QUIET) == PLAN_OFF;
    const panel_option_t order[] = {quiet_off ? PLAN_QUIET : PLAN_BOOST,
                                    quiet_off ? PLAN_BOOST : PLAN_QUIET, PLAN_HEATING};
    for (int i = 0; i < (tank ? 1 : 3); ++i) {
        panel_option_t field = tank ? PLAN_FORCE : order[i];
        int choice = panel_option(atomic_load(&plan->options), field);
        if (!choice) continue;
        int value = choice - 1;
        panel_cv_action_t action;
        if (tank) action = PANEL_CV_FORCE_DHW;
        else if (field == PLAN_HEATING) action = value ? PANEL_CV_EFFICIENCY : PANEL_CV_COMFORT;
        else action = field == PLAN_BOOST ? PANEL_CV_POWERFUL : PANEL_CV_QUIET;
        bool restart = value && (tank || action == PANEL_CV_POWERFUL);
        if (!timed_ready(view, action, value) || !queue_request(action, value, view, restart, false)) continue;
        clear_timed_option(kind, field);
        if (request.phase == CV_QUEUED) {
            request.scheduled = true;
            return;
        }
    }
}

void panel_control_broker_tick(void)
{
    panel_presence_tick();
    pthread_mutex_lock(&mutex);
    static uint64_t seed_after, retry_after, target_retry_after;
    uint64_t now = panel_now_ms();
    if (!request.available) {
        discard_powerful_edit();
        seed_after = now + 2000;
        retry_after = target_retry_after = 0;
    }
    /* Give retained delivery time to arrive before seeding an empty broker. */
    bool enabled, publish;
    bool seed = now >= seed_after && panel_master_can_heat();
    if (panel_prevention_get(&enabled, &publish, seed)) {
        apply_tank_control(enabled);
        if (publish && now >= retry_after) {
            if (panel_mqtt_broker_publish_prevention(enabled)) panel_prevention_published(enabled);
            else retry_after = now + 5000;
        }
    }
    request.available = true;
    char target_topic[PANEL_ROOM_TOPIC_MAX + 1];
    int target_tenths;
    if (now >= target_retry_after && panel_target_publication(target_topic, &target_tenths, seed)) {
        if (panel_mqtt_broker_publish_target(target_topic, target_tenths))
            panel_target_published(target_topic, target_tenths);
        else target_retry_after = now + 5000;
    }
    panel_hm_snapshot_t view;
    panel_heishamon_snapshot(panel_now_ms(), &view);
    process_fault_reset(&view);
    if (request.phase != CV_IDLE && request.owned && request.action == PANEL_CV_POWERFUL) {
        panel_room_control_input_t room;
        panel_room_control_input(&room);
        bool superseded = request.value == 0 ? !panel_powerful_at_stop(&room) :
            room.powerful_edit != powerful.seen || panel_powerful_at_stop(&room);
        if (superseded && view.fields[PANEL_HM_POWERFUL].value != request.value) {
            panel_master_cancel_cv();
            request.phase = CV_IDLE;
            snprintf(request.message, sizeof(request.message), "Powerful request superseded");
        }
    }
    if (request.phase != CV_IDLE && request.action == PANEL_CV_THERMOSTAT) {
        panel_room_control_input_t room;
        panel_room_control_input(&room);
        bool stop = panel_powerful_at_stop(&room) && panel_powerful_ready(&view, true) &&
            view.fields[PANEL_HM_POWERFUL].value != powerful.stop_attempted_mode;
        if (stop || (view.fields[PANEL_HM_ZONE_REQUEST].value != request.value &&
                     panel_thermostat_target(&view, &room) != request.value)) {
            panel_master_cancel_cv();
            request.phase = CV_IDLE;
            snprintf(request.message, sizeof(request.message), "Room request superseded");
        }
    }
    prioritize_cv(&view);
    prepare_goal_change();
    prepare_function_change(&view);
    prepare_curve_request(&view);
    /* Powerful can only be stopped while Heat is still enabled. */
    prepare_powerful(&view);
    prepare_thermostat(&view);
    prepare_cycle(&view);
    prepare_auto_curve(&view);
    prepare_timed(PANEL_PLAN_TANK, &view);
    prepare_timed(PANEL_PLAN_CV, &view);
    prepare_tank_control(&view);
    int goal; uint64_t goal_version;
    if (now >= goal_retry_ms &&
        (panel_tank_goal_publication(&goal, &goal_version) ||
         (seed && panel_tank_goal_seed(&goal, &goal_version)))) {
        if (panel_mqtt_broker_publish_tank_goal(goal)) panel_tank_goal_published(goal_version);
        else goal_retry_ms = panel_now_ms() + 5000;
    }
    if (request.phase == CV_IDLE) { pthread_mutex_unlock(&mutex); return; }
    const char *cancel_reason = NULL;
    panel_master_snapshot_t master;
    panel_master_snapshot(&master);
    if (((request.action == PANEL_CV_HEATING && !request.tank_function) || request.owned || request.scheduled) &&
        (!master.master || master.generation != request.master_generation))
        cancel_reason = "Request cancelled; control unavailable";
    else if (view.mqtt_generation != request.mqtt_generation)
        cancel_reason = "Request cancelled; MQTT session changed";
    else if (view.mqtt_status != PANEL_HM_LIVE)
        cancel_reason = "Request cancelled; MQTT feedback unavailable";
    else if (request.scheduled && request.phase == CV_QUEUED &&
             (!panel_master_can_heat() || !timed_ready(&view, request.action, request.value)))
        cancel_reason = "Scheduled control unavailable";
    else if (!cv_supported(request.action, request.field, request.value, &view))
        cancel_reason = "Request cancelled; control settings unavailable or changed";
    if (!cancel_reason && request.cycle_action != CYCLE_NONE && request.phase == CV_QUEUED &&
        !cycle_request_valid(&view)) {
        cancel_reason = "Request cancelled; automatic CV conditions changed";
        cycle.attempted = CYCLE_NONE;
    }
    if (!cancel_reason && request.startup_offset && !view.curve_correction.known)
        cancel_reason = "Request cancelled; curve correction unavailable";
    if (!cancel_reason && request.action == PANEL_CV_SHIFT && !request.startup_offset) {
        panel_room_control_input_t room;
        panel_room_control_input(&room);
        if (room.curve_auto != request.owned ||
            (request.owned && room.configuration_revision != request.zone_configuration))
            cancel_reason = "Request cancelled; curve control changed";
    }
    if (!cancel_reason && request.owned && request.action == PANEL_CV_TANK_TARGET &&
        !(tank_control_enabled ? tank_ready(&view) : panel_tank_write_allowed(&view)))
        cancel_reason = "Request cancelled; tank control inputs unavailable";
    if (!cancel_reason && request.action == PANEL_CV_HEATING && request.phase == CV_QUEUED &&
        view.fields[PANEL_HM_MODE].value != request.source_mode)
        cancel_reason = "Request cancelled; operating mode changed";
    if (cancel_reason || panel_now_ms() >= request.deadline) {
        if (!cancel_reason) remember_tank_failure();
        else if (request.owned && request.action == PANEL_CV_TANK_TARGET) tank_control.attempted = false;
        mark_tank_unconfirmed();
        if (request.owned) panel_master_cancel_cv();
        if (request.function_command) function_change.active = false;
        request.phase = CV_IDLE;
        snprintf(request.message, sizeof(request.message), "%s", cancel_reason ? cancel_reason :
            "No fresh confirmation; check pump status");
    } else if (request.phase == CV_WAITING) {
        bool matches;
        int expected = request.value;
        if (request.function_command && request.action == PANEL_CV_HEATING && view.fields[PANEL_HM_MODE].known &&
            mode_class((int)view.fields[PANEL_HM_MODE].value) == mode_class(request.value)) expected = (int)view.fields[PANEL_HM_MODE].value;
        uint64_t feedback = panel_heishamon_mqtt_revision(request.field, expected, &matches);
        if (feedback > request.revision && matches && (request.cycle_action == CYCLE_NONE || request.cycle_sent)) {
            if (request.owned) panel_master_cancel_cv();
            if (request.cycle_action != CYCLE_NONE) cycle.attempted = CYCLE_NONE;
            if (request.owned && request.action == PANEL_CV_TANK_TARGET) failed_tank.known = false;
            if (request.function_command) {
                function_change.source_mode = (int)view.fields[PANEL_HM_MODE].value;
                function_change.source_power = (int)view.fields[PANEL_HM_POWER_STATE].value;
            }
            request.phase = CV_IDLE;
            snprintf(request.message, sizeof(request.message), "Confirmed by heat pump feedback");
        }
    } else {
        char topic[PANEL_HEISHAMON_PREFIX_MAX + 64], payload[16];
        bool matches;
        request.revision = panel_heishamon_mqtt_revision(request.field, request.value, &matches);
        snprintf(payload, sizeof(payload), "%d", request.action == PANEL_CV_HEATING ? mode_class(request.value) : request.value);
        if (panel_heishamon_command_topic(request.command, topic, sizeof(topic)) &&
            (request.tank_function ? panel_mqtt_broker_publish_tank_function_command :
             request.owned ? panel_mqtt_broker_publish_owned_command : panel_mqtt_broker_publish_command)
                (topic, payload, request.deadline, request.mqtt_generation)) {
            request.phase = CV_WAITING;
            snprintf(request.message, sizeof(request.message), "Waiting for heat pump feedback...");
        } else {
            remember_tank_failure();
            if (request.function_command) function_change.active = false;
            request.phase = CV_IDLE;
            mark_tank_unconfirmed();
            snprintf(request.message, sizeof(request.message), "Request unconfirmed; check pump status");
        }
    }
    if (request.phase == CV_IDLE) finish_startup_offset(request.message);
    if (!curve_edit.pending && request.phase == CV_IDLE) curve_edit.known = false;
    pthread_mutex_unlock(&mutex);
}

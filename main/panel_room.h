#pragma once

#include "panel_heishamon.h"
#include <math.h>

static inline bool panel_internal_thermostat(const panel_hm_snapshot_t *view)
{
    return view->fields[PANEL_HM_ZONE_SENSOR].known && view->fields[PANEL_HM_ZONE_SENSOR].value == 2;
}

static inline bool panel_room_setpoint_valid(int value)
{
    return value >= 10 && value <= 30;
}

// Zero means hold. Compare before rounding to the Panasonic whole-degree setting.
static inline int panel_thermostat_target(const panel_hm_snapshot_t *view,
                                          const panel_room_control_input_t *room)
{
    const panel_hm_reading_t *f = view->fields;
    if (!panel_internal_thermostat(view) || room->curve_sync_pending ||
        !f[PANEL_HM_CONTROLLER_TEMP].known ||
        !room->temperature.known || !room->target.known ||
        room->temperature.value == room->target.value ||
        view->mqtt_status != PANEL_HM_LIVE || view->fault_blocked ||
        !f[PANEL_HM_POWER_STATE].known || f[PANEL_HM_POWER_STATE].value != 1 ||
        !f[PANEL_HM_MODE].known || (f[PANEL_HM_MODE].value != 0 && f[PANEL_HM_MODE].value != 4) ||
        !f[PANEL_HM_DEFROST].known || f[PANEL_HM_DEFROST].value != 0 ||
        !f[PANEL_HM_ZONE_REQUEST].known ||
        !panel_room_setpoint_valid((int)f[PANEL_HM_ZONE_REQUEST].value)) return 0;
    // The selected sensor determines demand. TOP33 supplies the Panasonic reference.
    int target = (int)lroundf(f[PANEL_HM_CONTROLLER_TEMP].value) +
        (room->temperature.value < room->target.value ? 2 : -2);
    if (target < 10) target = 10;
    if (target > 30) target = 30;
    return target == f[PANEL_HM_ZONE_REQUEST].value ? 0 : target;
}

static inline bool panel_cv_inputs(const panel_hm_snapshot_t *view,
                                  const panel_room_control_input_t *room)
{
    const panel_hm_reading_t *f = view->fields;
    return room->curve_auto && !room->curve_sync_pending && room->target.known && room->temperature.known &&
        view->mqtt_status == PANEL_HM_LIVE &&
        f[PANEL_HM_HEATING_MODE].known && f[PANEL_HM_HEATING_MODE].value == 0 &&
        f[PANEL_HM_ZONE_SENSOR].known && f[PANEL_HM_ZONE_SENSOR].value == 0 &&
        f[PANEL_HM_MODE].known && f[PANEL_HM_POWER_STATE].known &&
        f[PANEL_HM_VALVE].known && f[PANEL_HM_VALVE].value == 0 &&
        f[PANEL_HM_DEFROST].known && !f[PANEL_HM_DEFROST].value &&
        !view->fault_blocked;
}

static inline bool panel_cv_active(const panel_hm_snapshot_t *view,
                                   const panel_room_control_input_t *room)
{
    int mode = (int)view->fields[PANEL_HM_MODE].value;
    return panel_cv_inputs(view, room) && (mode == 0 || mode == 4) &&
        view->fields[PANEL_HM_POWER_STATE].value == 1;
}

// Targets have one decimal place. Compare the full sensor value to a
// single rounded boundary, avoiding float addition at exactly T + 0.2.
static inline float panel_room_boundary(const panel_room_control_input_t *room, int tenths)
{
    return (lroundf(room->target.value * 10) + tenths) / 10.0f;
}

static inline bool panel_room_cold(const panel_room_control_input_t *room)
{
    return room->temperature.value <= panel_room_boundary(room, -5);
}

static inline bool panel_room_recovered(const panel_room_control_input_t *room)
{
    return room->temperature.value >= panel_room_boundary(room, -2);
}

static inline float panel_room_brake_at(const panel_room_control_input_t *room)
{
    return panel_room_boundary(room, 2);
}

static inline bool panel_room_too_warm(const panel_room_control_input_t *room)
{
    return room->temperature.value > panel_room_brake_at(room);
}

static inline bool panel_room_restart(const panel_room_control_input_t *room)
{
    return room->temperature.value <= room->target.value;
}

static inline bool panel_cv_off(const panel_hm_snapshot_t *view)
{
    const panel_hm_reading_t *f = view->fields;
    return f[PANEL_HM_MODE].known && f[PANEL_HM_POWER_STATE].known &&
        ((f[PANEL_HM_MODE].value == 0 && f[PANEL_HM_POWER_STATE].value == 0) ||
         (f[PANEL_HM_MODE].value == 3 && f[PANEL_HM_POWER_STATE].value == 1));
}

// Before a restart the stored brake return still comes first. Once heating
// is active, a cold room takes priority over that one-time return.
static inline bool panel_brake_return_due(const panel_hm_snapshot_t *view,
                                          const panel_room_control_input_t *room)
{
    return room->brake_saved && panel_room_restart(room) &&
           (panel_cv_off(view) || !panel_room_cold(room));
}

static inline int panel_curve_desired(const panel_hm_snapshot_t *view,
                                      const panel_room_control_input_t *room)
{
    int current = (int)view->curve_correction.value;
    float temperature = room->temperature.value;
    if (panel_room_cold(room)) return 5;
    if (temperature == panel_room_brake_at(room)) return -5;
    if (temperature > room->target.value) return current > -5 ? current - 1 : current;
    if (temperature == room->target.value && !room->fell_to_target) return current;
    return !view->cv_warming_up && current < 5 ? current + 1 : current;
}

static inline bool panel_curve_allowed(const panel_hm_snapshot_t *view,
                                       const panel_room_control_input_t *room, int value)
{
    if (panel_brake_return_due(view, room)) {
        return panel_cv_inputs(view, room) && view->curve_correction.known &&
            (view->curve_correction.value == -5 || room->return_pending) &&
            view->curve_correction.value != value && value > -5 && value <= 4 &&
            value == room->before_brake - 1 &&
            (panel_cv_off(view) || (panel_cv_active(view, room) && !view->cv_warming_up));
    }
    return view->curve_correction.known && value >= -5 && value <= 5 &&
        value != view->curve_correction.value &&
        panel_cv_active(view, room) && !panel_room_too_warm(room) &&
        value == panel_curve_desired(view, room);
}

// The lease worker checks telemetry. The controller also checks the saved
// offset, direction and timing under its mutex immediately before dispatch.
static inline bool panel_zone_candidate(const panel_hm_snapshot_t *view,
                                         const panel_room_control_input_t *room, int value)
{
    if (panel_room_setpoint_valid(value)) return panel_thermostat_target(view, room) == value;
    if (panel_curve_allowed(view, room, value)) return true;
    if (!view->curve_correction.known || !panel_cv_active(view, room) ||
        room->temperature.value >= panel_room_brake_at(room)) return false;
    int current = (int)view->curve_correction.value;
    return panel_room_recovered(room) && current > -5 && value == current - 1;
}

/* Use the exact panel target, independently of the rounded Panasonic setpoint. */
static inline bool panel_powerful_at_stop(const panel_room_control_input_t *room)
{
    if (!room->powerful_stop_enabled || !room->temperature.known || !room->target.known) return false;
    int boundary = (int)lroundf(room->target.value * 10) - room->powerful_stop_tenths;
    return room->temperature.value >= boundary / 10.0f;
}

/* Automatic Powerful is meaningful only while space heating is enabled. */
static inline bool panel_powerful_ready(const panel_hm_snapshot_t *view, bool stop)
{
    const panel_hm_reading_t *f = view->fields;
    // Keep the installation checks for automatic starts independent of
    // curve control. Stopping an existing Powerful run needs no zone sensor.
    if (!stop) {
        if (!f[PANEL_HM_ZONE_SENSOR].known) return false;
        if (panel_internal_thermostat(view)) {
            if (!f[PANEL_HM_ZONE_REQUEST].known ||
                !panel_room_setpoint_valid((int)f[PANEL_HM_ZONE_REQUEST].value)) return false;
        } else if (f[PANEL_HM_ZONE_SENSOR].value != 0) return false;
    }
    return view->mqtt_status == PANEL_HM_LIVE &&
        f[PANEL_HM_POWER_STATE].known && f[PANEL_HM_POWER_STATE].value == 1 &&
        f[PANEL_HM_MODE].known && (f[PANEL_HM_MODE].value == 0 || f[PANEL_HM_MODE].value == 4) &&
        f[PANEL_HM_POWERFUL].known && (stop ? f[PANEL_HM_POWERFUL].value > 0 : f[PANEL_HM_POWERFUL].value != 3) &&
        f[PANEL_HM_DEFROST].known && f[PANEL_HM_DEFROST].value == 0 &&
        !view->fault_blocked;
}

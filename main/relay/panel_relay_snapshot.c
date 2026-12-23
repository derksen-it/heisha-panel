#include "cJSON.h"
#include "panel_heishamon.h"
#include "panel_remote.h"
#include "panel_relay_control.h"
#include "panel_control.h"
#include "panel_card_status.h"
#include "panel_settings.h"
#include "panel_room.h"
#include "panel_master.h"
#include "panel_schedule.h"
#include "panel_tank.h"
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static bool reading(cJSON *json, const char *key, panel_hm_reading_t value) {
  return (value.known && isfinite(value.value)
              ? cJSON_AddNumberToObject(json, key, value.value)
              : cJSON_AddNullToObject(json, key)) != NULL;
}

static bool schedule_action(cJSON *json, panel_schedule_kind_t kind,
                            const panel_schedule_slot_t *slot) {
  const char *key = kind == PANEL_PLAN_CV ? "next_schedule_action"
                                          : "tank_next_schedule_action";
  if (!slot)
    return cJSON_AddNullToObject(json, key) != NULL;
  cJSON *action = cJSON_AddObjectToObject(json, key);
  if (!action)
    return false;
  int boost =
      kind == PANEL_PLAN_CV ? panel_option(slot->options, PLAN_BOOST) : 0;
  int quiet =
      kind == PANEL_PLAN_CV ? panel_option(slot->options, PLAN_QUIET) : 0;
  int heat =
      kind == PANEL_PLAN_CV ? panel_option(slot->options, PLAN_HEATING) : 0;
  return (slot->tenths
              ? cJSON_AddNumberToObject(action, "target", slot->tenths / 10.0)
              : cJSON_AddNullToObject(action, "target")) &&
         (boost ? cJSON_AddNumberToObject(action, "powerful", boost - 1)
                : cJSON_AddNullToObject(action, "powerful")) &&
         (quiet ? cJSON_AddNumberToObject(action, "quiet", quiet - 1)
                : cJSON_AddNullToObject(action, "quiet")) &&
         (heat ? cJSON_AddNumberToObject(action, "heating_control", heat - 1)
               : cJSON_AddNullToObject(action, "heating_control")) &&
         cJSON_AddBoolToObject(action, "force_dhw",
                               kind == PANEL_PLAN_TANK &&
                                   slot->options == PLAN_ON);
}

static bool schedule(cJSON *json, panel_schedule_kind_t kind) {
  panel_schedule_t week;
  panel_settings_schedule(kind, &week);
  bool empty = true;
  for (unsigned day = 0; day < 7; ++day)
    if (week.days[day].count)
      empty = false;
  int now = panel_schedule_now();
  panel_schedule_event_t next;
  const char *status = empty           ? "empty"
                       : !week.enabled ? "paused"
                       : !now          ? "waiting"
                                       : "scheduled";
  char label[32];
  bool found =
      week.enabled && now && panel_schedule_find(&week, now, true, &next);
  if (found) {
    const char *days[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
    const char *day =
        (now + next.delta) / 1440 == now / 1440 ? "Today" : days[next.day];
    snprintf(label, sizeof(label), "%s %02u:%02u", day, next.slot.minute / 60,
             next.slot.minute % 60);
  }
  return schedule_action(json, kind, found ? &next.slot : NULL) &&
         cJSON_AddStringToObject(json,
                                 kind == PANEL_PLAN_CV ? "schedule_status"
                                                       : "tank_schedule_status",
                                 status) &&
         (found ? cJSON_AddStringToObject(json,
                                          kind == PANEL_PLAN_CV
                                              ? "next_schedule"
                                              : "tank_next_schedule",
                                          label)
                : cJSON_AddNullToObject(json, kind == PANEL_PLAN_CV
                                                  ? "next_schedule"
                                                  : "tank_next_schedule"));
}

static unsigned controls(const panel_hm_snapshot_t *view, bool automatic,
                         const panel_cv_command_snapshot_t *command) {
  const panel_hm_reading_t *f = view->fields;
  unsigned mask = (1u << REMOTE_ROOM_TARGET) | (1u << REMOTE_TANK_GOAL);
  bool curve = view->curve_correction.known && f[PANEL_HM_ZONE_SENSOR].known &&
               f[PANEL_HM_ZONE_SENSOR].value == 0;
  if (!panel_internal_thermostat(view) && (curve || automatic))
    mask |= 1u << REMOTE_CURVE_AUTO;
  if (!command->available || view->mqtt_status != PANEL_HM_LIVE)
    return mask;
  if (!command->cv_busy && command->functions_known) {
    mask |= 1u << REMOTE_TANK_POWER;
    int mode = (int)f[PANEL_HM_MODE].value;
    if ((mode == 0 || mode == 3 || mode == 4) && panel_master_can_heat())
      mask |= 1u << REMOTE_CV_POWER;
  }
  if (curve && !automatic) mask |= 1u << REMOTE_CURVE_SHIFT;
  if (command->busy)
    return mask;
  if (f[PANEL_HM_POWERFUL].known) mask |= 1u << REMOTE_POWERFUL;
  if (f[PANEL_HM_QUIET].known) mask |= 1u << REMOTE_QUIET;
  if (f[PANEL_HM_HEATING_CONTROL].known) mask |= 1u << REMOTE_HEATING_CONTROL;
  if (f[PANEL_HM_FORCE_DHW].known &&
      panel_force_dhw_allowed(view, !f[PANEL_HM_FORCE_DHW].value))
    mask |= 1u << REMOTE_FORCE_DHW;
  return mask;
}

static bool apply_value(unsigned action, int value, const panel_hm_snapshot_t *state,
                        const panel_room_control_input_t *input) {
  bool toggle = value == 0 || value == 1;
  switch (action) {
  case REMOTE_ROOM_TARGET: {
    int current = input->target.known ? (int)lroundf(input->target.value * 10) : 200;
    return value >= PANEL_ROOM_TARGET_MIN && value <= PANEL_ROOM_TARGET_MAX &&
           abs(current - value) == PANEL_ROOM_TARGET_STEP &&
           panel_settings_save_room_target(value);
  }
  case REMOTE_TANK_GOAL: {
    panel_tank_goal_t goal;
    panel_tank_goal_snapshot(&goal);
    int current = goal.known ? goal.value : PANEL_TANK_TARGET_DEFAULT;
    return value >= PANEL_TANK_TARGET_MIN && value <= PANEL_TANK_TARGET_MAX &&
           abs(current - value) == 1 && panel_settings_save_tank_target(value);
  }
  case REMOTE_CV_POWER:
  case REMOTE_TANK_POWER:
    return toggle && panel_control_set_function(action == REMOTE_TANK_POWER, value);
  case REMOTE_POWERFUL:
  case REMOTE_QUIET:
    return value >= 0 && value <= 3 &&
           panel_control_request(action == REMOTE_POWERFUL ? PANEL_CV_POWERFUL : PANEL_CV_QUIET, value);
  case REMOTE_CURVE_SHIFT:
    return value >= -5 && value <= 5 && abs((int)state->curve_correction.value - value) == 1 &&
           panel_control_request(PANEL_CV_SHIFT, value);
  case REMOTE_CURVE_AUTO:
    return toggle && (value == input->curve_auto || panel_settings_save_curve_auto(value));
  case REMOTE_HEATING_CONTROL:
    return toggle && panel_control_request(value ? PANEL_CV_EFFICIENCY : PANEL_CV_COMFORT, value);
  case REMOTE_FORCE_DHW:
    return toggle && (value == state->fields[PANEL_HM_FORCE_DHW].value ||
                      panel_control_request(PANEL_CV_FORCE_DHW, value));
  default:
    return false;
  }
}

static unsigned execute(uint64_t now, const panel_offer_t *offer, unsigned action,
                        int *value, bool relative) {
  if (action >= REMOTE_CONTROL_COUNT) return RELAY_UNSUPPORTED;
  panel_hm_snapshot_t view;
  panel_heishamon_snapshot(now, &view);
  panel_room_control_input_t room;
  panel_room_control_input(&room);
  if (view.mqtt_generation != offer->mqtt_generation) return RELAY_EXPIRED;
  if (action == REMOTE_CURVE_SHIFT && room.curve_auto) return RELAY_AUTO;
  panel_cv_command_snapshot_t command;
  panel_control_snapshot(&command);
  // C1 advertised allowable operations. C2 evaluates only at dispatch.
  if ((!relative && !(offer->mask & (1u << action))) ||
      !(controls(&view, room.curve_auto, &command) & (1u << action))) {
    if (view.mqtt_status != PANEL_HM_LIVE) return RELAY_OFFLINE;
    if (action == REMOTE_CV_POWER && !panel_master_can_heat()) return RELAY_FOLLOWER;
    return command.busy ? RELAY_BUSY : RELAY_UNAVAILABLE;
  }
  if (relative && action == REMOTE_ROOM_TARGET) {
    if (abs(*value) != PANEL_ROOM_TARGET_STEP) return RELAY_LIMIT;
    *value += room.target.known ? (int)lroundf(room.target.value * 10) : 200;
    if (*value < PANEL_ROOM_TARGET_MIN || *value > PANEL_ROOM_TARGET_MAX)
      return RELAY_LIMIT;
  } else if (relative && action == REMOTE_TANK_GOAL) {
    if (abs(*value) != 1) return RELAY_LIMIT;
    panel_tank_goal_t goal;
    panel_tank_goal_snapshot(&goal);
    *value += goal.known ? goal.value : PANEL_TANK_TARGET_DEFAULT;
    if (*value < PANEL_TANK_TARGET_MIN || *value > PANEL_TANK_TARGET_MAX)
      return RELAY_LIMIT;
  } else if (relative && action == REMOTE_CURVE_SHIFT) {
    if (abs(*value) != 1) return RELAY_LIMIT;
    // The local editor accumulates steps against its pending target and
    // coalesces intermediate changes while the pump is still responding.
    int step = *value;
    *value = command.curve_target + step;
    if (abs(*value) > 5) return RELAY_LIMIT;
    return panel_control_adjust_curve(step) ? RELAY_OK : RELAY_FAILED;
  }
  return apply_value(action, *value, &view, &room) ? RELAY_OK : RELAY_FAILED;
}

bool panel_relay_apply(uint64_t now, const panel_offer_t *offer,
                       unsigned action, int value) {
  return execute(now, offer, action, &value, false) == RELAY_OK;
}

unsigned panel_relay_execute(uint64_t now, const panel_offer_t *offer,
                             unsigned action, int *value) {
  return execute(now, offer, action, value, true);
}

bool panel_relay_snapshot(uint64_t now_ms, char *output, size_t capacity,
                          panel_offer_t *offer, int32_t result) {
  if (!output || capacity > INT_MAX || !capacity)
    return false;
  output[0] = '\0';
  panel_hm_snapshot_t view;
  panel_room_history_t room;
  panel_heishamon_snapshot(now_ms, &view);
  panel_room_history_snapshot(now_ms, &room);
  panel_cv_command_snapshot_t command;
  panel_control_snapshot(&command);
  const panel_hm_reading_t *fields = view.fields;
  const char *status[] = {"waiting", "live", "offline", "stale", "unavailable"};
  if ((unsigned)view.mqtt_status >= sizeof(status) / sizeof(status[0]))
    return false;
  cJSON *json = cJSON_CreateObject();
  if (!json)
    return false;
  bool functions_known =
      fields[PANEL_HM_MODE].known && fields[PANEL_HM_POWER_STATE].known;
  bool on =
      functions_known && fields[PANEL_HM_POWER_STATE].value == 1 &&
      (fields[PANEL_HM_MODE].value == 0 || fields[PANEL_HM_MODE].value == 4);
  panel_hm_reading_t water_target = fields[PANEL_HM_ZONE_TARGET];
  if (!water_target.known && fields[PANEL_HM_VALVE].known &&
      fields[PANEL_HM_VALVE].value == 0)
    water_target = fields[PANEL_HM_FLOW_TARGET];
  // TOP27 is a room setpoint only with the internal thermostat.
  panel_hm_reading_t room_setpoint = fields[PANEL_HM_ZONE_REQUEST];
  if (room_setpoint.known && !panel_room_setpoint_valid((int)room_setpoint.value))
    room_setpoint.known = false;
  offer->mqtt_generation = view.mqtt_generation;
  offer->mask = controls(&view, room.curve_auto, &command);
  bool ok =
      (!offer->request_phone_name || cJSON_AddBoolToObject(json, "request_phone_name", true)) &&
      cJSON_AddNumberToObject(json, "control_seq", offer->sequence) &&
      cJSON_AddNumberToObject(json, "controls", offer->mask) &&
      cJSON_AddNumberToObject(json, "control_result", result) &&
      cJSON_AddStringToObject(json, "type", "heisha-panel.cv") &&
      // Older readers require this constant. Never tie it to a release.
      cJSON_AddNumberToObject(json, "version", 1) &&
      schedule(json, PANEL_PLAN_CV) && schedule(json, PANEL_PLAN_TANK) &&
      cJSON_AddStringToObject(json, "mqtt_status", status[view.mqtt_status]) &&
      cJSON_AddStringToObject(json, "cv_status", panel_card_status(&view, &command, false)) &&
      cJSON_AddStringToObject(json, "tank_status", panel_card_status(&view, &command, true)) &&
      reading(json, "operating_mode", fields[PANEL_HM_MODE]) &&
      reading(json, "heating_mode", fields[PANEL_HM_HEATING_MODE]) &&
      reading(json, "zone_sensor", fields[PANEL_HM_ZONE_SENSOR]) &&
      reading(json, "pump_power", fields[PANEL_HM_POWER_STATE]) &&
      (functions_known ? cJSON_AddBoolToObject(json, "heating_on", on)
                       : cJSON_AddNullToObject(json, "heating_on")) &&
      cJSON_AddBoolToObject(json, "curve_auto", room.curve_auto) &&
      cJSON_AddBoolToObject(json, "warming_up", view.cv_warming_up) &&
      (view.error_known ? cJSON_AddStringToObject(json, "fault", view.error)
                        : cJSON_AddNullToObject(json, "fault")) &&
      (functions_known
           ? cJSON_AddBoolToObject(json, "tank_on", panel_tank_on(&view))
           : cJSON_AddNullToObject(json, "tank_on")) &&
      reading(json, "tank_temperature", fields[PANEL_HM_TANK_TEMP]) &&
      cJSON_AddNumberToObject(json, "tank_target", command.tank_target) &&
      reading(json, "tank_pump_target", fields[PANEL_HM_TANK_TARGET]) &&
      reading(json, "tank_delta", fields[PANEL_HM_TANK_DELTA]) &&
      reading(json, "force_dhw", fields[PANEL_HM_FORCE_DHW]) &&
      reading(json, "room_temperature", room.temperature) &&
      reading(json, "room_target", room.target) &&
      (!panel_internal_thermostat(&view) ||
       reading(json, "room_pump_target", room_setpoint)) &&
      reading(json, "outdoor_temperature", fields[PANEL_HM_OUTDOOR_TEMP]) &&
      reading(json, "flow_temperature", fields[PANEL_HM_FLOW_TEMP]) &&
      reading(json, "return_temperature", fields[PANEL_HM_RETURN_TEMP]) &&
      reading(json, "water_target", water_target) &&
      reading(json, "curve_shift", view.curve_correction) &&
      reading(json, "heating_control", fields[PANEL_HM_HEATING_CONTROL]) &&
      reading(json, "powerful", fields[PANEL_HM_POWERFUL]) &&
      reading(json, "quiet", fields[PANEL_HM_QUIET]) &&
      reading(json, "compressor_frequency", fields[PANEL_HM_COMPRESSOR]) &&
      reading(json, "electrical_power", view.electrical_power) &&
      reading(json, "thermal_power", view.thermal_power) &&
      (view.cop_known && isfinite(view.cop)
           ? cJSON_AddNumberToObject(json, "cop", view.cop)
           : cJSON_AddNullToObject(json, "cop"));
  if (ok)
    ok = cJSON_PrintPreallocated(json, output, (int)capacity, false);
  cJSON_Delete(json);
  if (!ok)
    output[0] = '\0';
  return ok;
}

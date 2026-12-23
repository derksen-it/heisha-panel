#include "cJSON.h"
#include "panel_heishamon.h"
#include "panel_remote.h"
#include "panel_schedule.h"
#include "panel_tank.h"
#include <limits.h>
#include <math.h>
#include <stdio.h>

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

bool panel_relay_snapshot(uint64_t now_ms, char *output, size_t capacity) {
  if (!output || capacity > INT_MAX || !capacity)
    return false;
  output[0] = '\0';
  panel_hm_snapshot_t view;
  panel_room_history_t room;
  panel_heishamon_snapshot(now_ms, &view);
  panel_room_history_snapshot(now_ms, &room);
  panel_tank_goal_t tank_goal;
  panel_tank_goal_snapshot(&tank_goal);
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
  bool ok =
      cJSON_AddStringToObject(json, "type", "heisha-panel.cv") &&
      cJSON_AddNumberToObject(json, "version", 1) &&
      schedule(json, PANEL_PLAN_CV) && schedule(json, PANEL_PLAN_TANK) &&
      cJSON_AddStringToObject(json, "mqtt_status", status[view.mqtt_status]) &&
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
      reading(json, "tank_target",
              (panel_hm_reading_t){.known = tank_goal.known,
                                   .value = tank_goal.value}) &&
      reading(json, "tank_pump_target", fields[PANEL_HM_TANK_TARGET]) &&
      reading(json, "tank_delta", fields[PANEL_HM_TANK_DELTA]) &&
      reading(json, "force_dhw", fields[PANEL_HM_FORCE_DHW]) &&
      reading(json, "room_temperature", room.temperature) &&
      reading(json, "room_target", room.target) &&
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

#pragma once

#include "panel_heishamon.h"

static inline bool panel_mode_has_tank(int mode)
{
    return mode == 3 || mode == 4 || mode == 5 || mode == 6 || mode == 8;
}

static inline bool panel_tank_on(const panel_hm_snapshot_t *view)
{
    const panel_hm_reading_t *fields = view->fields;
    return fields[PANEL_HM_MODE].known && panel_mode_has_tank((int)fields[PANEL_HM_MODE].value) &&
           fields[PANEL_HM_POWER_STATE].known && fields[PANEL_HM_POWER_STATE].value == 1;
}

static inline bool panel_tank_control_allowed(const panel_hm_snapshot_t *view)
{
    return view->mqtt_status == PANEL_HM_LIVE && panel_tank_on(view) &&
           view->fields[PANEL_HM_DEFROST].known && view->fields[PANEL_HM_DEFROST].value == 0 &&
           !view->fault_blocked;
}

static inline bool panel_sterilizing(const panel_hm_snapshot_t *view)
{
    return view->fields[PANEL_HM_STERILIZATION].known && view->fields[PANEL_HM_STERILIZATION].value == 1;
}

static inline bool panel_force_dhw_allowed(const panel_hm_snapshot_t *view, bool start)
{
    const panel_hm_reading_t *state = &view->fields[PANEL_HM_STERILIZATION];
    return panel_tank_control_allowed(view) && (!start || (state->known && state->value == 0));
}

/* Autonomous target changes also require a known pump setpoint. */
static inline bool panel_tank_write_allowed(const panel_hm_snapshot_t *view)
{
    return panel_tank_control_allowed(view) && view->fields[PANEL_HM_TANK_TARGET].known;
}

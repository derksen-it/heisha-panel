#pragma once
#include "panel_control.h"

// The power button shows enabled functions. This label describes actual activity.
static inline const char *panel_card_status(const panel_hm_snapshot_t *state,
                                            const panel_cv_command_snapshot_t *command, bool tank)
{
    if (state->status == PANEL_HM_UNAVAILABLE) return "MQTT unavailable";
    if (state->status == PANEL_HM_OFFLINE) return "Offline";
    if (state->status == PANEL_HM_STALE) return "Stale data";
    if (state->fault_blocked) return "Heat pump fault";
    if (tank ? command->tank_pending : command->cv_target_pending) return "Setting target...";
    if (tank ? command->tank_setting_pending : command->cv_setting_pending) return "Applying settings...";
    if (tank && command->tank_failed) return "Target unconfirmed";
    bool known = state->fields[tank ? PANEL_HM_TANK_TEMP : PANEL_HM_POWER_STATE].known;
    if (!known) return "Awaiting data";
    const panel_hm_reading_t *field = state->fields;
    if (field[PANEL_HM_DEFROST].known && field[PANEL_HM_DEFROST].value == 1) return tank ? "Paused" : "Defrosting";
    if (field[PANEL_HM_POWER_STATE].known && field[PANEL_HM_POWER_STATE].value == 0) return "Standby";
    if (!field[PANEL_HM_COMPRESSOR].known || !field[PANEL_HM_VALVE].known ||
        !field[PANEL_HM_POWER_STATE].known || !field[PANEL_HM_MODE].known) return "Status unknown";
    if (field[PANEL_HM_COMPRESSOR].value == 0) return "Idle";
    if (tank) return field[PANEL_HM_VALVE].value == 1 ? "Heating water" : "Ready";
    if (field[PANEL_HM_VALVE].value == 1) return "Paused";
    int mode = (int)field[PANEL_HM_MODE].value;
    if (mode == 3) return "DHW only";
    return mode == 1 || mode == 5 || mode == 7 || mode == 8 ? "Cooling" : "Heating";
}

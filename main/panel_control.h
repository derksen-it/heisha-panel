#pragma once
#include <stdbool.h>
#include "panel_heishamon.h"
#include "panel_schedule.h"

/* Current request only; never retained, retried or persisted. */
typedef enum {
    PANEL_CV_COMFORT, PANEL_CV_EFFICIENCY, PANEL_CV_QUIET, PANEL_CV_POWERFUL,
    PANEL_CV_SHIFT, PANEL_CV_HEATING, PANEL_CV_TANK_TARGET, PANEL_CV_POWER, PANEL_CV_FORCE_DHW,
    PANEL_CV_THERMOSTAT,
} panel_cv_action_t;
typedef enum { RESET_IDLE, RESET_QUEUED, RESET_WAITING, RESET_UNCONFIRMED } panel_reset_status_t;
bool panel_control_reset_fault(uint64_t fault_id, uint64_t session);
typedef struct {
    panel_reset_status_t reset_status;
    bool available, busy, cv_busy, curve_pending, tank_control;
    bool tank_pending, tank_failed, tank_heating;
    bool cv_target_pending, cv_setting_pending, tank_setting_pending;
    bool functions_known, cv_on, tank_on;
    int curve_target, tank_target;
    char message[128];
} panel_cv_command_snapshot_t;
/* Independent tank regulation; disabled by default. No DHW mode switching. */
void panel_control_set_tank_control(bool enabled);
bool panel_control_set_function(bool tank, bool enabled);
bool panel_control_request(panel_cv_action_t action, int value);
#ifdef PANEL_DESKTOP
/* Return true once the absolute startup offset is queued or already set. */
bool panel_control_startup_offset(int value);
#endif
/* Relative edits accumulate against the latest requested value, not old feedback. */
bool panel_control_adjust_curve(int step);
#define PANEL_TANK_TARGET_DEFAULT 55
#define PANEL_TANK_TARGET_MIN 40
#define PANEL_TANK_TARGET_MAX 75
void panel_control_snapshot(panel_cv_command_snapshot_t *snapshot);
/* Serialized MQTT worker hooks, shared by internal broker and external client. */
void panel_control_broker_tick(void);
// The MQTT worker installs live actions. Zero cancels unsent actions for this plan.
void panel_control_schedule(panel_schedule_kind_t kind, uint16_t options);
/* Called by the master worker without the master mutex. */
bool panel_control_validate_cv_switch(const panel_hm_snapshot_t *view);
void panel_control_cv_sent(uint64_t deadline, uint64_t session);
bool panel_control_validate_zone_request(const panel_hm_snapshot_t *view, int value);
void panel_control_broker_stopped(void);

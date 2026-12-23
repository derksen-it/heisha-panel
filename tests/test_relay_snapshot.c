#include "panel_relay.h"
#include "panel_heishamon.h"
#include "panel_schedule.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "panel_control.h"
#include "panel_card_status.h"
#include "panel_settings.h"
static panel_offer_t offer = {.sequence = 10};
static bool master = true, busy, tank_pending;
static int last, curve = -2;
bool panel_control_adjust_curve(int step) { curve += step; return true; }
static panel_cv_action_t requested;
bool panel_master_can_heat(void) { return master; }
void panel_control_snapshot(panel_cv_command_snapshot_t *s) {
    *s = (panel_cv_command_snapshot_t){.curve_target=curve, .tank_target=55, .tank_pending=tank_pending, .available=true, .functions_known=true, .busy=busy, .cv_busy=busy};
}
bool panel_control_set_function(bool tank, bool enabled) { last = tank*2 + enabled; return true; }
bool panel_control_request(panel_cv_action_t action, int value) { requested=action; last=value; return true; }
bool panel_settings_save_room_target(int value) { last=value; return true; }
bool panel_settings_save_tank_target(int value) { last=value; return true; }
bool panel_settings_save_curve_auto(bool value) { last=value; return true; }

static void receive(const char *topic, const char *value)
{
    assert(panel_heishamon_receive(topic, value, strlen(value), 1000));
}
static void snapshot(uint64_t now)
{
    char json[2048];
    assert(panel_relay_snapshot(now, json, sizeof(json), &offer, 0));
    puts(json);
}
static panel_schedule_t test_schedule, test_tank_schedule;
void panel_settings_schedule(panel_schedule_kind_t kind, panel_schedule_t *week)
{
    assert(kind == PANEL_PLAN_CV || kind == PANEL_PLAN_TANK);
    *week = kind == PANEL_PLAN_CV ? test_schedule : test_tank_schedule;
}

int main(void)
{
    assert(panel_heishamon_configure("pump", 360000));
    panel_hm_snapshot_t status_view = {.status=PANEL_HM_OFFLINE};
    panel_cv_command_snapshot_t pending = {.cv_setting_pending=true, .tank_pending=true};
    assert(!strcmp(panel_card_status(&status_view, &pending, false), "Offline"));
    assert(!strcmp(panel_card_status(&status_view, &pending, true), "Offline"));
    status_view.status = PANEL_HM_LIVE;
    status_view.fault_blocked = true;
    assert(!strcmp(panel_card_status(&status_view, &pending, false), "Heat pump fault"));
    assert(!strcmp(panel_card_status(&status_view, &pending, true), "Heat pump fault"));
    offer.request_phone_name = true;
    snapshot(1000);
    offer.request_phone_name = false;
    assert(panel_room_select("sensors/room/temperature"));
    panel_target_restore_local(205, true);
    receive("sensors/room/temperature", "20.1");
    receive("pump/main/Outside_Temp", "8");
    receive("pump/main/Main_Outlet_Temp", "35");
    receive("pump/main/Main_Inlet_Temp", "30");
    receive("pump/main/Z1_Water_Target_Temp", "36");
    receive("pump/main/Heating_Mode", "0");
    receive("pump/main/Z1_Heat_Request_Temp", "-2");
    receive("pump/main/Heatpump_State", "1");
    receive("pump/main/Operating_Mode_State", "4");
    receive("pump/main/ThreeWay_Valve_State", "0");
    receive("pump/main/Defrosting_State", "0");
    receive("pump/main/Compressor_Freq", "35");
    receive("pump/main/Heating_Control", "1");
    receive("pump/main/Powerful_Mode_Time", "2");
    receive("pump/main/Quiet_Mode_Level", "0");
    receive("pump/main/Heat_Power_Consumption", "1000");
    receive("pump/main/Heat_Power_Production", "4000");
    receive("pump/main/Error", "No error");
    receive("pump/main/DHW_Temp", "52");
    receive("pump/main/DHW_Target_Temp", "47");
    receive("pump/main/DHW_Heat_Delta", "-8");
    receive("pump/main/Force_DHW_State", "0");
    receive("pump/main/Z1_Sensor_Settings", "0");
    receive("pump/main/Sterilization_State", "0");
    panel_tank_goal_restore(55, true);
    snapshot(1000);
    assert(panel_relay_apply(1000,&offer,REMOTE_ROOM_TARGET,210) && last==210);
    assert(!panel_relay_apply(1000,&offer,REMOTE_ROOM_TARGET,215));
    assert(panel_relay_apply(1000,&offer,REMOTE_TANK_GOAL,54) && last==54);
    assert(!panel_relay_apply(1000,&offer,REMOTE_TANK_GOAL,75));
    assert(panel_relay_apply(1000,&offer,REMOTE_CV_POWER,0) && last==0);
    assert(panel_relay_apply(1000,&offer,REMOTE_TANK_POWER,0) && last==2);
    assert(panel_relay_apply(1000,&offer,REMOTE_POWERFUL,3) && requested==PANEL_CV_POWERFUL && last==3);
    assert(panel_relay_apply(1000,&offer,REMOTE_QUIET,1) && requested==PANEL_CV_QUIET && last==1);
    assert(panel_relay_apply(1000,&offer,REMOTE_HEATING_CONTROL,0) && requested==PANEL_CV_COMFORT);
    assert(panel_relay_apply(1000,&offer,REMOTE_FORCE_DHW,1) && requested==PANEL_CV_FORCE_DHW);
    assert(panel_relay_apply(1000,&offer,REMOTE_CURVE_SHIFT,-3) && requested==PANEL_CV_SHIFT && last==-3);
    assert(panel_relay_apply(1000,&offer,REMOTE_CURVE_AUTO,1) && last==1);
    assert(!panel_relay_apply(1000,&offer,REMOTE_QUIET,4));
    assert(!panel_relay_apply(1000,&offer,255,1));
    int step = 5;
    offer.mask = 0;
    assert(panel_relay_execute(1000,&offer,255,&step)==RELAY_UNSUPPORTED);
    assert(panel_relay_execute(1000,&offer,REMOTE_ROOM_TARGET,&step)==RELAY_OK && step==210);
    panel_target_restore_local(last, true);
    step = 5;
    assert(panel_relay_execute(1000,&offer,REMOTE_ROOM_TARGET,&step)==RELAY_OK && last==215);
    panel_target_restore_local(350, true);
    step = 5;
    assert(panel_relay_execute(1000,&offer,REMOTE_ROOM_TARGET,&step)==RELAY_LIMIT);
    panel_target_restore_local(205, true);
    step = -1;
    assert(panel_relay_execute(1000,&offer,REMOTE_TANK_GOAL,&step)==RELAY_OK && step==54);
    step = -1;
    assert(panel_relay_execute(1000,&offer,REMOTE_CURVE_SHIFT,&step)==RELAY_OK && step==-3);
    busy=true;
    step = -1;
    assert(panel_relay_execute(1000,&offer,REMOTE_CURVE_SHIFT,&step)==RELAY_OK && curve==-4);
    busy=false;
    step = 0;
    offer.mask = 1023;
    master=false;
    assert(panel_relay_execute(1000,&offer,REMOTE_CV_POWER,&step)==RELAY_FOLLOWER);
    assert(!panel_relay_apply(1000,&offer,REMOTE_CV_POWER,0));
    busy=true;
    assert(panel_relay_execute(1000,&offer,REMOTE_POWERFUL,&step)==RELAY_BUSY);
    assert(!panel_relay_apply(1000,&offer,REMOTE_POWERFUL,0));
    assert(panel_relay_apply(1000,&offer,REMOTE_ROOM_TARGET,200));
    busy=false;
    assert(!panel_relay_apply(361001,&offer,REMOTE_TANK_POWER,0));
    receive("pump/main/Main_Outlet_Temp", "nan");
    snapshot(1000);
    snapshot(361001);
    panel_heishamon_transport_lost();
    snapshot(361001);
    int next = panel_schedule_now() + 5;
    int day = (next / 1440) % 7;
    test_schedule.enabled = true;
    test_schedule.days[day].count = 1;
    test_schedule.days[day].slots[0] = (panel_schedule_slot_t){.minute = next % 1440, .tenths = 210};
    int tank_next = next + 30;
    int tank_day = (tank_next / 1440) % 7;
    test_tank_schedule.enabled = true;
    test_tank_schedule.days[tank_day].count = 1;
    test_tank_schedule.days[tank_day].slots[0] = (panel_schedule_slot_t){.minute = tank_next % 1440, .tenths = 550};
    snapshot(361001);
    test_schedule.enabled = false;
    snapshot(361001);
    test_schedule.enabled = true;
    test_schedule.days[day].slots[0].tenths = 0;
    test_schedule.days[day].slots[0].options = panel_with_option(0, PLAN_BOOST, 2);
    test_tank_schedule.days[tank_day].slots[0].tenths = 0;
    test_tank_schedule.days[tank_day].slots[0].options = PLAN_ON;
    snapshot(361001);
    test_schedule.days[day].slots[0].tenths = 205;
    test_schedule.days[day].slots[0].options = panel_with_option(panel_with_option(0, PLAN_QUIET, 3), PLAN_HEATING, 2);
    snapshot(361001);
    receive("pump/main/Z1_Sensor_Settings", "2");
    receive("pump/main/Z1_Heat_Request_Temp", "23");
    snapshot(1000);
    receive("pump/main/Z1_Heat_Request_Temp", "-2");
    snapshot(1000);
    receive("pump/main/Heating_Mode", "1");
    receive("pump/main/Z1_Sensor_Settings", "0");
    receive("pump/main/Operating_Mode_State", "3");
    snapshot(1000);
    receive("pump/main/Compressor_Freq", "0");
    receive("pump/main/Heatpump_State", "1");
    receive("pump/main/ThreeWay_Valve_State", "0");
    receive("pump/main/DHW_Temp", "51.25");
    receive("pump/main/Operating_Mode_State", "4");
    snapshot(1000);
    receive("pump/main/Compressor_Freq", "32");
    receive("pump/main/ThreeWay_Valve_State", "1");
    snapshot(1000);
    tank_pending = true;
    snapshot(1000);
    tank_pending = false;
    receive("pump/main/Defrosting_State", "1");
    snapshot(1000);
    receive("pump/main/Defrosting_State", "0");
    receive("pump/main/Heatpump_State", "0");
    snapshot(1000);
    char tiny[2] = {'x', 'x'};
    assert(!panel_relay_snapshot(361001, tiny, sizeof(tiny), &offer, 0) && tiny[0] == 0);
    assert(!panel_relay_snapshot(361001, NULL, 0, &offer, 0));
    return 0;
}

#include "panel_relay.h"
#include "panel_heishamon.h"
#include "panel_schedule.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void receive(const char *topic, const char *value)
{
    assert(panel_heishamon_receive(topic, value, strlen(value), 1000));
}
static void snapshot(uint64_t now)
{
    char json[2048];
    assert(panel_relay_snapshot(now, json, sizeof(json)));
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
    snapshot(1000);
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
    panel_tank_goal_restore(55, true);
    snapshot(1000);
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
    char tiny[2] = {'x', 'x'};
    assert(!panel_relay_snapshot(361001, tiny, sizeof(tiny)) && tiny[0] == 0);
    assert(!panel_relay_snapshot(361001, NULL, 0));
    return 0;
}

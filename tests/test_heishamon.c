#define _POSIX_C_SOURCE 200809L
#include "panel_heishamon.h"
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

static panel_hm_snapshot_t state;
static void reset(void)
{
    assert(panel_heishamon_configure("panasonic_heat_pump", 10000));
}
static void receive(const char *suffix, const char *value, uint64_t time)
{
    char topic[160];
    snprintf(topic, sizeof(topic), "panasonic_heat_pump/%s", suffix);
    assert(panel_heishamon_receive(topic, value, strlen(value), time));
}
static void powers(uint64_t time)
{
    receive("main/Heatpump_State", "1", time);
    receive("main/Compressor_Freq", "38", time);
    receive("main/Defrosting_State", "0", time);
    receive("main/Operating_Mode_State", "4", time);
    receive("main/ThreeWay_Valve_State", "0", time);
    receive("main/Heat_Power_Consumption", "1200", time);
    receive("main/Heat_Power_Production", "4800", time);
}
static void test_validation(void)
{
    reset();
    panel_heishamon_snapshot(0, &state);
    assert(state.status == PANEL_HM_WAITING);
    assert(!panel_heishamon_receive("other/main/Main_Outlet_Temp", "32", 2, 100));
    assert(!panel_heishamon_receive("panasonic_heat_pump2/main/Main_Outlet_Temp", "32", 2, 100));
    assert(!panel_heishamon_receive("panasonic_heat_pump", "32", 2, 100));
    assert(!panel_heishamon_receive("panasonic_heat_pump/commands/SetHeatpump", "1", 1, 100));
    assert(panel_heishamon_receive("panasonic_heat_pump/main/Main_Outlet_Temp", "32junk", 2, 100));
    panel_heishamon_snapshot(100, &state);
    assert(state.fields[PANEL_HM_FLOW_TEMP].known && state.fields[PANEL_HM_FLOW_TEMP].value == 32);
    const char *invalid[] = {"32junk", "NaN", "inf", "0x20", "3e1", "127", "-128", "", "..", "1.2.3"};
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
        receive("main/Main_Outlet_Temp", invalid[i], 100);
        panel_heishamon_snapshot(100, &state);
        assert(!state.fields[PANEL_HM_FLOW_TEMP].known);
    }
    char binary[] = {'3', '2', '\0', '1'};
    assert(panel_heishamon_receive("panasonic_heat_pump/main/Main_Outlet_Temp", binary, sizeof(binary), 100));
    panel_heishamon_snapshot(100, &state);
    assert(!state.fields[PANEL_HM_FLOW_TEMP].known);
    char oversized[1000]; memset(oversized, '1', sizeof(oversized));
    assert(panel_heishamon_receive("panasonic_heat_pump/main/Main_Outlet_Temp", oversized, sizeof(oversized), 100));
    receive("main/Main_Outlet_Temp", " 32.25 \n", 100);
    receive("main/Heatpump_State", "0.5", 100);
    receive("main/Heat_Power_Consumption", "-200", 100);
    panel_heishamon_snapshot(100, &state);
    assert(state.fields[PANEL_HM_FLOW_TEMP].known && state.fields[PANEL_HM_FLOW_TEMP].value == 32.25f);
    assert(!state.fields[PANEL_HM_POWER_STATE].known && !state.fields[PANEL_HM_HEAT_IN].known);
    receive("main/Heatpump_State", "0.99999999999", 101);
    receive("main/Main_Outlet_Temp", "120.000000001", 101);
    panel_heishamon_snapshot(101, &state);
    assert(!state.fields[PANEL_HM_POWER_STATE].known && !state.fields[PANEL_HM_FLOW_TEMP].known);
    assert(!panel_heishamon_configure("bad/#", 10000));
    assert(!panel_heishamon_configure("/bad", 10000));
    assert(!panel_heishamon_configure("bad/", 10000));
    assert(!panel_heishamon_configure("good", 0));
    assert(panel_heishamon_configure("test/device", 10000));
    assert(!panel_heishamon_receive("panasonic_heat_pump/main/Main_Outlet_Temp", "32", 2, 100));
    assert(panel_heishamon_receive("test/device/main/Main_Outlet_Temp", "32", 2, 100));
}
static void test_freshness(void)
{
    reset();
    receive("main/Main_Outlet_Temp", "32", 100);
    receive("main/DHW_Temp", "46", 10000);
    panel_heishamon_snapshot(10101, &state);
    assert(state.status == PANEL_HM_LIVE);
    assert(!state.fields[PANEL_HM_FLOW_TEMP].known && state.fields[PANEL_HM_TANK_TEMP].known);
    receive("LWT", "Online", 20000);
    panel_heishamon_snapshot(20001, &state);
    assert(state.status == PANEL_HM_STALE); // Online alone cannot refresh measurements.
    receive("main/Main_Outlet_Temp", "33", 20002);
    receive("LWT", "Offline", 20003);
    panel_heishamon_snapshot(20003, &state);
    assert(state.status == PANEL_HM_OFFLINE && !state.fields[PANEL_HM_FLOW_TEMP].known);
    receive("main/Main_Outlet_Temp", "34", 20004);
    receive("LWT", "Online", 20005);
    panel_heishamon_snapshot(20005, &state);
    assert(!state.fields[PANEL_HM_FLOW_TEMP].known); // No cached values revived.
    assert(state.mqtt_status == PANEL_HM_WAITING && state.status == PANEL_HM_WAITING);
    receive("main/Main_Outlet_Temp", "35", 20006);
    panel_heishamon_snapshot(20006, &state);
    assert(state.fields[PANEL_HM_FLOW_TEMP].known);
    panel_heishamon_transport_lost();
    panel_heishamon_snapshot(20007, &state);
    assert(state.status == PANEL_HM_UNAVAILABLE && !state.fields[PANEL_HM_FLOW_TEMP].known);
    receive("LWT", "Online", 20008);
    panel_heishamon_snapshot(20008, &state);
    assert(state.mqtt_status == PANEL_HM_WAITING && state.status == PANEL_HM_WAITING);
    receive("main/Error", "H72", 20008);
    panel_heishamon_snapshot(20008, &state);
    assert(state.error_known && !strcmp(state.error, "H72"));
    receive("main/Error", "invalid", 20009);
    panel_heishamon_snapshot(20009, &state);
    assert(!state.error_known);
}
static void test_cop(void)
{
    reset(); powers(100);
    panel_heishamon_snapshot(100, &state);
    assert(state.cop_known && state.cop == 4);
    receive("extra/Heat_Power_Consumption_Extra", "1000", 100);
    panel_heishamon_snapshot(100, &state);
    assert(!state.cop_known); // Never mix extra and legacy power data.
    receive("extra/Heat_Power_Production_Extra", "4500", 100);
    panel_heishamon_snapshot(100, &state);
    assert(state.cop_known && state.cop == 4.5f);
    receive("extra/Heat_Power_Consumption_Extra", "-200", 100);
    panel_heishamon_snapshot(100, &state);
    assert(!state.cop_known); // Do not fall back to plausible legacy values.
    reset(); powers(100);
    receive("main/ThreeWay_Valve_State", "1", 100);
    receive("main/DHW_Power_Consumption", "1800", 100);
    receive("main/DHW_Power_Production", "4800", 100);
    panel_heishamon_snapshot(100, &state);
    assert(state.cop_known && fabsf(state.cop - 4800.0f/1800.0f) < 0.001f);
    receive("main/Defrosting_State", "1", 100);
    panel_heishamon_snapshot(100, &state); assert(!state.cop_known);
    receive("main/Defrosting_State", "0", 100);
    receive("main/DHW_Power_Consumption", "0", 100);
    panel_heishamon_snapshot(100, &state); assert(!state.cop_known);
    reset(); powers(100);
    receive("main/Heat_Power_Production", "4800", 6100);
    panel_heishamon_snapshot(6100, &state); assert(state.cop_known); // On-change updates need not be simultaneous.
    receive("main/Heat_Power_Consumption", "1200", 6100);
    panel_heishamon_snapshot(6100, &state); assert(state.cop_known);
    receive("main/Compressor_Freq", "0", 6100);
    panel_heishamon_snapshot(6100, &state); assert(!state.cop_known);
}
static void test_counters_and_sensors(void)
{
    reset();
    receive("main/Operations_Hours", "622", 100);
    receive("main/Operations_Counter", "445", 100);
    receive("main/Room_Heater_Operations_Hours", "0", 100);
    receive("main/DHW_Heater_Operations_Hours", "0", 100);
    receive("main/Water_Pressure", "1.66", 100);
    receive("main/Main_Inlet_Temp", "47.25", 100);
    receive("main/Main_Outlet_Temp", "51", 100);
    receive("main/Room_Thermostat_Temp", "20", 100);
    receive("main/Heating_Mode", "0", 100);
    receive("main/Z1_Heat_Request_Temp", "-5", 100);
    // Z1_Temp can be water temperature: never turn it into a room reading.
    assert(!panel_heishamon_receive("panasonic_heat_pump/main/Z1_Temp", "51", 2, 100));
    panel_heishamon_snapshot(100, &state);
    assert(state.counters[PANEL_HM_OPERATING_HOURS].known && state.counters[PANEL_HM_OPERATING_HOURS].value == 622);
    assert(state.counters[PANEL_HM_STARTS].value == 445);
    assert(state.counters[PANEL_HM_CV_HEATER_HOURS].known && state.counters[PANEL_HM_CV_HEATER_HOURS].value == 0);
    assert(state.delta_t.known && state.delta_t.value == 3.75f);
    assert(state.curve_correction.known && state.curve_correction.value == -5);
    assert(state.fields[PANEL_HM_CONTROLLER_TEMP].known && state.fields[PANEL_HM_CONTROLLER_TEMP].value == 20);
    receive("main/Heating_Mode", "1", 100);
    receive("main/Z1_Heat_Request_Temp", "35", 100);
    panel_heishamon_snapshot(100, &state);
    assert(!state.curve_correction.known); // Direct temperature is never a curve shift.
    const char *invalid[] = {"127", "-128", "-78", "NaN", ""};
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(invalid[0]); ++i) {
        receive("main/Room_Thermostat_Temp", invalid[i], 100);
        receive("main/Main_Outlet_Temp", invalid[i], 100);
        panel_heishamon_snapshot(100, &state);
        assert(!state.fields[PANEL_HM_CONTROLLER_TEMP].known && !state.delta_t.known);
    }
    receive("main/Operations_Counter", "4294967295", 100);
    panel_heishamon_snapshot(100, &state);
    assert(state.counters[PANEL_HM_STARTS].known && state.counters[PANEL_HM_STARTS].value == UINT32_MAX);
    const char *bad_counts[] = {"4294967296", "-1", "1.5", "NaN", "1e3", "", "999999999999999999999999"};
    for (unsigned i = 0; i < sizeof(bad_counts)/sizeof(bad_counts[0]); ++i) {
        receive("main/Operations_Counter", bad_counts[i], 100);
        panel_heishamon_snapshot(100, &state);
        assert(!state.counters[PANEL_HM_STARTS].known);
    }
    receive("main/Operations_Counter", "127", 100); // 127 is a valid counter, not a sensor sentinel.
    receive("main/Operations_Counter", "3", 100); // Accept reported resets; never accumulate or extrapolate.
    panel_heishamon_snapshot(100, &state);
    assert(state.counters[PANEL_HM_STARTS].value == 3);
    panel_heishamon_snapshot(10101, &state);
    assert(!state.counters[PANEL_HM_OPERATING_HOURS].known);
    receive("main/Operations_Hours", "623", 10102);
    receive("LWT", "Offline", 10103);
    receive("LWT", "Online", 10104);
    panel_heishamon_snapshot(10104, &state);
    assert(!state.counters[PANEL_HM_OPERATING_HOURS].known);
}

static void test_real_power_profile(void)
{
    reset(); powers(100);
    receive("main/Cool_Power_Consumption", "-200", 100);
    panel_heishamon_snapshot(100, &state);
    assert(state.cop_known && state.power_source == PANEL_HM_POWER_LEGACY);
    receive("main/ThreeWay_Valve_State", "1", 100);
    receive("main/DHW_Power_Consumption", "-200", 100);
    receive("main/DHW_Power_Production", "-200", 100);
    receive("extra/DHW_Power_Consumption_Extra", "1256", 100);
    receive("extra/DHW_Power_Production_Extra", "2556", 6100);
    panel_heishamon_snapshot(6100, &state);
    assert(state.power_source == PANEL_HM_POWER_EXTRA && state.cop_known);
    assert(fabsf(state.cop - 2556.0f/1256.0f) < 0.001f);
    assert(!state.fields[PANEL_HM_HEAT_IN].known);
    // A real mode change must not reuse old readings from the previous period.
    receive("main/ThreeWay_Valve_State", "0", 7000);
    panel_heishamon_snapshot(7000, &state);
    assert(!state.cop_known && !state.electrical_power.known);
    receive("extra/Heat_Power_Consumption_Extra", "1200", 7100);
    receive("extra/Heat_Power_Production_Extra", "4800", 7100);
    panel_heishamon_snapshot(7100, &state);
    assert(state.cop_known && state.cop == 4);
    // Switching away and back invalidates earlier same-mode powers as well.
    receive("main/ThreeWay_Valve_State", "1", 10000);
    receive("main/ThreeWay_Valve_State", "0", 13000);
    panel_heishamon_snapshot(13000, &state);
    assert(!state.electrical_power.known && !state.cop_known);
}

static void test_http_recovery(void)
{
    reset();
    bool wanted[PANEL_HM_PARAMETER_COUNT];
    panel_hm_http_update_t batch[] = {
        {.parameter = PANEL_HM_FLOW_TEMP, .length = 2, .payload = "32"},
        {.parameter = PANEL_HM_ZONE_SENSOR, .length = 1, .payload = "0"},
        {.parameter = PANEL_HM_FIELD_COUNT, .length = 10, .payload = "4294967295"},
    };
    uint64_t ticket = panel_heishamon_http_plan(100, true, wanted);
    receive("main/Main_Outlet_Temp", "44", 101);
    assert(panel_heishamon_http_apply(batch, 3, ticket, 102));
    panel_heishamon_snapshot(102, &state);
    assert(state.fields[PANEL_HM_FLOW_TEMP].value == 44);
    assert(state.fields[PANEL_HM_ZONE_SENSOR].known);
    assert(state.counters[PANEL_HM_OPERATING_HOURS].value == UINT32_MAX);
    panel_heishamon_transport_lost();
    panel_heishamon_snapshot(103, &state);
    assert(state.status == PANEL_HM_LIVE);
    assert(!state.fields[PANEL_HM_FLOW_TEMP].known);
    assert(state.fields[PANEL_HM_ZONE_SENSOR].known);

    receive("LWT", "Online", 104);
    ticket = panel_heishamon_http_plan(104, true, wanted);
    receive("LWT", "Offline", 105);
    assert(!panel_heishamon_http_apply(batch, 3, ticket, 106));
    panel_heishamon_snapshot(106, &state);
    assert(state.status == PANEL_HM_OFFLINE);
    // Only a request started after Offline may recover through HTTP.
    ticket = panel_heishamon_http_plan(107, true, wanted);
    assert(panel_heishamon_http_apply(batch, 3, ticket, 108));
    panel_heishamon_snapshot(108, &state);
    assert(state.status == PANEL_HM_LIVE && state.fields[PANEL_HM_FLOW_TEMP].value == 32);
    receive("LWT", "Online", 109);
    receive("main/Main_Outlet_Temp", "45", 109);
    panel_heishamon_clear_http();
    panel_heishamon_snapshot(110, &state);
    assert(state.fields[PANEL_HM_FLOW_TEMP].value == 45);
    assert(!state.fields[PANEL_HM_ZONE_SENSOR].known);
    assert(!panel_heishamon_http_apply(batch, 3, ticket, 111));
}

static void test_zone_refresh_before_expiry(void)
{
    assert(panel_heishamon_configure("pump", 360000));
    bool wanted[PANEL_HM_PARAMETER_COUNT];
    panel_hm_http_update_t zone = {.parameter = PANEL_HM_ZONE_SENSOR, .length = 1, .payload = "0"};
    uint64_t ticket = panel_heishamon_http_plan(100, true, wanted);
    assert(panel_heishamon_http_apply(&zone, 1, ticket, 100));
    panel_heishamon_http_plan(355099, false, wanted);
    assert(!wanted[PANEL_HM_ZONE_SENSOR]);
    panel_heishamon_http_plan(355100, false, wanted);
    assert(wanted[PANEL_HM_ZONE_SENSOR]);
    panel_heishamon_snapshot(355100, &state);
    assert(state.fields[PANEL_HM_ZONE_SENSOR].known);
    panel_heishamon_snapshot(360101, &state);
    assert(!state.fields[PANEL_HM_ZONE_SENSOR].known);
}

static void test_http_missing_availability_race(void)
{
    reset();
    bool wanted[PANEL_HM_PARAMETER_COUNT];
    uint64_t ticket = panel_heishamon_http_plan(100, true, wanted);
    receive("LWT", "Online", 101);
    // A 404 from an older availability generation must not suppress a new read.
    panel_heishamon_http_missing(PANEL_HM_ZONE_SENSOR, ticket, 102);
    ticket = panel_heishamon_http_plan(103, false, wanted);
    assert(wanted[PANEL_HM_ZONE_SENSOR]);
    panel_heishamon_http_missing(PANEL_HM_ZONE_SENSOR, ticket, 104);
    panel_heishamon_http_plan(105, false, wanted);
    assert(!wanted[PANEL_HM_ZONE_SENSOR]);
}

static void test_http_power_cycle_race(void)
{
    reset(); powers(100);
    bool wanted[PANEL_HM_PARAMETER_COUNT];
    uint64_t ticket = panel_heishamon_http_plan(200, true, wanted);
    panel_hm_http_update_t batch[] = {
        {.parameter = PANEL_HM_DHW_IN, .length = 4, .payload = "1200"},
        {.parameter = PANEL_HM_DHW_OUT, .length = 4, .payload = "4800"},
        {.parameter = PANEL_HM_TANK_TEMP, .length = 2, .payload = "46"},
    };
    receive("main/ThreeWay_Valve_State", "1", 3000);
    assert(panel_heishamon_http_apply(batch, 3, ticket, 3100));
    panel_heishamon_snapshot(3100, &state);
    assert(state.fields[PANEL_HM_TANK_TEMP].known);
    assert(!state.fields[PANEL_HM_DHW_IN].known && !state.cop_known);
}

static void test_independent_connections(void)
{
    reset();
    panel_heishamon_snapshot(100, &state);
    assert(state.mqtt_status == PANEL_HM_WAITING && state.http_status == PANEL_HM_WAITING);
    panel_heishamon_http_result(true, 100);
    panel_heishamon_snapshot(101, &state);
    assert(state.mqtt_status == PANEL_HM_WAITING && state.http_status == PANEL_HM_LIVE);
    receive("main/Main_Outlet_Temp", "32", 102);
    panel_heishamon_snapshot(102, &state);
    assert(state.mqtt_status == PANEL_HM_LIVE && state.http_status == PANEL_HM_LIVE);
    panel_heishamon_http_result(false, 103);
    panel_heishamon_snapshot(103, &state);
    assert(state.mqtt_status == PANEL_HM_LIVE && state.http_status == PANEL_HM_UNAVAILABLE);
    panel_heishamon_http_result(true, 104);
    receive("LWT", "Offline", 105);
    panel_heishamon_snapshot(105, &state);
    assert(state.mqtt_status == PANEL_HM_OFFLINE && state.http_status == PANEL_HM_LIVE);
    bool wanted[PANEL_HM_PARAMETER_COUNT];
    uint64_t ticket = panel_heishamon_http_plan(106, true, wanted);
    panel_hm_http_update_t value = {.parameter = PANEL_HM_FLOW_TEMP, .length = 2, .payload = "33"};
    assert(panel_heishamon_http_apply(&value, 1, ticket, 107));
    panel_heishamon_snapshot(107, &state);
    assert(state.status == PANEL_HM_LIVE && state.mqtt_status == PANEL_HM_OFFLINE);
    receive("main/Main_Outlet_Temp", "99", 108);
    panel_heishamon_snapshot(108, &state);
    assert(state.fields[PANEL_HM_FLOW_TEMP].value == 33); // HTTP cannot clear MQTT Offline.
    receive("LWT", "Online", 109);
    panel_heishamon_snapshot(109, &state);
    assert(state.mqtt_status == PANEL_HM_WAITING && state.status == PANEL_HM_LIVE);
    receive("main/Main_Outlet_Temp", "34", 110);
    panel_heishamon_transport_lost();
    panel_heishamon_snapshot(111, &state);
    assert(state.mqtt_status == PANEL_HM_UNAVAILABLE && state.http_status == PANEL_HM_LIVE);
    receive("main/Main_Outlet_Temp", "35", 10105);
    panel_heishamon_snapshot(10105, &state);
    assert(state.mqtt_status == PANEL_HM_LIVE && state.http_status == PANEL_HM_STALE);
    panel_heishamon_clear_http();
    panel_heishamon_snapshot(10106, &state);
    assert(state.mqtt_status == PANEL_HM_LIVE && state.http_status == PANEL_HM_WAITING);
}

static void *writer(void *arg)
{
    (void)arg;
    for (int i = 0; i < 10000; ++i) receive("main/Main_Outlet_Temp", i % 2 ? "bad" : "32", 100);
    return NULL;
}
static void test_concurrent(void)
{
    reset(); pthread_t thread; assert(pthread_create(&thread, NULL, writer, NULL) == 0);
    for (int i = 0; i < 10000; ++i) {
        panel_heishamon_snapshot(100, &state);
        assert(!state.fields[PANEL_HM_FLOW_TEMP].known || state.fields[PANEL_HM_FLOW_TEMP].value == 32);
    }
    assert(pthread_join(thread, NULL) == 0);
}
static void test_room_sensors(void)
{
    reset();
    const char *topic = "sensors/living_room/temperature";
    panel_room_snapshot_t room;
    assert(!panel_room_select("sensors/+/temperature"));
    assert(!panel_room_topic_valid("sensors/a/b/temperature"));
    assert(!panel_room_topic_valid("sensors//temperature"));
    assert(!panel_room_topic_valid("sensors/a/temperature\n"));
    assert(panel_room_select(topic));
    panel_room_snapshot(100, &room);
    assert(!room.temperature.known && room.count == 0);
    assert(panel_heishamon_receive(topic, "19.6", 4, 100));
    panel_room_snapshot(100, &room);
    assert(room.count == 1 && room.temperature.known && fabsf(room.temperature.value - 19.6f) < .001f);
    panel_heishamon_snapshot(100, &state);
    assert(state.mqtt_status == PANEL_HM_WAITING); // Room data cannot make pump feedback live.
    receive("LWT", "Offline", 101);
    panel_room_snapshot(101, &room);
    assert(room.temperature.known); // Independent publisher.
    assert(panel_heishamon_receive(topic, "NaN", 3, 102));
    panel_room_snapshot(102, &room); assert(!room.temperature.known);
    assert(panel_heishamon_receive(topic, "19\0x", 4, 103));
    panel_room_snapshot(103, &room); assert(!room.temperature.known);
    assert(panel_heishamon_receive(topic, "61", 2, 104));
    panel_room_snapshot(104, &room); assert(!room.temperature.known);
    assert(panel_heishamon_receive(topic, "20.2", 4, 105));
    panel_room_snapshot(UINT64_C(86400000), &room); assert(room.temperature.known && fabsf(room.temperature.value - 20.2f) < .001f);
    assert(panel_room_select(""));
    panel_room_snapshot(105, &room); assert(!room.temperature.known);
    assert(panel_room_select(topic));
    panel_room_snapshot(105, &room); assert(room.temperature.known);
    panel_heishamon_transport_lost();
    panel_room_snapshot(106, &room); assert(!room.temperature.known);
    assert(panel_heishamon_receive(topic, "21", 2, 107));
    panel_room_snapshot(107, &room); assert(room.temperature.known);
    for (unsigned i = 0; i < PANEL_ROOM_SENSOR_MAX + 3; ++i) {
        char other[80]; snprintf(other, sizeof(other), "sensors/room%u/temperature", i);
        assert(panel_heishamon_receive(other, "18", 2, 108));
    }
    panel_room_snapshot(108, &room); assert(room.count == PANEL_ROOM_SENSOR_MAX);
    assert(panel_room_select("sensors/overflow/temperature"));
    assert(panel_heishamon_receive("sensors/overflow/temperature", "22", 2, 109));
    panel_room_snapshot(109, &room); assert(room.temperature.known && room.temperature.value == 22);
    assert(panel_room_select(""));
}

static void test_target_topics(void)
{
    const char *topic = "sensors/living_room/target_temperature";
    panel_room_snapshot_t target;
    assert(panel_target_topic_valid(topic));
    assert(!panel_room_topic_valid(topic));
    assert(!panel_target_topic_valid("sensors/living_room/temperature"));
    assert(!panel_target_topic_valid("thermostat/living_room/target_temperature"));
    assert(!panel_target_topic_valid("sensors/+/target_temperature"));
    assert(!panel_target_topic_valid("sensors/a/b/target_temperature"));
    assert(!panel_target_topic_valid("sensors//target_temperature"));
    assert(panel_heishamon_receive(topic, "21.6", 4, 100));
    assert(panel_target_select(topic));
    panel_target_snapshot(&target);
    assert(target.count == 1 && target.temperature.known && fabsf(target.temperature.value - 21.6f) < .001f);
    panel_room_history_t history;
    panel_room_history_snapshot(100, &history);
    assert(history.target.known && history.target.value == target.temperature.value);
    assert(panel_heishamon_receive("sensors/other/target_temperature", "25", 2, 101));
    panel_target_snapshot(&target);
    assert(fabsf(target.temperature.value - 21.6f) < .001f);
    const char *invalid[] = {"NaN", "36", "4", "21.65", "35.00000000001", "21 C", ""};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        assert(panel_heishamon_receive(topic, invalid[i], strlen(invalid[i]), 102 + i));
        panel_target_snapshot(&target); assert(!target.temperature.known);
    }
    assert(panel_heishamon_receive(topic, "21\0x", 4, 110));
    panel_target_snapshot(&target); assert(!target.temperature.known);
    panel_target_apply(205, true);
    panel_target_snapshot(&target); assert(target.temperature.known && target.temperature.value == 20.5f);
    assert(panel_heishamon_receive(topic, "22", 2, 111));
    panel_target_snapshot(&target); assert(target.temperature.value == 22);
    assert(panel_target_select("sensors/other/target_temperature"));
    panel_target_snapshot(&target); assert(target.temperature.value == 25);
    panel_heishamon_transport_lost();
    panel_target_snapshot(&target); assert(target.temperature.known && target.temperature.value == 25);
    assert(panel_target_select(""));
}

static void test_room_control_input(void)
{
    panel_room_control_input_t input;
    panel_room_select("");
    panel_target_select("");
    panel_target_restore_local(0, false);
    panel_room_control_input(&input);
    assert(!input.temperature.known && !input.target.known);
    panel_target_restore_local(205, true);
    panel_room_select("sensors/control/temperature");
    panel_heishamon_receive("sensors/control/temperature", "20.6", 4, 200);
    panel_room_control_input(&input);
    assert(input.temperature.known && input.temperature.value > input.target.value);
    assert(input.target.known && input.target.value == 20.5f);
    uint64_t configuration = input.configuration_revision;
    panel_heishamon_receive("sensors/control/temperature", "19.9", 4, 201);
    panel_room_control_input(&input);
    assert(input.configuration_revision == configuration); // Same sensor; demand may change.
    panel_target_select("sensors/control/target_temperature");
    panel_room_control_input(&input);
    assert(!input.target.known); // No fallback from an unknown selected target.
    panel_heishamon_receive("sensors/control/target_temperature", "21", 2, 202);
    panel_room_control_input(&input);
    assert(input.target.known && input.target.value == 21);
    panel_target_restore_local(190, true);
    panel_room_control_input(&input);
    assert(input.target.value == 21); // Loading preferences cannot replace MQTT feedback.
    panel_target_apply(195, true);
    panel_room_control_input(&input);
    assert(input.target.value == 19.5f);
    panel_heishamon_receive("sensors/control/target_temperature", "bad", 3, 203);
    panel_room_control_input(&input);
    assert(!input.target.known);
    panel_target_select("");
    panel_room_control_input(&input);
    assert(input.target.known && input.target.value == 19.5f);
    panel_room_select("");
    panel_room_control_input(&input);
    assert(!input.temperature.known);
    panel_target_restore_local(0, false);
}

static void test_target_publication(void)
{
    const char *selected = "sensors/publication/target_temperature";
    char topic[PANEL_ROOM_TOPIC_MAX + 1];
    int tenths;
    panel_target_select(selected);
    panel_target_restore_local(200, true);
    assert(!panel_target_publication(topic, &tenths, false));
    panel_heishamon_receive(selected, "21", 2, 1000);
    assert(!panel_target_publication(topic, &tenths, false));
    panel_target_apply(215, true);
    panel_target_apply(220, true);
    assert(panel_target_publication(topic, &tenths, false));
    assert(!strcmp(topic, selected) && tenths == 220);
    panel_target_published(topic, 215);
    assert(panel_target_publication(topic, &tenths, false) && tenths == 220);
    panel_target_published(topic, tenths);
    assert(!panel_target_publication(topic, &tenths, false));
    panel_target_select("");
    panel_target_select(selected);
    panel_room_snapshot_t state;
    panel_target_snapshot(&state);
    assert(state.temperature.known && state.temperature.value == 22);
    panel_target_apply(225, true);
    panel_heishamon_receive(selected, "23", 2, 1001);
    assert(!panel_target_publication(topic, &tenths, false));
    panel_target_apply(235, true);
    panel_target_select("sensors/other/target_temperature");
    assert(!panel_target_publication(topic, &tenths, false));
    panel_target_select(selected);
    panel_target_apply(245, true);
    panel_heishamon_transport_lost();
    panel_heishamon_transport_lost();
    assert(panel_heishamon_receive_mqtt(selected, "20", 2, 1002, true));
    assert(panel_target_publication(topic, &tenths, false) && tenths == 245);
    panel_target_published(topic, tenths);
    assert(panel_heishamon_receive_mqtt(selected, "20", 2, 1003, true));
    panel_target_snapshot(&state);
    assert(state.temperature.known && state.temperature.value == 24.5f);
    assert(!panel_target_publication(topic, &tenths, false));
    assert(panel_heishamon_receive(selected, "22", 2, 1004));
    panel_target_snapshot(&state);
    assert(state.temperature.value == 22);
    panel_heishamon_transport_lost();
    assert(panel_heishamon_receive_mqtt(selected, "21", 2, 1005, true));
    panel_target_snapshot(&state);
    assert(state.temperature.value == 21);
    panel_target_select("");
    panel_target_apply(250, true);
    assert(!panel_target_publication(topic, &tenths, false));
}

static void test_shared_prevention(void)
{
    reset();
    const char *topic = "heisha_panel/panasonic_heat_pump/prevent_tank_heating";
    bool enabled, publish;
    panel_prevention_set(false, false);
    assert(panel_prevention_get(&enabled, &publish, false) && !enabled && !publish);
    panel_heishamon_receive_mqtt(topic, "1", 1, 100, true);
    assert(panel_prevention_get(&enabled, &publish, true) && enabled && !publish);
    panel_heishamon_transport_lost();
    panel_prevention_set(false, true);
    panel_heishamon_receive_mqtt(topic, "1", 1, 101, true);
    assert(panel_prevention_get(&enabled, &publish, false) && !enabled && publish);
    panel_prevention_published(false);
    panel_heishamon_receive_mqtt(topic, "1", 1, 102, true);
    panel_heishamon_receive(topic, "10", 2, 103);
    assert(panel_prevention_get(&enabled, &publish, true) && !enabled && !publish);
    panel_heishamon_receive(topic, "1", 1, 104);
    assert(panel_prevention_get(&enabled, &publish, true) && enabled && !publish);
    panel_heishamon_transport_lost();
    assert(panel_prevention_get(&enabled, &publish, true) && enabled && publish);
}

static void test_topic_visibility(bool target)
{
    const char *suffix = target ? "target_temperature" : "temperature";
    bool (*select_topic)(const char *) = target ? panel_target_select : panel_room_select;
    assert(select_topic(""));
    const uint64_t start = 86400000;
    char topic[80];
    for (unsigned i = 0; i < PANEL_ROOM_SENSOR_MAX; ++i) {
        snprintf(topic, sizeof(topic), "sensors/fresh%u/%s", i, suffix);
        assert(panel_heishamon_receive(topic, "20", 2, start));
    }
    assert(select_topic(topic));
    panel_room_snapshot_t view;
    if (target) panel_target_snapshot(&view);
    else panel_room_snapshot(start, &view);
    assert(view.count == PANEL_ROOM_SENSOR_MAX);
    for (size_t i = 0; i < view.count; ++i) {
        assert(panel_room_topic_visible(&view, i, start + 900000));
        assert(panel_room_topic_visible(&view, i, start + 900001) == !strcmp(view.sensors[i].topic, topic));
    }
    char next[80];
    snprintf(next, sizeof(next), "sensors/new/%s", suffix);
    assert(panel_heishamon_receive(next, "21", 2, start + 900001));
    assert(select_topic(""));
    if (target) panel_target_snapshot(&view);
    else panel_room_snapshot(start + 900001, &view);
    size_t visible = 0;
    for (size_t i = 0; i < view.count; ++i) {
        if (!panel_room_topic_visible(&view, i, start + 900001)) continue;
        assert(!strcmp(view.sensors[i].topic, next));
        ++visible;
    }
    assert(visible == 1);
    assert(panel_heishamon_receive(topic, "20", 2, start + 900002));
    if (target) panel_target_snapshot(&view);
    else panel_room_snapshot(start + 900002, &view);
    size_t index = 0;
    while (index < view.count && strcmp(view.sensors[index].topic, topic)) ++index;
    assert(panel_room_topic_visible(&view, index, start + 900002));
}

static void test_only_live_feedback_confirms_commands(void)
{
    reset();
    const panel_hm_field_t fields[] = {
        PANEL_HM_MODE, PANEL_HM_POWER_STATE, PANEL_HM_ZONE_REQUEST, PANEL_HM_TANK_TARGET,
        PANEL_HM_POWERFUL, PANEL_HM_QUIET, PANEL_HM_HEATING_CONTROL
    };
    for (size_t i = 0; i < sizeof(fields)/sizeof(fields[0]); ++i) {
        panel_hm_field_t field = fields[i];
        char topic[160];
        snprintf(topic, sizeof(topic), "panasonic_heat_pump/%s", panel_heishamon_definition(field)->topic);
        int expected = field == PANEL_HM_TANK_TARGET ? 50 : 1;
        const char *text = expected == 50 ? "50" : "1";
        bool matches;
        assert(panel_heishamon_receive_mqtt(topic, text, strlen(text), 1000, true));
        assert(!panel_heishamon_mqtt_revision(field, expected, &matches) && matches);
        assert(panel_heishamon_receive(topic, text, strlen(text), 1001));
        assert(panel_heishamon_mqtt_revision(field, expected, &matches) && matches);
    }
}

static void test_sterilization_reconnect(void)
{
    reset();
    receive("main/Sterilization_State", "1", 100);
    panel_heishamon_transport_lost();
    assert(panel_heishamon_receive_mqtt("panasonic_heat_pump/main/Sterilization_State", "0", 1, 120, true));
    panel_heishamon_snapshot(120, &state);
    assert(!state.fields[PANEL_HM_STERILIZATION].known);
    bool wanted[PANEL_HM_PARAMETER_COUNT];
    uint64_t ticket = panel_heishamon_http_plan(130, false, wanted);
    assert(wanted[PANEL_HM_STERILIZATION]);
    panel_hm_http_update_t off = {.parameter = PANEL_HM_STERILIZATION, .length = 1, .payload = "0"};
    assert(panel_heishamon_http_apply(&off, 1, ticket, 140));
    panel_heishamon_snapshot(140, &state);
    assert(state.fields[PANEL_HM_STERILIZATION].known && !state.fields[PANEL_HM_STERILIZATION].value);
    assert(!state.live_mqtt_feedback);
}

static void test_fault_first_seen(void)
{
    reset();
    const char *key = "heisha_panel/panasonic_heat_pump/fault_since";
    const char *topic = "panasonic_heat_pump/main/Error";
    char value[16];
    assert(panel_heishamon_receive_mqtt(key, "H76,1750000000", 14, 100, true));
    assert(panel_heishamon_receive_mqtt(topic, "H76", 3, 110, true));
    panel_heishamon_snapshot(110, &state);
    assert(state.error_replay && !state.fault_id && !panel_fault_sync(110, 1800000000000ULL, value));
    bool wanted[PANEL_HM_PARAMETER_COUNT];
    panel_heishamon_http_plan(120, false, wanted);
    assert(wanted[PANEL_HM_ERROR_PARAMETER]);
    receive("main/Error", "H76", 200);
    assert(!panel_fault_sync(200, 0, value));
    assert(panel_fault_sync(1200, 1800000000000ULL, value) && !strcmp(value, "H76,1750000000"));
    panel_heishamon_snapshot(1200, &state);
    uint64_t id = state.fault_id;
    assert(id && state.fault_since_utc == 1750000000);
    receive("main/Error", "H76", 1500);
    assert(panel_heishamon_receive_mqtt(topic, "No error", 8, 1600, true));
    panel_heishamon_snapshot(1600, &state);
    assert(state.fault_id == id);
    receive("LWT", "Offline", 2000);
    assert(!panel_fault_sync(2000, 1800000001000ULL, value));
    receive("LWT", "Online", 2100);
    receive("main/Error", "H76", 2200);
    panel_heishamon_snapshot(2200, &state);
    assert(state.fault_id == id && state.fault_since_utc == 1750000000);
    receive("main/Error", "No error", 2300);
    assert(panel_fault_sync(2300, 1800000002000ULL, value) && !*value);
    receive("main/Error", "H76", 3000);
    assert(panel_heishamon_receive_mqtt(key, "H76,1750000000", 14, 3100, true));
    assert(panel_fault_sync(5000, 1800000005000ULL, value) && !strcmp(value, "H76,1800000003"));
    panel_heishamon_snapshot(5000, &state);
    assert(state.fault_id && state.fault_id != id);
    receive("main/Error", "F12", 6000);
    assert(panel_fault_sync(6000, 1800000006000ULL, value) && !strcmp(value, "F12,1800000006"));
}

int main(void)
{
    test_sterilization_reconnect();
    test_fault_first_seen();
    test_only_live_feedback_confirms_commands();
    test_shared_prevention();
    test_validation(); test_freshness(); test_cop(); test_counters_and_sensors(); test_real_power_profile();
    test_http_recovery(); test_zone_refresh_before_expiry(); test_http_missing_availability_race(); test_http_power_cycle_race(); test_independent_connections(); test_concurrent(); test_room_sensors(); test_target_topics(); test_room_control_input(); test_target_publication();
    test_topic_visibility(false);
    test_topic_visibility(true);
    puts("HeishaMon parsing, expiry, COP, HTTP recovery, and concurrent access passed.");
    return 0;
}

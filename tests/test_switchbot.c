#include "panel_heishamon.h"
#include "panel_time.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static const uint8_t mac[6] = {0xff,0xee,0xdd,0xcc,0xbb,0xaa};
static const uint8_t other[6] = {6,5,4,3,2,1};
static const char topic[] = "sensors/switchbot_AABBCCDDEEFF/temperature";
static int sent;
static bool publish(const char *name, const char *value)
{
    assert(!strcmp(name, topic) && !strcmp(value, "22.2"));
    return ++sent > 1;
}

int main(void)
{
    uint64_t now = panel_now_ms();
    assert(panel_heishamon_configure("test", 360000));
    assert(panel_room_select(topic));
    uint8_t report[] = {2,1,6, 15,0xff,0x69,9,0xaa,0xbb,0xcc,0xdd,0xee,0xff,0x36,3,2,0x96,55,0,
                        6,0x16,0x3d,0xfd,'i',0,92};
    uint8_t legacy[] = {9,0x16,0,0x0d,'I',0,0x80|83,0x43,5,0x80|67};
    panel_room_snapshot_t room;
    for (size_t n = 0; n < sizeof(report); ++n)
        assert(!panel_switchbot_report(mac, -58, report, n, now));
    report[23] = 'w';
    assert(!panel_switchbot_report(mac, -58, report, sizeof(report), now));
    report[23] = 'i';
    report[15] = 15;
    assert(!panel_switchbot_report(mac, -58, report, sizeof(report), now));
    report[15] = 2;
    report[25] = 101;
    assert(!panel_switchbot_report(mac, -58, report, sizeof(report), now));
    report[25] = 92;
    panel_room_snapshot(now, &room);
    assert(!room.count && !room.temperature.known);
    assert(panel_switchbot_report(mac, -58, report, sizeof(report), now));
    panel_room_snapshot(now, &room);
    assert(room.count == 1 && room.temperature.known && fabsf(room.temperature.value - 22.2f) < .001f);
    assert(room.sensors[0].meter.humidity == 55 && room.sensors[0].meter.battery == 92);
    assert(room.sensors[0].meter.rssi == -58);
    panel_room_control_input_t control;
    panel_room_control_input(&control);
    assert(control.temperature.known && !control.powerful_edit);
    panel_room_meter_publish(now, publish);
    assert(sent == 0);
    panel_meter_sharing_t sharing = {.ids = {"AABBCCDDEEFF"}, .count = 1};
    panel_room_set_meter_sharing(&sharing);
    panel_room_meter_publish(now, publish);
    panel_room_meter_publish(now + 100, publish);
    panel_room_meter_publish(now + 101, publish);
    assert(sent == 2);
    assert(panel_heishamon_receive_mqtt(topic, "10", 2, now + 300, false));
    panel_room_snapshot(now + 300, &room);
    assert(room.temperature.updated_ms == now);
    assert(panel_heishamon_receive_mqtt(topic, "18.5", 4, now + 11000, false));
    panel_room_snapshot(now + 11000, &room);
    panel_room_control_input(&control);
    assert(room.sensors[0].local_meter && room.sensors[0].temperature.value == 18.5f);
    assert(control.temperature.known && control.temperature.value == 18.5f);
    panel_heishamon_transport_lost();
    panel_room_snapshot(now + 11001, &room);
    assert(room.temperature.known && room.temperature.updated_ms == now);
    assert(fabsf(room.temperature.value - 22.2f) < .001f);
    panel_room_snapshot(now + 60000, &room);
    assert(!room.temperature.known && !room.sensors[0].local_meter);
    panel_room_control_input(&control);
    assert(!control.temperature.known);
    assert(panel_heishamon_receive_mqtt(topic, "19", 2, now + 61000, true));
    panel_room_snapshot(now + 61000, &room);
    assert(room.temperature.known && room.temperature.value == 19);
    panel_room_control_input(&control);
    assert(!control.temperature.known);
    assert(panel_room_select("") && panel_room_select(topic));
    panel_room_snapshot(now + 61000, &room);
    assert(room.temperature.known && room.temperature.value == 19);
    panel_target_apply(230, true);
    panel_room_control_input(&control);
    assert(!control.temperature.known && !control.powerful_edit);
    panel_room_meter_publish(now + 61000, publish);
    assert(sent == 2);
    assert(panel_heishamon_receive_mqtt(topic, "23", 2, now + 61000, false));
    assert(panel_heishamon_receive_mqtt(topic, "10", 2, now + 61001, true));
    panel_room_control_input(&control);
    assert(control.temperature.known && control.temperature.value == 23);
    panel_room_snapshot(now + 61000, &room);
    assert(room.temperature.known && room.temperature.value == 23);
    panel_room_meter_publish(now + 61000, publish);
    assert(sent == 2);
    panel_heishamon_transport_lost();
    assert(!panel_switchbot_report(mac, -50, report, 19, now + 62000));
    assert(!panel_switchbot_report(other, -50, report + 19, 7, now + 62001));
    assert(panel_switchbot_report(mac, -50, report + 19, 7, now + 62002));
    assert(panel_switchbot_report(other, -50, legacy, sizeof(legacy), now + 62003));
    panel_room_snapshot(now + 62003, &room);
    assert(room.count == 2 && room.sensors[1].meter.tenths == -53 && room.sensors[1].meter.humidity == 67);
    assert(room.sensors[1].meter.battery == 83 && room.sensors[0].meter.tenths == 222);
    panel_room_meter_publish(now + 62004, publish);
    assert(sent == 3); /* The second meter stays private. */
    /* A complete report takes precedence over an older unpaired fragment. */
    assert(!panel_switchbot_report(other, -50, report, 19, now + 62005));
    assert(panel_switchbot_report(other, -50, legacy, sizeof(legacy), now + 62006));
    panel_room_snapshot(now + 62006, &room);
    assert(room.sensors[1].meter.tenths == -53 && room.sensors[1].meter.humidity == 67);
    sharing.count = 0;
    panel_room_set_meter_sharing(&sharing);
    assert(panel_switchbot_report(mac, -50, report, sizeof(report), now + 74000));
    panel_room_meter_publish(now + 74000, publish);
    assert(sent == 3);
    /* Fill both discovery quotas before a saved publisher comes back in range. */
    now += 150000;
    char name[80];
    for (unsigned i = 0; i < PANEL_ROOM_SENSOR_MAX; ++i) {
        snprintf(name, sizeof(name), "sensors/room%u/temperature", i);
        assert(panel_heishamon_receive(name, "20", 2, now));
        snprintf(name, sizeof(name), "sensors/switchbot_%012X/temperature", i);
        assert(panel_heishamon_receive(name, "19", 2, now));
    }
    panel_room_snapshot(now, &room);
    assert(room.count == PANEL_ROOM_DISCOVERY_MAX);
    for (size_t i = 0; i < room.count; ++i) assert(strcmp(room.sensors[i].topic, topic));
    sharing.count = 1;
    panel_room_set_meter_sharing(&sharing);
    assert(panel_room_select("sensors/room0/temperature"));
    assert(panel_switchbot_report(mac, -50, report, sizeof(report), now + 1));
    panel_room_meter_publish(now + 1, publish);
    panel_room_snapshot(now + 1, &room);
    assert(sent == 4 && room.count == PANEL_ROOM_DISCOVERY_MAX);
    assert(room.temperature.known && room.temperature.value == 20);
    panel_heishamon_transport_lost();
    assert(panel_room_select(topic));
    now += 70000;
    assert(panel_heishamon_receive_mqtt(topic, "19.5", 4, now, true));
    assert(panel_heishamon_receive_mqtt(topic, "18.5", 4, now + 59999, true));
    panel_room_snapshot(now + 59999, &room);
    assert(room.temperature.known && room.temperature.value == 19.5f);
    panel_room_history_t history;
    panel_room_history_snapshot(now + 59999, &history);
    assert(!history.local_meter && !history.temperature.known);
    panel_room_snapshot(now + 60000, &room);
    assert(!room.temperature.known);
    panel_heishamon_transport_lost();
    assert(panel_heishamon_receive_mqtt(topic, "20", 2, now + 60001, true));
    panel_room_snapshot(now + 60001, &room);
    assert(room.temperature.known && room.temperature.value == 20);
    assert(panel_room_meter_receive(topic, &(panel_meter_t){217, 46, 88, -63}, now + 60002));
    assert(panel_heishamon_receive_mqtt(topic, "10", 2, now + 71000, true));
    panel_room_control_input(&control);
    assert(control.temperature.known && fabsf(control.temperature.value - 21.7f) < .001f);
    panel_room_history_snapshot(now + 71000, &history);
    assert(history.local_meter && history.meter.humidity == 46 && history.meter.rssi == -63);
    assert(history.temperature.known && history.target.known && history.target.value == 23);
    // A weak meter may only deliver the manufacturer advertisement.
    uint8_t adv[] = {2,1,6, 14,0xff,0x69,9,0xaa,0xbb,0xcc,0xdd,0xee,0xff,0x53,0x0f,0,0x93,50};
    now += 80000;
    panel_room_set_meter_sharing(NULL);
    assert(panel_room_select(""));
    assert(!panel_switchbot_report(mac, -89, adv, sizeof(adv), now));
    assert(panel_room_select(topic));
    assert(!panel_switchbot_report(other, -89, adv, sizeof(adv), now));
    adv[7] ^= 1;
    assert(!panel_switchbot_report(mac, -89, adv, sizeof(adv), now));
    adv[7] ^= 1;
    assert(panel_switchbot_report(mac, -89, adv, sizeof(adv), now));
    panel_room_snapshot(now, &room);
    assert(room.temperature.known && room.temperature.value == 19);
    for (size_t i = 0; i < room.count; ++i)
        if (!strcmp(room.sensors[i].topic, topic))
            assert(room.sensors[i].meter.battery == PANEL_BATTERY_UNKNOWN);
    assert(!panel_switchbot_report(mac, -89, report + 19, 7, now + 2001));
    panel_room_snapshot(now + 60000, &room);
    assert(!room.temperature.known);
    panel_room_history_snapshot(now + 60000, &history);
    assert(!history.local_meter && !history.temperature.known);
    puts("SwitchBot Meter Plus decoding, sensor identity, control freshness and MQTT forwarding passed.");
}

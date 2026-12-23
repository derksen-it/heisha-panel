#!/usr/bin/env python3
"""Independent tank hysteresis and explicit function switches; no real pump writes."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HARNESS = r'''
#define _POSIX_C_SOURCE 200809L
#include "panel_control.h"
#include "panel_room.h"
#include "panel_heishamon.h"
#include "panel_mqtt_broker.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
extern bool panel_master_test_allowed;
extern uint64_t panel_master_test_generation;
static uint64_t now_ms = 100;
static struct { char command[64]; int value; uint64_t deadline, session; } sent[64];
static int sends, publications, confirmed;
int heisha_test_clock(clockid_t clock, struct timespec *time) {
    (void)clock; time->tv_sec = now_ms / 1000; time->tv_nsec = now_ms % 1000 * 1000000; return 0;
}
bool panel_mqtt_broker_publish_command(const char *topic, const char *payload, uint64_t deadline, uint64_t session) {
    assert(deadline > now_ms && sends < 64);
    sent[sends].deadline = deadline;
    sent[sends].session = session;
    const char *command = strrchr(topic, '/'); assert(command);
    snprintf(sent[sends].command, sizeof(sent[sends].command), "%s", command + 1);
    sent[sends++].value = atoi(payload); return true;
}
bool panel_mqtt_broker_publish_owned_command(const char *topic, const char *payload, uint64_t deadline, uint64_t session) {
    assert(panel_master_test_allowed); return panel_mqtt_broker_publish_command(topic, payload, deadline, session);
}
bool panel_mqtt_broker_publish_tank_function_command(const char *topic, const char *payload, uint64_t deadline, uint64_t session) {
    return panel_mqtt_broker_publish_command(topic, payload, deadline, session);
}
static int target_attempts, last_target;
bool panel_mqtt_broker_publish_target(const char *topic, int tenths) {
    assert(!strcmp(topic, "sensors/room/target_temperature"));
    last_target = tenths;
    return ++target_attempts > 1;
}
bool panel_mqtt_broker_publish_prevention(bool enabled) { (void)enabled; return true; }
bool panel_mqtt_broker_publish_tank_goal(int value) { assert(value >= 40 && value <= 75); ++publications; return true; }
static void feedback(const char *name, const char *value) {
    char topic[128]; snprintf(topic, sizeof(topic), "pump/main/%s", name);
    assert(panel_heishamon_receive(topic, value, strlen(value), now_ms));
}
static void tick(void) { panel_control_broker_tick(); }
static void expect(int index, const char *name, int value) {
    if (!(index < sends && !strcmp(sent[index].command, name) && sent[index].value == value)) {
        fprintf(stderr, "Expected %d %s=%d, sends=%d\n", index, name, value, sends);
        for (int i=0; i<sends; ++i) fprintf(stderr, "%d %s=%d\n", i,sent[i].command,sent[i].value);
        abort();
    }
}
static void confirm(void) {
    assert(sends > confirmed); const char *command = sent[confirmed].command;
    const char *field = !strcmp(command, "SetZ1HeatRequestTemperature") ? "Z1_Heat_Request_Temp" :
        !strcmp(command, "SetPowerfulMode") ? "Powerful_Mode_Time" :
        !strcmp(command, "SetDHWTemp") ? "DHW_Target_Temp" :
        !strcmp(command, "SetHeatpump") ? "Heatpump_State" : !strcmp(command,"SetQuietMode") ? "Quiet_Mode_Level" : "Operating_Mode_State";
    if (!strcmp(command,"SetHeatpump") || !strcmp(command,"SetOperationMode") ||
        !strcmp(command,"SetZ1HeatRequestTemperature"))
        panel_control_cv_sent(sent[confirmed].deadline, sent[confirmed].session);
    char value[8]; snprintf(value,sizeof(value),"%d",sent[confirmed++].value);
    ++now_ms; feedback(field,value); tick();
}
static panel_cv_command_snapshot_t state(void) {
    panel_cv_command_snapshot_t snapshot; panel_control_snapshot(&snapshot); return snapshot;
}
static void drain_function(void) {
    for (int i=0; i<10 && state().cv_busy; ++i) { if (sends>confirmed) confirm(); else tick(); }
    assert(!state().cv_busy);
}
static void function_case(const char *name) {
    bool tank = strstr(name,"tank") != NULL, on = strstr(name,"_on_") != NULL || !strcmp(name + strlen(name) - 3,"_on");
    int initial_mode=4, initial_power=1, mode=3, power=1;
    if (!strcmp(name,"func_cv_on")) { initial_mode=3; mode=4; }
    else if (!strcmp(name,"func_cv_off")) { mode=3; }
    else if (!strcmp(name,"func_cv_on_both_off")) { initial_mode=3; initial_power=0; mode=0; }
    else if (!strcmp(name,"func_cv_off_only")) { initial_mode=0; mode=0; power=0; }
    else if (!strcmp(name,"func_tank_off_cv")) { mode=0; }
    else if (!strcmp(name,"func_tank_on_cv")) { initial_mode=0; mode=4; }
    else if (!strcmp(name,"func_tank_off_only")) { initial_mode=3; mode=3; power=0; }
    else if (!strcmp(name,"func_tank_on_both_off")) { initial_mode=0; initial_power=0; mode=3; }
    else if (!strcmp(name,"func_tank_on_cool")) { initial_mode=1; mode=5; }
    else if (!strcmp(name,"func_tank_off_cool")) { initial_mode=5; mode=1; }
    else if (!strcmp(name,"func_tank_on_auto")) { initial_mode=2; mode=6; }
    else if (!strcmp(name,"func_tank_off_auto")) { initial_mode=8; mode=2; }
    else if (!strcmp(name,"func_follower_tank_off")) { tank=true; on=false; mode=0; panel_master_test_allowed=false; }
    else if (!strcmp(name,"func_follower_cv_on")) { panel_master_test_allowed=false; assert(!panel_control_set_function(false,true)); return; }
    char value[8]; snprintf(value,sizeof(value),"%d",initial_mode); feedback("Operating_Mode_State",value);
    snprintf(value,sizeof(value),"%d",initial_power); feedback("Heatpump_State",value);
    assert(panel_control_set_function(tank,on)); tick(); drain_function();
    panel_hm_snapshot_t model; panel_heishamon_snapshot(now_ms,&model);
    assert(model.fields[PANEL_HM_MODE].value == mode && model.fields[PANEL_HM_POWER_STATE].value == power);
    for(int i=0;i<sends;++i) assert(strcmp(sent[i].command,"SetDHWTemp"));
}
static void room_reading(const char *text) {
    assert(panel_heishamon_receive("sensors/room/temperature", text, strlen(text), now_ms));
}
static const uint64_t up_wait = 30 * 60000, down_wait = 15 * 60000, warmup = 30 * 60000;
static void curve_case(const char *name) {
    const char *shift = "SetZ1HeatRequestTemperature";
    feedback("Operating_Mode_State", "4");
    feedback("Heating_Mode", "0");
    feedback("Z1_Heat_Request_Temp", "0");
    feedback("Compressor_Freq", "39");
    panel_target_restore_local(200, true);
    assert(panel_room_select("sensors/room/temperature"));
    room_reading("19.9");
    panel_room_set_curve_auto(true);
    tick(); assert(!sends && !panel_control_adjust_curve(1));
    if (!strncmp(name, "curve_cold_", 11)) {
        const uint64_t interval = 5 * 60000;
        panel_hm_snapshot_t view;
        feedback("Z1_Heat_Request_Temp","2");
        if (!strcmp(name,"curve_cold_start")) {
            feedback("Heatpump_State","0"); feedback("Heatpump_State","1");
        } else if (!strcmp(name,"curve_cold_min")) feedback("Z1_Heat_Request_Temp","-5");
        else if (!strcmp(name,"curve_cold_max")) feedback("Z1_Heat_Request_Temp","5");
        room_reading("19.501"); tick(); assert(!sends);
        room_reading("19.5"); tick();
        if (!strcmp(name,"curve_cold_max")) {
            assert(!sends);
            room_reading("19.8"); now_ms+=interval; tick(); assert(!sends);
            return;
        }
        expect(0,shift,5);
        panel_heishamon_snapshot(now_ms,&view);
        if (!strcmp(name,"curve_cold_cancel")) {
            room_reading("19.51"); assert(!panel_control_validate_zone_request(&view,5));
            room_reading("19.9"); now_ms+=interval; tick(); assert(sends==1);
            return;
        }
        assert(panel_control_validate_zone_request(&view,5));
        if (!strcmp(name,"curve_cold_late") || !strcmp(name,"curve_cold_slow")) {
            panel_control_cv_sent(sent[0].deadline, sent[0].session);
            room_reading("19.7"); now_ms+=1000; tick(); assert(sends==1);
            // The feedback can arrive after the retry timer, on the next full report.
            if (!strcmp(name,"curve_cold_slow")) { now_ms+=31000; tick(); assert(sends==1); }
            feedback("Z1_Heat_Request_Temp","5"); tick();
            room_reading("19.8"); tick(); expect(1,shift,4); return;
        }
        if (!strcmp(name,"curve_cold_rearm")) {
            panel_control_cv_sent(sent[0].deadline, sent[0].session);
            now_ms+=16000; room_reading("19.65"); tick();
            feedback("Z1_Heat_Request_Temp","2"); tick();
            room_reading("19.5"); tick(); expect(1,shift,5);
            return;
        }
        if (!strcmp(name,"curve_cold_retry")) {
            for (int i=0; i<3; ++i) {
                expect(i,shift,5); panel_control_cv_sent(sent[i].deadline,sent[i].session);
                now_ms+=16000; tick(); now_ms+=13999; tick(); assert(sends==i+1);
                ++now_ms; tick();
            }
            assert(sends==3);
            room_reading("19.8"); tick(); assert(sends==3);
            return;
        }
        confirm();
        room_reading("19.799"); now_ms+=1000; tick(); assert(sends==1);
        if (!strcmp(name,"curve_cold_brake")) {
            room_reading("20.2"); tick(); expect(1,shift,-5); confirm();
            room_reading("20"); tick(); expect(2,shift,4); confirm();
            now_ms+=interval; tick(); assert(sends==3); return;
        }
        room_reading("19.8"); tick(); expect(1,shift,4);
        panel_heishamon_snapshot(now_ms,&view);
        if (!strcmp(name,"curve_cold_cancel_return")) {
            room_reading("19.79"); assert(!panel_control_validate_zone_request(&view,4));
            // The dispatch check was the only observation of this dip.
            room_reading("19.8"); now_ms+=interval; tick(); assert(sends==2);
            return;
        }
        assert(panel_control_validate_zone_request(&view,4)); confirm();
        if (!strcmp(name,"curve_cold_dispatch_drop")) {
            now_ms+=interval; tick(); expect(2,shift,3);
            panel_heishamon_snapshot(now_ms,&view);
            room_reading("19.7"); assert(!panel_control_validate_zone_request(&view,3));
            room_reading("19.9"); tick(); assert(sends==3); return;
        }
        if (!strcmp(name,"curve_cold_abort")) {
            room_reading("19.799"); tick(); room_reading("19.8");
            now_ms+=up_wait-2; tick(); assert(sends==2);
            ++now_ms; tick(); expect(2,shift,5); confirm();
            tick(); assert(sends==3); return;
        }
        if (!strcmp(name,"curve_cold_new")) {
            room_reading("19.5"); tick(); expect(2,shift,5); confirm();
            room_reading("19.9"); tick(); expect(3,shift,4); confirm();
            now_ms+=interval; tick(); assert(sends==4); return;
        }
        if (!strcmp(name,"curve_cold_switch")) {
            ++panel_master_test_generation; tick();
            now_ms+=interval; tick(); assert(sends==2);
            room_reading("19.4"); tick(); expect(2,shift,5); confirm();
            room_reading("20"); tick(); expect(3,shift,4); confirm();
            now_ms+=interval; tick(); assert(sends==4); return;
        }
        if (!strcmp(name,"curve_cold_pause")) {
            feedback("Defrosting_State","1"); now_ms+=interval; tick(); assert(sends==2);
            feedback("Defrosting_State","0"); tick(); expect(2,shift,3); return;
        }
        int saved = !strcmp(name,"curve_cold_min") ? -5 : 2;
        for (int i=3; i>=saved; --i) {
            now_ms+=interval-2; tick(); assert(sends==5-i);
            ++now_ms; tick(); expect(5-i,shift,i);
            panel_heishamon_snapshot(now_ms,&view);
            assert(panel_control_validate_zone_request(&view,i)); confirm();
        }
        panel_room_control_input_t room; panel_room_control_input(&room); assert(!room.brake_saved);
        now_ms+=interval; tick(); assert(sends==6-saved);
        return;
    }
    if (!strcmp(name,"curve_return") || !strcmp(name,"curve_return_min")) {
        bool minimum = !strcmp(name,"curve_return_min");
        feedback("Z1_Heat_Request_Temp",minimum ? "-4" : "2");
        room_reading("20.2"); tick(); expect(0,shift,-5); confirm();
        now_ms += 1000; room_reading("20"); tick();
        if (!minimum) { expect(1,shift,1); confirm(); }
        int count = minimum ? 1 : 2;
        room_reading("19.9"); now_ms+=up_wait-2; tick(); assert(sends==count);
        now_ms+=2; tick(); expect(count,shift,minimum ? -4 : 2);
        return;
    }
    if (!strcmp(name,"curve_return_heat") || !strcmp(name,"curve_return_combined")) {
        bool heat = !strcmp(name,"curve_return_heat");
        const char *command = heat ? "SetHeatpump" : "SetOperationMode";
        if (heat) feedback("Operating_Mode_State","0");
        feedback("Z1_Heat_Request_Temp","-2");
        room_reading("20.2"); tick(); expect(0,shift,-5); confirm();
        room_reading("20.3"); tick(); expect(1,command,heat ? 0 : 3); confirm();
        room_reading("20.1"); tick(); assert(sends==2);
        room_reading("19.9"); tick(); expect(2,shift,-3);
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        assert(panel_control_validate_zone_request(&view,-3));
        panel_control_cv_sent(sent[2].deadline,sent[2].session);
        assert(panel_heishamon_receive_mqtt("pump/main/Z1_Heat_Request_Temp","-3",2,now_ms,true));
        tick(); assert(sends==3);
        ++confirmed; ++now_ms; feedback("Z1_Heat_Request_Temp","-3"); tick();
        tick(); expect(3,command,heat ? 1 : 4); confirm();
        panel_room_set_cv_step(true,1);
        now_ms+=warmup-1; tick(); assert(sends==4);
        ++now_ms; tick(); expect(4,shift,-2);
        return;
    }
    if (!strcmp(name,"curve_return_mismatch")) {
        room_reading("20.2"); tick(); expect(0,shift,-5); confirm();
        room_reading("20.3"); tick(); expect(1,"SetOperationMode",3); confirm();
        room_reading("20"); tick(); expect(2,shift,-1);
        panel_control_cv_sent(sent[2].deadline,sent[2].session);
        ++confirmed; ++now_ms; feedback("Z1_Heat_Request_Temp","-3");
        now_ms+=15000; tick(); tick(); assert(sends==3);
        assert(panel_heishamon_receive_mqtt("pump/main/Z1_Heat_Request_Temp","-1",2,now_ms,true));
        tick(); feedback("Z1_Heat_Request_Temp","-3"); tick(); assert(sends==3);
        now_ms+=14999; tick(); expect(3,shift,-1);
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        assert(panel_control_validate_zone_request(&view,-1)); confirm();
        tick(); expect(4,"SetOperationMode",4);
        return;
    }
    if (!strcmp(name,"curve_return_cold_override")) {
        room_reading("20.2"); tick(); expect(0,shift,-5); confirm();
        room_reading("20.3"); tick(); expect(1,"SetOperationMode",3); confirm();
        room_reading("20"); tick(); expect(2,shift,-1);
        panel_control_cv_sent(sent[2].deadline,sent[2].session);
        ++confirmed; now_ms+=16000; tick();
        // Another controller started heating before the old return was confirmed.
        feedback("Operating_Mode_State","4"); room_reading("19.4"); tick();
        expect(3,shift,5); confirm();
        panel_room_control_input_t room; panel_room_control_input(&room);
        assert(!room.brake_saved && !room.return_pending);
        room_reading("19.8"); tick(); expect(4,shift,4); return;
    }
    if (!strcmp(name,"curve_return_external")) {
        room_reading("20.2"); tick(); expect(0,shift,-5); confirm();
        room_reading("20"); tick(); expect(1,shift,-1);
        panel_control_cv_sent(sent[1].deadline,sent[1].session);
        feedback("Z1_Heat_Request_Temp","2");
        now_ms+=30001; tick(); tick(); assert(sends==2);
        panel_room_control_input_t room; panel_room_control_input(&room);
        assert(!room.brake_saved && !room.return_pending);
        return;
    }
    if (!strcmp(name,"curve_return_replay")) {
        const char *topic = "heisha_panel/pump/cv_before_brake";
        const char *invalid[] = {"200,-4,r","200,6,r","200,-5","200,1,","200,2,rX","200,","200,r","200,2.0"};
        feedback("Z1_Heat_Request_Temp","-5");
        panel_curve_wait_for_sync(true);
        panel_room_control_input_t room;
        for (size_t i=0; i<sizeof(invalid)/sizeof(*invalid); ++i) {
            assert(panel_heishamon_receive_mqtt(topic,invalid[i],strlen(invalid[i]),now_ms,true));
            panel_room_control_input(&room); assert(!room.brake_saved);
        }
        assert(panel_heishamon_receive_mqtt(topic,"200,2",5,now_ms,true));
        panel_curve_wait_for_sync(false);
        assert(panel_heishamon_receive_mqtt(topic,"",0,now_ms,true));
        room_reading("20"); tick(); expect(0,shift,1); confirm();
        return;
    }
    if (!strcmp(name,"curve_return_retry")) {
        room_reading("20.2"); tick(); expect(0,shift,-5); confirm();
        room_reading("20.3"); tick(); expect(1,"SetOperationMode",3); confirm();
        room_reading("20"); tick(); expect(2,shift,-1);
        panel_control_cv_sent(sent[2].deadline,sent[2].session);
        ++confirmed; now_ms+=15001; tick();
        now_ms+=14998; tick(); assert(sends==3);
        ++now_ms; tick(); expect(3,shift,-1); confirm();
        tick(); expect(4,"SetOperationMode",4);
        return;
    }
    if (!strcmp(name,"curve_return_reset")) {
        room_reading("20.2"); tick(); expect(0,shift,-5); confirm();
        panel_target_apply(201, true); panel_target_apply(200, true);
        room_reading("20"); tick(); assert(sends==1);
        room_reading("19.9"); tick(); now_ms+=up_wait; tick(); expect(1,shift,-4);
        return;
    }
    if (!strcmp(name,"curve_return_cancel")) {
        room_reading("20.2"); tick(); expect(0,shift,-5); confirm();
        room_reading("20"); tick(); expect(1,shift,-1);
        room_reading("20.1");
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        assert(!panel_control_validate_zone_request(&view,-1));
        feedback("Z1_Heat_Request_Temp","3");
        room_reading("20"); tick(); assert(sends==2);
        return;
    }
    if (!strcmp(name,"curve_drop_warmup")) {
        panel_room_set_cv_step(true, 1);
        feedback("Heatpump_State","0"); feedback("Heatpump_State","1");
        now_ms+=warmup-1;
        room_reading("20.1"); room_reading("20");
        ++now_ms; tick(); assert(!sends);
        room_reading("20.1"); room_reading("20"); tick(); expect(0,shift,1);
        return;
    }
    if (!strcmp(name,"curve_drop_delayed") || !strcmp(name,"curve_drop_busy")) {
        bool busy = !strcmp(name,"curve_drop_busy");
        now_ms+=up_wait-5000;
        if (busy) {
            feedback("Quiet_Mode_Level","0");
            assert(panel_control_request(PANEL_CV_QUIET,1)); tick();
            expect(0,"SetQuietMode",1);
        }
        room_reading("20.1"); room_reading("20");
        if (busy) tick();
        now_ms+=6000;
        if (busy) confirm();
        tick(); assert(sends==busy);
        now_ms+=up_wait; tick(); assert(sends==busy);
        room_reading("19.99"); tick(); expect(busy,shift,1);
        return;
    }
    if (!strcmp(name,"curve_switch_no_shift") || !strcmp(name,"curve_switch_replay")) {
        if (!strcmp(name,"curve_switch_replay"))
            assert(panel_heishamon_receive_mqtt("pump/main/Z1_Heat_Request_Temp","0",1,now_ms,true));
        else feedback("Z1_Heat_Request_Temp","bad");
        feedback("Compressor_Freq","0");
        room_reading("20.2"); tick(); assert(!sends);
        room_reading("20.3"); tick(); expect(0,"SetOperationMode",3);
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        assert(panel_control_validate_cv_switch(&view)); confirm();
        room_reading("20"); tick(); expect(1,"SetOperationMode",4);
        panel_heishamon_snapshot(now_ms,&view);
        assert(panel_control_validate_cv_switch(&view)); confirm();
        room_reading("19.9"); now_ms+=up_wait; tick(); assert(sends==2);
        feedback("Z1_Heat_Request_Temp","-3"); tick(); expect(2,shift,-2);
        return;
    }
    if (!strcmp(name,"curve_stop_busy") || !strcmp(name,"curve_brake_busy")) {
        feedback("Quiet_Mode_Level","0");
        assert(panel_control_request(PANEL_CV_QUIET,1)); tick(); expect(0,"SetQuietMode",1);
        if (!strcmp(name,"curve_stop_busy")) {
            room_reading("20.21"); tick(); expect(1,"SetOperationMode",3);
        } else {
            room_reading("20.2"); tick(); expect(1,shift,-5);
        }
        feedback("Quiet_Mode_Level","1"); tick(); assert(state().busy);
        confirmed=1; confirm(); assert(!state().busy);
        return;
    }
    if (!strcmp(name,"curve_brake_late_feedback")) {
        room_reading("20.2"); tick(); expect(0,shift,-5);
        panel_control_cv_sent(sent[0].deadline, sent[0].session);
        now_ms+=15001; tick(); assert(!state().busy);
        now_ms+=4999; feedback("Z1_Heat_Request_Temp","-5"); tick();
        now_ms+=10000; tick(); assert(sends==1);
        now_ms+=up_wait; tick(); assert(sends==1);
        return;
    }
    if (!strcmp(name,"curve_brake_retries")) {
        room_reading("20.2");
        for (int attempt=0; attempt<3; ++attempt) {
            tick(); expect(attempt,shift,-5);
            panel_control_cv_sent(sent[attempt].deadline, sent[attempt].session);
            now_ms+=15001; tick(); tick(); assert(!state().busy && sends==attempt+1);
            now_ms+=14998; room_reading("20.2"); tick(); assert(sends==attempt+1);
            ++now_ms;
        }
        tick(); now_ms+=up_wait; tick(); assert(sends==3);
        room_reading("20.1"); feedback("Z1_Heat_Request_Temp","-5"); tick();
        feedback("Z1_Heat_Request_Temp","-4"); room_reading("20.2"); tick(); expect(3,shift,-5);
        room_reading("20.3"); tick(); expect(4,"SetOperationMode",3);
        return;
    }
    if (!strcmp(name,"curve_intervals")) {
        now_ms+=60000;
        panel_room_set_cv_step(true,2);
        panel_room_set_cv_step(false,1);
        now_ms+=59999; tick(); assert(!sends);
        ++now_ms; tick(); expect(0,shift,1);
        panel_room_set_cv_step(true,3);
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        assert(!panel_control_validate_zone_request(&view,1));
        ++confirmed; // Discard the cancelled request in the fake broker.
        now_ms+=59999; tick(); assert(sends==1);
        ++now_ms; tick(); expect(1,shift,1); confirm();
        room_reading("20.1");
        now_ms+=59998; tick(); assert(sends==2);
        ++now_ms; tick(); expect(2,shift,0);
        return;
    }
    if (!strcmp(name,"curve_compressor_heat") || !strcmp(name,"curve_compressor_both")) {
        if (!strcmp(name,"curve_compressor_heat")) feedback("Operating_Mode_State","0");
        now_ms+=up_wait-1;
        feedback("Compressor_Freq","0"); feedback("Compressor_Freq","24");
        tick(); assert(!sends);
        ++now_ms; tick(); expect(0,shift,1);
        feedback("Compressor_Freq","0"); feedback("Compressor_Freq","1");
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        assert(!view.cv_warming_up && panel_control_validate_zone_request(&view,1));
        return;
    }
    if (!strcmp(name,"curve_compressor_replay")) {
        const char *topic="pump/main/Compressor_Freq";
        feedback("Compressor_Freq","0");
        assert(panel_heishamon_receive_mqtt(topic,"31",2,now_ms,true));
        assert(panel_heishamon_receive_mqtt(topic,"0",1,now_ms,true));
        feedback("Compressor_Freq","23");
        feedback("Compressor_Freq","bad"); feedback("Compressor_Freq","15");
        now_ms+=up_wait; tick(); expect(0,shift,1);
        return;
    }
    if (!strcmp(name,"curve_missed_restart")) {
        const char *topic="heisha_panel/pump/cv_warmup_until";
        const uint64_t utc=1735689600000ULL;
        uint64_t end;
        feedback("Heatpump_State","0"); feedback("Heatpump_State","1");
        assert(panel_cv_warmup_sync(now_ms,utc,&end) && end==utc+warmup);
        // A stop and a new start both occurred while this panel was offline.
        panel_heishamon_transport_lost();
        now_ms+=600000;
        assert(panel_heishamon_receive_mqtt(topic,"1735691880000",13,now_ms,true));
        assert(panel_heishamon_receive_mqtt("pump/main/Operating_Mode_State","4",1,now_ms,true));
        assert(panel_heishamon_receive_mqtt("pump/main/Heatpump_State","1",1,now_ms,true));
        assert(panel_cv_warmup_sync(now_ms,utc+600000,&end) && end==utc+2280000);
        // A delayed older deadline must never shorten the current wait.
        assert(panel_heishamon_receive_mqtt(topic,"1735691400000",13,now_ms,true));
        assert(panel_cv_warmup_sync(now_ms,utc+600000,&end) && end==utc+2280000);
        panel_hm_snapshot_t view;
        panel_heishamon_snapshot(now_ms+1679999,&view); assert(view.cv_warming_up);
        panel_heishamon_snapshot(now_ms+1680000,&view); assert(!view.cv_warming_up);
        return;
    }
    if (!strcmp(name,"curve_rejoin_warmup")) {
        uint64_t end;
        feedback("Operating_Mode_State","3");
        panel_heishamon_transport_lost();
        assert(panel_heishamon_receive_mqtt("heisha_panel/pump/cv_warmup_until","1735690320000",13,now_ms,true));
        assert(panel_heishamon_receive_mqtt("pump/main/Operating_Mode_State","4",1,now_ms,true));
        assert(panel_heishamon_receive_mqtt("pump/main/Heatpump_State","1",1,now_ms,true));
        assert(panel_cv_warmup_sync(now_ms,1735689600000ULL,&end) && end==1735690320000ULL);
        feedback("Operating_Mode_State","3");
        assert(panel_cv_warmup_sync(now_ms,1735689600000ULL,&end) && !end);
        return;
    }
    if (!strcmp(name,"curve_shared_warmup")) {
        const char *topic="heisha_panel/pump/cv_warmup_until";
        const uint64_t utc=1735689600000ULL;
        uint64_t end;
        panel_hm_snapshot_t view;
        const char *invalid[]={"1735689599999","1735691400001","17356896000xx","123"};
        for (int i=0; i<4; ++i) {
            assert(panel_heishamon_receive_mqtt(topic,invalid[i],strlen(invalid[i]),now_ms,true));
            assert(panel_cv_warmup_sync(now_ms,utc,&end) && !end);
        }
        // Twelve minutes remain. A late clock sync must not restart that period.
        const char *deadline="1735690320000";
        assert(panel_heishamon_receive_mqtt(topic,deadline,13,now_ms,true));
        assert(!panel_cv_warmup_sync(now_ms,0,&end));
        now_ms+=600000; tick(); assert(!sends);
        assert(panel_cv_warmup_sync(now_ms,utc+600000,&end) && end==utc+720000);
        assert(panel_heishamon_receive_mqtt(topic,deadline,13,now_ms,true));
        now_ms+=720000-600000-1; tick(); assert(!sends);
        ++now_ms; tick(); assert(!sends);
        assert(panel_cv_warmup_sync(now_ms,utc+720000,&end) && !end);
        panel_heishamon_snapshot(now_ms,&view); assert(!view.cv_warming_up);
        now_ms+=up_wait-720000; tick(); expect(0,shift,1);
        return;
    }
    if (!strcmp(name,"curve_warmup") || !strcmp(name,"curve_warmup_dispatch")) {
        bool queued = !strcmp(name,"curve_warmup_dispatch");
        if (queued) { now_ms+=up_wait; tick(); expect(0,shift,1); }
        feedback("Heatpump_State","0");
        feedback("Heatpump_State","1");
        if (queued) {
            panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
            assert(!panel_control_validate_zone_request(&view,1));
            return;
        }
        uint64_t started = now_ms;
        panel_room_set_cv_step(true, 1);
        now_ms+=down_wait; tick(); assert(!sends);
        room_reading("20.1"); tick(); expect(0,shift,-1); confirm();
        room_reading("19.8");
        now_ms=started+warmup-1;
        feedback("Compressor_Freq","0"); feedback("Compressor_Freq","27");
        tick(); assert(sends==1);
        ++now_ms; tick(); expect(1,shift,0);
        return;
    }
    if (!strcmp(name,"curve_retry_start")) {
        feedback("Operating_Mode_State","3");
        feedback("Z1_Heat_Request_Temp","-2");
        room_reading("20"); tick(); expect(0,"SetOperationMode",4);
        panel_control_cv_sent(sent[0].deadline, sent[0].session);
        now_ms+=16000; tick(); tick(); assert(!state().busy && sends==1);
        now_ms+=13999; tick(); assert(sends==1);
        ++now_ms; tick(); expect(1,"SetOperationMode",4);
        confirmed=1; confirm(); tick(); assert(state().cv_on);
        return;
    }
    if (!strcmp(name,"curve_retry_stop")) {
        room_reading("20.3"); tick(); expect(0,"SetOperationMode",3);
        panel_control_cv_sent(sent[0].deadline, sent[0].session);
        now_ms+=16000; tick(); tick(); assert(sends==1);
        now_ms+=14000; tick(); expect(1,"SetOperationMode",3);
        room_reading("20"); now_ms+=31000; tick(); tick(); assert(sends==2);
        return;
    }
    if (!strncmp(name,"curve_cycle_",12)) {
        bool heat = !strcmp(name,"curve_cycle_power");
        const char *command=heat ? "SetHeatpump" : "SetOperationMode";
        if (heat) feedback("Operating_Mode_State","0");
        feedback("Z1_Heat_Request_Temp","-3");
        if (heat) feedback("Compressor_Freq","0");
        room_reading("20.21"); tick(); expect(0,command,heat ? 0 : 3);
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        if (!strcmp(name,"curve_cycle_cancel")) {
            room_reading("20.2"); assert(!panel_control_validate_cv_switch(&view));
            tick(); expect(1,shift,-5);
            return;
        }
        if (!strcmp(name,"curve_cycle_unsent")) {
            feedback("Operating_Mode_State","3"); tick();
            panel_control_cv_sent(sent[0].deadline, sent[0].session + 1);
            room_reading("19.8"); tick(); assert(state().busy);
            now_ms+=16000; tick(); tick(); expect(1,command,4);
            return;
        }
        assert(panel_control_validate_cv_switch(&view));
        if (!strcmp(name,"curve_cycle_replay")) {
            panel_control_cv_sent(sent[0].deadline, sent[0].session);
            assert(panel_heishamon_receive_mqtt("pump/main/Operating_Mode_State","3",1,++now_ms,true));
            tick(); assert(state().busy);
            now_ms+=16000; tick(); room_reading("18"); tick(); assert(sends==1);
            return;
        }
        if (!strcmp(name,"curve_cycle_disable")) panel_room_set_curve_auto(false);
        confirm(); tick(); assert(!state().cv_on);
        room_reading("20.01"); now_ms+=up_wait; tick(); assert(sends==1);
        feedback("Z1_Heat_Request_Temp","-4");
        if (!strcmp(name,"curve_cycle_handover")) ++panel_master_test_generation;
        if (!strcmp(name,"curve_cycle_manual")) assert(panel_control_set_function(false,false));
        if (!strcmp(name,"curve_cycle_toggle")) panel_room_set_curve_auto(false);
        panel_room_set_curve_auto(true);
        if (!strcmp(name,"curve_cycle_interrupted")) {
            feedback("Operating_Mode_State","4"); feedback("Operating_Mode_State","3");
        }
        if (!strcmp(name,"curve_cycle_powerful")) {
            feedback("Powerful_Mode_Time","0");
            panel_target_apply(215, true); tick(); expect(1,command,4); confirm();
            tick(); expect(2,"SetPowerfulMode",3); confirm(); return;
        }
        if (!strcmp(name,"curve_cycle_new_target")) panel_target_apply(205, true);
        else room_reading("20");
        tick(); expect(1,command,heat ? 1 : 4);
        panel_heishamon_snapshot(now_ms,&view);
        assert(panel_control_validate_cv_switch(&view)); confirm(); tick();
        panel_heishamon_snapshot(now_ms,&view);
        assert(view.cv_warming_up && view.curve_correction.value==-4 && state().cv_on);
        room_reading(!strcmp(name,"curve_cycle_new_target") ? "20.01" : "19.99");
        now_ms+=warmup-1; tick(); assert(sends==2);
        ++now_ms; tick(); expect(2,shift,-3);
        return;
    }
    if (!strcmp(name,"curve_overshoot") || !strcmp(name,"curve_overshoot_timeout")) {
        feedback("Z1_Heat_Request_Temp","5"); feedback("Powerful_Mode_Time","3"); room_reading("19.4"); tick();
        room_reading("20.3"); tick(); expect(0,"SetPowerfulMode",0);
        tick(); assert(sends==1);
        if (!strcmp(name,"curve_overshoot_timeout")) {
            now_ms+=16000; tick(); confirmed=1;
        } else confirm();
        tick(); expect(1,"SetOperationMode",3); confirm(); tick();
        assert(sends==2 && !state().cv_on);
        return;
    }
    if (!strcmp(name,"curve_thermostat")) {
        feedback("Z1_Sensor_Settings","2");
        feedback("Z1_Heat_Request_Temp","20");
        tick(); assert(sends==0);
        feedback("Room_Thermostat_Temp","127"); tick(); assert(sends==0);
        feedback("Room_Thermostat_Temp","20.5");
        tick(); expect(0,shift,23);
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        room_reading("20.0");
        assert(!panel_control_validate_zone_request(&view,23));
        tick(); assert(sends==1);
        room_reading("19.7"); tick(); expect(1,shift,23);
        assert(panel_control_validate_zone_request(&view,23));
        panel_control_cv_sent(sent[1].deadline,sent[1].session);
        now_ms+=16000; tick(); tick(); assert(sends==2);
        room_reading("20.1"); tick(); expect(2,shift,19);
        view.fields[PANEL_HM_CONTROLLER_TEMP].known = false;
        assert(!panel_control_validate_zone_request(&view,19));
        tick(); expect(3,shift,19);
        feedback("Z1_Sensor_Settings","0");
        panel_heishamon_snapshot(now_ms,&view);
        assert(!panel_control_validate_zone_request(&view,19));
        return;
    }
    if (!strcmp(name,"curve_powerful")) {
        feedback("Powerful_Mode_Time","0");
        panel_target_apply(215, true); tick(); expect(0,"SetPowerfulMode",3); confirm();
        tick(); expect(1,shift,5); confirm();
        room_reading("21.29"); tick(); assert(sends==2);
        room_reading("21.3"); tick(); expect(2,"SetPowerfulMode",0); confirm();
        room_reading("21.5"); tick(); expect(3,shift,4); confirm();
        now_ms+=5*60000; tick(); expect(4,shift,3);
        return;
    }
    if (!strcmp(name,"curve_all_offsets")) {
        const char *readings[] = {"16","19.8","19.99","20","20.01","20.2","26"};
        for (int current=-5; current<=5; ++current) {
            char value[8]; snprintf(value,sizeof(value),"%d",current);
            feedback("Z1_Heat_Request_Temp",value);
            panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
            for (int i=0; i<7; ++i) {
                room_reading(readings[i]);
                panel_room_control_input_t room; panel_room_control_input(&room);
                int next = i == 0 ? 5 : i < 3 ? (current < 5 ? current+1 : 5) :
                           i == 3 ? current : i == 4 && current > -5 ? current-1 : -5;
                for (int candidate=-5; candidate<=5; ++candidate)
                    assert(panel_curve_allowed(&view,&room,candidate)==(i!=6 && candidate==next && current!=next));
            }
        }
        return;
    }
    if (!strcmp(name,"curve_delayed_dispatch")) {
        room_reading("20.1"); now_ms+=down_wait; tick(); expect(0,shift,-1);
        now_ms+=4000;
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        assert(panel_control_validate_zone_request(&view,-1));
        uint64_t dispatched=now_ms;
        confirm(); room_reading("19.8");
        now_ms=dispatched+down_wait; tick(); assert(sends==1);
        now_ms=dispatched+up_wait-1; tick(); assert(sends==1);
        ++now_ms; tick(); expect(1,shift,0);
        return;
    }
    if (!strcmp(name,"curve_reverse_dispatch")) {
        room_reading("20.1"); now_ms+=down_wait; tick(); expect(0,shift,-1);
        // The queued -1 would now increase the live shift from -2 after only fifteen minutes.
        feedback("Z1_Heat_Request_Temp","-2"); room_reading("19.8");
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        assert(!panel_control_validate_zone_request(&view,-1));
        // No step was sent. Only the difference between the two intervals remains.
        now_ms+=up_wait-down_wait-1; tick(); assert(sends==1);
        ++now_ms; tick(); expect(1,shift,-1);
        return;
    }
    if (!strcmp(name,"curve_full_range")) {
        feedback("Z1_Heat_Request_Temp","-5");
        for (int sign=1; sign>=-1; sign-=2) {
            for (int step=1; step<=10; ++step) {
                int count=sends;
                room_reading(sign>0 ? "19.8" : "20.1"); tick();
                uint64_t interval = sign > 0 ? up_wait : down_wait;
                now_ms+=step==1 && sign==1 ? interval-1 : interval-2;
                room_reading(sign>0 ? "19.51" : "20.19"); tick(); assert(sends==count);
                ++now_ms; tick(); expect(count,shift,sign*(step-5)); confirm();
            }
        }
        assert(sends==20);
        return;
    }
    if (!strcmp(name,"curve_target_change")) {
        room_reading("19.6"); now_ms+=up_wait; tick(); expect(0,shift,1); confirm();
        panel_target_apply(175, true); room_reading("17.6"); tick(); assert(sends==1);
        now_ms+=down_wait-1; tick(); assert(sends==1);
        ++now_ms; tick(); expect(1,shift,0);
        return;
    }
    if (!strcmp(name,"curve_unconfirmed")) {
        now_ms+=up_wait; tick(); expect(0,shift,1);
        const char *topic="pump/main/Z1_Heat_Request_Temp";
        assert(panel_heishamon_receive_mqtt(topic,"1",1,++now_ms,true));
        tick(); assert(state().busy);
        now_ms+=up_wait; tick(); tick(); assert(!state().busy && sends==1);
        feedback("Z1_Heat_Request_Temp","1"); tick(); expect(1,shift,2);
        now_ms+=up_wait; tick(); tick(); expect(2,shift,2);
        return;
    }
    if (!strcmp(name,"curve_takeover") || !strcmp(name,"curve_boundary_pause")) {
        feedback("Z1_Heat_Request_Temp","-3"); room_reading("20.1");
        bool pause=!strcmp(name,"curve_boundary_pause");
        if (pause) feedback("Defrosting_State","1"); else panel_master_test_allowed=false;
        tick(); now_ms+=up_wait*2; tick(); assert(!sends);
        if (pause) feedback("Defrosting_State","0");
        else { panel_master_test_allowed=true; ++panel_master_test_generation; }
        tick(); now_ms+=down_wait-1; tick(); assert(!sends);
        ++now_ms; tick(); expect(0,shift,-4); confirm();
        room_reading("19.6"); tick(); assert(sends==1);
        now_ms+=up_wait; tick(); expect(1,shift,-3);
        return;
    }
    if (!strcmp(name,"curve_at_target")) {
        now_ms+=up_wait; room_reading("20"); tick(); assert(!sends);
        room_reading("20"); now_ms+=up_wait; tick(); assert(!sends);
        room_reading("20.1"); room_reading("20"); tick(); expect(0,shift,1);
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        assert(panel_control_validate_zone_request(&view,1)); confirm();
        now_ms+=up_wait; tick(); assert(sends==1);
        room_reading("20"); now_ms+=up_wait; tick(); assert(sends==1);
        room_reading("19.99"); tick(); expect(1,shift,2);
        return;
    }
    if (!strcmp(name,"curve_drop_blocked")) {
        room_reading("20.1"); room_reading("20"); tick(); assert(!sends);
        now_ms+=up_wait; tick(); assert(!sends);
        room_reading("20.1"); room_reading("20"); tick(); expect(0,shift,1);
        room_reading("20");
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        assert(!panel_control_validate_zone_request(&view,1));
        return;
    }
    if (!strcmp(name,"curve_brake")) {
        feedback("Z1_Heat_Request_Temp","-4");
        feedback("Heatpump_State","0"); feedback("Heatpump_State","1");
        room_reading("20.199"); tick(); assert(!sends);
        room_reading("20.2"); tick(); expect(0,shift,-5);
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        assert(panel_control_validate_zone_request(&view,-5)); confirm();
        tick(); assert(sends==1 && state().cv_on);
        feedback("Compressor_Freq","0");
        room_reading("20.201"); tick(); expect(1,"SetOperationMode",3);
        return;
    }
    if (!strcmp(name,"curve_fractional_target")) {
        assert(panel_target_select("sensors/room/target_temperature"));
        const char *target = "sensors/room/target_temperature";
        assert(panel_heishamon_receive(target, "19.1", 4, now_ms));
        room_reading("19.3"); tick(); expect(0,shift,-5); confirm();
        now_ms+=up_wait;
        room_reading("19.1"); tick(); expect(1,shift,-1); confirm();
        now_ms+=up_wait; tick(); assert(sends==2);
        // A replay at T must not create another live drop.
        room_reading("19.2");
        assert(panel_heishamon_receive_mqtt("sensors/room/temperature","19.1",4,now_ms,true));
        tick(); assert(sends==2);
        room_reading("19.31"); tick(); expect(2,"SetOperationMode",3);
        return;
    }
    if (!strcmp(name,"curve_brake_dispatch")) {
        room_reading("20.2"); tick(); expect(0,shift,-5);
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        assert(panel_control_validate_zone_request(&view,-5));
        room_reading("20.1"); assert(!panel_control_validate_zone_request(&view,-5));
        return;
    }
    if (!strcmp(name,"curve_brake_pending")) {
        now_ms+=up_wait; tick(); expect(0,shift,1);
        room_reading("20.2"); tick(); expect(1,shift,-5);
        room_reading("20.21"); tick(); expect(2,"SetOperationMode",3);
        return;
    }
    if (!strcmp(name,"curve_guards")) {
        room_reading("19.7");
        panel_curve_wait_for_sync(true); tick(); assert(!sends);
        panel_master_test_allowed=false; panel_curve_wait_for_sync(false); tick(); assert(!sends);
        panel_master_test_allowed=true;
        const char *keys[] = {"Defrosting_State","ThreeWay_Valve_State","Heatpump_State","Heating_Mode",
            "Operating_Mode_State","Z1_Sensor_Settings","Error"};
        const char *bad[] = {"1","1","0","1","1","2","H72"};
        const char *ok[] = {"0","0","1","0","4","0","No error"};
        for(unsigned i=0;i<7;++i) {
            feedback(keys[i],bad[i]); tick(); assert(!sends);
            feedback(keys[i],ok[i]);
        }
        room_reading("bad"); tick(); assert(!sends);
        room_reading("19.7"); panel_room_set_curve_auto(false); tick(); assert(!sends);
        assert(panel_control_adjust_curve(-1)); tick(); expect(0,shift,-1); confirm();
        return;
    }
    room_reading("19.8"); now_ms+=up_wait; tick(); expect(0,shift,1);
    if (!strcmp(name,"curve_timeout")) {
        panel_control_cv_sent(sent[0].deadline, sent[0].session);
        now_ms+=16000; tick(); tick(); assert(!state().busy && sends==1);
        now_ms+=down_wait-16000;
        room_reading("20.1"); tick(); expect(1,shift,-1);
        room_reading("20.2"); tick(); expect(2,shift,-5);
    } else if (!strcmp(name,"curve_dispatch")) {
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        assert(panel_control_validate_zone_request(&view,1));
        room_reading("20.1"); assert(!panel_control_validate_zone_request(&view,1));
        tick(); expect(1,shift,-1);
    } else if (!strcmp(name,"curve_late_feedback")) {
        room_reading("20.1"); tick(); assert(sends==1 && state().busy);
        confirm(); tick(); assert(sends==1);
        now_ms+=down_wait-2; tick(); assert(sends==1);
        ++now_ms; tick(); expect(1,shift,0);
    } else abort();
}
int main(int argc, char **argv) {
    assert(argc==2); const char *scenario=argv[1];
    assert(panel_heishamon_configure("pump", !strncmp(scenario,"curve_",6) ? 36000000 : 360000)); panel_tank_goal_restore(55,true);
    feedback("Z1_Sensor_Settings","0");
    feedback("Operating_Mode_State",!strncmp(scenario,"curve_",6) ? "4" : "3");
    feedback("DHW_Temp","54"); feedback("DHW_Target_Temp","55");
    feedback("DHW_Heat_Delta","-8"); feedback("Heatpump_State","1"); feedback("Defrosting_State","0");
    feedback("ThreeWay_Valve_State","0");
    // Curve scenarios start with an already running compressor, not a restart.
    if (strncmp(scenario,"curve_",6)) feedback("Compressor_Freq","0");
    tick(); assert(sends==0);
    if (!strcmp(scenario, "reset_replay")) {
        panel_heishamon_transport_lost();
        assert(panel_heishamon_receive_mqtt("pump/main/Heatpump_State","1",1,now_ms,true));
        bool wanted[PANEL_HM_PARAMETER_COUNT];
        uint64_t ticket=panel_heishamon_http_plan(now_ms,false,wanted);
        panel_hm_http_update_t error={.parameter=PANEL_HM_ERROR_PARAMETER,.payload="H76",.length=3};
        assert(panel_heishamon_http_apply(&error,1,ticket,now_ms));
        panel_hm_snapshot_t view;
        panel_heishamon_snapshot(now_ms,&view);
        assert(view.fault_id && !panel_control_reset_fault(view.fault_id,view.mqtt_generation));
        feedback("Heatpump_State","?");
        assert(!panel_control_reset_fault(view.fault_id,view.mqtt_generation));
        tick(); assert(!sends);
        feedback("Heatpump_State","1");
        assert(panel_control_reset_fault(view.fault_id,view.mqtt_generation));
        tick(); expect(0,"SetReset",1);
        return 0;
    }
    if (!strncmp(scenario,"blocked_",8)) {
        feedback("Error","H76");
        if (!strcmp(scenario,"blocked_replay")) {
            panel_heishamon_transport_lost();
            assert(panel_heishamon_receive_mqtt("pump/main/Error","No error",8,now_ms,true));
        } else if (!strcmp(scenario,"blocked_expiry")) now_ms+=360001;
        else feedback("Error","?");
        feedback("Operating_Mode_State","4"); feedback("Heatpump_State","1");
        feedback("Defrosting_State","0"); feedback("Force_DHW_State","0");
        feedback("Sterilization_State","0");
        panel_control_schedule(PANEL_PLAN_TANK,2);
        tick(); assert(!sends);
        feedback("Error","No error");
        panel_control_schedule(PANEL_PLAN_TANK,2);
        tick(); expect(0,"SetForceDHW",1);
        return 0;
    }
    if (!strcmp(scenario,"sterilization_replay") || !strcmp(scenario,"sterilization_overlap")) {
        feedback("Force_DHW_State","0");
        if (!strcmp(scenario,"sterilization_replay")) {
            feedback("Sterilization_State","1");
            assert(panel_heishamon_receive_mqtt("pump/main/Sterilization_State","0",1,now_ms,true));
            panel_control_schedule(PANEL_PLAN_TANK,2);
            tick(); assert(!sends);
        } else {
            feedback("Sterilization_State","0");
            feedback("Defrosting_State","1");
            panel_control_schedule(PANEL_PLAN_TANK,2);
            tick(); assert(!sends);
            feedback("Sterilization_State","1");
        }
        feedback("Sterilization_State","0");
        feedback("Defrosting_State","0");
        tick(); assert(!sends);
        panel_control_schedule(PANEL_PLAN_TANK,2);
        tick(); expect(0,"SetForceDHW",1);
        return 0;
    }
    if (!strcmp(scenario, "fault_reset")) {
        panel_hm_snapshot_t view;
        assert(panel_heishamon_receive_mqtt("pump/main/Error","H76",3,now_ms,true));
        panel_heishamon_snapshot(now_ms,&view);
        assert(!panel_control_reset_fault(view.fault_id,view.mqtt_generation));
        feedback("Error","H76");
        panel_heishamon_snapshot(now_ms,&view);
        assert(panel_control_reset_fault(view.fault_id,view.mqtt_generation));
        feedback("Error","F12"); tick(); assert(!sends);
        panel_heishamon_snapshot(now_ms,&view);
        assert(panel_control_reset_fault(view.fault_id,view.mqtt_generation));
        assert(panel_heishamon_receive("pump/LWT","Offline",7,now_ms));
        assert(panel_heishamon_receive("pump/LWT","Online",6,now_ms));
        feedback("Error","F12"); tick(); assert(!sends);
        assert(!panel_control_reset_fault(view.fault_id,view.mqtt_generation));
        panel_heishamon_snapshot(now_ms,&view);
        assert(panel_control_reset_fault(view.fault_id,view.mqtt_generation));
        tick(); expect(0,"SetReset",1);
        assert(state().reset_status==RESET_WAITING);
        now_ms+=30001; tick(); assert(state().reset_status==RESET_UNCONFIRMED);
        now_ms+=60000; tick(); assert(sends==1);
        feedback("Error","No error"); tick(); assert(state().reset_status==RESET_IDLE);
        return 0;
    }
    if (!strncmp(scenario, "target_retry", 12)) {
        const char *topic = "sensors/room/target_temperature";
        assert(panel_target_select(topic));
        panel_master_test_allowed = false;
        panel_target_apply(200, true); tick(); assert(target_attempts == 1 && last_target == 200);
        now_ms += 4999; tick(); assert(target_attempts == 1);
        bool incoming = !strcmp(scenario, "target_retry_incoming");
        bool newer = !strcmp(scenario, "target_retry_newer");
        if (incoming) assert(panel_heishamon_receive(topic, "21", 2, now_ms));
        if (newer) panel_target_apply(205, true);
        ++now_ms; tick(); now_ms += 6000; tick();
        assert(target_attempts == (incoming ? 1 : 2) && last_target == (newer ? 205 : 200));
        return 0;
    }
    if (!strncmp(scenario,"curve_",6)) { curve_case(scenario); return 0; }
    if (!strncmp(scenario,"func_",5)) { function_case(scenario); return 0; }
    if (!strcmp(scenario,"manual_tank_off_no_restart")) {
        assert(panel_control_set_function(true,false)); tick(); drain_function();
        expect(0,"SetHeatpump",0);
        panel_target_apply(200, true);
        assert(panel_room_select("sensors/room/temperature"));
        assert(panel_heishamon_receive("sensors/room/temperature","19",2,now_ms));
        tick(); drain_function(); assert(sends==1); return 0;
    }
    if (!strcmp(scenario,"resume_after_disconnect") || !strcmp(scenario,"resume_after_handover")) {
        feedback("Operating_Mode_State","0"); panel_target_apply(200, true);
        assert(panel_room_select("sensors/room/temperature"));
        assert(panel_heishamon_receive("sensors/room/temperature","21",2,now_ms));
        tick(); assert(!sends);
        if (!strcmp(scenario,"resume_after_disconnect")) panel_heishamon_transport_lost();
        else panel_master_test_generation += 2;
        feedback("Operating_Mode_State","0"); feedback("Heatpump_State","0"); feedback("Defrosting_State","0");
        assert(panel_heishamon_receive("sensors/room/temperature","19",2,now_ms));
        tick(); drain_function(); assert(!sends); return 0;
    }
    if (!strcmp(scenario,"guard_goal")) {
        feedback("Defrosting_State","1"); assert(panel_tank_goal_set(57)); tick();
        feedback("Defrosting_State","bad"); tick();
        feedback("Defrosting_State","0"); feedback("Error","H72"); tick(); assert(sends==0);
        feedback("Error","No error"); tick(); expect(0,"SetDHWTemp",57); return 0;
    }
    if (!strcmp(scenario,"guard_restore")) {
        panel_control_set_tank_control(true); tick(); expect(0,"SetDHWTemp",47); confirm();
        feedback("Defrosting_State","1"); panel_control_set_tank_control(false); tick(); assert(sends==1);
        feedback("Defrosting_State","0"); tick(); expect(1,"SetDHWTemp",55); return 0;
    }
    if (!strcmp(scenario,"offline_goal")) {
        const char *topic = "heisha_panel/pump/tank_target";
        panel_heishamon_transport_lost();
        assert(panel_tank_goal_set(56));
        assert(panel_heishamon_receive_mqtt(topic,"50",2,now_ms,true));
        assert(state().tank_target==56 && publications==0);
        feedback("Heatpump_State","1"); tick(); assert(publications==1);
        assert(panel_heishamon_receive_mqtt(topic,"50",2,now_ms,true));
        assert(state().tank_target==56);
        assert(panel_heishamon_receive(topic,"57",2,now_ms));
        tick(); assert(state().tank_target==57 && publications==1);
        panel_heishamon_transport_lost();
        assert(panel_heishamon_receive_mqtt(topic,"58",2,now_ms,true));
        assert(state().tank_target==58); return 0;
    }
    if (!strcmp(scenario,"dispatch_manual")) {
        assert(panel_control_set_function(false, true)); tick(); expect(0,"SetOperationMode",4);
        panel_hm_snapshot_t view; panel_heishamon_snapshot(now_ms,&view);
        assert(panel_control_validate_cv_switch(&view));
        return 0;
    }
    if (!strcmp(scenario,"auto_cv_without_tank")) {
        feedback("Operating_Mode_State","0"); panel_target_apply(200, true);
        assert(panel_room_select("sensors/room/temperature"));
        room_reading("21"); tick(); room_reading("19"); tick(); assert(!sends); return 0;
    }
    if (!strcmp(scenario,"manual_cv_pause")) {
        feedback("Operating_Mode_State","4"); panel_target_apply(200, true);
        assert(panel_room_select("sensors/room/temperature"));
        assert(panel_heishamon_receive("sensors/room/temperature","19",2,now_ms)); tick();
        assert(panel_control_set_function(false,false)); tick(); expect(0,"SetOperationMode",3); drain_function();
        tick(); assert(sends==1);
        assert(panel_control_set_function(false,true)); tick(); expect(1,"SetOperationMode",4); drain_function(); return 0;
    }
    panel_control_set_tank_control(true);
    if (!strcmp(scenario,"startup_still_heating")) {
        feedback("DHW_Temp","55"); feedback("Compressor_Freq","bad"); tick();
        assert(sends==0);
        feedback("ThreeWay_Valve_State","1"); feedback("Compressor_Freq","42"); tick();
        assert(sends==0 && state().tank_heating);
        feedback("Compressor_Freq","0"); tick(); expect(0,"SetDHWTemp",47); return 0;
    }
    if (!strcmp(scenario,"missing_delta_cv")) {
        feedback("DHW_Heat_Delta","bad"); assert(panel_control_set_function(false,true)); tick();
        expect(0,"SetOperationMode",4); drain_function(); assert(sends==1); return 0;
    }
    if (!strcmp(scenario,"external_off") || !strcmp(scenario,"external_power_off")) {
        tick(); expect(0,"SetDHWTemp",47);
        feedback(!strcmp(scenario,"external_off") ? "Operating_Mode_State" : "Heatpump_State","0"); tick();
        assert(panel_tank_goal_set(56)); now_ms+=500; tick(); assert(sends==1 && state().tank_target==56); return 0;
    }
    if (!strcmp(scenario,"follower")) {
        panel_master_test_allowed=false; tick(); assert(sends==0);
        assert(panel_tank_goal_set(56)); tick(); assert(publications==1 && sends==0);
        assert(panel_heishamon_receive("heisha_panel/pump/tank_target","57",2,now_ms)); tick();
        assert(state().tank_target==57 && publications==1 && sends==0); return 0;
    }
    if (!strcmp(scenario,"minimum")) {
        assert(panel_tank_goal_set(40)); tick(); expect(0,"SetDHWTemp",40); return 0;
    }
    if (!strcmp(scenario,"cv_independent")) {
        tick(); expect(0,"SetDHWTemp",47); confirm();
        assert(panel_control_set_function(false,true)); tick(); expect(1,"SetOperationMode",4); drain_function();
        assert(panel_control_set_function(false,false)); tick(); expect(2,"SetOperationMode",3); drain_function();
        assert(sends==3); return 0;
    }
    if (!strcmp(scenario,"cv_preempts_pending")) {
        tick(); expect(0,"SetDHWTemp",47);
        assert(panel_control_set_function(false,true)); tick(); expect(1,"SetOperationMode",4); return 0;
    }
    if (!strcmp(scenario,"rapid_goals")) {
        feedback("DHW_Temp","47"); feedback("DHW_Target_Temp","46"); tick(); expect(0,"SetDHWTemp",55);
        assert(panel_tank_goal_set(56)); tick(); assert(panel_tank_goal_set(57)); tick(); assert(sends==1);
        now_ms+=399; tick(); assert(sends==1); now_ms++; tick(); expect(1,"SetDHWTemp",57); return 0;
    }
    tick(); expect(0,"SetDHWTemp",47);
    if (!strcmp(scenario,"timeout")) {
        now_ms+=15001; tick(); tick();
        assert(sends==1 && state().tank_failed && !state().tank_pending);
        feedback("DHW_Target_Temp","48"); tick();
        assert(sends==1 && state().tank_failed);
        feedback("DHW_Target_Temp","47"); tick();
        assert(sends==1 && !state().tank_failed);
        return 0;
    }
    if (!strcmp(scenario,"handover")) { panel_master_test_allowed=false; panel_master_test_generation+=2; tick(); assert(sends==1); return 0; }
    if (!strcmp(scenario,"offline")) { panel_heishamon_transport_lost(); tick(); assert(sends==1); return 0; }
    confirm(); tick(); assert(sends==1);
    if (!strcmp(scenario, "reconnect_running") || !strcmp(scenario, "reconnect_paused")) {
        bool paused = !strcmp(scenario, "reconnect_paused");
        if (paused) {
            feedback("DHW_Temp", "47"); tick(); expect(1, "SetDHWTemp", 55); confirm();
        }
        panel_control_broker_stopped();
        panel_heishamon_transport_lost();
        feedback("Operating_Mode_State", "3"); feedback("Heatpump_State", "1");
        feedback("Defrosting_State", "0"); feedback("DHW_Temp", "54");
        feedback("DHW_Target_Temp", "55"); feedback("DHW_Heat_Delta", "-8");
        int before = sends;
        tick(); assert(sends == before);
        feedback("ThreeWay_Valve_State", "1"); tick(); assert(sends == before);
        feedback("Compressor_Freq", paused ? "0" : "42"); tick();
        assert(state().tank_heating && sends == before);
        if (!paused) {
            feedback("DHW_Temp", "55"); tick(); assert(state().tank_heating && sends == before);
            feedback("Compressor_Freq", "0");
        }
        feedback("DHW_Temp", "55"); tick();
        expect(before, "SetDHWTemp", 47); return 0;
    }
    if (!strcmp(scenario,"idle")) { feedback("DHW_Temp","52"); tick(); assert(sends==1); return 0; }
    if (!strcmp(scenario,"disable")) { panel_control_set_tank_control(false); tick(); expect(1,"SetDHWTemp",55); return 0; }
    feedback("DHW_Temp","47"); tick(); expect(1,"SetDHWTemp",55); confirm();
    feedback("DHW_Temp","50"); tick(); assert(state().tank_heating && sends==2);
    if (!strcmp(scenario,"stop_at_goal") || !strcmp(scenario,"switch_to_cv") ||
        !strcmp(scenario,"dip_before_stop") || !strcmp(scenario,"unknown_activity") ||
        !strcmp(scenario,"defrost_at_goal") || !strcmp(scenario,"stale_activity")) {
        feedback("ThreeWay_Valve_State","1"); feedback("Compressor_Freq","38"); tick();
        feedback("DHW_Temp","55"); tick();
        assert(state().tank_heating && sends==2);
        if (!strcmp(scenario,"switch_to_cv")) {
            feedback("Operating_Mode_State","4"); tick();
            assert(state().tank_heating && sends==2);
            feedback("ThreeWay_Valve_State","0");
        } else if (!strcmp(scenario,"dip_before_stop")) {
            feedback("DHW_Temp","54.5"); feedback("Compressor_Freq","0"); tick();
            assert(state().tank_heating && sends==2);
            feedback("DHW_Temp","55");
        } else if (!strcmp(scenario,"unknown_activity")) {
            feedback("Compressor_Freq","bad"); tick(); assert(state().tank_heating && sends==2);
            feedback("ThreeWay_Valve_State","bad"); feedback("Compressor_Freq","0"); tick();
            assert(state().tank_heating && sends==2);
            feedback("ThreeWay_Valve_State","1");
        } else if (!strcmp(scenario,"stale_activity")) {
            now_ms+=360001;
            feedback("Operating_Mode_State","3"); feedback("Heatpump_State","1");
            feedback("DHW_Temp","56"); feedback("DHW_Target_Temp","55");
            feedback("DHW_Heat_Delta","-8"); feedback("Defrosting_State","0");
            feedback("Compressor_Freq","0"); tick(); assert(state().tank_heating && sends==2);
            feedback("ThreeWay_Valve_State","1");
        } else if (!strcmp(scenario,"defrost_at_goal")) {
            feedback("Defrosting_State","1"); feedback("Compressor_Freq","0"); tick();
            assert(state().tank_heating && sends==2);
            feedback("Defrosting_State","0");
        } else {
            feedback("DHW_Temp","56"); tick(); assert(state().tank_heating && sends==2);
            feedback("Compressor_Freq","0");
        }
        tick(); assert(!state().tank_heating); expect(2,"SetDHWTemp",47);
        confirm(); tick(); assert(sends==3); return 0;
    }
    if (!strcmp(scenario,"peak_while_busy")) {
        feedback("Quiet_Mode_Level","0"); assert(panel_control_request(PANEL_CV_QUIET,1)); tick(); expect(2,"SetQuietMode",1);
        feedback("DHW_Temp","55"); tick(); assert(!state().tank_heating);
        feedback("DHW_Temp","54"); tick(); confirm(); tick(); expect(3,"SetDHWTemp",47); return 0;
    }
    if (!strcmp(scenario,"cycle_ui_follows")) {
        assert(panel_tank_goal_set(56)); tick(); expect(2,"SetDHWTemp",56); confirm();
        assert(panel_tank_goal_set(55)); tick(); expect(3,"SetDHWTemp",55); confirm();
        feedback("DHW_Temp","55"); tick(); expect(4,"SetDHWTemp",47); confirm();
        feedback("DHW_Temp","54"); tick(); assert(!state().tank_heating && sends==5); return 0;
    }
    if (!strcmp(scenario,"follower_observes_peak")) {
        panel_master_test_allowed=false; tick(); feedback("DHW_Temp","55"); tick();
        feedback("DHW_Temp","54"); tick(); assert(!state().tank_heating);
        panel_master_test_allowed=true; panel_master_test_generation+=2; tick(); expect(2,"SetDHWTemp",47); return 0;
    }
    abort();
}
'''
SCENARIOS = ("dispatch_manual", "reconnect_running", "reconnect_paused",
             "curve_compressor_heat", "curve_compressor_both", "curve_compressor_replay",
             "target_retry", "target_retry_newer", "target_retry_incoming",
             "curve_return_cold_override", "curve_cold_slow", "curve_cold_rearm", "curve_cold_dispatch_drop",
             "curve_cold_start", "curve_cold_min", "curve_cold_max", "curve_cold_cancel",
             "curve_cold_retry", "curve_cold_brake", "curve_cold_cancel_return", "curve_cold_abort",
             "curve_cold_switch", "curve_cold_pause", "curve_cold_late", "curve_cold_new",
             "curve_drop_warmup", "curve_drop_delayed", "curve_drop_busy", "curve_switch_no_shift", "curve_switch_replay",
             "curve_return_external", "curve_return_replay", "curve_return_mismatch", "curve_return_retry", "curve_return_reset",
             "curve_return", "curve_return_min", "curve_return_heat", "curve_return_combined", "curve_return_cancel",
             "curve_stop_busy", "curve_brake_busy", "curve_brake_retries", "curve_brake_late_feedback",
             "curve_intervals", "curve_missed_restart", "curve_rejoin_warmup", "curve_shared_warmup", "curve_warmup", "curve_warmup_dispatch", "curve_retry_start", "curve_retry_stop",
             "curve_cycle_power", "curve_cycle_mode",
             "curve_overshoot", "curve_overshoot_timeout",
             "curve_cycle_new_target", "curve_cycle_cancel", "curve_cycle_unsent", "curve_cycle_replay",
             "curve_cycle_manual", "curve_cycle_disable", "curve_cycle_toggle", "curve_cycle_powerful", "curve_cycle_handover", "curve_cycle_interrupted",
             "curve_unconfirmed", "curve_takeover", "curve_all_offsets",
             "curve_reverse_dispatch", "curve_delayed_dispatch",
             "curve_full_range", "curve_at_target", "curve_fractional_target", "curve_brake", "curve_brake_dispatch", "curve_brake_pending", "curve_drop_blocked", "curve_boundary_pause",
             "curve_late_feedback", "curve_thermostat", "curve_powerful", "curve_target_change", "curve_timeout",
             "curve_dispatch", "curve_guards", "manual_tank_off_no_restart", "resume_after_disconnect", "resume_after_handover",
             "startup_still_heating", "stop_at_goal", "switch_to_cv", "dip_before_stop",
             "unknown_activity", "defrost_at_goal", "stale_activity",
             "guard_goal", "guard_restore", "offline_goal",
             "idle", "cycle_ui_follows", "peak_while_busy", "follower_observes_peak", "cv_independent", "cv_preempts_pending",
             "missing_delta_cv", "external_off", "external_power_off", "follower", "minimum", "rapid_goals", "timeout", "handover", "offline", "disable",
             "reset_replay", "blocked_replay", "blocked_expiry", "blocked_invalid",
             "sterilization_replay", "sterilization_overlap",
             "fault_reset", "func_cv_on", "func_cv_off", "func_cv_on_both_off", "func_cv_off_only", "func_tank_off_cv", "func_tank_on_cv",
             "func_tank_off_only", "func_tank_on_both_off", "func_tank_on_cool", "func_tank_off_cool", "func_tank_on_auto", "func_tank_off_auto",
             "func_follower_tank_off", "func_follower_cv_on", "auto_cv_without_tank", "manual_cv_pause")
with tempfile.TemporaryDirectory(prefix="heisha-tank-control-") as temporary:
    directory = Path(temporary)
    source = directory / "test.c"
    source.write_text(HARNESS)
    binary = directory / "probe"
    compile_command = [*shlex.split(os.environ.get("HOST_CC", "cc")), "-std=c11", "-D_POSIX_C_SOURCE=200809L",
                    "-Dclock_gettime=heisha_test_clock", "-Wall", "-Wextra", "-Werror", "-pthread",
                    "-fsanitize=address,undefined", "-I", str(ROOT / "main"), str(source),
                    *(str(ROOT / "main" / name) for name in ("panel_control.c", "panel_heishamon.c")),
                    str(ROOT / "tests/panel_master_stub.c"), "-lm", "-o", str(binary)]
    subprocess.run(compile_command, check=True)
    for scenario in SCENARIOS:
        subprocess.run([str(binary), scenario], check=True, timeout=5)
    print(f"Tank regulation and manual functions: {len(SCENARIOS)} clock-controlled scenarios passed.")

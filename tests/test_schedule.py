#!/usr/bin/env python3
"""Exercise the actual settings and weekly scheduler with a simulated clock."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DESKTOP = ROOT / "build/desktop"
HARNESS = r'''
#include "panel_settings.h"
#include "panel_schedule.h"
#include "panel_heishamon.h"
#include <assert.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
static time_t stamp;
static long uptime;
static int writes, tank_slots;
static bool send_ok = true;
time_t schedule_time(time_t *out) { if (out) *out = stamp; return stamp; }
int schedule_clock(clockid_t id, struct timespec *out) {
    (void)id; *out = (struct timespec){.tv_sec=uptime}; return 0;
}
static uint16_t scheduled_options;
void panel_control_schedule(panel_schedule_kind_t kind, uint16_t options) {
    if (kind == PANEL_PLAN_CV) scheduled_options = (scheduled_options & 0xf000) | options;
    else scheduled_options = (scheduled_options & 0xfff) | (options << 12);
}
void panel_control_set_tank_control(bool enabled) { (void)enabled; }
static bool publish(const char *topic, const char *text) {
    assert(text);
    if (strstr(topic, "/room_target")) writes++;
    if (strstr(topic, "/tank_slot")) tank_slots++;
    return send_ok;
}
static void tick(bool owner) { panel_settings_sync_tick(owner, publish); }
static void target(int expected) {
    panel_room_control_input_t room;
    panel_room_control_input(&room);
    assert(room.target.known && (int)(room.target.value * 10 + 0.5) == expected);
}
// Exercise repeated copy, edit, delete and full-day conflicts on both schedules.
static void stress_week(panel_schedule_kind_t kind) {
    panel_schedule_t plan = {.enabled=true}, decoded;
    char encoded[PANEL_SCHEDULE_SIZE];
    srand(31416);
    for (int step=0; step<10000; ++step) {
        int d=rand()%7, operation=rand()%5;
        panel_schedule_day_t *day=&plan.days[d];
        panel_schedule_t before=plan;
        if (operation==0) panel_schedule_copy_day(&plan,d,rand()%128);
        else {
            panel_schedule_slot_t slot={5*(rand()%288),kind==PANEL_PLAN_TANK ? 510 : 195,0,
                                        kind==PANEL_PLAN_TANK ? 2 : 0x412};
            int index=day->count && operation<4 ? rand()%day->count : -1;
            int conflict=panel_schedule_edit(&plan,d,index,operation==1 && index>=0 ? NULL : &slot,operation==3);
            if (conflict!=-1) assert(conflict>=0 && panel_schedule_equal(&before,&plan));
        }
        assert(panel_schedule_encode(kind,&plan,encoded));
        assert(panel_schedule_decode(kind,encoded,&decoded));
        assert(panel_schedule_equal(&plan,&decoded));
    }
}

int main(void) {
    stress_week(PANEL_PLAN_CV);
    stress_week(PANEL_PLAN_TANK);
    panel_schedule_t week={0};
    panel_schedule_copy_day(&week,-1,127);
    assert(panel_schedule_edit(&week,7,-1,NULL,false)==-2);
    assert(panel_schedule_edit(&week,0,0,NULL,false)==-2);
    assert(panel_schedule_edit(&week,0,-1,NULL,false)==-2);
    panel_schedule_event_t event;
    char text[PANEL_SCHEDULE_SIZE];
    assert(panel_schedule_decode(PANEL_PLAN_TANK, "1|0700000-002||||||", &week));
    assert(!panel_schedule_decode(PANEL_PLAN_TANK, "1|0700500-001||||||", &week));
    assert(!panel_schedule_decode(PANEL_PLAN_TANK, "1|0700000-001||||||", &week));
    assert(!panel_schedule_decode(PANEL_PLAN_TANK, "1|0700000-200||||||", &week));
    assert(panel_schedule_decode(PANEL_PLAN_CV, "1|0700000-142||||||", &week));
    const char *bad[] = {"1|0700000-000||||||","1|0700190-220||||||","1|0700190-500||||||",
        "1|0700190-003||||||","1|0700190A200|0700190A300|||||","1|0700190||||||","1|0700190A000||||||","1|0700190Z000|0700195Z000|||||",
        "1|0700190c000|0700190c000|||||","1|0700190A000|0800190A000|||||","","0","2|||||||","1||||||","0||||||||","1|070019||||||",
        "1|2400190-000||||||","1|0660190-000||||||","1|0601190-000||||||","1|0600049-000||||||",
        "1|0600351-000||||||","1|0700190-0000600190-000||||||","1|0600190-0000600200-000||||||"};
    for (size_t i=0; i<sizeof(bad)/sizeof(*bad); ++i) assert(!panel_schedule_decode(PANEL_PLAN_CV, bad[i], &week));
    assert(panel_schedule_decode(PANEL_PLAN_CV, PANEL_SCHEDULE_EMPTY,&week));
    assert(!panel_schedule_find(&week,1,true,&event));
    assert(panel_schedule_decode(PANEL_PLAN_CV, "1|0000050-0002355350-000||||||",&week));
    assert(panel_schedule_encode(PANEL_PLAN_CV, &week,text) && !strcmp(text,"1|0000050-0002355350-000||||||"));
    assert(panel_schedule_find(&week,7*1440,false,&event) && event.delta==0 && event.slot.tenths==50);
    assert(panel_schedule_find(&week,7*1440-1,true,&event) && event.delta==1);
    assert(panel_schedule_find(&week,7*1440-1,false,&event) && event.slot.tenths==350);
    // Four events per day link to the next day and four to the previous day.
    // This fills every slot with the maximum 28 distinct groups.
    week=(panel_schedule_t){0};
    for (int d=0; d<7; ++d) for (int i=0; i<4; ++i) {
        int id=d*4+i+1;
        panel_schedule_slot_t pair={id*5,190,id,0};
        assert(panel_schedule_edit(&week,d,-1,&pair,false)==-1);
        assert(panel_schedule_edit(&week,(d+1)%7,-1,&pair,false)==-1);
    }
    for (int d=0; d<7; ++d) for (int i=0; i<8; ++i)
        week.days[d].slots[i].group=week.days[d].slots[i].minute/5;
    assert(panel_schedule_encode(PANEL_PLAN_CV,&week,text) && strlen(text)==PANEL_SCHEDULE_SIZE-1);
    assert(panel_schedule_decode(PANEL_PLAN_CV,text,&week));
    assert(panel_schedule_group_days(&week,28)==65);
    for (int n=0; n<PANEL_SCHEDULE_SIZE-1; ++n) {
        char c=text[n]; text[n]=0;
        panel_schedule_t shorter;
        if (panel_schedule_decode(PANEL_PLAN_CV,text,&shorter)) {
            char roundtrip[PANEL_SCHEDULE_SIZE];
            assert(panel_schedule_encode(PANEL_PLAN_CV,&shorter,roundtrip) && !strcmp(text,roundtrip));
        }
        text[n]=c;
    }
    panel_schedule_copy_day(&week,0,2);
    assert(panel_schedule_encode(PANEL_PLAN_CV,&week,text));
    // A weekend copy splits every entry, including the unchanged second one.
    for (int kind=PANEL_PLAN_CV; kind<PANEL_PLAN_COUNT; ++kind) {
        const char *plan = kind==PANEL_PLAN_CV ? "1|0700190-2010800200-000||||||" :
                                                "1|0700490-0020800500-000||||||";
        assert(panel_schedule_decode(kind,plan,&week));
        panel_schedule_copy_day(&week,0,127);
        panel_schedule_slot_t change=week.days[5].slots[0];
        change.tenths+=10;
        assert(panel_schedule_edit(&week,5,0,&change,false)==-1);
        panel_schedule_copy_day(&week,5,96);
        assert(panel_schedule_encode(kind,&week,text));
        assert(panel_schedule_decode(kind,text,&week));
        for (int d=0; d<7; ++d) {
            assert(week.days[d].slots[0].tenths==change.tenths-(d<5 ? 10 : 0));
            for (int i=0; i<2; ++i)
                assert(panel_schedule_group_days(&week,week.days[d].slots[i].group)==(d<5 ? 31 : 96));
        }
        // Copy Tuesday onto Saturday. Sunday loses its last partner.
        panel_schedule_copy_day(&week,1,32);
        for (int i=0; i<2; ++i) {
            assert(!week.days[6].slots[i].group);
            assert(panel_schedule_group_days(&week,week.days[5].slots[i].group)==34);
            assert(panel_schedule_group_days(&week,week.days[0].slots[i].group)==29);
        }
        assert(panel_schedule_encode(kind,&week,text));
    }
    // Monday and Thursday were entered independently with the same time and target.
    assert(panel_schedule_decode(PANEL_PLAN_CV, "1|0700190-0000800200-000|||0700190-000|||",&week));
    panel_schedule_copy_day(&week,0,6);
    unsigned group=week.days[0].slots[0].group;
    assert(panel_schedule_group_days(&week,group)==7);
    panel_schedule_slot_t slot={540,205,0,0};
    assert(panel_schedule_edit(&week,2,-1,&slot,false)==-1);
    panel_schedule_t original=week;
    assert(panel_schedule_edit(&week,1,0,&slot,true)==2);
    assert(!memcmp(&original,&week,sizeof(week)));
    slot.minute=600;
    assert(panel_schedule_edit(&week,1,0,&slot,true)==-1);
    assert(week.days[0].slots[1].minute==600 && week.days[2].slots[2].tenths==205);
    assert(week.days[3].slots[0].minute==420 && !week.days[3].slots[0].group);
    assert(panel_schedule_encode(PANEL_PLAN_CV,&week,text));
    assert(panel_schedule_decode(PANEL_PLAN_CV,text,&week));
    assert(panel_schedule_group_days(&week,group)==7);
    slot.minute=630;
    assert(panel_schedule_edit(&week,0,1,&slot,false)==-1);
    assert(!week.days[0].slots[1].group && panel_schedule_group_days(&week,group)==6);
    assert(panel_schedule_edit(&week,1,1,NULL,false)==-1);
    assert(!week.days[2].slots[2].group);
    panel_schedule_copy_day(&week,3,7);
    assert(panel_schedule_group_days(&week,week.days[3].slots[0].group)==15);
    assert(panel_schedule_encode(PANEL_PLAN_CV,&week,text));
    assert(panel_heishamon_configure("pump",360000));
    panel_settings_init();
    panel_settings_schedule(PANEL_PLAN_CV, &week); assert(!week.enabled);
    assert(panel_settings_save_room_target(180));
    assert(panel_schedule_decode(PANEL_PLAN_CV, "1|0700195-2010800200-000||||||2230175-400",&week));
    assert(panel_settings_save_schedule(PANEL_PLAN_CV, &week));
    panel_settings_sync_begin();
    const char *topic="heisha_panel/pump/schedule";
    panel_settings_sync_receive(topic,PANEL_SCHEDULE_EMPTY,8,false);
    send_ok=false; tick(false); uptime+=6;
    panel_settings_sync_receive(topic,PANEL_SCHEDULE_EMPTY,8,true);
    panel_settings_schedule(PANEL_PLAN_CV, &week); assert(week.enabled);
    send_ok=true; tick(false); tick(true); target(180);
    assert(panel_schedule_now()==0);
    stamp=1704092340; // 2024-01-01 Monday 06:59 UTC
    assert(panel_schedule_now()/1440%7 == 0 && panel_schedule_now()%1440 == 419);
    tick(false); target(180);
    tick(true); target(175);
    stamp+=60; tick(true); target(195);
    assert(scheduled_options==0x201);
    scheduled_options=0;
    int prior=writes;
    tick(true); assert(prior==writes);
    assert(!scheduled_options);
    assert(panel_settings_save_room_target(216));
    tick(true); stamp+=60; tick(false); tick(true); target(216);
    panel_settings_sync_begin(); tick(true); uptime+=3; tick(true); target(216);
    stamp+=59*60; tick(false); target(216); tick(true); target(200);
    panel_settings_sync_receive(topic,PANEL_SCHEDULE_EMPTY,8,false);
    stamp+=86400*7; tick(true); target(200);
    panel_settings_schedule(PANEL_PLAN_CV, &week); assert(!week.enabled);
    setenv("TZ","CET-1CEST,M3.5.0/2,M10.5.0/3",1); tzset();
    assert(panel_schedule_decode(PANEL_PLAN_CV, "1|||||||0200180-0000230195-0000300200-000",&week));
    assert(panel_settings_save_schedule(PANEL_PLAN_CV, &week));
    stamp=1729989000; // 2024-10-27 00:30 UTC, first 02:30
    tick(true); tick(true); target(195);
    assert(panel_settings_save_room_target(210)); tick(true);
    stamp+=1800; tick(true); target(210);
    stamp+=1800; tick(true); target(210);
    stamp+=1800; tick(true); target(200);
    // A disconnected master must not publish the failed slot as a follower.
    stamp+=86400*7; send_ok=false; tick(true);
    prior=writes;
    uptime+=6; send_ok=true; tick(false); assert(writes==prior);
    panel_settings_sync_receive("heisha_panel/pump/room_target","18.5",4,false);
    target(185);
    // A manual change made after a failed automatic write is still pending.
    stamp+=86400*7; send_ok=false; tick(true);
    assert(panel_settings_save_room_target(205));
    prior=writes;
    uptime+=6; send_ok=true; tick(false); assert(writes==prior+1);
    target(205);
    // Separate goals, deadlines and manual holds, including simultaneous events.
    setenv("TZ","UTC",1); tzset();
    stamp=1704092340;
    assert(!panel_schedule_decode(PANEL_PLAN_TANK, "1|0700390-000||||||", &week));
    assert(!panel_schedule_decode(PANEL_PLAN_TANK, "1|0700760-000||||||", &week));
    assert(!panel_schedule_decode(PANEL_PLAN_TANK, "1|0700525-000||||||", &week));
    assert(panel_schedule_decode(PANEL_PLAN_TANK, "1|0700750-0020800400-000||||||2230510-000", &week));
    assert(!panel_settings_save_schedule(PANEL_PLAN_CV, &week));
    assert(panel_settings_save_schedule(PANEL_PLAN_TANK, &week));
    assert(panel_schedule_decode(PANEL_PLAN_CV, "1|0700195-2010800200-000||||||2230175-400", &week));
    assert(panel_settings_save_schedule(PANEL_PLAN_CV, &week));
    tick(false);
    int goal;
    uint64_t revision;
    assert(!panel_tank_goal_publication(&goal,&revision));
    tick(true); target(175);
    assert(panel_tank_goal_publication(&goal,&revision) && goal==51 && !tank_slots);
    panel_tank_goal_published(revision);
    tick(true); assert(tank_slots==1);
    stamp+=60; tick(true); target(195);
    assert(scheduled_options==0x2201);
    assert(panel_tank_goal_publication(&goal,&revision) && goal==75);
    panel_tank_goal_published(revision); tick(true);
    assert(panel_tank_goal_set(53));
    tick(false); tick(true);
    assert(panel_tank_goal_publication(&goal,&revision) && goal==53);
    panel_tank_goal_published(revision);
    stamp+=3600; tick(true); target(200);
    assert(panel_tank_goal_publication(&goal,&revision) && goal==40);
    tick(false);
    assert(!panel_tank_goal_publication(&goal,&revision));
    assert(panel_tank_goal_set(54));
    stamp+=86400*7; tick(true);
    assert(panel_tank_goal_publication(&goal,&revision) && goal==54);
    panel_tank_goal_published(revision); tick(true);
    assert(panel_tank_goal_publication(&goal,&revision) && goal==40);
    assert(panel_tank_goal_set(55)); tick(false);
    assert(panel_tank_goal_publication(&goal,&revision) && goal==55);
    panel_settings_schedule(PANEL_PLAN_TANK, &week);
    panel_schedule_copy_day(&week,0,6);
    assert(panel_settings_save_schedule(PANEL_PLAN_TANK, &week));
    // Reload both locally saved plans without any MQTT replay.
    assert(panel_heishamon_configure("pump",360000));
    panel_settings_init();
    panel_settings_schedule(PANEL_PLAN_TANK, &week);
    assert(week.enabled && week.days[0].count==2 && week.days[0].slots[0].tenths==750);
    assert(panel_schedule_group_days(&week,week.days[0].slots[0].group)==7);
    assert(week.days[2].slots[0].options==PLAN_ON);
    panel_settings_schedule(PANEL_PLAN_CV, &week);
    assert(week.enabled && week.days[0].count==2 && week.days[0].slots[0].tenths==195);
    assert(week.days[0].slots[0].options==0x201);
    // Mode-only events leave both targets alone and never replay on takeover.
    stamp=1704092340;
    assert(panel_schedule_decode(PANEL_PLAN_TANK, "1|0700000-002||||||", &week));
    assert(panel_settings_save_schedule(PANEL_PLAN_TANK, &week));
    assert(panel_schedule_decode(PANEL_PLAN_CV, "1|0700000-041||||||", &week));
    assert(panel_settings_save_schedule(PANEL_PLAN_CV, &week));
    assert(panel_settings_save_room_target(225));
    scheduled_options=0;
    tick(false); uptime+=6; tick(true); tick(true);
    assert(!scheduled_options);
    prior=writes;
    stamp+=60; tick(true); target(225);
    assert(scheduled_options==0x2041 && writes==prior);
    scheduled_options=0;
    tick(false); tick(true);
    assert(!scheduled_options);
    // A missed temperature still applies when a later mode-only time has elapsed.
    assert(panel_schedule_decode(PANEL_PLAN_CV,"1|0700000-0410730200-4000800000-030||||||",&week));
    assert(panel_settings_save_schedule(PANEL_PLAN_CV,&week));
    assert(panel_schedule_decode(PANEL_PLAN_TANK,"1|0700000-0020730520-0020800000-002||||||",&week));
    assert(panel_settings_save_schedule(PANEL_PLAN_TANK,&week));
    tick(false); stamp+=65*60; tick(true);
    target(200);
    assert(!scheduled_options);
    assert(panel_tank_goal_publication(&goal,&revision) && goal==52);
    panel_tank_goal_published(revision);
    assert(panel_settings_save_room_target(225));
    tick(true); tick(false); tick(true); target(225);
    assert(!scheduled_options);
    // Pause CV while both plans have commands waiting for pump feedback.
    stamp+=86400*7-5*60;
    tick(true);
    assert(scheduled_options==0x2030);
    panel_settings_schedule(PANEL_PLAN_CV,&week);
    week.enabled=false;
    assert(panel_settings_save_schedule(PANEL_PLAN_CV,&week));
    assert(scheduled_options==0x2000);
    tick(false);
    assert(!scheduled_options);
    // Spring forward skips 02:30. Catch up the temperature without the boost.
    setenv("TZ","CET-1CEST,M3.5.0/2,M10.5.0/3",1); tzset();
    assert(panel_schedule_decode(PANEL_PLAN_CV,"1|||||||0130180-0000230210-300",&week));
    assert(panel_settings_save_schedule(PANEL_PLAN_CV,&week));
    stamp=1711846740; // 2024-03-31 00:59 UTC
    tick(true); tick(true); target(180);
    stamp+=60; tick(true); target(210);
    assert(!scheduled_options);
    puts("Schedule validation, week boundaries, replay, ownership, manual hold and DST passed.");
}
'''
with tempfile.TemporaryDirectory(prefix="heisha-schedule-") as tmp:
    source = Path(tmp) / "schedule.c"
    source.write_text(HARNESS)
    binary = Path(tmp) / "probe"
    subprocess.run([*shlex.split(os.environ.get("HOST_CC", "cc")), "-std=c11", "-pthread",
        "-D_POSIX_C_SOURCE=200809L", "-Dtime=schedule_time", "-Dclock_gettime=schedule_clock",
        "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
        "-I", str(ROOT / "main"), "-I", str(DESKTOP / "_deps/panel_cjson-src"), str(source),
        *(str(ROOT / "main" / name) for name in ("panel_schedule.c", "panel_settings.c", "panel_heishamon.c")),
        str(DESKTOP / "libheisha_settings.a"), str(DESKTOP / "libheisha_cjson.a"),
        *shlex.split(subprocess.check_output(["curl-config", "--libs"], text=True)), "-lm", "-o", str(binary)], check=True)
    subprocess.run([str(binary)], env=dict(os.environ, TZ="UTC", HEISHA_SETTINGS_FILE=tmp+"/settings.conf"),
                   check=True, timeout=10)

#ifndef ESP_PLATFORM
#define _POSIX_C_SOURCE 200809L
#endif
#include "panel_psram.h"
#include "panel_gui.h"
#if defined(ESP_PLATFORM) || defined(PANEL_WIFI_UI_TEST)
#define PANEL_RADIO_UI
#include "panel_wifi_setup.h"
#endif
#include "lvgl.h"
#include "panel_heishamon.h"
#include "panel_time.h"
#include "panel_settings.h"
#include "panel_control.h"
#include "panel_room.h"
#include "panel_master.h"
#include <stdio.h>
#include <inttypes.h>
#include <math.h>
#include <string.h>

/* All dimensions use a 720 px design grid; the S3 scales it to 480 px. */
static int32_t screen_size;
static bool compact;
static lv_obj_t *settings_overlay, *details_overlay, *details_status;
static lv_obj_t *detail_values[18];
static void refresh(lv_timer_t *timer);
static const char *zone_sensor_name(const panel_hm_snapshot_t *state);
static lv_timer_t *refresh_timer;
typedef struct {
    lv_obj_t *current, *target, *status, *arc, *subtitle, *reading, *unit;
} thermostat_view_t;
static thermostat_view_t thermostats[2], expanded_cv;
static void thermostat(lv_obj_t *parent, int x, int y, bool tank, thermostat_view_t *view);
static lv_obj_t *tank_target_buttons[2], *expanded_tank_buttons[2], *home_power_buttons[2];
static lv_obj_t *tank_overlay, *cv_power_button, *tank_power_button, *tank_cycle, *tank_pump_target, *tank_threshold, *tank_command_message;
static thermostat_view_t expanded_tank;
static void open_tank(lv_event_t *event);
static lv_obj_t *metric_values[3], *connection_label[2], *connection_dot[2], *fault_label;
static lv_obj_t *compressor_label, *power_label;
static lv_obj_t *settings_host, *settings_message, *settings_keyboard, *settings_sensor, *settings_target;
static lv_obj_t *tank_control_switch;
static lv_obj_t *powerful_toggle[2], *curve_auto_switch, *curve_auto_label;
static lv_obj_t *powerful_threshold_value, *powerful_stop_value;
static char displayed_host[PANEL_SETTINGS_HOST_MAX + 1];
static bool tank_control_save_failed;
static bool settings_closing, mqtt_closing;
#ifdef PANEL_RADIO_UI
static bool setup_active, checking_host, importing_broker;
static lv_obj_t *wifi_next, *host_choices;
static bool discovering_host;
static void setup_finish(lv_event_t *event);
#else
#define setup_active false
#endif
static lv_obj_t *mqtt_overlay, *mqtt_mode, *mqtt_address, *mqtt_address_label;
static lv_obj_t *mqtt_message, *mqtt_keyboard, *mqtt_description;
static lv_obj_t *settings_icon, *details_icon, *panel_count;
static lv_obj_t *cv_overlay, *cv_message, *cv_command_message, *cv_heating_caption;
static bool cv_target_save_failed, tank_target_save_failed;
static lv_obj_t *cv_control_values[5], *cv_request_caption;
static struct {
    lv_obj_t *button;
    panel_cv_action_t action;
    int value;
} cv_buttons[18];
static unsigned cv_button_count;
static PANEL_EXTERNAL_BSS char sensor_options[PANEL_ROOM_DISCOVERY_MAX + 2][PANEL_ROOM_TOPIC_MAX + 1];
static size_t sensor_option_count;
static PANEL_EXTERNAL_BSS char target_options[PANEL_ROOM_SENSOR_MAX + 2][PANEL_ROOM_TOPIC_MAX + 1];
static size_t target_option_count;
/* GUI-thread scratch buffers keep discovery off the firmware task stack. */
static PANEL_EXTERNAL_BSS panel_room_snapshot_t room_view, target_view;

static void meter_details(char *text, size_t capacity, const panel_meter_t *meter)
{
    char battery[8] = "--";
    if (meter->battery != PANEL_BATTERY_UNKNOWN)
        snprintf(battery, sizeof(battery), "%u%%", meter->battery);
    snprintf(text, capacity, "RH %u%%  Bat %s  %d dBm", meter->humidity, battery, meter->rssi);
}

static void append_sensor_option(char *options, const char *topic, const panel_room_sensor_t *sensor)
{
    strcat(options, "\n");
    const char *id = panel_room_meter_id(topic);
    if (!id) {
        strcat(options, topic);
        return;
    }
    char name[PANEL_ROOM_TOPIC_MAX + 1];
    if (sensor && sensor->local_meter && sensor->temperature.known && sensor->radio_ms == sensor->temperature.updated_ms) {
        char details[40];
        meter_details(details, sizeof(details), &sensor->meter);
        snprintf(name, sizeof(name), "Meter Plus %.12s  %s", id, details);
    } else
        snprintf(name, sizeof(name), "Meter Plus %.12s  %s", id,
                 sensor && sensor->temperature.known ? "MQTT" : "Waiting for data");
    strcat(options, name);
}

static void refresh_topic_options(lv_obj_t *dropdown, const panel_room_snapshot_t *view, uint64_t now,
                                  char entries[][PANEL_ROOM_TOPIC_MAX + 1], size_t *count)
{
    if (!dropdown || lv_dropdown_is_open(dropdown)) return;
    const char *pending = view->selected;
    static PANEL_EXTERNAL_BSS char options[(PANEL_ROOM_DISCOVERY_MAX + 2) * (PANEL_ROOM_TOPIC_MAX + 2)];
    strcpy(options, "None");
    (*count) = 1;
    entries[0][0] = 0;
    for (size_t i = 0; i < view->count; ++i) {
        if (!panel_room_topic_visible(view, i, now)) continue;
        strcpy(entries[(*count)++], view->sensors[i].topic);
        append_sensor_option(options, view->sensors[i].topic, &view->sensors[i]);
    }
    unsigned selected = 0;
    for (size_t i = 1; i < (*count); ++i)
        if (!strcmp(pending, entries[i])) selected = (unsigned)i;
    if (*pending && !selected) {
        selected = (unsigned)(*count);
        strcpy(entries[(*count)++], pending);
        append_sensor_option(options, pending, NULL);
    }
    if (strcmp(lv_dropdown_get_options(dropdown), options)) lv_dropdown_set_options(dropdown, options);
    lv_dropdown_set_selected(dropdown, selected);
}

static void refresh_sensor_options(void)
{
    uint64_t now = panel_now_ms();
    panel_room_snapshot(now, &room_view);
    panel_target_snapshot(&target_view);
    refresh_topic_options(settings_sensor, &room_view, now, sensor_options, &sensor_option_count);
    refresh_topic_options(settings_target, &target_view, now, target_options, &target_option_count);
}

#define BG       0x0C161C
#define CARD     0x15242D
#define BORDER   0x263943
#define TEXT     0xF0F5F5
#define MUTED    0x91A7B2
#define HEAT     0xF3AF73
#define WATER    0x7BCEDB

static int32_t px(int32_t value)
{
    return value * screen_size / 720;
}

static const lv_font_t *small_font(void)
{
    return compact ? &lv_font_montserrat_12 : &lv_font_montserrat_16;
}

static const lv_font_t *body_font(void)
{
    return compact ? &lv_font_montserrat_14 : &lv_font_montserrat_20;
}

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h,
                     uint32_t color, int radius)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, px(x), px(y));
    lv_obj_set_size(obj, px(w), px(h));
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, px(radius), 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, int x, int y,
                       const lv_font_t *font, uint32_t color)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_label_set_text(obj, text);
    lv_obj_set_style_text_font(obj, font, 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(color), 0);
    lv_obj_set_pos(obj, px(x), px(y));
    return obj;
}

static lv_obj_t *centered(lv_obj_t *parent, const char *text, int y,
                     const lv_font_t *font, uint32_t color)
{
    lv_obj_t *obj = label(parent, text, 0, y, font, color);
    lv_obj_set_width(obj, lv_pct(100));
    lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
    return obj;
}

static void cv_close(lv_event_t *event)
{
    (void)event;
    if (cv_overlay) lv_obj_delete(cv_overlay);
    cv_overlay = cv_message = cv_command_message = cv_heating_caption = NULL;
    cv_power_button = NULL;
    memset(&expanded_cv, 0, sizeof(expanded_cv));
}

static void cv_adjust(lv_event_t *event)
{
    int step = (int)(intptr_t)lv_event_get_user_data(event);
    /* Include feedback received since the last GUI refresh in this adjustment. */
    refresh(NULL);
    panel_room_control_input_t room;
    panel_room_control_input(&room);
    int current = room.target.known ? (int)lroundf(room.target.value * 10) : 200;
    int next = current + step;
    if (next < PANEL_ROOM_TARGET_MIN || next > PANEL_ROOM_TARGET_MAX) return;
    if (!panel_settings_save_room_target(next)) {
        cv_target_save_failed = true;
        if (cv_message) lv_label_set_text(cv_message, "Cannot save room target; try again");
        refresh(NULL);
        return;
    }
    cv_target_save_failed = false;
    if (cv_message) lv_label_set_text(cv_message, "Room target saved");
    refresh(NULL);
}

static void cv_target_buttons(lv_obj_t *parent, int width, int y)
{
    const char *names[] = {"-", "+"};
    for (int i = 0; i < 2; ++i) {
        lv_obj_t *button = box(parent, i ? width - 88 : 20, y, 68, 44, BORDER, 12);
        lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(button, cv_adjust, LV_EVENT_CLICKED,
                           (void *)(intptr_t)(i ? PANEL_ROOM_TARGET_STEP : -PANEL_ROOM_TARGET_STEP));
        lv_obj_center(label(button, names[i], 0, 0, body_font(), TEXT));
        if (lv_group_get_default()) lv_group_add_obj(lv_group_get_default(), button);
    }
}

static void tank_adjust(lv_event_t *event)
{
    tank_target_save_failed = !panel_settings_adjust_tank_target((int)(intptr_t)lv_event_get_user_data(event));
    refresh(NULL);
}

static void tank_buttons(lv_obj_t *parent, int width, int y, lv_obj_t **buttons)
{
    for (int i = 0; i < 2; ++i) {
        lv_obj_t *button = box(parent, i ? width - 88 : 20, y, 68, 44, BORDER, 12);
        buttons[i] = button;
        lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(button, tank_adjust, LV_EVENT_CLICKED, (void *)(intptr_t)(i ? 1 : -1));
        lv_obj_center(label(button, i ? "+" : "-", 0, 0, body_font(), TEXT));
        if (lv_group_get_default()) lv_group_add_obj(lv_group_get_default(), button);
    }
}

static lv_obj_t *target_readout(lv_obj_t *parent, int width, int y)
{
    lv_obj_t *target = label(parent, "-- °C", 96, y + 10, body_font(), TEXT);
    lv_obj_set_width(target, px(width - 192));
    lv_obj_set_style_text_align(target, LV_TEXT_ALIGN_CENTER, 0);
    return target;
}

static void cv_command_click(lv_event_t *event)
{
    unsigned index = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (index >= cv_button_count) return;
    bool accepted = cv_buttons[index].action == PANEL_CV_SHIFT ?
        panel_control_adjust_curve(cv_buttons[index].value) :
        panel_control_request(cv_buttons[index].action, cv_buttons[index].value);
    if (!accepted)
        lv_label_set_text(cv_command_message, "Control unavailable; check connection and feedback");
    refresh(NULL);
}

static void cv_control_button(lv_obj_t *parent, const char *name, int x, int y, int width, int height,
                              panel_cv_action_t action, int value)
{
    unsigned index = cv_button_count++;
    lv_obj_t *button = box(parent, x, y, width, height, BORDER, 12);
    cv_buttons[index].button = button;
    cv_buttons[index].action = action;
    cv_buttons[index].value = value;
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(button, cv_command_click, LV_EVENT_CLICKED, (void *)(uintptr_t)index);
    lv_obj_center(label(button, name, 0, 0, small_font(), TEXT));
    if (lv_group_get_default()) lv_group_add_obj(lv_group_get_default(), button);
}

static void function_power_click(lv_event_t *event)
{
    bool tank = (bool)(uintptr_t)lv_event_get_user_data(event);
    panel_cv_command_snapshot_t state; panel_control_snapshot(&state);
    bool accepted = state.functions_known && panel_control_set_function(tank, !(tank ? state.tank_on : state.cv_on));
    refresh(NULL);
    if (!accepted) {
        lv_obj_t *message = tank ? tank_command_message : cv_command_message;
        if (message) lv_label_set_text(message, "Control unavailable; check connection and feedback");
    }
}

static void show_switch(lv_obj_t *control, bool on)
{
    /* Open the screen at the current position. Animate subsequent changes. */
    bool animate = lv_obj_get_style_anim_duration(control, 0) != 0;
    if (lv_obj_has_state(control, LV_STATE_CHECKED) != on) {
        if (on) lv_obj_add_state(control, LV_STATE_CHECKED);
        else lv_obj_remove_state(control, LV_STATE_CHECKED);
        if (animate) lv_obj_send_event(control, LV_EVENT_VALUE_CHANGED, NULL);
    }
    if (!animate) lv_obj_set_style_anim_duration(control, 160, 0);
}

static lv_obj_t *slide_switch(lv_obj_t *parent, int x, int y, lv_event_cb_t click, bool option)
{
    lv_obj_t *control = lv_switch_create(parent);
    lv_obj_remove_style_all(control);
    /* Only show saved preferences or confirmed pump feedback. */
    lv_obj_remove_flag(control, LV_OBJ_FLAG_CHECKABLE);
    lv_obj_set_pos(control, px(x), px(y));
    lv_obj_set_size(control, px(76), px(44));
    lv_obj_set_ext_click_area(control, px(7));
    lv_obj_set_style_radius(control, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(control, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(control, lv_color_hex(0x46565F), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(control, lv_color_hex(0x34C759), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(control, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_bg_color(control, lv_color_white(), LV_PART_KNOB);
    lv_obj_set_style_radius(control, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(control, -px(4), LV_PART_KNOB);
    lv_obj_add_event_cb(control, click, LV_EVENT_CLICKED, (void *)(uintptr_t)option);
    return control;
}

static lv_obj_t *function_power_button(lv_obj_t *parent, bool tank)
{
    const int size = 44;
    lv_obj_t *button = box(parent, 254, 22, size, size, CARD, size / 2);
    lv_obj_set_style_border_width(button, 1, 0);
    lv_obj_set_style_border_color(button, lv_color_hex(BORDER), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(button, function_power_click, LV_EVENT_CLICKED, (void *)(uintptr_t)tank);
    lv_obj_center(label(button, LV_SYMBOL_POWER, 0, 0,
        compact ? &lv_font_montserrat_20 : &lv_font_montserrat_26, MUTED));
    if (lv_group_get_default()) lv_group_add_obj(lv_group_get_default(), button);
    return button;
}

static lv_obj_t *back_button(lv_obj_t *parent, lv_event_cb_t callback)
{
    lv_obj_t *button = box(parent, 604, 14, 92, 48, BG, 14);
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(button, 1, 0);
    lv_obj_set_style_border_color(button, lv_color_hex(BORDER), 0);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, NULL);
    label(button, LV_SYMBOL_LEFT, 10, 16, small_font(), MUTED);
    label(button, "Back", 32, 16, small_font(), MUTED);
    if (lv_group_get_default()) lv_group_add_obj(lv_group_get_default(), button);
    return button;
}

static void tank_control_click(lv_event_t *event)
{
    bool enabled = !lv_obj_has_state(lv_event_get_target(event), LV_STATE_CHECKED);
    tank_control_save_failed = !panel_settings_save_independent_tank_control(enabled);
    refresh(NULL);
}

static void tank_close(lv_event_t *event)
{
    (void)event;
    if (tank_overlay) lv_obj_delete(tank_overlay);
    tank_overlay = tank_power_button = tank_cycle = tank_pump_target = tank_threshold = tank_command_message = NULL;
    tank_control_switch = NULL;
    tank_control_save_failed = false;
    memset(&expanded_tank, 0, sizeof(expanded_tank));
    memset(expanded_tank_buttons, 0, sizeof(expanded_tank_buttons));
}

static void open_tank(lv_event_t *event)
{
    (void)event;
    if (tank_overlay || cv_overlay || settings_overlay || details_overlay) return;
    tank_overlay = box(lv_screen_active(), 0, 0, 720, 720, BG, 0);
    back_button(tank_overlay, tank_close);
    lv_obj_t *reading = box(tank_overlay, 24, 72, 320, 332, CARD, 24);
    label(reading, "TANK", 24, 18, body_font(), WATER);
    expanded_tank.subtitle = label(reading, "Hot water", 24, 48, small_font(), MUTED);
    tank_power_button = function_power_button(reading, true);
    expanded_tank.arc = lv_arc_create(reading);
    lv_obj_remove_style_all(expanded_tank.arc);
    lv_obj_set_pos(expanded_tank.arc, px(60), px(82));
    lv_obj_set_size(expanded_tank.arc, px(200), px(200));
    lv_arc_set_rotation(expanded_tank.arc, 135); lv_arc_set_bg_angles(expanded_tank.arc, 0, 270);
    lv_obj_set_style_arc_color(expanded_tank.arc, lv_color_hex(WATER), LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(expanded_tank.arc, lv_color_hex(0x2C4954), LV_PART_MAIN);
    lv_obj_set_style_arc_width(expanded_tank.arc, px(9), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(expanded_tank.arc, px(9), LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(expanded_tank.arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(expanded_tank.arc, true, LV_PART_MAIN);
    lv_obj_remove_flag(expanded_tank.arc, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    expanded_tank.reading = centered(reading, "WATER", 112, small_font(), WATER);
    expanded_tank.current = centered(reading, "--", 138, compact ? &lv_font_montserrat_32 : &lv_font_montserrat_48, TEXT);
    expanded_tank.unit = centered(reading, "°C", 194, body_font(), MUTED);
    expanded_tank.status = centered(reading, "", 238, small_font(), MUTED);
    tank_buttons(reading, 320, 276, expanded_tank_buttons);
    expanded_tank.target = target_readout(reading, 320, 276);
    lv_obj_t *target = box(tank_overlay, 364, 72, 332, 332, CARD, 24);
    label(target, "Pump target", 20, 18, small_font(), MUTED);
    tank_pump_target = label(target, "-- °C", 20, 48, compact ? &lv_font_montserrat_24 : &lv_font_montserrat_32, TEXT);
    box(target, 20, 104, 292, 1, BORDER, 0);
    label(target, "Reheat threshold", 20, 182, small_font(), MUTED);
    tank_threshold = label(target, "-- °C", 20, 212, body_font(), TEXT);
    lv_obj_t *control = box(tank_overlay, 24, 424, 672, 184, CARD, 24);
    label(control, "Tank control", 24, 22, body_font(), WATER);
    lv_obj_t *setting = label(control, "Prevent unnecessary tank heating", 24, 68, small_font(), MUTED);
    lv_obj_set_width(setting, px(520));
    lv_label_set_long_mode(setting, LV_LABEL_LONG_WRAP);
    tank_control_switch = slide_switch(control, 572, 56, tank_control_click, false);
    tank_cycle = label(control, "", 24, 132, small_font(), TEXT);
    lv_obj_set_width(tank_cycle, px(624));
    tank_command_message = label(tank_overlay, "", 32, 634, small_font(), MUTED);
    lv_obj_set_width(tank_command_message, px(656));
    lv_label_set_long_mode(tank_command_message, LV_LABEL_LONG_WRAP);
    refresh(NULL);
}

static void toggle_curve_auto(lv_event_t *event)
{
    bool enabled = !lv_obj_has_state(lv_event_get_target(event), LV_STATE_CHECKED);
    if (!panel_settings_save_curve_auto(enabled)) {
        lv_label_set_text(cv_command_message, "Cannot save Auto setting");
        return;
    }
    refresh(NULL);
}

static void open_cv(lv_event_t *event)
{
    (void)event;
    if (cv_overlay || tank_overlay || settings_overlay || details_overlay) return;
    cv_overlay = box(lv_screen_active(), 0, 0, 720, 720, BG, 0);
    lv_obj_add_flag(cv_overlay, LV_OBJ_FLAG_CLICKABLE);
    /* A fixed square layout keeps every action visible on both displays. */
    back_button(cv_overlay, cv_close);

    lv_obj_t *reading = box(cv_overlay, 24, 72, 320, 332, CARD, 24);
    label(reading, "CV", 24, 18, body_font(), HEAT);
    expanded_cv.subtitle = label(reading, "", 24, 48, small_font(), MUTED);
    cv_power_button = function_power_button(reading, false);
    expanded_cv.arc = lv_arc_create(reading);
    lv_obj_remove_style_all(expanded_cv.arc);
    lv_obj_set_pos(expanded_cv.arc, px(60), px(82));
    lv_obj_set_size(expanded_cv.arc, px(200), px(200));
    lv_arc_set_rotation(expanded_cv.arc, 135);
    lv_arc_set_bg_angles(expanded_cv.arc, 0, 270);
    lv_obj_set_style_arc_color(expanded_cv.arc, lv_color_hex(HEAT), LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(expanded_cv.arc, lv_color_hex(0x4A3F37), LV_PART_MAIN);
    lv_obj_set_style_arc_width(expanded_cv.arc, px(9), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(expanded_cv.arc, px(9), LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(expanded_cv.arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(expanded_cv.arc, true, LV_PART_MAIN);
    lv_obj_remove_flag(expanded_cv.arc, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    expanded_cv.reading = centered(reading, "ROOM", 112, small_font(), HEAT);
    expanded_cv.current = centered(reading, "--", 138,
        compact ? &lv_font_montserrat_32 : &lv_font_montserrat_48, TEXT);
    expanded_cv.unit = centered(reading, "°C", 194, body_font(), MUTED);
    expanded_cv.status = centered(reading, "", 238, small_font(), MUTED);

    lv_obj_t *target = box(cv_overlay, 364, 72, 332, 332, CARD, 24);
    cv_target_buttons(reading, 320, 276);
    expanded_cv.target = target_readout(reading, 320, 276);
    box(target, 20, 104, 292, 1, BORDER, 0);
    cv_heating_caption = label(target, "Space heating", 20, 18, small_font(), MUTED);
    label(target, "Heating control", 20, 182, small_font(), MUTED);
    cv_control_values[0] = label(target, "--", 20, 48, body_font(), HEAT);
    cv_control_values[1] = label(target, "--", 218, 182, small_font(), HEAT);
    for (int i = 0; i < 2; ++i) {
        lv_obj_set_width(cv_control_values[i], px(i ? 94 : 292));
        lv_label_set_long_mode(cv_control_values[i], LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(cv_control_values[i], i ? LV_TEXT_ALIGN_RIGHT : LV_TEXT_ALIGN_LEFT, 0);
    }
    cv_button_count = 0;
    cv_control_button(target, "Comfort", 20, 212, 140, 52, PANEL_CV_COMFORT, 0);
    cv_control_button(target, "Efficiency", 172, 212, 140, 52, PANEL_CV_EFFICIENCY, 1);

    lv_obj_t *power = box(cv_overlay, 24, 420, 320, 132, CARD, 24);
    lv_obj_t *quiet_card = box(cv_overlay, 364, 420, 332, 132, CARD, 24);
    label(power, "Powerful", 20, 18, body_font(), TEXT);
    label(quiet_card, "Quiet", 20, 18, body_font(), TEXT);
    cv_control_values[2] = label(power, "--", 224, 22, small_font(), HEAT);
    cv_control_values[3] = label(quiet_card, "--", 236, 22, small_font(), HEAT);
    const char *powerful[] = {"Off", "30 min", "60 min", "90 min"};
    const char *quiet[] = {"Off", "1", "2", "3"};
    for (int i = 0; i < 4; ++i) {
        cv_control_button(power, powerful[i], 16 + i * 74, 62, 66, 52, PANEL_CV_POWERFUL, i);
        cv_control_button(quiet_card, quiet[i], 16 + i * 77, 62, 69, 52, PANEL_CV_QUIET, i);
    }
    lv_obj_t *curve = box(cv_overlay, 24, 568, 672, 86, CARD, 24);
    cv_request_caption = label(curve, "Curve shift", 20, 14, small_font(), MUTED);
    cv_control_values[4] = label(curve, "--", 20, 40, body_font(), HEAT);
    curve_auto_label = label(curve, "Auto", 222, 31, body_font(), TEXT);
    curve_auto_switch = slide_switch(curve, 284, 21, toggle_curve_auto, false);
    cv_control_button(curve, "-1 K", 384, 18, 120, 50, PANEL_CV_SHIFT, -1);
    cv_control_button(curve, "+1 K", 520, 18, 132, 50, PANEL_CV_SHIFT, 1);

    cv_message = label(cv_overlay, "", 24, 668, small_font(), MUTED);
    lv_obj_set_width(cv_message, px(320));
    lv_label_set_long_mode(cv_message, LV_LABEL_LONG_WRAP);
    cv_command_message = label(cv_overlay, "", 364, 668, small_font(), MUTED);
    lv_obj_set_width(cv_command_message, px(332));
    lv_label_set_long_mode(cv_command_message, LV_LABEL_LONG_WRAP);
    refresh(NULL);
}

static void close_settings(lv_event_t *event)
{
    (void)event;
    if(settings_overlay != NULL) {
        settings_closing = mqtt_closing = true;
        lv_obj_delete(settings_overlay);
        settings_overlay = NULL;
        settings_host = settings_message = settings_keyboard = settings_sensor = settings_target = powerful_threshold_value = powerful_stop_value = NULL;
        mqtt_overlay = mqtt_mode = mqtt_address = mqtt_address_label = NULL;
        mqtt_message = mqtt_keyboard = mqtt_description = NULL;
        settings_closing = mqtt_closing = false;
    }
}

static void hide_keyboard(lv_event_t *event)
{
    (void)event;
    if (settings_keyboard) lv_obj_add_flag(settings_keyboard, LV_OBJ_FLAG_HIDDEN);
}

static void address_layout(lv_obj_t *keyboard, bool ip)
{
    lv_keyboard_set_mode(keyboard, ip ? LV_KEYBOARD_MODE_USER_1 : LV_KEYBOARD_MODE_USER_2);
    const lv_font_t *large = compact ? &lv_font_montserrat_24 : &lv_font_montserrat_32;
    lv_obj_set_style_text_font(keyboard, ip ? large : body_font(), 0);
}

static void address_key(lv_event_t *event)
{
    lv_obj_t *keyboard = lv_event_get_current_target(event);
    uint32_t index = lv_buttonmatrix_get_selected_button(keyboard);
    if (index == LV_BUTTONMATRIX_BUTTON_NONE) return;
    const char *key = lv_buttonmatrix_get_button_text(keyboard, index);
    if (!key) return;
    if (!strcmp(key, "1#")) address_layout(keyboard, true);
    else if (!strcmp(key, "abc")) address_layout(keyboard, false);
    else if (!strcmp(key, "ABC")) lv_keyboard_set_mode(keyboard, LV_KEYBOARD_MODE_USER_3);
    else lv_keyboard_def_event_cb(event);
}

static void edit_address(lv_event_t *event)
{
    lv_obj_t *keyboard = lv_event_get_user_data(event);
    // Keep a manual layout choice when tapping to reposition the cursor.
    if (!lv_obj_has_flag(keyboard, LV_OBJ_FLAG_HIDDEN)) return;
    const char *text = lv_textarea_get_text(lv_keyboard_get_textarea(keyboard));
    address_layout(keyboard, text[0] == '[' || text[strspn(text, "0123456789.:")] == 0);
    lv_obj_remove_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
}

static lv_obj_t *address_keyboard(lv_obj_t *parent, lv_obj_t *input, lv_event_cb_t done)
{
    // LVGL shares maps across keyboards. Leave the built-in Wi-Fi layouts intact.
    static const char *const ip[] = {
        "1", "2", "3", LV_SYMBOL_BACKSPACE, "\n",
        "4", "5", "6", "abc", "\n",
        "7", "8", "9", LV_SYMBOL_CLOSE, "\n",
        ".", "0", ":", LV_SYMBOL_OK, ""
    };
    static const char *const host[] = {
        "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
        "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
        "a", "s", "d", "f", "g", "h", "j", "k", "l", LV_SYMBOL_BACKSPACE, "\n",
        "z", "x", "c", "v", "b", "n", "m", "-", ".", ":", "\n",
        "1#", "ABC", "[", "]", LV_SYMBOL_LEFT, LV_SYMBOL_RIGHT, LV_SYMBOL_CLOSE, LV_SYMBOL_OK, ""
    };
    static const char *const host_upper[] = {
        "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "\n",
        "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
        "A", "S", "D", "F", "G", "H", "J", "K", "L", LV_SYMBOL_BACKSPACE, "\n",
        "Z", "X", "C", "V", "B", "N", "M", "-", ".", ":", "\n",
        "1#", "abc", "[", "]", LV_SYMBOL_LEFT, LV_SYMBOL_RIGHT, LV_SYMBOL_CLOSE, LV_SYMBOL_OK, ""
    };
    enum { action = LV_BUTTONMATRIX_CTRL_CHECKED | LV_BUTTONMATRIX_CTRL_NO_REPEAT };
    static const lv_buttonmatrix_ctrl_t ip_ctrl[] = {
        1, 1, 1, LV_BUTTONMATRIX_CTRL_CHECKED | 1,
        1, 1, 1, action | 1,
        1, 1, 1, action | 1,
        1, 1, 1, action | 1
    };
    static const lv_buttonmatrix_ctrl_t host_ctrl[] = {
        1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
        1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
        1, 1, 1, 1, 1, 1, 1, 1, 1, LV_BUTTONMATRIX_CTRL_CHECKED | 1,
        1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
        action | 1, action | 2, 1, 1, 1, 1, action | 1, action | 2
    };
    lv_obj_t *keyboard = lv_keyboard_create(parent);
    lv_obj_set_size(keyboard, px(720), px(310));
    lv_obj_align(keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(keyboard, input);
    lv_keyboard_set_map(keyboard, LV_KEYBOARD_MODE_USER_1, ip, ip_ctrl);
    lv_keyboard_set_map(keyboard, LV_KEYBOARD_MODE_USER_2, host, host_ctrl);
    lv_keyboard_set_map(keyboard, LV_KEYBOARD_MODE_USER_3, host_upper, host_ctrl);
    lv_obj_remove_event_cb(keyboard, lv_keyboard_def_event_cb);
    lv_obj_add_event_cb(keyboard, address_key, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(keyboard, done, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(keyboard, done, LV_EVENT_CANCEL, NULL);
    lv_obj_add_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(input, edit_address, LV_EVENT_FOCUSED, keyboard);
    lv_obj_add_event_cb(input, edit_address, LV_EVENT_CLICKED, keyboard);
    return keyboard;
}

#ifdef PANEL_RADIO_UI
static void dismiss_discovery(void)
{
    discovering_host = false;
    if (host_choices) lv_obj_add_flag(host_choices, LV_OBJ_FLAG_HIDDEN);
}
#endif

static void host_changed(lv_event_t *event)
{
#ifdef PANEL_RADIO_UI
    checking_host = false;
    dismiss_discovery();
#endif
    (void)event;
    if (settings_message) lv_obj_add_flag(settings_message, LV_OBJ_FLAG_HIDDEN);
}

static void show_settings_message(const char *text)
{
    lv_label_set_text(settings_message, text);
    lv_obj_remove_flag(settings_message, LV_OBJ_FLAG_HIDDEN);
}

/* Text commits when editing finishes; never reconnect on a partial hostname. */
static bool store_host(void)
{
    char normalized[PANEL_SETTINGS_HOST_MAX + 1];
    if (!panel_settings_normalize_host(lv_textarea_get_text(settings_host), normalized, sizeof(normalized))) {
        show_settings_message("Enter an IP address or hostname, optionally with :port");
        return false;
    }
    panel_settings_snapshot_t saved;
    panel_settings_snapshot(&saved);
    if (!strcmp(normalized, displayed_host)) strcpy(normalized, saved.host);
    if (strcmp(normalized, saved.host) && !panel_settings_save_host(normalized)) {
        show_settings_message("Cannot save settings; check storage and try again");
        return false;
    }
    strcpy(displayed_host, normalized);
    lv_textarea_set_text(settings_host, normalized);
    host_changed(NULL);
    return true;
}

static void host_finished(lv_event_t *event)
{
    (void)event;
    if (settings_host && !settings_closing && store_host() && lv_event_get_code(event) == LV_EVENT_READY)
        hide_keyboard(NULL);
}

static void settings_keyboard_done(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CANCEL) {
        panel_settings_snapshot_t saved;
        panel_settings_snapshot(&saved);
        strcpy(displayed_host, saved.host);
        lv_textarea_set_text(settings_host, saved.host);
        host_changed(NULL);
    } else if (!store_host()) return;
    hide_keyboard(NULL);
}

static void selection_changed(lv_event_t *event)
{
    lv_obj_t *object = lv_event_get_target(event);
    bool ok = false;
    if (object == settings_sensor) {
        unsigned selected = lv_dropdown_get_selected(settings_sensor);
        ok = selected < sensor_option_count && panel_settings_save_room_sensor(sensor_options[selected]);
    } else if (object == settings_target) {
        unsigned selected = lv_dropdown_get_selected(settings_target);
        ok = selected < target_option_count && panel_settings_save_target_topic(target_options[selected]);
    }
    if (!ok) show_settings_message("Cannot save setting; check storage and try again");
    else host_changed(NULL);
    hide_keyboard(NULL);
}

static void leave_settings(lv_event_t *event)
{
    (void)event;
    if (store_host()) close_settings(NULL);
}

static void reload_settings(lv_event_t *event)
{
    (void)event;
    if (!store_host()) return;
    panel_settings_reload();
    hide_keyboard(NULL);
}

static void mqtt_hide_keyboard(lv_event_t *event)
{
    (void)event;
    if (mqtt_keyboard) lv_obj_add_flag(mqtt_keyboard, LV_OBJ_FLAG_HIDDEN);
}

static bool mqtt_store(void);

static void mqtt_mode_changed(lv_event_t *event)
{
#ifdef PANEL_RADIO_UI
    importing_broker = false;
#endif
    (void)event;
    bool external = !mqtt_mode || lv_dropdown_get_selected(mqtt_mode) == 1;
    if (external) {
        lv_obj_remove_flag(mqtt_address_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(mqtt_address, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(mqtt_address_label, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(mqtt_address, LV_OBJ_FLAG_HIDDEN);
    }
    lv_label_set_text(mqtt_description, !mqtt_mode ? "Leave empty to disconnect." :
                      external ? "Enter a broker address to connect." :
                      "HeishaMon connects directly to this panel.");
    lv_label_set_text(mqtt_message, "");
    mqtt_hide_keyboard(NULL);
    if (event && !setup_active) mqtt_store();
}

static bool mqtt_store(void)
{
    bool external = !mqtt_mode || lv_dropdown_get_selected(mqtt_mode) == 1;
    const char *address = lv_textarea_get_text(mqtt_address);
    char host[PANEL_SETTINGS_HOST_MAX + 1];
    int port;
    bool valid_address = panel_settings_mqtt_address(address, host, sizeof(host), &port);
    /* An empty field disconnects an external-only panel. */
    if (external && !valid_address && (mqtt_mode || *address)) {
        lv_label_set_text(mqtt_message, "Enter a broker IP address or hostname, optionally with :port");
        return false;
    }
    if (!external && !valid_address) address = "";
    panel_settings_snapshot_t previous;
    panel_settings_snapshot(&previous);
    char normalized[PANEL_SETTINGS_HOST_MAX + 1] = "";
    if (valid_address) {
        int length = snprintf(normalized, sizeof(normalized), strchr(host, ':') ? "[%s]:%d" : "%s:%d", host, port);
        if (length < 0 || (size_t)length >= sizeof(normalized)) {
            lv_label_set_text(mqtt_message, "Broker address including port is too long");
            return false;
        }
    }
    if ((setup_active || external != previous.mqtt_external || strcmp(normalized, previous.mqtt_address)) &&
        !panel_settings_save_mqtt(external, address)) {
        lv_label_set_text(mqtt_message, "Cannot save MQTT settings; check storage and try again");
        return false;
    }
    panel_settings_snapshot_t settings;
    panel_settings_snapshot(&settings);
    lv_textarea_set_text(mqtt_address, settings.mqtt_address);
    lv_label_set_text(mqtt_message, "");
    return true;
}

static void mqtt_address_changed(lv_event_t *event)
{
#ifdef PANEL_RADIO_UI
    importing_broker = false;
#endif
    (void)event;
    lv_label_set_text(mqtt_message, "");
}

static void mqtt_address_finished(lv_event_t *event)
{
    (void)event;
    if (mqtt_address && !mqtt_closing && (setup_active || mqtt_store()) && lv_event_get_code(event) == LV_EVENT_READY)
        mqtt_hide_keyboard(NULL);
}

static void mqtt_keyboard_done(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CANCEL) {
        panel_settings_snapshot_t saved;
        panel_settings_snapshot(&saved);
        if (mqtt_mode) lv_dropdown_set_selected(mqtt_mode, saved.mqtt_external ? 1 : 0);
        lv_textarea_set_text(mqtt_address, saved.mqtt_address);
        mqtt_mode_changed(NULL);
    } else if (!setup_active && !mqtt_store()) return;
    mqtt_hide_keyboard(NULL);
}

static void mqtt_leave(lv_event_t *event)
{
    (void)event;
    if (!setup_active && !mqtt_store()) return;
#ifdef PANEL_RADIO_UI
    importing_broker = false;
#endif
    mqtt_closing = true;
    if (mqtt_overlay) lv_obj_delete(mqtt_overlay);
    mqtt_overlay = mqtt_mode = mqtt_address = mqtt_address_label = NULL;
    mqtt_message = mqtt_keyboard = mqtt_description = NULL;
    mqtt_closing = false;
}

#ifdef PANEL_RADIO_UI
static void import_broker(lv_event_t *event)
{
    (void)event;
    if (importing_broker) return;
    mqtt_hide_keyboard(NULL);
    importing_broker = true;
    lv_label_set_text(mqtt_message, "Reading broker from HeishaMon...");
    panel_settings_request_broker();
}

static void refresh_broker_import(void)
{
    char address[PANEL_SETTINGS_HOST_MAX + 1];
    if (!panel_settings_broker_result(address, sizeof(address))) return;
    importing_broker = false;
    if (!*address) {
        lv_label_set_text(mqtt_message, "No usable broker found. Enter the address manually.");
        return;
    }
    lv_dropdown_set_selected(mqtt_mode, 1);
    lv_textarea_set_text(mqtt_address, address);
    mqtt_mode_changed(NULL);
}

static lv_obj_t *setup_button(lv_obj_t *parent, const char *text, int x, int y, int width, lv_event_cb_t action)
{
    lv_obj_t *button = box(parent, x, y, width, 60, WATER, 14);
    lv_obj_set_style_bg_color(button, lv_color_hex(MUTED), LV_STATE_PRESSED);
    lv_obj_add_event_cb(button, action, LV_EVENT_CLICKED, NULL);
    lv_obj_center(label(button, text, 0, 0, body_font(), BG));
    return button;
}
#endif

static void open_mqtt_settings(lv_event_t *event)
{
    (void)event;
    if (mqtt_overlay || (!setup_active && !store_host())) return;
    hide_keyboard(NULL);
    mqtt_overlay = box(settings_overlay, 0, 0, 720, 720, BG, 0);
    lv_obj_add_flag(mqtt_overlay, LV_OBJ_FLAG_CLICKABLE);
    label(mqtt_overlay, "MQTT settings", 32, 22,
          compact ? &lv_font_montserrat_24 : &lv_font_montserrat_32, TEXT);
#ifndef PANEL_MQTT_EXTERNAL_ONLY
    label(mqtt_overlay, "Connection", 32, 130, body_font(), WATER);
    mqtt_mode = lv_dropdown_create(mqtt_overlay);
    lv_obj_set_pos(mqtt_mode, px(32), px(174));
    lv_obj_set_size(mqtt_mode, px(setup_active ? 300 : 656), px(64));
    lv_dropdown_set_options(mqtt_mode, "Internal broker\nExternal broker");
    lv_obj_set_style_text_font(mqtt_mode, body_font(), 0);
    lv_obj_set_style_text_color(mqtt_mode, lv_color_hex(TEXT), 0);
    lv_obj_set_style_bg_color(mqtt_mode, lv_color_hex(CARD), 0);
    lv_obj_set_style_border_color(mqtt_mode, lv_color_hex(BORDER), 0);
    lv_obj_t *list = lv_dropdown_get_list(mqtt_mode);
    lv_obj_set_style_text_font(list, body_font(), 0);
    lv_obj_set_style_text_color(list, lv_color_hex(TEXT), 0);
    lv_obj_set_style_bg_color(list, lv_color_hex(CARD), 0);
#endif
    int address_y = mqtt_mode ? 322 : 174;
    mqtt_address_label = label(mqtt_overlay, mqtt_mode ? "Broker IP / hostname" : "External broker IP / hostname",
                               32, address_y - 44, body_font(), WATER);
    mqtt_address = lv_textarea_create(mqtt_overlay);
    lv_obj_set_pos(mqtt_address, px(32), px(address_y));
    lv_obj_set_size(mqtt_address, px(656), px(64));
    lv_textarea_set_one_line(mqtt_address, true);
    lv_textarea_set_max_length(mqtt_address, PANEL_SETTINGS_HOST_MAX);
    lv_textarea_set_placeholder_text(mqtt_address, "e.g. 192.0.2.10:1883");
    lv_obj_set_style_text_font(mqtt_address, body_font(), 0);
    lv_obj_set_style_text_color(mqtt_address, lv_color_hex(TEXT), 0);
    lv_obj_set_style_bg_color(mqtt_address, lv_color_hex(CARD), 0);
    lv_obj_set_style_border_color(mqtt_address, lv_color_hex(BORDER), 0);
    mqtt_description = label(mqtt_overlay, "", 32, address_y + 104, body_font(), MUTED);
    lv_obj_set_width(mqtt_description, px(656));
    lv_label_set_long_mode(mqtt_description, LV_LABEL_LONG_WRAP);
    mqtt_message = label(mqtt_overlay, "", 32, mqtt_mode ? 552 : 340, small_font(), MUTED);
    lv_obj_set_width(mqtt_message, px(656));
    lv_label_set_long_mode(mqtt_message, LV_LABEL_LONG_WRAP);
    back_button(mqtt_overlay, mqtt_leave);
#ifdef PANEL_RADIO_UI
    if (setup_active) {
        label(mqtt_overlay, "Step 3 of 3", 32, 78, small_font(), MUTED);
        setup_button(mqtt_overlay, "Use HeishaMon broker", 348, 176, 340, import_broker);
        setup_button(mqtt_overlay, "Finish setup", 32, 622, 656, setup_finish);
    }
#endif
    mqtt_keyboard = address_keyboard(mqtt_overlay, mqtt_address, mqtt_keyboard_done);

    if (lv_group_get_default()) {
        if (mqtt_mode) lv_group_add_obj(lv_group_get_default(), mqtt_mode);
        lv_group_add_obj(lv_group_get_default(), mqtt_address);
    }
    panel_settings_snapshot_t settings;
    panel_settings_snapshot(&settings);
    if (mqtt_mode) {
        lv_dropdown_set_selected(mqtt_mode, settings.mqtt_external ? 1 : 0);
        lv_obj_add_event_cb(mqtt_mode, mqtt_mode_changed, LV_EVENT_VALUE_CHANGED, NULL);
    }
    lv_textarea_set_text(mqtt_address, settings.mqtt_address);
    mqtt_mode_changed(NULL);
    lv_obj_add_event_cb(mqtt_address, mqtt_address_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(mqtt_address, mqtt_address_finished, LV_EVENT_DEFOCUSED, NULL);
    lv_obj_add_event_cb(mqtt_address, mqtt_address_finished, LV_EVENT_READY, NULL);
    if (!setup_active) refresh(NULL);
}

static void set_text(lv_obj_t *object, const char *text)
{
    if (strcmp(lv_label_get_text(object), text)) lv_label_set_text(object, text);
}

static void display_powerful_threshold(lv_obj_t *value, int tenths)
{
    char text[24];
    snprintf(text, sizeof(text), "%d.%d °C", tenths / 10, tenths % 10);
    set_text(value, text);
}

static void toggle_powerful(lv_event_t *event)
{
    hide_keyboard(NULL);
    bool stop = (intptr_t)lv_event_get_user_data(event) != 0;
    panel_settings_snapshot_t settings;
    panel_settings_snapshot(&settings);
    bool enabled = !(stop ? settings.powerful_stop_enabled : settings.powerful_start_enabled);
    if (!panel_settings_save_powerful_enabled(stop, enabled)) {
        show_settings_message("Cannot save Powerful setting");
        return;
    }
    show_switch(powerful_toggle[stop], enabled);
}

static void adjust_powerful_threshold(lv_event_t *event)
{
    hide_keyboard(NULL);
    panel_settings_snapshot_t settings;
    panel_settings_snapshot(&settings);
    int button = (int)(intptr_t)lv_event_get_user_data(event);
    bool stop = button >= 2;
    int current = stop ? settings.powerful_stop_tenths : settings.powerful_threshold_tenths;
    int step = stop ? PANEL_POWERFUL_STOP_STEP : PANEL_ROOM_TARGET_STEP;
    int next = current + ((button & 1) ? step : -step);
    if (next < 0 || next > PANEL_POWERFUL_THRESHOLD_MAX) return;
    if (!(stop ? panel_settings_save_powerful_stop(next) : panel_settings_save_powerful_threshold(next))) {
        show_settings_message("Cannot save Powerful threshold");
        return;
    }
    host_changed(NULL);
    display_powerful_threshold(stop ? powerful_stop_value : powerful_threshold_value, next);
}

#ifdef PANEL_RADIO_UI
static lv_obj_t *ble_overlay, *ble_list, *ble_note;
typedef struct {
    char id[13];
    lv_obj_t *share, *use, *reading;
} meter_row_t;
/* Discovered meters plus saved permissions and a selected, missing meter. */
static PANEL_EXTERNAL_BSS meter_row_t ble_rows[2 * PANEL_ROOM_SENSOR_MAX + 1];
static size_t ble_count;

static void close_bluetooth(lv_event_t *event)
{
    (void)event;
    lv_obj_delete(ble_overlay);
    ble_overlay = NULL;
}

static void update_meter_checks(void)
{
    const char *selected = panel_room_meter_id(room_view.selected);
    for (size_t i = 0; i < ble_count; ++i)
        lv_obj_set_state(ble_rows[i].use, LV_STATE_CHECKED, selected && !strncmp(ble_rows[i].id, selected, 12));
}

static void toggle_meter(lv_event_t *event)
{
    meter_row_t *row = lv_event_get_user_data(event);
    lv_obj_t *check = lv_event_get_target(event);
    bool enabled = lv_obj_has_state(check, LV_STATE_CHECKED);
    bool ok;
    if (check == row->share) {
        ok = panel_settings_share_meter(row->id, enabled);
    } else {
        char topic[48];
        snprintf(topic, sizeof(topic), "sensors/switchbot_%s/temperature", row->id);
        panel_room_snapshot(panel_now_ms(), &room_view);
        /* A peer may have changed the selection since the last GUI refresh. */
        ok = (!enabled && strcmp(topic, room_view.selected)) ||
             panel_settings_save_room_sensor(enabled ? topic : "");
    }
    set_text(ble_note, ok ? "" : "Could not save setting. Check storage and try again.");
    if (!ok) lv_obj_set_state(check, LV_STATE_CHECKED, !enabled);
    refresh_sensor_options();
    /* Do not delete the active checkbox inside its own event handler. */
    update_meter_checks();
}

static lv_obj_t *meter_checkbox(lv_obj_t *parent, int x, meter_row_t *row)
{
    lv_obj_t *check = lv_checkbox_create(parent);
    lv_checkbox_set_text(check, "");
    lv_obj_set_pos(check, px(x), px(8));
    lv_obj_set_size(check, px(76), px(68));
    lv_obj_set_style_text_font(check, body_font(), 0);
    lv_obj_set_style_pad_left(check, px(23), 0);
    lv_obj_set_style_pad_top(check, px(19), 0);
    lv_obj_add_event_cb(check, toggle_meter, LV_EVENT_VALUE_CHANGED, row);
    return check;
}

static void add_meter_row(const char *id)
{
    meter_row_t *row = &ble_rows[ble_count];
    strcpy(row->id, id);
    lv_obj_t *card = box(ble_list, 0, ble_count++ * 94, 644, 84, CARD, 14);
    label(card, row->id, 18, 12, body_font(), TEXT);
    row->reading = label(card, "", 18, 48, small_font(), WATER);
    row->share = meter_checkbox(card, 426, row);
    row->use = meter_checkbox(card, 548, row);
}

typedef struct {
    char id[13];
    const panel_room_sensor_t *sensor;
    bool shared;
} visible_meter_t;

static visible_meter_t *visible_meter(visible_meter_t *meters, size_t *count, const char *id)
{
    for (size_t i = 0; i < *count; ++i)
        if (!strncmp(meters[i].id, id, 12)) return &meters[i];
    visible_meter_t *entry = &meters[(*count)++];
    snprintf(entry->id, sizeof(entry->id), "%.12s", id);
    return entry;
}

static void refresh_bluetooth(void)
{
    if (!ble_overlay) return;
    panel_meter_sharing_t sharing;
    panel_room_meter_sharing(&sharing);
    static PANEL_EXTERNAL_BSS visible_meter_t meters[2 * PANEL_ROOM_SENSOR_MAX + 1];
    memset(meters, 0, sizeof(meters));
    size_t count = 0;
    for (size_t i = 0; i < room_view.count; ++i) {
        const panel_room_sensor_t *sensor = &room_view.sensors[i];
        const char *id = panel_room_meter_id(sensor->topic);
        if (id && (sensor->temperature.known || sensor->local_meter))
            visible_meter(meters, &count, id)->sensor = sensor;
    }
    for (size_t i = 0; i < sharing.count; ++i)
        visible_meter(meters, &count, sharing.ids[i])->shared = true;
    const char *selected = panel_room_meter_id(room_view.selected);
    if (selected) visible_meter(meters, &count, selected);

    /* Rebuild only when identities change. Expired unselected, unshared
     * meters disappear even if the user leaves this screen open. */
    bool changed = count != ble_count;
    for (size_t i = 0; !changed && i < count; ++i)
        changed = strcmp(meters[i].id, ble_rows[i].id) != 0;
    if (changed) {
        lv_obj_clean(ble_list);
        ble_count = 0;
        for (size_t i = 0; i < count; ++i) add_meter_row(meters[i].id);
    }
    update_meter_checks();
    for (size_t i = 0; i < count; ++i) {
        meter_row_t *row = &ble_rows[i];
        const panel_room_sensor_t *sensor = meters[i].sensor;
        bool local = sensor && sensor->local_meter;
        lv_obj_set_state(row->share, LV_STATE_CHECKED, meters[i].shared);
        lv_obj_set_state(row->share, LV_STATE_DISABLED, !meters[i].shared && !local);
        char text[96] = "Waiting for data";
        if (sensor && sensor->temperature.known) {
            double value = sensor->temperature.value;
            if (local && sensor->radio_ms == sensor->temperature.updated_ms) {
                char details[40];
                meter_details(details, sizeof(details), &sensor->meter);
                snprintf(text, sizeof(text), "%.1f °C   %s", value, details);
            } else snprintf(text, sizeof(text), "%.1f °C   MQTT", value);
        }
        set_text(row->reading, text);
    }
    if (!ble_count) set_text(ble_note, "No Meter Plus sensors found yet.");
    else if (!strcmp(lv_label_get_text(ble_note), "No Meter Plus sensors found yet."))
        set_text(ble_note, "");
}

static void open_bluetooth(lv_event_t *event)
{
    (void)event;
    hide_keyboard(NULL);
    ble_overlay = box(lv_screen_active(), 0, 0, 720, 720, BG, 0);
    label(ble_overlay, "Bluetooth", 32, 22, compact ? &lv_font_montserrat_24 : &lv_font_montserrat_32, TEXT);
    back_button(ble_overlay, close_bluetooth);
    label(ble_overlay, "Share via MQTT from one panel per sensor.", 32, 86, small_font(), MUTED);
    label(ble_overlay, "Use sets the room sensor for all panels.", 32, 114, small_font(), MUTED);
    label(ble_overlay, "SwitchBot Meter Plus", 48, 166, body_font(), WATER);
    label(ble_overlay, "Share", 466, 166, body_font(), WATER);
    label(ble_overlay, "Use", 598, 166, body_font(), WATER);
    ble_list = box(ble_overlay, 32, 212, 656, 432, BG, 0);
    lv_obj_add_flag(ble_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(ble_list, LV_DIR_VER);
    ble_note = label(ble_overlay, "", 32, 660, small_font(), HEAT);
    ble_count = 0;
    panel_room_snapshot(panel_now_ms(), &room_view);
    refresh_bluetooth();
}

static lv_obj_t *wifi_overlay, *wifi_list, *wifi_name, *wifi_password, *wifi_keyboard;
static lv_obj_t *wifi_status, *wifi_note, *wifi_keys;
static PANEL_EXTERNAL_BSS panel_wifi_view_t wifi_view;
static unsigned displayed_scan;

static void setup_host(void);

static bool wifi_ready(void)
{
    return wifi_view.ssid[0] && wifi_view.ip[0] && !wifi_view.testing &&
           !wifi_view.save_failed && !wifi_view.unavailable;
}

static void close_wifi(lv_event_t *event)
{
    (void)event;
    lv_obj_delete(wifi_overlay);
    wifi_overlay = NULL;
}

static void setup_wifi_next(lv_event_t *event)
{
    panel_wifi_snapshot(&wifi_view);
    if (!wifi_ready()) return;
    close_wifi(event);
    setup_host();
}

static void wifi_edit(lv_event_t *event)
{
    lv_keyboard_set_textarea(wifi_keyboard, lv_event_get_target(event));
    lv_obj_remove_flag(wifi_keys, LV_OBJ_FLAG_HIDDEN);
}

static void wifi_extra_key(lv_event_t *event)
{
    lv_obj_t *keys = lv_event_get_target(event);
    uint32_t index = lv_buttonmatrix_get_selected_button(keys);
    if (index != LV_BUTTONMATRIX_BUTTON_NONE)
        lv_textarea_add_text(lv_keyboard_get_textarea(wifi_keyboard), lv_buttonmatrix_get_button_text(keys, index));
}

static void wifi_keyboard_done(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_READY &&
        lv_keyboard_get_textarea(wifi_keyboard) == wifi_name) {
        lv_keyboard_set_textarea(wifi_keyboard, wifi_password);
    } else {
        lv_obj_add_flag(wifi_keys, LV_OBJ_FLAG_HIDDEN);
    }
}

static void wifi_select(lv_event_t *event)
{
    lv_obj_t *row = lv_event_get_target(event);
    lv_textarea_set_text(wifi_name, lv_label_get_text(lv_obj_get_child(row, 0)));
    lv_textarea_set_text(wifi_password, "");
    lv_label_set_text(wifi_note, "");
    lv_keyboard_set_textarea(wifi_keyboard, wifi_password);
    lv_obj_remove_flag(wifi_keys, LV_OBJ_FLAG_HIDDEN);
}

static void refresh_wifi(void)
{
    if (!wifi_overlay) return;
    panel_wifi_snapshot(&wifi_view);
    if (setup_active) {
        if (wifi_ready()) lv_obj_remove_flag(wifi_next, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(wifi_next, LV_OBJ_FLAG_HIDDEN);
    }
    if (wifi_view.unavailable) lv_label_set_text(wifi_status, "Wi-Fi unavailable. Restart the panel.");
    else if (wifi_view.testing) lv_label_set_text(wifi_status, "Connecting... Waiting for an IP address.");
    else if (wifi_view.save_failed) lv_label_set_text(wifi_status, "Could not save Wi-Fi settings. Try again.");
    else if (wifi_view.failed && *wifi_view.ip)
        lv_label_set_text_fmt(wifi_status, "Attempt failed. Back on %s   %s", wifi_view.ssid, wifi_view.ip);
    else if (wifi_view.failed) lv_label_set_text(wifi_status, "Connection failed. Check the network and password.");
    else if (*wifi_view.ip) lv_label_set_text_fmt(wifi_status, "Connected to %s   %s", wifi_view.ssid, wifi_view.ip);
    else if (*wifi_view.ssid) lv_label_set_text_fmt(wifi_status, "Connecting to %s...", wifi_view.ssid);
    else lv_label_set_text(wifi_status, "Choose a 2.4 GHz network or enter its name.");

    if (wifi_view.scanning) {
        lv_label_set_text(wifi_note, "Scanning...");
        return;
    }
    if (displayed_scan == wifi_view.scan_id) return;
    displayed_scan = wifi_view.scan_id;
    lv_obj_clean(wifi_list);
    lv_label_set_text(wifi_note, wifi_view.scan_failed ? "Scan failed. Try again." :
                      wifi_view.count ? "WPA2 / WPA3 networks" : "No supported networks found. Try scanning again.");
    for (unsigned i = 0; i < wifi_view.count; ++i) {
        const panel_wifi_network_t *network = &wifi_view.networks[i];
        lv_obj_t *row = box(wifi_list, 0, i * 70, 644, 62, CARD, 12);
        lv_obj_add_event_cb(row, wifi_select, LV_EVENT_CLICKED, NULL);
        lv_obj_t *name = label(row, network->ssid, 16, 16, body_font(), TEXT);
        lv_obj_set_width(name, px(490));
        lv_label_set_long_mode(name, LV_LABEL_LONG_CLIP);
        lv_obj_t *signal = label(row, "", 516, 18, small_font(), WATER);
        lv_label_set_text_fmt(signal, "%d dBm", network->rssi);
    }
}

static void wifi_action(lv_event_t *event)
{
    panel_wifi_snapshot(&wifi_view);
    if (wifi_view.testing || wifi_view.scanning || wifi_view.unavailable) return;
    if (lv_event_get_user_data(event)) {
        const char *name = lv_textarea_get_text(wifi_name);
        const char *password = lv_textarea_get_text(wifi_password);
        if (!panel_wifi_connect(name, password)) {
            lv_label_set_text(wifi_note, !*name || strlen(name) > 32 ? "Network name must be 1-32 bytes." :
                              "Use 8-63 password bytes or a 64-digit hexadecimal key.");
            return;
        }
        lv_textarea_set_text(wifi_password, "");
        lv_label_set_text(wifi_note, "");
    } else {
        panel_wifi_scan();
    }
    lv_obj_add_flag(wifi_keys, LV_OBJ_FLAG_HIDDEN);
    refresh_wifi();
}

static lv_obj_t *wifi_input(int y, const char *hint, bool password)
{
    lv_obj_t *input = lv_textarea_create(wifi_overlay);
    lv_obj_set_pos(input, px(32), px(y));
    lv_obj_set_size(input, px(656), px(64));
    lv_textarea_set_one_line(input, true);
    lv_textarea_set_password_mode(input, password);
    lv_textarea_set_max_length(input, password ? 65 : 33);
    lv_textarea_set_placeholder_text(input, hint);
    lv_obj_set_style_text_font(input, body_font(), 0);
    lv_obj_set_style_text_color(input, lv_color_hex(TEXT), 0);
    lv_obj_set_style_bg_color(input, lv_color_hex(CARD), 0);
    lv_obj_set_style_border_color(input, lv_color_hex(BORDER), 0);
    lv_obj_add_event_cb(input, wifi_edit, LV_EVENT_CLICKED, NULL);
    return input;
}

static void open_wifi(lv_event_t *event)
{
    (void)event;
    if (wifi_overlay) return;
    if (settings_overlay) hide_keyboard(NULL);
    wifi_overlay = box(lv_screen_active(), 0, 0, 720, 720, BG, 0);
    label(wifi_overlay, "Wi-Fi", 32, 22, compact ? &lv_font_montserrat_24 : &lv_font_montserrat_32, TEXT);
    if (setup_active) {
        label(wifi_overlay, "Step 1 of 3", 190, 32, small_font(), MUTED);
        wifi_next = setup_button(wifi_overlay, "Next", 536, 10, 152, setup_wifi_next);
    } else back_button(wifi_overlay, close_wifi);
    wifi_status = label(wifi_overlay, "", 32, 78, small_font(), WATER);
    lv_obj_set_width(wifi_status, px(656));
    wifi_name = wifi_input(130, "Network name (SSID)", false);
    wifi_password = wifi_input(212, "Password", true);
    for (int i = 0; i < 2; ++i) {
        lv_obj_t *button = box(wifi_overlay, 32 + i * 336, 292, 320, 60, i ? WATER : BORDER, 14);
        lv_obj_add_event_cb(button, wifi_action, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_center(label(button, i ? "Connect" : "Scan", 0, 0, body_font(), i ? BG : TEXT));
    }
    wifi_note = label(wifi_overlay, "", 32, 370, small_font(), MUTED);
    wifi_list = box(wifi_overlay, 32, 410, 656, 294, BG, 0);
    lv_obj_add_flag(wifi_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(wifi_list, LV_DIR_VER);
    // Include the printable ASCII symbols missing from the standard LVGL keyboard.
    static const char *const extras[] = {"1","2","3","4","5","6","7","8","9","0","^","~","|","`",""};
    wifi_keys = box(wifi_overlay, 0, 410, 720, 310, BG, 0);
    lv_obj_t *extra = lv_buttonmatrix_create(wifi_keys);
    lv_buttonmatrix_set_map(extra, extras);
    lv_obj_set_size(extra, px(720), px(60));
    lv_obj_set_style_pad_all(extra, px(4), 0);
    lv_obj_set_style_pad_column(extra, px(3), 0);
    lv_obj_set_style_text_font(extra, small_font(), 0);
    lv_obj_add_event_cb(extra, wifi_extra_key, LV_EVENT_VALUE_CHANGED, NULL);
    wifi_keyboard = lv_keyboard_create(wifi_keys);
    lv_obj_set_size(wifi_keyboard, px(720), px(250));
    lv_obj_align(wifi_keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_text_font(wifi_keyboard, small_font(), 0);
    lv_obj_add_flag(wifi_keys, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(wifi_keyboard, wifi_keyboard_done, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(wifi_keyboard, wifi_keyboard_done, LV_EVENT_CANCEL, NULL);
    panel_wifi_snapshot(&wifi_view);
    lv_textarea_set_text(wifi_name, wifi_view.ssid);
    displayed_scan = wifi_view.scan_id - 1;
    panel_wifi_scan();
    refresh_wifi();
}
#endif

static void host_input(const char *host)
{
    label(settings_overlay, "HeishaMon IP / hostname", 32, 112, body_font(), WATER);
    settings_host = lv_textarea_create(settings_overlay);
    lv_obj_set_pos(settings_host, px(32), px(154));
    lv_obj_set_size(settings_host, px(430), px(64));
    lv_textarea_set_one_line(settings_host, true);
    lv_textarea_set_max_length(settings_host, PANEL_SETTINGS_HOST_MAX);
    lv_textarea_set_placeholder_text(settings_host, "e.g. heishamon.local");
    lv_obj_set_style_text_font(settings_host, body_font(), 0);
    lv_obj_set_style_text_color(settings_host, lv_color_hex(TEXT), 0);
    lv_obj_set_style_bg_color(settings_host, lv_color_hex(CARD), 0);
    lv_obj_set_style_border_color(settings_host, lv_color_hex(BORDER), 0);
    lv_obj_set_style_text_color(settings_host, lv_color_hex(TEXT), LV_PART_CURSOR);
    if (lv_group_get_default()) lv_group_add_obj(lv_group_get_default(), settings_host);
    strcpy(displayed_host, host);
    lv_textarea_set_text(settings_host, host);
    lv_obj_add_event_cb(settings_host, host_changed, LV_EVENT_VALUE_CHANGED, NULL);
    if (setup_active) return;
    lv_obj_add_event_cb(settings_host, host_finished, LV_EVENT_DEFOCUSED, NULL);
    lv_obj_add_event_cb(settings_host, host_finished, LV_EVENT_READY, NULL);
}

#ifdef PANEL_RADIO_UI
static void setup_back_wifi(lv_event_t *event)
{
    checking_host = false;
    dismiss_discovery();
    host_choices = NULL;
    close_settings(event);
    open_wifi(NULL);
}

static void setup_connect(lv_event_t *event)
{
    (void)event;
    hide_keyboard(NULL);
    if (checking_host) {
        panel_hm_snapshot_t state;
        panel_heishamon_snapshot(panel_now_ms(), &state);
        if (state.http_status != PANEL_HM_UNAVAILABLE) return;
    }
    char host[PANEL_SETTINGS_HOST_MAX + 1];
    if (!panel_settings_normalize_host(lv_textarea_get_text(settings_host), host, sizeof(host)) || !*host) {
        show_settings_message("Enter an IP address or hostname, optionally with :port");
        return;
    }
    dismiss_discovery();
    if (!panel_settings_setup_connect(host)) {
        show_settings_message("Cannot save setup. Check storage and try again.");
        return;
    }
    lv_textarea_set_text(settings_host, host);
    checking_host = true;
    show_settings_message("Connecting to HeishaMon...");
}

static void setup_keyboard_done(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CANCEL) settings_keyboard_done(event);
    else setup_connect(event);
}

static void choose_host(lv_event_t *event)
{
    lv_obj_t *button = lv_event_get_current_target(event);
    hide_keyboard(NULL);
    lv_textarea_set_text(settings_host, lv_label_get_text(lv_obj_get_child(button, 0)));
    show_settings_message("Tap Connect to check this address.");
}

static void refresh_discovery(void)
{
    char ip[16];
    if (!panel_settings_discovery_result(ip)) return;
    discovering_host = false;
    if (!*ip) {
        show_settings_message("HeishaMon not found. Enter an IP address or hostname.");
        return;
    }
    show_settings_message("HeishaMon found. Use the name or IP address?");
    host_choices = box(settings_overlay, 32, 326, 656, 60, BG, 0);
    setup_button(host_choices, PANEL_SETUP_HOST, 0, 0, 320, choose_host);
    setup_button(host_choices, ip, 336, 0, 320, choose_host);
}

static void setup_host(void)
{
    settings_overlay = box(lv_screen_active(), 0, 0, 720, 720, BG, 0);
    label(settings_overlay, "HeishaMon", 32, 22,
          compact ? &lv_font_montserrat_24 : &lv_font_montserrat_32, TEXT);
    label(settings_overlay, "Step 2 of 3", 32, 78, small_font(), MUTED);
    back_button(settings_overlay, setup_back_wifi);
    panel_settings_snapshot_t settings;
    panel_settings_snapshot(&settings);
    host_input(settings.host);
    setup_button(settings_overlay, "Connect", 478, 154, 210, setup_connect);
    discovering_host = true;
    panel_settings_discover_host();
    settings_message = label(settings_overlay, "Looking for " PANEL_SETUP_HOST "...", 32, 240, body_font(), WATER);
    lv_obj_set_width(settings_message, px(656));
    settings_keyboard = address_keyboard(settings_overlay, settings_host, setup_keyboard_done);
}

static void setup_refresh(panel_hm_status_t status)
{
    if (status == PANEL_HM_LIVE) {
        checking_host = false;
        show_settings_message("HeishaMon connected");
        open_mqtt_settings(NULL);
    } else if (status == PANEL_HM_UNAVAILABLE) {
        // Keep watching the worker's retries until the user edits the address or goes back.
        set_text(settings_message, "Cannot read HeishaMon. Retrying automatically...");
    } else {
        panel_settings_snapshot_t settings;
        panel_settings_snapshot(&settings);
        set_text(settings_message, settings.status);
    }
}

static void setup_finish(lv_event_t *event)
{
    if (importing_broker || !mqtt_store()) return;
    close_settings(event);
    panel_gui_start();
}
#endif

static void open_settings(lv_event_t *event)
{
    (void)event;
    if(settings_overlay != NULL || details_overlay != NULL) return;
    settings_overlay = box(lv_screen_active(), 0, 0, 720, 720, BG, 0);
    lv_obj_add_flag(settings_overlay, LV_OBJ_FLAG_CLICKABLE);
    label(settings_overlay, "Settings", 32, 22,
          compact ? &lv_font_montserrat_24 : &lv_font_montserrat_32, TEXT);
#ifdef PANEL_RADIO_UI
    lv_obj_t *ble = box(settings_overlay, 208, 14, 166, 48, CARD, 14);
    lv_obj_add_event_cb(ble, open_bluetooth, LV_EVENT_CLICKED, NULL);
    lv_obj_center(label(ble, "Bluetooth", 0, 0, body_font(), TEXT));
    lv_obj_t *wifi = box(settings_overlay, 384, 14, 96, 48, CARD, 14);
    lv_obj_add_event_cb(wifi, open_wifi, LV_EVENT_CLICKED, NULL);
    lv_obj_center(label(wifi, "Wi-Fi", 0, 0, body_font(), TEXT));
    lv_obj_t *mqtt = box(settings_overlay, 490, 14, 100, 48, CARD, 14);
#else
    lv_obj_t *mqtt = box(settings_overlay, 436, 14, 152, 48, CARD, 14);
#endif
    lv_obj_add_flag(mqtt, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(mqtt, open_mqtt_settings, LV_EVENT_CLICKED, NULL);
    lv_obj_center(label(mqtt, "MQTT", 0, 0, body_font(), TEXT));
    if (lv_group_get_default()) lv_group_add_obj(lv_group_get_default(), mqtt);
    panel_settings_snapshot_t settings_view;
    panel_settings_snapshot(&settings_view);
    host_input(settings_view.host);
    lv_obj_t *reload = box(settings_overlay, 478, 154, 210, 64, BORDER, 14);
    lv_obj_update_layout(settings_host);
    lv_obj_set_height(reload, lv_obj_get_height(settings_host));
    lv_obj_add_flag(reload, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(reload, reload_settings, LV_EVENT_CLICKED, NULL);
    lv_obj_t *reload_text = label(reload, "Reload readings", 0, 0, body_font(), TEXT);
    lv_obj_center(reload_text);
    box(settings_overlay, 32, 238, 656, 1, BORDER, 0);
    box(settings_overlay, 32, 476, 656, 1, BORDER, 0);
    back_button(settings_overlay, leave_settings);
    label(settings_overlay, "Room temperature sensor", 32, 254, body_font(), WATER);
    settings_sensor = lv_dropdown_create(settings_overlay);
    lv_obj_set_pos(settings_sensor, px(32), px(296));
    lv_obj_set_size(settings_sensor, px(656), px(56));
    lv_obj_set_style_text_font(settings_sensor, small_font(), 0);
    lv_obj_set_style_text_color(settings_sensor, lv_color_hex(TEXT), 0);
    lv_obj_set_style_bg_color(settings_sensor, lv_color_hex(CARD), 0);
    lv_obj_set_style_border_color(settings_sensor, lv_color_hex(BORDER), 0);
    lv_obj_t *list = lv_dropdown_get_list(settings_sensor);
    lv_obj_set_style_text_font(list, small_font(), 0);
    lv_obj_set_style_text_color(list, lv_color_hex(TEXT), 0);
    lv_obj_set_style_bg_color(list, lv_color_hex(CARD), 0);
    lv_obj_set_style_max_height(list, px(210), 0);
    if (lv_group_get_default()) lv_group_add_obj(lv_group_get_default(), settings_sensor);
    lv_obj_add_event_cb(settings_sensor, hide_keyboard, LV_EVENT_CLICKED, NULL);
    sensor_option_count = 0;
    refresh_sensor_options();
    label(settings_overlay, "Room target topic", 32, 364, body_font(), WATER);
    settings_target = lv_dropdown_create(settings_overlay);
    lv_obj_set_pos(settings_target, px(32), px(402));
    lv_obj_set_size(settings_target, px(656), px(56));
    lv_obj_set_style_text_font(settings_target, small_font(), 0);
    lv_obj_set_style_text_color(settings_target, lv_color_hex(TEXT), 0);
    lv_obj_set_style_bg_color(settings_target, lv_color_hex(CARD), 0);
    lv_obj_set_style_border_color(settings_target, lv_color_hex(BORDER), 0);
    list = lv_dropdown_get_list(settings_target);
    lv_obj_set_style_text_font(list, small_font(), 0);
    lv_obj_set_style_text_color(list, lv_color_hex(TEXT), 0);
    lv_obj_set_style_bg_color(list, lv_color_hex(CARD), 0);
    lv_obj_set_style_max_height(list, px(210), 0);
    if (lv_group_get_default()) lv_group_add_obj(lv_group_get_default(), settings_target);
    lv_obj_add_event_cb(settings_target, hide_keyboard, LV_EVENT_CLICKED, NULL);
    target_option_count = 0;
    refresh_sensor_options();
    lv_obj_add_event_cb(settings_sensor, selection_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(settings_target, selection_changed, LV_EVENT_VALUE_CHANGED, NULL);
    for (int row = 0; row < 2; ++row) {
        lv_obj_t *line = box(settings_overlay, 32, 490 + row * 78, 656, 66, BG, 0);
        powerful_toggle[row] = slide_switch(line, 0, 10, toggle_powerful, row);
        show_switch(powerful_toggle[row], row ? settings_view.powerful_stop_enabled : settings_view.powerful_start_enabled);
        label(line, row ? "Powerful off" : "Powerful (90 min)", 96, 0, body_font(), WATER);
        label(line, row ? "Degrees below target" : "Target exceeds room by",
              96, 34, small_font(), MUTED);
        lv_obj_t *value = label(line, "", 454, 18, body_font(), TEXT);
        lv_obj_set_width(value, px(120));
        lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_CENTER, 0);
        if (row) powerful_stop_value = value;
        else powerful_threshold_value = value;
        display_powerful_threshold(value, row ? settings_view.powerful_stop_tenths : settings_view.powerful_threshold_tenths);
        for (int i = 0; i < 2; ++i) {
            lv_obj_t *button = box(line, i ? 584 : 372, 0, 72, 64, BORDER, 14);
            lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(button, adjust_powerful_threshold, LV_EVENT_CLICKED, (void *)(intptr_t)(row * 2 + i));
            lv_obj_center(label(button, i ? "+" : "-", 0, 0, body_font(), TEXT));
            if (lv_group_get_default()) lv_group_add_obj(lv_group_get_default(), button);
        }
    }
    settings_message = label(settings_overlay, "", 32, 646, small_font(), MUTED);
    lv_obj_set_width(settings_message, px(656));
    lv_obj_add_flag(settings_message, LV_OBJ_FLAG_HIDDEN);
    settings_keyboard = address_keyboard(settings_overlay, settings_host, settings_keyboard_done);
}

static void close_details(lv_event_t *event)
{
    (void)event;
    if (details_overlay) {
        lv_obj_delete(details_overlay);
        details_overlay = NULL;
        details_status = NULL;
        memset(detail_values, 0, sizeof(detail_values));
    }
}

static void open_details(lv_event_t *event)
{
    (void)event;
    if (details_overlay || settings_overlay) return;
    details_overlay = box(lv_screen_active(), 0, 0, 720, 720, BG, 0);
    lv_obj_add_flag(details_overlay, LV_OBJ_FLAG_CLICKABLE);
    label(details_overlay, "Heat pump details", 32, 22,
          compact ? &lv_font_montserrat_24 : &lv_font_montserrat_32, TEXT);
    details_status = label(details_overlay, "", 32, 88, small_font(), MUTED);
    back_button(details_overlay, close_details);
    lv_obj_t *content = box(details_overlay, 32, 130, 656, 552, CARD, 20);
    lv_obj_add_flag(content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(content, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(content, LV_SCROLLBAR_MODE_ACTIVE);
    const char *names[] = {
        "Operating hours", "Heat pump starts", "CV backup heater", "Tank backup heater",
        "Return temperature", "Delta T (flow - return)", "Water pressure", "Controller sensor",
        "Heating control", "Curve correction", "Power source", "Electrical power", "Thermal power",
        "Zone 1 sensor", "Flow temperature", "Water target", "Pump tank target", "Tank reheat delta",
    };
    label(content, "Counters", 22, 18, body_font(), WATER);
    label(content, "Installation settings", 22, 704, body_font(), WATER);
    label(content, "Water temperatures", 22, 902, body_font(), WATER);
    for (int i = 0; i < 18; ++i) {
        int y;
        if (i >= 14) y = 944 + (i - 14) * 52;
        else if (i < 4) y = 56 + i * 52;
        else if (i == 13) y = 746;
        else if (i == 8 || i == 9) y = 798 + (i - 8) * 52;
        else y = 314 + (i - 4 - (i >= 10 ? 2 : 0)) * 52;
        if (i == 4) label(content, "Readings", 22, 274, body_font(), WATER);
        lv_obj_t *name = label(content, names[i], 22, y, body_font(), MUTED);
        lv_obj_set_size(name, px(i == 13 ? 250 : 330), px(32));
        lv_label_set_long_mode(name, LV_LABEL_LONG_CLIP);
        detail_values[i] = label(content, "--", i == 13 ? 290 : 360, y, body_font(), TEXT);
        lv_obj_set_width(detail_values[i], px(i == 13 ? 340 : 270));
        lv_obj_set_style_text_align(detail_values[i], LV_TEXT_ALIGN_RIGHT, 0);
        box(content, 22, y + 40, 610, 1, BORDER, 0);
    }
    refresh(NULL);
}

static const char *zone_sensor_name(const panel_hm_snapshot_t *state)
{
    if (!state->fields[PANEL_HM_ZONE_SENSOR].known) return "--";
    int value = (int)state->fields[PANEL_HM_ZONE_SENSOR].value;
    if (value == 0) return "Water temperature";
    if (value == 1) return "External thermostat";
    if (value == 2) return "Internal thermostat";
    if (value == 3) return "Room thermistor";
    return "--";
}

static void equipment_icon(lv_obj_t *parent, bool tank, uint32_t accent)
{
    lv_obj_t *badge = box(parent, 22, 22, 46, 46, tank ? 0x203D47 : 0x3C332E, 14);
    if(tank) {
        lv_obj_t *outline = box(badge, 13, 8, 20, 30, 0x203D47, 7);
        lv_obj_set_style_border_width(outline, px(2), 0);
        lv_obj_set_style_border_color(outline, lv_color_hex(accent), 0);
        box(badge, 18, 19, 10, 2, accent, 1);
        box(badge, 18, 25, 10, 2, accent, 1);
    }
    else {
        for(int i = 0; i < 4; ++i) box(badge, 10 + i * 7, 12, 4, 23, accent, 2);
        box(badge, 10, 17, 25, 2, accent, 1);
        box(badge, 10, 28, 25, 2, accent, 1);
    }
}

static void thermostat(lv_obj_t *parent, int x, int y, bool tank, thermostat_view_t *view)
{
    uint32_t accent = tank ? WATER : HEAT;
    lv_obj_t *card = box(parent, x, y, 318, 344, CARD, 26);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, tank ? open_tank : open_cv, LV_EVENT_CLICKED, NULL);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(BORDER), 0);
    equipment_icon(card, tank, accent);
    home_power_buttons[tank ? 1 : 0] = function_power_button(card, tank);
    label(card, tank ? "TANK" : "CV", 82, 22,
          compact ? &lv_font_montserrat_20 : &lv_font_montserrat_26, TEXT);
    view->subtitle = label(card, tank ? "Hot water" : "Space heating", 82, 55, small_font(), MUTED);

    /* Read-only temperature indication; this arc never sends a setpoint. */
    lv_obj_t *arc = lv_arc_create(card);
    lv_obj_remove_style_all(arc);
    lv_obj_set_pos(arc, px(52), px(84));
    lv_obj_set_size(arc, px(214), px(214));
    lv_arc_set_rotation(arc, 135);
    lv_arc_set_bg_angles(arc, 0, 270);
    lv_arc_set_range(arc, 0, 1000);
    lv_arc_set_value(arc, 0);
    lv_obj_set_style_arc_color(arc, lv_color_hex(accent), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(arc, px(10), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    view->arc = arc;
    lv_obj_set_style_arc_color(arc, lv_color_hex(tank ? 0x2C4954 : 0x4A3F37), LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, px(10), LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(arc, LV_OPA_TRANSP, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_SCROLLABLE);
    view->reading = centered(card, tank ? "WATER" : "ROOM", 130, small_font(), accent);
    view->current = centered(card, "--", 154,
             compact ? &lv_font_montserrat_32 : &lv_font_montserrat_48, TEXT);
    view->unit = centered(card, "°C", 208, body_font(), MUTED);
    view->status = centered(card, "Awaiting data", 248, small_font(), MUTED);

    if (!tank) cv_target_buttons(card, 318, 276);
    else tank_buttons(card, 318, 276, tank_target_buttons);
    view->target = target_readout(card, 318, 276);
}

static void format_reading(char *text, size_t size, panel_hm_reading_t reading,
                           const char *unit, unsigned decimals)
{
    if (!reading.known) snprintf(text, size, "--%s", unit);
    else snprintf(text, size, "%.*f%s", (int)decimals, (double)reading.value, unit);
}

static void refresh_details(const panel_hm_snapshot_t *state)
{
    if (!details_overlay) return;
    char text[64];
    for (int i = 0; i < PANEL_HM_COUNTER_COUNT; ++i) {
        const panel_hm_counter_reading_t *counter = &state->counters[i];
        const char *unit = i == PANEL_HM_STARTS ? "" : " h";
        if (counter->known) snprintf(text, sizeof(text), "%" PRIu32 "%s", counter->value, unit);
        else snprintf(text, sizeof(text), "--%s", unit);
        set_text(detail_values[i], text);
    }
    format_reading(text, sizeof(text), state->fields[PANEL_HM_RETURN_TEMP], " °C", 2);
    set_text(detail_values[4], text);
    format_reading(text, sizeof(text), state->delta_t, " °C", 2);
    set_text(detail_values[5], text);
    format_reading(text, sizeof(text), state->fields[PANEL_HM_WATER_PRESSURE], " bar", 2);
    set_text(detail_values[6], text);
    format_reading(text, sizeof(text), state->fields[PANEL_HM_CONTROLLER_TEMP], " °C", 1);
    set_text(detail_values[7], text);
    panel_hm_reading_t heating = state->fields[PANEL_HM_HEATING_MODE];
    set_text(detail_values[8], !heating.known ? "--" : heating.value == 0 ? "Weather curve" : "Direct water");
    format_reading(text, sizeof(text), state->curve_correction, " K", 0);
    set_text(detail_values[9], text);
    set_text(detail_values[10], state->power_source == PANEL_HM_POWER_EXTRA ? "Extra data" :
        state->power_source == PANEL_HM_POWER_LEGACY ? "Legacy data" : "--");
    format_reading(text, sizeof(text), state->electrical_power, " W", 0);
    set_text(detail_values[11], text);
    format_reading(text, sizeof(text), state->thermal_power, " W", 0);
    set_text(detail_values[12], text);
    set_text(detail_values[13], zone_sensor_name(state));
    format_reading(text, sizeof(text), state->fields[PANEL_HM_FLOW_TEMP], " °C", 2);
    set_text(detail_values[14], text);
    panel_hm_reading_t water_target = state->fields[PANEL_HM_ZONE_TARGET];
    if (!water_target.known && state->fields[PANEL_HM_VALVE].known && state->fields[PANEL_HM_VALVE].value == 0)
        water_target = state->fields[PANEL_HM_FLOW_TARGET];
    format_reading(text, sizeof(text), water_target, " °C", 1);
    set_text(detail_values[15], text);
    format_reading(text, sizeof(text), state->fields[PANEL_HM_TANK_TARGET], " °C", 0);
    set_text(detail_values[16], text);
    format_reading(text, sizeof(text), state->fields[PANEL_HM_TANK_DELTA], " K", 0);
    set_text(detail_values[17], text);
}

static const char *operating_status(const panel_hm_snapshot_t *state, bool tank, bool known)
{
    if (state->status == PANEL_HM_UNAVAILABLE) return "MQTT unavailable";
    if (state->status == PANEL_HM_OFFLINE) return "Offline";
    if (state->status == PANEL_HM_STALE) return "Stale data";
    if (!known) return "Awaiting data";
    if (state->error_known && strcmp(state->error, "No error")) return "Heat pump fault";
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

static void refresh(lv_timer_t *timer)
{
#ifdef PANEL_RADIO_UI
    refresh_wifi();
    if (setup_active && discovering_host) refresh_discovery();
    if (setup_active && importing_broker) refresh_broker_import();
    if (setup_active && !checking_host) return;
#endif
    (void)timer;
    panel_hm_snapshot_t state;
    panel_heishamon_snapshot(panel_now_ms(), &state);
#ifdef PANEL_RADIO_UI
    if (setup_active) {
        setup_refresh(state.http_status);
        return;
    }
#endif
    const panel_hm_reading_t *field = state.fields;
    char text[128];
    panel_master_snapshot_t master;
    panel_master_snapshot(&master);
    if (settings_icon) {
        lv_color_t color = lv_color_hex(master.master ? HEAT : TEXT);
        lv_obj_set_style_text_color(settings_icon, color, 0);
        lv_obj_set_style_text_color(details_icon, color, 0);
        bool multiple = master.online_count > 1;
        if (multiple) lv_label_set_text_fmt(panel_count, "%u", master.online_count);
        lv_obj_set_flag(panel_count, LV_OBJ_FLAG_HIDDEN, !multiple);
    }
    refresh_sensor_options();
#ifdef PANEL_RADIO_UI
    refresh_bluetooth();
#endif
    if (settings_host && powerful_threshold_value && !settings_closing) {
        panel_settings_snapshot_t settings;
        panel_settings_snapshot(&settings);
        show_switch(powerful_toggle[0], settings.powerful_start_enabled);
        show_switch(powerful_toggle[1], settings.powerful_stop_enabled);
        display_powerful_threshold(powerful_threshold_value, settings.powerful_threshold_tenths);
        display_powerful_threshold(powerful_stop_value, settings.powerful_stop_tenths);
        if (strcmp(displayed_host, settings.host) && !strcmp(lv_textarea_get_text(settings_host), displayed_host)) {
            strcpy(displayed_host, settings.host);
            lv_textarea_set_text(settings_host, displayed_host);
        }
    }
    panel_room_control_input_t room;
    panel_room_control_input(&room);
    panel_hm_reading_t room_target = room.target;
    panel_cv_command_snapshot_t command;
    panel_control_snapshot(&command);
    for (int tank = 0; tank < 2; ++tank) {
        panel_hm_reading_t current = tank ? field[PANEL_HM_TANK_TEMP] : room_view.temperature;
        format_reading(text, sizeof(text), current, "", tank ? 2 : 1);
        if (current.known && tank) {
            size_t length = strlen(text);
            while (length > 2 && text[length - 1] == '0' && text[length - 2] != '.') text[--length] = '\0';
        }
        set_text(thermostats[tank].current, text);
        set_text(thermostats[tank].reading, tank ? "WATER" : "ROOM");
        set_text(thermostats[tank].unit, "°C");
        if (!tank) {
            set_text(thermostats[tank].subtitle, "Room temperature");
        }
        panel_hm_reading_t target = room_target;
        if (tank) {
            target = (panel_hm_reading_t){.known = true, .value = command.tank_target};
            for (int i = 0; i < 2; ++i) {
                int next = command.tank_target + (i ? 1 : -1);
                bool enabled =
                    next >= PANEL_TANK_TARGET_MIN && next <= PANEL_TANK_TARGET_MAX;
                if (enabled) lv_obj_remove_state(tank_target_buttons[i], LV_STATE_DISABLED);
                else lv_obj_add_state(tank_target_buttons[i], LV_STATE_DISABLED);
                lv_obj_set_style_opa(tank_target_buttons[i], enabled ? LV_OPA_COVER : LV_OPA_40, 0);
            }
        }
        format_reading(text, sizeof(text), target, " °C", 1);
        set_text(thermostats[tank].target, text);
        set_text(thermostats[tank].status, !tank && cv_target_save_failed ? "Cannot save target" :
            operating_status(&state, tank, tank ? current.known : field[PANEL_HM_POWER_STATE].known));
        if (tank && (command.tank_pending || command.tank_failed))
            set_text(thermostats[tank].status, command.tank_pending ? "Setting target..." : "Target unconfirmed");
        if (tank && tank_target_save_failed) set_text(thermostats[tank].status, "Cannot save target");
        lv_obj_set_style_arc_opa(thermostats[tank].arc,
            current.known ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_INDICATOR);
        lv_arc_set_range(thermostats[tank].arc, 0, tank ? 1000 : 400);
        lv_arc_set_value(thermostats[tank].arc, current.known ? (int)(current.value * 10) : 0);
    }
    if (tank_overlay) {
        set_text(expanded_tank.current, lv_label_get_text(thermostats[1].current));
        set_text(expanded_tank.status, lv_label_get_text(thermostats[1].status));
        set_text(expanded_tank.target, lv_label_get_text(thermostats[1].target));
        lv_arc_set_range(expanded_tank.arc, 0, 1000);
        lv_arc_set_value(expanded_tank.arc, lv_arc_get_value(thermostats[1].arc));
        lv_obj_set_style_arc_opa(expanded_tank.arc, field[PANEL_HM_TANK_TEMP].known ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_INDICATOR);
        for (int i = 0; i < 2; ++i) {
            bool enabled = command.tank_target + (i ? 1 : -1) >= PANEL_TANK_TARGET_MIN &&
                command.tank_target + (i ? 1 : -1) <= PANEL_TANK_TARGET_MAX;
            if (enabled) lv_obj_remove_state(expanded_tank_buttons[i], LV_STATE_DISABLED);
            else lv_obj_add_state(expanded_tank_buttons[i], LV_STATE_DISABLED);
        }
        format_reading(text, sizeof(text), field[PANEL_HM_TANK_TARGET], " °C", 0); set_text(tank_pump_target, text);
        if (field[PANEL_HM_TANK_DELTA].known) snprintf(text, sizeof(text), "%.0f °C", command.tank_target + (double)field[PANEL_HM_TANK_DELTA].value);
        else snprintf(text, sizeof(text), "-- °C");
        set_text(tank_threshold, text);
        bool reached = field[PANEL_HM_TANK_TEMP].known && field[PANEL_HM_TANK_TEMP].value >= command.tank_target;
        set_text(tank_cycle, !command.functions_known ? "Waiting for pump status" : !command.tank_on ? "Tank is Off" :
            !command.tank_control ? "Pump controls the tank target" :
            !field[PANEL_HM_COMPRESSOR].known || !field[PANEL_HM_VALVE].known ? "Waiting for pump status" :
            !command.tank_heating ? "Waiting for the reheat threshold" :
            reached ? "Waiting for tank heating to stop" : "Heating to the UI target");
        show_switch(tank_control_switch, command.tank_control);
        set_text(tank_command_message, tank_control_save_failed ? "Cannot save setting; check storage and try again" : command.message);
    }
    lv_obj_t *power_buttons[] = {home_power_buttons[0], home_power_buttons[1], cv_power_button, tank_power_button};
    for (int i = 0; i < 4; ++i) if (power_buttons[i]) {
        bool tank = i % 2 == 1;
        bool on = tank ? command.tank_on : command.cv_on;
        bool supported = tank || (field[PANEL_HM_MODE].value == 0 || field[PANEL_HM_MODE].value == 3 || field[PANEL_HM_MODE].value == 4);
        bool enabled = command.available && command.functions_known && state.mqtt_status == PANEL_HM_LIVE &&
            !command.cv_busy && supported && (tank || master.master);
        uint32_t accent = tank ? WATER : HEAT;
        lv_obj_set_style_bg_color(power_buttons[i], lv_color_hex(on ? tank ? 0x203D47 : 0x3C332E : CARD), 0);
        lv_obj_set_style_border_color(power_buttons[i], lv_color_hex(on ? accent : BORDER), 0);
        lv_obj_set_style_text_color(lv_obj_get_child(power_buttons[i], 0), lv_color_hex(on ? accent : MUTED), 0);
        if (on) lv_obj_add_state(power_buttons[i], LV_STATE_CHECKED);
        else lv_obj_remove_state(power_buttons[i], LV_STATE_CHECKED);
        if (enabled) lv_obj_remove_state(power_buttons[i], LV_STATE_DISABLED);
        else lv_obj_add_state(power_buttons[i], LV_STATE_DISABLED);
        lv_obj_set_style_opa(power_buttons[i], enabled ? LV_OPA_COVER : LV_OPA_40, 0);
    }
    if (cv_overlay) {
        format_reading(text, sizeof(text), room_target, " °C", 1);
        set_text(expanded_cv.target, text);
        set_text(expanded_cv.subtitle, lv_label_get_text(thermostats[0].subtitle));
        set_text(expanded_cv.status, lv_label_get_text(thermostats[0].status));
        set_text(expanded_cv.current, lv_label_get_text(thermostats[0].current));
        set_text(expanded_cv.reading, lv_label_get_text(thermostats[0].reading));
        set_text(expanded_cv.unit, lv_label_get_text(thermostats[0].unit));
        lv_arc_set_range(expanded_cv.arc, lv_arc_get_min_value(thermostats[0].arc), lv_arc_get_max_value(thermostats[0].arc));
        lv_arc_set_value(expanded_cv.arc, lv_arc_get_value(thermostats[0].arc));
        lv_obj_set_style_arc_opa(expanded_cv.arc, lv_obj_get_style_arc_opa(thermostats[0].arc, LV_PART_INDICATOR), LV_PART_INDICATOR);
        set_text(cv_heating_caption, "Space heating");
        bool thermostat = panel_internal_thermostat(&state);
        bool curve_available = state.curve_correction.known && field[PANEL_HM_ZONE_SENSOR].known &&
            field[PANEL_HM_ZONE_SENSOR].value == 0;
        if (thermostat) {
            lv_obj_add_flag(curve_auto_switch, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(curve_auto_label, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(curve_auto_switch, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(curve_auto_label, LV_OBJ_FLAG_HIDDEN);
        }
        show_switch(curve_auto_switch, room.curve_auto);
        if (curve_available || room.curve_auto) lv_obj_remove_state(curve_auto_switch, LV_STATE_DISABLED);
        else lv_obj_add_state(curve_auto_switch, LV_STATE_DISABLED);
        lv_obj_set_style_opa(curve_auto_switch, curve_available || room.curve_auto ? LV_OPA_COVER : LV_OPA_40, 0);
        set_text(cv_request_caption, thermostat ? "Panasonic room target" : "Curve shift");
        if (*command.message) set_text(cv_command_message, command.message);
        const panel_hm_field_t control_fields[] = {PANEL_HM_MODE, PANEL_HM_HEATING_CONTROL,
            PANEL_HM_POWERFUL, PANEL_HM_QUIET, PANEL_HM_ZONE_REQUEST};
        for (unsigned i = 0; i < 5; ++i) {
            panel_hm_reading_t reading = field[control_fields[i]];
            if (!reading.known) snprintf(text, sizeof(text), "--");
            else if (i == 0) snprintf(text, sizeof(text), "%s", reading.value == 3 ? "Off" :
                reading.value == 0 || reading.value == 4 ? "On" : "Other operating mode");
            else if (i == 1) snprintf(text, sizeof(text), "%s", reading.value == 0 ? "Comfort" : "Efficiency");
            else if (i == 2) snprintf(text, sizeof(text), reading.value == 0 ? "Off" : "%d min", (int)reading.value * 30);
            else if (i == 3) snprintf(text, sizeof(text), reading.value == 0 ? "Off" : "Level %d", (int)reading.value);
            else if (thermostat) {
                if (panel_room_setpoint_valid((int)reading.value))
                    snprintf(text, sizeof(text), "%.0f °C", (double)reading.value);
                else snprintf(text, sizeof(text), "--");
            }
            else if (state.curve_correction.known && command.curve_pending)
                snprintf(text, sizeof(text), "%+.0f K / set %+d K", (double)state.curve_correction.value, command.curve_target);
            else if (state.curve_correction.known) snprintf(text, sizeof(text), "%+.0f K", (double)state.curve_correction.value);
            else snprintf(text, sizeof(text), "--");
            set_text(cv_control_values[i], text);
        }
        for (unsigned i = 0; i < cv_button_count; ++i) {
            panel_cv_action_t action = cv_buttons[i].action;
            panel_hm_field_t parameter = action == PANEL_CV_QUIET ? PANEL_HM_QUIET : action == PANEL_CV_POWERFUL ? PANEL_HM_POWERFUL :
                action == PANEL_CV_SHIFT ? PANEL_HM_ZONE_REQUEST : PANEL_HM_HEATING_CONTROL;
            if (action == PANEL_CV_SHIFT) {
                if (thermostat) lv_obj_add_flag(cv_buttons[i].button, LV_OBJ_FLAG_HIDDEN);
                else lv_obj_remove_flag(cv_buttons[i].button, LV_OBJ_FLAG_HIDDEN);
            }
            bool enabled = command.available && (!command.busy || action == PANEL_CV_SHIFT) &&
                state.mqtt_status == PANEL_HM_LIVE && field[parameter].known;
            if (action == PANEL_CV_SHIFT) enabled &= curve_available && !room.curve_auto &&
                command.curve_target + cv_buttons[i].value >= -5 &&
                command.curve_target + cv_buttons[i].value <= 5;
            if (enabled) lv_obj_remove_state(cv_buttons[i].button, LV_STATE_DISABLED);
            else lv_obj_add_state(cv_buttons[i].button, LV_STATE_DISABLED);
            lv_obj_set_style_opa(cv_buttons[i].button, enabled ? LV_OPA_COVER : LV_OPA_40, 0);
            bool active = action != PANEL_CV_SHIFT && field[parameter].known && field[parameter].value == cv_buttons[i].value;
            lv_obj_set_style_bg_color(cv_buttons[i].button, lv_color_hex(active ? 0x4A3F37 : BORDER), 0);
        }
    }
    format_reading(text, sizeof(text), field[PANEL_HM_OUTDOOR_TEMP], " °C", 1);
    set_text(metric_values[0], text);
    format_reading(text, sizeof(text), field[PANEL_HM_FLOW_RATE], " l/min", 1);
    set_text(metric_values[1], text);
    if (state.cop_known) snprintf(text, sizeof(text), "%.1f", (double)state.cop);
    else snprintf(text, sizeof(text), "--");
    set_text(metric_values[2], text);
    char frequency[24], input[24], output[24];
    format_reading(frequency, sizeof(frequency), field[PANEL_HM_COMPRESSOR], " Hz", 0);
    snprintf(text, sizeof(text), "Compressor %s", frequency);
    set_text(compressor_label, text);
    format_reading(input, sizeof(input), state.electrical_power, " W", 0);
    format_reading(output, sizeof(output), state.thermal_power, " W", 0);
    snprintf(text, sizeof(text), "In %s / Out %s", input, output);
    set_text(power_label, text);
    char connections[2][40];
    uint32_t colors[2];
    for (int source = 0; source < 2; ++source) {
        panel_hm_status_t status = source ? state.http_status : state.mqtt_status;
        const char *name = source ? "HeishaMon" : "MQTT";
        colors[source] = status == PANEL_HM_LIVE ? 0x9DDFBC : status == PANEL_HM_STALE ? HEAT : MUTED;
        if (status == PANEL_HM_WAITING)
            snprintf(connections[source], sizeof(connections[source]), "Waiting for %s", name);
        else
            snprintf(connections[source], sizeof(connections[source]), "%s %s", name,
                status == PANEL_HM_LIVE ? "connected" : status == PANEL_HM_STALE ? "data is stale" :
                status == PANEL_HM_UNAVAILABLE && !source ? "broker unavailable" : "offline");
        set_text(connection_label[source], connections[source]);
        lv_obj_set_style_bg_color(connection_dot[source], lv_color_hex(colors[source]), 0);
        lv_obj_set_style_text_color(connection_label[source], lv_color_hex(colors[source]), 0);
    }
    bool fault = state.error_known && strcmp(state.error, "No error");
    snprintf(text, sizeof(text), fault ? "Heat pump fault: %s" : "%s", fault ? state.error : "");
    set_text(fault_label, text);
    if (details_status) {
        if (!fault) snprintf(text, sizeof(text), "%s | %s", connections[0], connections[1]);
        set_text(details_status, text);
        lv_obj_set_style_text_color(details_status, lv_color_hex(fault ? 0xF18B86 : MUTED), 0);
    }
    refresh_details(&state);
}

static void reset_screen(void)
{
#ifdef PANEL_RADIO_UI
    wifi_overlay = ble_overlay = wifi_next = host_choices = NULL;
    discovering_host = false;
    setup_active = checking_host = importing_broker = false;
#endif
    if (refresh_timer) { lv_timer_delete(refresh_timer); refresh_timer = NULL; }
    cv_overlay = cv_message = cv_command_message = cv_heating_caption = NULL;
    memset(&expanded_cv, 0, sizeof(expanded_cv));
    settings_overlay = NULL;
    tank_overlay = tank_power_button = cv_power_button = tank_cycle = tank_pump_target = tank_threshold = tank_command_message = NULL;
    tank_control_switch = NULL;
    tank_control_save_failed = false;
    memset(&expanded_tank, 0, sizeof(expanded_tank));
    memset(home_power_buttons, 0, sizeof(home_power_buttons));
    mqtt_overlay = mqtt_mode = mqtt_address = mqtt_address_label = NULL;
    mqtt_message = mqtt_keyboard = mqtt_description = NULL;
    settings_icon = details_icon = panel_count = NULL;
    settings_host = settings_message = settings_keyboard = settings_sensor = settings_target = powerful_threshold_value = powerful_stop_value = NULL;
    details_overlay = NULL;
    details_status = NULL;
}

static void screen_deleted(lv_event_t *event)
{
    (void)event;
    reset_screen();
}

void panel_gui_start(void)
{
    reset_screen();
    screen_size = lv_display_get_horizontal_resolution(lv_display_get_default());
    compact = screen_size < 600;
    lv_obj_t *screen = lv_screen_active();
    lv_obj_clean(screen);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(screen, lv_color_hex(BG), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(screen, body_font(), 0);

    lv_obj_remove_event_cb(screen, screen_deleted);
    lv_obj_add_event_cb(screen, screen_deleted, LV_EVENT_DELETE, NULL);
    refresh_timer = lv_timer_create(refresh, 1000, NULL);
#ifdef PANEL_RADIO_UI
    panel_settings_snapshot_t saved;
    panel_settings_snapshot(&saved);
    setup_active = !saved.broker_configured;
    if (setup_active) {
        open_wifi(NULL);
        return;
    }
#endif
    label(screen, "Heisha Panel", 32, 62,
          compact ? &lv_font_montserrat_20 : &lv_font_montserrat_26, WATER);
    lv_obj_t *details = box(screen, 540, 52, 68, 60, CARD, 18);
    lv_obj_add_flag(details, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(details, lv_color_hex(BORDER), LV_STATE_PRESSED);
    lv_obj_add_event_cb(details, open_details, LV_EVENT_CLICKED, NULL);
    lv_obj_t *list = label(details, LV_SYMBOL_LIST, 0, 0,
                          compact ? &lv_font_montserrat_20 : &lv_font_montserrat_26, TEXT);
    lv_obj_center(list);
    details_icon = list;
    lv_obj_t *settings = box(screen, 620, 52, 68, 60, CARD, 18);
    lv_obj_add_flag(settings, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_color(settings, lv_color_hex(BORDER), LV_STATE_PRESSED);
    lv_obj_add_event_cb(settings, open_settings, LV_EVENT_CLICKED, NULL);
    lv_obj_t *gear = label(settings, LV_SYMBOL_SETTINGS, 0, 0,
                          compact ? &lv_font_montserrat_20 : &lv_font_montserrat_26, TEXT);
    lv_obj_center(gear);
    settings_icon = gear;
    panel_count = label(settings, "", 0, 0, &lv_font_montserrat_12, TEXT);
    lv_obj_align(panel_count, LV_ALIGN_TOP_RIGHT, -px(7), px(3));

    fault_label = label(screen, "", 32, 104, small_font(), 0xF18B86);
    compressor_label = label(screen, "Compressor -- Hz", 32, 130, small_font(), MUTED);
    power_label = label(screen, "In -- W / Out -- W", 370, 130, small_font(), MUTED);
    thermostat(screen, 32, 178, false, &thermostats[0]);
    thermostat(screen, 370, 178, true, &thermostats[1]);

    lv_obj_t *readings = box(screen, 32, 542, 656, 82, CARD, 20);
    const char *names[] = {"OUTDOOR", "WATER FLOW", "COP"};
    const char *values[] = {"-- °C", "-- l/min", "--"};
    for(int i = 0; i < 3; ++i) {
        int x = 22 + i * 219;
        label(readings, names[i], x, 14, small_font(), MUTED);
        metric_values[i] = label(readings, values[i], x, 40, body_font(), TEXT);
        if(i > 0) box(readings, i * 219, 18, 1, 46, BORDER, 0);
    }
    for (int source = 0; source < 2; ++source) {
        connection_dot[source] = box(screen, 34 + source * 338, 652, 8, 8, MUTED, 4);
        connection_label[source] = label(screen, "", 54 + source * 338, 644, small_font(), MUTED);
    }
    refresh(NULL);
#ifdef PANEL_RADIO_UI
    panel_wifi_snapshot(&wifi_view);
    if (!wifi_view.ssid[0]) open_wifi(NULL);
#endif
}

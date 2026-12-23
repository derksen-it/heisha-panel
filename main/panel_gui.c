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
#include "panel_schedule.h"
#include "panel_control.h"
#include "panel_card_status.h"
#include "panel_room.h"
#include "panel_tank.h"
#include "panel_master.h"
#include <stdio.h>
#include <inttypes.h>
#include <time.h>
#include <math.h>
#include <string.h>

/* All dimensions use a 720 px design grid; the S3 scales it to 480 px. */
static int32_t screen_size;
static bool compact;
static lv_obj_t *settings_overlay, *details_overlay, *details_status;
static lv_obj_t *detail_values[18];
static void refresh(lv_timer_t *timer);
static void set_text(lv_obj_t *object, const char *text);
static const char *zone_sensor_name(const panel_hm_snapshot_t *state);
static lv_timer_t *refresh_timer;
typedef struct {
    lv_obj_t *current, *target, *status, *arc, *power, *next_change, *tank_buttons[2];
} thermostat_view_t;
static thermostat_view_t home_cards[PANEL_PLAN_COUNT], detail_views[PANEL_PLAN_COUNT];
static void schedule_card(lv_obj_t *parent, panel_schedule_kind_t kind);
static void thermostat(lv_obj_t *parent, int x, int y, panel_schedule_kind_t kind, bool home);
static lv_obj_t *force_dhw_switch;
static lv_obj_t *tank_overlay, *tank_cycle, *tank_pump_target, *tank_threshold, *tank_command_message;
static void open_tank(lv_event_t *event);
static lv_obj_t *metric_values[3], *connection_label[2], *connection_dot[2], *fault_label;
static lv_obj_t *compressor_label, *power_label;
static struct {
    lv_obj_t *page, *code, *seen, *status, *hint, *reset, *cancel, *confirm;
    uint64_t id, session, confirm_until;
    bool rejected;
} fault_ui;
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
static lv_obj_t *schedule_overlay;
static lv_obj_t *cv_overlay, *cv_message, *cv_command_message;
static bool cv_target_save_failed, tank_target_save_failed;
static lv_obj_t *cv_control_values[3], *cv_request_caption;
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
    schedule_overlay = cv_overlay = cv_message = cv_command_message = NULL;
    detail_views[PANEL_PLAN_CV] = (thermostat_view_t){0};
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

static void force_dhw_click(lv_event_t *event)
{
    bool enable = !lv_obj_has_state(lv_event_get_target(event), LV_STATE_CHECKED);
    panel_control_request(PANEL_CV_FORCE_DHW, enable);
    refresh(NULL);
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
    schedule_overlay = tank_overlay = tank_cycle = tank_pump_target = tank_threshold = tank_command_message = NULL;
    tank_control_switch = NULL;
    tank_control_save_failed = false;
    detail_views[PANEL_PLAN_TANK] = (thermostat_view_t){0};
}

static void detail_cards(lv_obj_t *parent, panel_schedule_kind_t kind)
{
    thermostat(parent, 24, 66, kind, false);
    schedule_card(parent, kind);
}

static void open_tank(lv_event_t *event)
{
    (void)event;
    if (tank_overlay || cv_overlay || settings_overlay || details_overlay) return;
    tank_overlay = box(lv_screen_active(), 0, 0, 720, 720, BG, 0);
    back_button(tank_overlay, tank_close);
    detail_cards(tank_overlay, PANEL_PLAN_TANK);
    lv_obj_t *target = box(tank_overlay, 364, 284, 332, 120, CARD, 24);
    label(target, "Pump target", 20, 18, small_font(), MUTED);
    tank_pump_target = label(target, "-- °C", 228, 16, body_font(), TEXT);
    box(target, 20, 59, 292, 1, BORDER, 0);
    label(target, "Reheat threshold", 20, 78, small_font(), MUTED);
    tank_threshold = label(target, "-- °C", 228, 76, body_font(), TEXT);
    lv_obj_t *control = box(tank_overlay, 24, 424, 672, 204, CARD, 24);
    label(control, "Tank control", 24, 14, body_font(), WATER);
    label(control, "Force DHW", 24, 58, small_font(), TEXT);
    lv_obj_t *setting = label(control, "Prevent unnecessary tank heating", 24, 118, small_font(), MUTED);
    lv_obj_set_width(setting, px(520));
    lv_label_set_long_mode(setting, LV_LABEL_LONG_WRAP);
    tank_control_switch = slide_switch(control, 572, 106, tank_control_click, false);
    force_dhw_switch = slide_switch(control, 572, 46, force_dhw_click, false);
    tank_cycle = label(control, "", 24, 166, small_font(), TEXT);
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

// Weekly schedule. The editor keeps a private draft until Save or Copy & replace.
static const char *const weekdays[] = {"Monday","Tuesday","Wednesday","Thursday","Friday","Saturday","Sunday"};
static const char *const day_short[] = {"Mon","Tue","Wed","Thu","Fri","Sat","Sun"};
static lv_obj_t *schedule_lines[3], *schedule_times[3], *schedule_targets[3], *schedule_message, *edit_values[3];
static PANEL_EXTERNAL_BSS panel_schedule_t shown_week;
static int shown_minute, selected_day, edit_index, edit_minute, edit_target;
static unsigned copy_days;
static bool include_target;
static uint16_t edit_options;
static enum { PLAN_WEEK, PLAN_EDIT, PLAN_COPY, PLAN_DELETE, PLAN_SCOPE } plan_view;
enum {
    PLAN_BACK, PLAN_TOGGLE, PLAN_ADD, PLAN_SAVE, PLAN_REMOVE, PLAN_CONFIRM,
    PLAN_COPY_DAY, PLAN_WORKDAYS, PLAN_WEEKEND, PLAN_ALL, PLAN_APPLY, PLAN_SINGLE, PLAN_LINKED,
    PLAN_DAY = 20, PLAN_ROW = 30, PLAN_ADJUST = 40, PLAN_TARGET = 46, PLAN_TOGGLE_FORCE, PLAN_CHOICE = 64
};

static void draw_schedule(void);
static void schedule_click(lv_event_t *event);

// CV and TANK detail pages are mutually exclusive and share one editor.
static panel_schedule_kind_t plan_kind;
static uint32_t plan_color;

static void schedule_temperature(panel_schedule_kind_t kind, int tenths, char *out, size_t size)
{
    if (!tenths) snprintf(out, size, "Keep");
    else if (kind == PANEL_PLAN_TANK) snprintf(out, size, "%d °C", tenths / 10);
    else snprintf(out, size, "%d.%d °C", tenths / 10, tenths % 10);
}

static lv_obj_t *action_button(lv_obj_t *parent, const char *text, int x, int y, int w, int h,
                               lv_event_cb_t callback, int action, uint32_t color, uint32_t ink)
{
    lv_obj_t *button = box(parent, x, y, w, h, color, 14);
    lv_obj_set_style_bg_opa(button, LV_OPA_60, LV_STATE_PRESSED);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(button, callback, LV_EVENT_CLICKED, (void *)(intptr_t)action);
    if (text) lv_obj_center(label(button, text, 0, 0, body_font(), ink));
    if (lv_group_get_default()) lv_group_add_obj(lv_group_get_default(), button);
    return button;
}

static lv_obj_t *schedule_button(lv_obj_t *parent, const char *text, int x, int y, int w, int h,
                                 int action, uint32_t color)
{
    return action_button(parent, text, x, y, w, h, schedule_click, action, color, color == plan_color ? BG : TEXT);
}

static void schedule_modes(panel_schedule_kind_t kind, uint16_t options, char *out, size_t size)
{
    if (kind == PANEL_PLAN_TANK) {
        snprintf(out, size, "%s", options == PLAN_ON ? "Force DHW" : "");
        return;
    }
    const char *boost[] = {"", "Powerful off", "Powerful 30m", "Powerful 60m", "Powerful 90m"};
    const char *quiet[] = {"", "Quiet off", "Quiet 1", "Quiet 2", "Quiet 3"};
    const char *heat[] = {"", "Comfort", "Efficiency"};
    int b = panel_option(options, PLAN_BOOST), q = panel_option(options, PLAN_QUIET);
    int h = panel_option(options, PLAN_HEATING);
    snprintf(out, size, "%s%s%s%s%s", boost[b], b && q ? "   " : "", quiet[q],
             (b || q) && h ? "   " : "", heat[h]);
}

static void disable_schedule_button(lv_obj_t *button)
{
    lv_obj_add_state(button, LV_STATE_DISABLED);
    lv_obj_set_style_opa(button, LV_OPA_40, 0);
}

static void schedule_check(lv_obj_t *row, const char *name, bool checked, int action)
{
    lv_obj_t *button = schedule_button(row, NULL, 0, 0, action == PLAN_TOGGLE_FORCE ? 672 : 222, 82, action, CARD);
    lv_obj_t *check = box(button, 16, 22, 38, 38, checked ? plan_color : BORDER, 8);
    lv_obj_remove_flag(check, LV_OBJ_FLAG_CLICKABLE);
    if (checked) lv_obj_center(label(check, LV_SYMBOL_OK, 0, 0, body_font(), BG));
    label(button, name, 66, 30, small_font(), checked ? TEXT : MUTED);
}

static void schedule_choices(lv_obj_t *root, int y, const char *name, panel_option_t field,
                             const char *const choices[], int count)
{
    lv_obj_t *row = box(root, 24, y, 672, 82, CARD, 18);
    int current = panel_option(edit_options, field);
    int base = PLAN_CHOICE + field * 16;
    schedule_check(row, name, current != 0, base + (current ? 0 : 1));
    int width = 444 / count;
    for (int i = 1; i <= count; ++i) {
        lv_obj_t *button = schedule_button(row, NULL, 222 + (i - 1) * width, 10, width - 8, 62,
                                            base + i, current == i ? plan_color : BORDER);
        lv_obj_center(label(button, choices[i - 1], 0, 0, small_font(), current == i ? BG : TEXT));
        if (!panel_options_valid(plan_kind, panel_with_option(edit_options, field, i)))
            disable_schedule_button(button);
        else if (!current) lv_obj_set_style_opa(button, LV_OPA_60, 0);
    }
}

static void set_next_change(panel_schedule_kind_t kind, const char *text)
{
    set_text(home_cards[kind].next_change, text);
    if (detail_views[kind].next_change) set_text(detail_views[kind].next_change, text);
}

static void schedule_preview(panel_schedule_kind_t kind)
{
    panel_schedule_t week;
    panel_settings_schedule(kind, &week);
    bool details = kind == PANEL_PLAN_TANK ? tank_overlay != NULL : cv_overlay != NULL;
    int now = week.enabled || schedule_overlay ? panel_schedule_now() : 0;
    if (details && schedule_overlay && plan_view == PLAN_WEEK &&
        (now != shown_minute || !panel_schedule_equal(&week, &shown_week))) draw_schedule();
    int cursor = now, count = 0;
    panel_schedule_event_t event;
    char text[64];
    if (week.enabled && now) {
        while (count < 3 && panel_schedule_find(&week, cursor, true, &event)) {
            cursor += event.delta;
            if (cursor > now + 7 * 1440) break;
            int minutes = event.slot.minute;
            const char *day = cursor / 1440 == now / 1440 ? "Today" : day_short[event.day];
            char temperature[16];
            if (event.slot.tenths)
                schedule_temperature(kind, event.slot.tenths, temperature, sizeof(temperature));
            else {
                uint16_t options = event.slot.options;
                int boost = panel_option(options, PLAN_BOOST);
                if (kind == PANEL_PLAN_TANK)
                    schedule_modes(kind, options, temperature, sizeof(temperature));
                else if (!!boost + !!panel_option(options, PLAN_QUIET) + !!panel_option(options, PLAN_HEATING) > 1)
                    snprintf(temperature, sizeof(temperature), "Modes");
                else if (boost)
                    snprintf(temperature, sizeof(temperature), "%s", ((const char *[]){"", "Boost off", "Boost 30", "Boost 60", "Boost 90"})[boost]);
                else schedule_modes(kind, options, temperature, sizeof(temperature));
            }
            if (!count) {
                snprintf(text, sizeof(text), "%s %02d:%02d  " LV_SYMBOL_RIGHT "  %s",
                         day, minutes / 60, minutes % 60, temperature);
                set_next_change(kind, text);
                if (!details) return;
            }
            set_text(schedule_lines[count], day);
            snprintf(text, sizeof(text), "%02d:%02d", minutes / 60, minutes % 60);
            set_text(schedule_times[count], text);
            set_text(schedule_targets[count], temperature);
            ++count;
        }
    }
    if (!count) {
        bool empty = true;
        for (int d = 0; d < 7; ++d) if (week.days[d].count) empty = false;
        bool paused = !empty && !week.enabled;
        set_next_change(kind, paused ? "Schedules paused" : "");
        if (!details) return;
        set_text(schedule_lines[0], empty ? "Set up a week" : paused ? "Paused" : "Waiting for clock");
    }
    for (int i = count; i < 3; ++i) {
        set_text(schedule_times[i], "");
        set_text(schedule_targets[i], "");
        if (i > 0) set_text(schedule_lines[i], "");
    }
}

static void schedule_values(void)
{
    char text[32];
    snprintf(text, sizeof(text), "%02d", edit_minute / 60);
    set_text(edit_values[0], text);
    snprintf(text, sizeof(text), "%02d", edit_minute % 60);
    set_text(edit_values[1], text);
    schedule_temperature(plan_kind, edit_target, text, sizeof(text));
    set_text(edit_values[2], text);
}

static void schedule_days(char text[80], unsigned days, const char *separator)
{
    text[0] = 0;
    for (int d = 0; d < 7; ++d) if (days & (1u << d)) {
        if (*text) strcat(text, separator);
        strcat(text, day_short[d]);
    }
}

static void draw_schedule(void)
{
    lv_obj_t *root = schedule_overlay;
    lv_obj_clean(root);
    back_button(root, schedule_click);
    bool tank = plan_kind == PANEL_PLAN_TANK;
    const char *target_label = tank ? "Tank target" : "Room target";
    const char *title = plan_view == PLAN_WEEK ? (tank ? "TANK schedules" : "CV schedules") : plan_view == PLAN_COPY ? "Copy day" :
                        plan_view == PLAN_DELETE ? "Delete time" : edit_index < 0 ? "Add time" : "Edit time";
    label(root, title, 24, 24, body_font(), TEXT);
    schedule_message = centered(root, "", 590, small_font(), plan_color);
    char text[96];
    if (plan_view == PLAN_WEEK) {
        panel_settings_schedule(plan_kind, &shown_week);
        shown_minute = panel_schedule_now();
        label(root, shown_week.enabled ? "On" : "Off", 436, 28, small_font(), MUTED);
        show_switch(slide_switch(root, 482, 16, schedule_click, false), shown_week.enabled);
    }
    panel_schedule_day_t *day = &shown_week.days[selected_day];
    if (plan_view == PLAN_WEEK || plan_view == PLAN_COPY) {
        bool copy = plan_view == PLAN_COPY;
        for (int d = 0; d < 7; ++d) {
            bool selected = copy ? (copy_days & (1u << d)) != 0 : d == selected_day;
            lv_obj_t *button = schedule_button(root, day_short[d], 24 + d * 97, 88, 90, 66,
                                               PLAN_DAY + d, selected ? plan_color : BORDER);
            if (copy && d == selected_day) lv_obj_set_style_opa(button, LV_OPA_40, 0);
            if (!copy && shown_minute && d == shown_minute / 1440 % 7)
                lv_obj_remove_flag(box(button, 30, 55, 30, 4, selected ? BG : plan_color, 2), LV_OBJ_FLAG_CLICKABLE);
        }
        snprintf(text, sizeof(text), "%s%s", copy ? "Copy from " : "", weekdays[selected_day]);
        label(root, text, 28, 180, body_font(), TEXT);
        if (copy) {
            schedule_button(root, "Weekdays", 24, 244, 216, 76, PLAN_WORKDAYS, BORDER);
            schedule_button(root, "Weekend", 252, 244, 216, 76, PLAN_WEEKEND, BORDER);
            schedule_button(root, "All days", 480, 244, 216, 76, PLAN_ALL, BORDER);
            lv_obj_t *info = box(root, 24, 364, 672, 146, CARD, 20);
            centered(info, copy_days ? "Replace all times on these days?" : "Select one or more days above", 32, body_font(), TEXT);
            schedule_days(text, copy_days, "   ");
            centered(info, text, 82, body_font(), plan_color);
            schedule_button(root, "Cancel", 24, 624, 324, 72, PLAN_BACK, BORDER);
            schedule_button(root, "Copy & replace", 372, 624, 324, 72, PLAN_APPLY, plan_color);
            return;
        }
        label(root, "Linked days", 196, 182, small_font(), MUTED);
        label(root, target_label, 490, 182, small_font(), MUTED);
        lv_obj_t *list = box(root, 24, 218, 672, 352, BG, 0);
        lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(list, LV_DIR_VER);
        panel_schedule_event_t current, next;
        bool active = shown_week.enabled && panel_schedule_find(&shown_week, shown_minute, false, &current);
        bool future = shown_week.enabled && panel_schedule_find(&shown_week, shown_minute, true, &next);
        for (unsigned i = 0; i < day->count; ++i) {
            panel_schedule_slot_t slot = day->slots[i];
            lv_obj_t *button = schedule_button(list, NULL, 0, i * 90, 664, 80, PLAN_ROW + i, CARD);
            snprintf(text, sizeof(text), "%02d:%02d", slot.minute / 60, slot.minute % 60);
            int y = slot.options ? 9 : 26;
            label(button, text, 24, y, body_font(), TEXT);
            if (active && current.day == selected_day && current.index == (int)i)
                label(button, "Now", 102, y + 3, small_font(), MUTED);
            else if (future && next.day == selected_day && next.index == (int)i)
                label(button, "Next", 102, y + 3, small_font(), plan_color);
            if (slot.group) {
                schedule_days(text, panel_schedule_group_days(&shown_week, slot.group), " ");
                label(button, text, 172, y + 3, small_font(), MUTED);
            }
            if (slot.tenths) {
                schedule_temperature(plan_kind, slot.tenths, text, sizeof(text));
                label(button, text, 466, y, body_font(), plan_color);
            }
            if (slot.options) {
                schedule_modes(plan_kind, slot.options, text, sizeof(text));
                label(button, text, 24, 45, small_font(), plan_color);
            }
            label(button, LV_SYMBOL_RIGHT, 616, 28, small_font(), MUTED);
        }
        if (!day->count) {
            centered(list, "No changes on this day", 124, body_font(), TEXT);
            centered(list, "The previous target stays in effect.", 174, small_font(), MUTED);
        }
        set_text(schedule_message, !shown_week.enabled ? "Paused. Turn on to use this schedule." :
                 !shown_minute ? "Waiting for clock sync" : day->count > 4 ?
                 "Scroll for more times" : "Each target stays until the next change.");
        schedule_button(root, "Copy day", 24, 624, 324, 72, PLAN_COPY_DAY, BORDER);
        schedule_button(root, "+ Add time", 372, 624, 324, 72, PLAN_ADD, plan_color);
        return;
    }
    if (plan_view == PLAN_SCOPE) {
        panel_schedule_slot_t slot = day->slots[edit_index];
        char before[24], after[24];
        schedule_temperature(plan_kind, slot.tenths, before, sizeof(before));
        schedule_temperature(plan_kind, include_target ? edit_target : 0, after, sizeof(after));
        centered(root, "Which days should change?", 136, body_font(), TEXT);
        lv_obj_t *info = box(root, 24, 202, 672, 184, CARD, 20);
        snprintf(text, sizeof(text), "%02d:%02d   %s    " LV_SYMBOL_RIGHT "    %02d:%02d   %s",
                 slot.minute / 60, slot.minute % 60, before, edit_minute / 60, edit_minute % 60, after);
        centered(info, text, 32, body_font(), TEXT);
        schedule_modes(plan_kind, edit_options, text, sizeof(text));
        centered(info, text, 72, small_font(), TEXT);
        schedule_days(text, panel_schedule_group_days(&shown_week, slot.group), "   ");
        centered(info, text, 108, body_font(), plan_color);
        snprintf(text, sizeof(text), "Only this one unlinks %s.", weekdays[selected_day]);
        centered(root, text, 454, small_font(), MUTED);
        schedule_button(root, "Only this one", 24, 624, 324, 72, PLAN_SINGLE, BORDER);
        schedule_button(root, "All copies", 372, 624, 324, 72, PLAN_LINKED, plan_color);
        return;
    }
    if (plan_view == PLAN_DELETE) {
        panel_schedule_slot_t slot = shown_week.days[selected_day].slots[edit_index];
        char temperature[16];
        temperature[0] = 0;
        if (slot.tenths) schedule_temperature(plan_kind, slot.tenths, temperature, sizeof(temperature));
        snprintf(text, sizeof(text), "%s   %02d:%02d   %s", weekdays[selected_day], slot.minute / 60,
                 slot.minute % 60, temperature);
        char before_delete[80];
        schedule_modes(plan_kind, slot.options, before_delete, sizeof(before_delete));
        centered(root, before_delete, 356, small_font(), TEXT);
        centered(root, "Delete this change?", 240, body_font(), TEXT);
        centered(root, text, 308, body_font(), plan_color);
        schedule_button(root, "Cancel", 24, 624, 324, 72, PLAN_BACK, BORDER);
        schedule_button(root, "Delete", 372, 624, 324, 72, PLAN_CONFIRM, 0x943F3C);
        return;
    }
    centered(root, weekdays[selected_day], 24, body_font(), plan_color);
    for (int i = 0; i < 2; ++i) {
        lv_obj_t *card = box(root, i ? 368 : 24, 84, 328, 102, CARD, 18);
        centered(card, i ? "Minute" : "Hour", 12, small_font(), MUTED);
        schedule_button(card, "-", 12, 14, 86, 74, PLAN_ADJUST + i * 2, BORDER);
        schedule_button(card, "+", 230, 14, 86, 74, PLAN_ADJUST + i * 2 + 1, BORDER);
        edit_values[i] = centered(card, "", 46, compact ? &lv_font_montserrat_20 : &lv_font_montserrat_26, TEXT);
    }
    lv_obj_t *target = box(root, 24, 202, 672, 82, CARD, 18);
    schedule_check(target, target_label, include_target, PLAN_TARGET);
    lv_obj_t *adjust = box(target, 222, 0, 444, 82, CARD, 0);
    lv_obj_set_style_bg_opa(adjust, LV_OPA_TRANSP, 0);
    edit_values[2] = centered(adjust, "", 28, body_font(), TEXT);
    lv_obj_t *minus = schedule_button(adjust, tank ? "- 1" : "- 0.5", 0, 10, 112, 62, PLAN_ADJUST + 4, BORDER);
    lv_obj_t *plus = schedule_button(adjust, tank ? "+ 1" : "+ 0.5", 324, 10, 112, 62, PLAN_ADJUST + 5, BORDER);
    if (!include_target) {
        disable_schedule_button(minus);
        disable_schedule_button(plus);
        lv_obj_set_style_opa(edit_values[2], LV_OPA_40, 0);
    }
    schedule_values();
    if (tank) {
        lv_obj_t *force = box(root, 24, 298, 672, 82, CARD, 18);
        schedule_check(force, "Force DHW", edit_options == PLAN_ON, PLAN_TOGGLE_FORCE);
        centered(root, "Force DHW requires TANK to be on.", 418, small_font(), MUTED);
    } else {
        const char *boost[] = {"Off", "30 min", "60 min", "90 min"};
        const char *quiet[] = {"Off", "1", "2", "3"};
        const char *heat[] = {"Comfort", "Efficiency"};
        schedule_choices(root, 298, "Powerful", PLAN_BOOST, boost, 4);
        schedule_choices(root, 394, "Quiet", PLAN_QUIET, quiet, 4);
        schedule_choices(root, 490, "Heating control", PLAN_HEATING, heat, 2);
    }
    set_text(schedule_message, "Only checked settings will change.");
    schedule_button(root, edit_index < 0 ? "Cancel" : "Delete", 24, 624, 324, 72,
                    edit_index < 0 ? PLAN_BACK : PLAN_REMOVE, edit_index < 0 ? BORDER : 0x743B39);
    schedule_button(root, "Save", 372, 624, 324, 72, PLAN_SAVE, plan_color);
}

static void schedule_click(lv_event_t *event)
{
    int action = (int)(intptr_t)lv_event_get_user_data(event);
    if (lv_obj_check_type(lv_event_get_target(event), &lv_switch_class)) action = PLAN_TOGGLE;
    panel_schedule_t updated = shown_week;
    panel_schedule_day_t *day = &updated.days[selected_day];
    bool save = false;
    if (action == PLAN_BACK) {
        if (plan_view == PLAN_WEEK) {
            lv_obj_delete(schedule_overlay);
            schedule_overlay = NULL;
            refresh(NULL);
            return;
        }
        plan_view = (plan_view == PLAN_DELETE || plan_view == PLAN_SCOPE) ? PLAN_EDIT : PLAN_WEEK;
    } else if (action == PLAN_TOGGLE) {
        updated.enabled = !updated.enabled;
        save = true;
    } else if (action == PLAN_COPY_DAY) {
        copy_days = 0;
        plan_view = PLAN_COPY;
    } else if (action == PLAN_WORKDAYS || action == PLAN_WEEKEND || action == PLAN_ALL) {
        copy_days = (action == PLAN_WORKDAYS ? 31u : action == PLAN_WEEKEND ? 96u : 127u) & ~(1u << selected_day);
    } else if (action == PLAN_APPLY) {
        if (!copy_days) { set_text(schedule_message, "Select a day first"); return; }
        panel_schedule_copy_day(&updated, selected_day, copy_days);
        save = true;
    } else if (action >= PLAN_CHOICE) {
        int choice = action - PLAN_CHOICE;
        uint16_t options = panel_with_option(edit_options, choice / 16, choice % 16);
        if (!panel_options_valid(plan_kind, options)) return;
        edit_options = options;
    } else if (action == PLAN_TOGGLE_FORCE) {
        edit_options = edit_options == PLAN_ON ? PLAN_KEEP : PLAN_ON;
    } else if (action == PLAN_TARGET) {
        include_target = !include_target;
    } else if (action >= PLAN_ADJUST) {
        int field = (action - PLAN_ADJUST) / 2, step = action % 2 ? 1 : -1;
        if (field == 0) edit_minute = (edit_minute + step * 60 + 1440) % 1440;
        if (field == 1) edit_minute = edit_minute / 60 * 60 + (edit_minute % 60 + step * 5 + 60) % 60;
        step *= plan_kind == PANEL_PLAN_TANK ? 10 : PANEL_ROOM_TARGET_STEP;
        if (field == 2 && include_target && panel_schedule_target_valid(plan_kind, edit_target + step))
            edit_target += step;
        schedule_values();
        set_text(schedule_message, "Only checked settings will change.");
        return;
    } else if (action >= PLAN_ROW || action == PLAN_ADD) {
        if (action == PLAN_ADD && day->count == PANEL_SCHEDULE_LIMIT) {
            set_text(schedule_message, "Maximum of eight times per day");
            return;
        }
        edit_index = action == PLAN_ADD ? -1 : action - PLAN_ROW;
        edit_options = edit_index < 0 ? 0 : day->slots[edit_index].options;
        include_target = edit_index < 0 || day->slots[edit_index].tenths != 0;
        if (edit_index >= 0) {
            edit_minute = day->slots[edit_index].minute;
            edit_target = day->slots[edit_index].tenths;
        } else {
            edit_minute = day->count ? (day->slots[day->count - 1].minute + 60) % 1440 : 420;
        }
        if (edit_index < 0 || !include_target) {
            if (plan_kind == PANEL_PLAN_TANK) {
                panel_tank_goal_t goal;
                panel_tank_goal_snapshot(&goal);
                edit_target = (goal.known ? goal.value : PANEL_TANK_TARGET_DEFAULT) * 10;
            } else {
                panel_room_control_input_t room;
                panel_room_control_input(&room);
                edit_target = room.target.known ? (int)lroundf(room.target.value * 10) : 200;
            }
        }
        plan_view = PLAN_EDIT;
    } else if (action >= PLAN_DAY) {
        int d = action - PLAN_DAY;
        if (plan_view != PLAN_COPY) selected_day = d;
        else if (d != selected_day) copy_days ^= 1u << d;
    } else if (action == PLAN_REMOVE) {
        plan_view = PLAN_DELETE;
    } else if (action == PLAN_SAVE || action == PLAN_SINGLE || action == PLAN_LINKED || action == PLAN_CONFIRM) {
        int target = include_target ? edit_target : 0;
        if (action != PLAN_CONFIRM && !target && !edit_options) {
            set_text(schedule_message, "Check at least one setting");
            return;
        }
        if (edit_index >= 0 && (action == PLAN_SAVE || action == PLAN_LINKED)) {
            panel_schedule_slot_t old = day->slots[edit_index];
            // Choosing Only this one can unlink a day without changing any values.
            if (action == PLAN_SAVE && old.group) {
                plan_view = PLAN_SCOPE;
                draw_schedule();
                return;
            }
            if (old.minute == edit_minute && old.tenths == target && old.options == edit_options) {
                plan_view = PLAN_WEEK;
                draw_schedule();
                return;
            }
        }
        panel_schedule_slot_t slot = {edit_minute, target, 0, edit_options};
        int conflict = panel_schedule_edit(&updated, selected_day, edit_index,
                                           action == PLAN_CONFIRM ? NULL : &slot, action == PLAN_LINKED);
        if (conflict == -2) {
            plan_view = PLAN_WEEK;
            draw_schedule();
            return;
        }
        if (conflict >= 0) {
            char message[64];
            if (action == PLAN_SAVE) set_text(schedule_message, "This time already exists");
            else {
                snprintf(message, sizeof(message), "%s already has a time at %02d:%02d",
                         weekdays[conflict], edit_minute / 60, edit_minute % 60);
                set_text(schedule_message, message);
            }
            return;
        }
        save = true;
    }
    if (save) {
        panel_schedule_t actual;
        panel_settings_schedule(plan_kind, &actual);
        if (!panel_schedule_equal(&actual, &shown_week)) {
            plan_view = PLAN_WEEK;
            draw_schedule();
            set_text(schedule_message, "Schedule changed on another panel. Try again.");
            return;
        }
        if (!panel_settings_save_schedule(plan_kind, &updated)) {
            set_text(schedule_message, "Could not save schedule");
            return;
        }
        plan_view = PLAN_WEEK;
    }
    draw_schedule();
}

static void open_schedule(lv_event_t *event)
{
    (void)event;
    if (schedule_overlay) return;
    selected_day = panel_schedule_now() / 1440 % 7;
    plan_view = PLAN_WEEK;
    schedule_overlay = box(plan_kind == PANEL_PLAN_TANK ? tank_overlay : cv_overlay, 0, 0, 720, 720, BG, 0);
    lv_obj_add_flag(schedule_overlay, LV_OBJ_FLAG_CLICKABLE);
    draw_schedule();
}

static void schedule_card(lv_obj_t *parent, panel_schedule_kind_t kind)
{
    plan_kind = kind;
    plan_color = kind == PANEL_PLAN_TANK ? WATER : HEAT;
    lv_obj_t *summary = box(parent, 364, 66, 332, 202, CARD, 24);
    lv_obj_add_flag(summary, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(summary, open_schedule, LV_EVENT_CLICKED, NULL);
    if (lv_group_get_default()) lv_group_add_obj(lv_group_get_default(), summary);
    label(summary, "Schedules", 20, 16, body_font(), TEXT);
    label(summary, LV_SYMBOL_RIGHT, 292, 20, small_font(), plan_color);
    for (int i = 0; i < 3; ++i) {
        int y = 60 + i * 42;
        uint32_t color = i ? MUTED : plan_color;
        schedule_lines[i] = label(summary, "", 20, y, body_font(), color);
        schedule_times[i] = label(summary, "", 124, y, body_font(), color);
        schedule_targets[i] = label(summary, "", 212, y, body_font(), color);
    }
}

static void open_cv(lv_event_t *event)
{
    (void)event;
    if (cv_overlay || tank_overlay || settings_overlay || details_overlay) return;
    cv_overlay = box(lv_screen_active(), 0, 0, 720, 720, BG, 0);
    lv_obj_add_flag(cv_overlay, LV_OBJ_FLAG_CLICKABLE);
    /* A fixed square layout keeps every action visible on both displays. */
    back_button(cv_overlay, cv_close);

    detail_cards(cv_overlay, PANEL_PLAN_CV);
    lv_obj_t *target = box(cv_overlay, 364, 284, 332, 120, CARD, 24);
    label(target, "Heating control", 20, 12, small_font(), MUTED);
    cv_button_count = 0;
    cv_control_button(target, "Comfort", 16, 44, 144, 60, PANEL_CV_COMFORT, 0);
    cv_control_button(target, "Efficiency", 172, 44, 144, 60, PANEL_CV_EFFICIENCY, 1);

    lv_obj_t *power = box(cv_overlay, 24, 420, 320, 132, CARD, 24);
    lv_obj_t *quiet_card = box(cv_overlay, 364, 420, 332, 132, CARD, 24);
    label(power, "Powerful", 20, 18, body_font(), TEXT);
    label(quiet_card, "Quiet", 20, 18, body_font(), TEXT);
    cv_control_values[0] = label(power, "--", 224, 22, small_font(), HEAT);
    cv_control_values[1] = label(quiet_card, "--", 236, 22, small_font(), HEAT);
    const char *powerful[] = {"Off", "30 min", "60 min", "90 min"};
    const char *quiet[] = {"Off", "1", "2", "3"};
    for (int i = 0; i < 4; ++i) {
        cv_control_button(power, powerful[i], 16 + i * 74, 62, 66, 52, PANEL_CV_POWERFUL, i);
        cv_control_button(quiet_card, quiet[i], 16 + i * 77, 62, 69, 52, PANEL_CV_QUIET, i);
    }
    lv_obj_t *curve = box(cv_overlay, 24, 568, 672, 86, CARD, 24);
    cv_request_caption = label(curve, "Curve shift", 20, 14, small_font(), MUTED);
    cv_control_values[2] = label(curve, "--", 20, 40, body_font(), HEAT);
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

#if defined(ESP_PLATFORM) || defined(PANEL_DESKTOP)
#include "panel_remote.h"
static lv_obj_t *remote_page, *remote_settings, *remote_server, *remote_status, *remote_keyboard;
static lv_obj_t *remote_state, *remote_toggle, *remote_pair_button, *remote_phone[3], *remote_action[3];
static lv_obj_t *remote_scan, *remote_code_card, *remote_scan_status;
static lv_timer_t *remote_timer;
static uint64_t remote_qr_until, remote_error_until, remote_wait_until;
static bool remote_show_scan(void);

static void remote_hide_scan(void)
{
    if (!remote_scan) return;
    lv_obj_delete(remote_scan);
    remote_scan = NULL;
    remote_qr_until = 0;
    lv_obj_remove_flag(remote_settings, LV_OBJ_FLAG_HIDDEN);
}

static void remote_cancel_scan(lv_event_t *event)
{
    (void)event;
    panel_remote_cancel_pair();
    remote_hide_scan();
}

static void remote_refresh(lv_timer_t *timer)
{
    (void)timer;
    if (!remote_page) return;
    panel_remote_view_t view;
    panel_remote_view(&view);
    const uint64_t now = panel_now_ms();
    char text[96];
    unsigned paired = 0;
    for (unsigned i = 0; i < PANEL_REMOTE_PHONES; ++i) {
        paired += view.paired[i];
        const char *name = view.names[i][0] ? view.names[i] : "Paired";
        snprintf(text, sizeof(text), "Phone %u: %s", i + 1, view.paired[i] ? name : "Not paired");
        set_text(remote_phone[i], text);
        lv_obj_set_flag(remote_action[i], LV_OBJ_FLAG_HIDDEN, !view.paired[i]);
    }
    bool clock_ready = panel_utc_now_ms() != 0;
    if (!view.enabled || paired == PANEL_REMOTE_PHONES || now >= remote_wait_until)
        remote_wait_until = 0;
    if (remote_wait_until && clock_ready) {
        remote_wait_until = 0;
        if (remote_show_scan()) panel_remote_view(&view);
        else {
            remote_error_until = now + 5000;
            set_text(remote_status, "Could not start pairing. Please try again.");
        }
    }
    set_text(lv_obj_get_child(remote_pair_button, 0), remote_wait_until ? "Cancel" : "Pair phone");
    set_text(remote_state, view.enabled ? "Enabled" : "Disabled");
    lv_obj_set_style_text_color(remote_state, lv_color_hex(view.enabled ? 0x69DDBC : MUTED), 0);
    set_text(lv_obj_get_child(remote_toggle, 0), view.enabled ? "Disable" : "Enable");
    lv_obj_set_state(remote_server, LV_STATE_DISABLED, view.enabled);
    lv_obj_set_state(remote_pair_button, LV_STATE_DISABLED, !view.enabled || paired == PANEL_REMOTE_PHONES);
    lv_obj_set_style_opa(remote_pair_button, LV_OPA_40, LV_STATE_DISABLED);
    if (now >= remote_error_until) {
        if (!view.enabled) snprintf(text, sizeof(text), "Enable remote access to pair a phone.");
        else if (remote_wait_until) snprintf(text, sizeof(text), "Waiting for clock sync. Pairing will start automatically.");
        else if (!clock_ready) snprintf(text, sizeof(text), "Waiting for clock sync. Check Wi-Fi.");
        else if (!view.active) snprintf(text, sizeof(text), "Ready to pair");
        else if (!view.connected) snprintf(text, sizeof(text), "Connecting to relay...");
        else snprintf(text, sizeof(text), "Relay connected  |  %u/3 phones online", view.sessions);
        set_text(remote_status, text);
    }
    if (!remote_scan) return;
    if (!view.inviting || now >= remote_qr_until) {
        remote_hide_scan();
        return;
    }
    lv_obj_set_flag(remote_code_card, LV_OBJ_FLAG_HIDDEN, !view.connected);
    unsigned seconds = (unsigned)((remote_qr_until - now + 999) / 1000);
    if (view.connected)
        snprintf(text, sizeof(text), "Scan to pair  |  %u:%02u remaining", seconds / 60, seconds % 60);
    else
        snprintf(text, sizeof(text), "Connecting to relay... Check Wi-Fi if this persists.");
    set_text(remote_scan_status, text);
    lv_obj_set_y(remote_scan_status, px(view.connected ? 570 : 330));
}

static void remote_deleted(lv_event_t *event)
{
    if (lv_event_get_target(event) != remote_page) return;
    if (remote_scan) panel_remote_cancel_pair();
    if (remote_timer) lv_timer_delete(remote_timer);
    remote_timer = NULL;
    remote_page = remote_scan = NULL;
    remote_qr_until = remote_error_until = remote_wait_until = 0;
}

static void remote_close(lv_event_t *event) { (void)event; if (remote_page) lv_obj_delete(remote_page); }
static void remote_key_ready(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_READY || lv_event_get_code(event) == LV_EVENT_CANCEL)
        lv_obj_add_flag(remote_keyboard, LV_OBJ_FLAG_HIDDEN);
}
static void remote_focus(lv_event_t *event)
{
    (void)event;
    lv_obj_remove_flag(remote_keyboard, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(remote_keyboard);
}

static bool remote_show_scan(void)
{
    char qr[PANEL_REMOTE_QR];
    if (!panel_remote_pair(qr, sizeof(qr))) return false;
    remote_qr_until = panel_now_ms() + 300000;
    lv_obj_add_flag(remote_settings, LV_OBJ_FLAG_HIDDEN);
    remote_scan = box(remote_page, 0, 0, 720, 720, BG, 0);
    centered(remote_scan, "Pair phone", 28, body_font(), TEXT);
    remote_scan_status = centered(remote_scan, "", 570, small_font(), MUTED);
    action_button(remote_scan, "Close", 230, 618, 260, 68, remote_cancel_scan, 0, CARD, TEXT);
    remote_code_card = box(remote_scan, 120, 72, 480, 480, 0xFFFFFF, 14);
    lv_obj_t *code = lv_qrcode_create(remote_code_card);
    lv_qrcode_set_size(code, px(420));
    lv_obj_center(code);
    lv_qrcode_set_dark_color(code, lv_color_black());
    lv_qrcode_set_light_color(code, lv_color_white());
    bool ok = lv_qrcode_update(code, qr, strlen(qr)) == LV_RESULT_OK;
    memset(qr, 0, sizeof(qr));
    if (!ok) remote_cancel_scan(NULL);
    return ok;
}

static void remote_click(lv_event_t *event)
{
    unsigned action = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    bool ok = false;
    const char *error = "Action unavailable or configuration could not be saved";
    lv_obj_add_flag(remote_keyboard, LV_OBJ_FLAG_HIDDEN);
    if (action == 0) {
        panel_remote_view_t view;
        panel_remote_view(&view);
        ok = view.enabled ? panel_remote_disable() : panel_remote_enable(lv_textarea_get_text(remote_server));
    } else if (action == 1) {
        if (remote_wait_until || !panel_utc_now_ms()) {
            remote_wait_until = remote_wait_until ? 0 : panel_now_ms() + 120000;
            ok = true;
        } else ok = remote_show_scan();
    } else if (action >= 3 && action < 6) {
        unsigned phone = action - 3;
        ok = panel_remote_remove(phone);
    }
    remote_error_until = ok ? 0 : panel_now_ms() + 5000;
    remote_refresh(NULL);
    if (!ok) set_text(remote_status, error);
}

static void open_remote(lv_event_t *event)
{
    (void)event;
    if (remote_page) return;
    remote_page = box(lv_screen_active(), 0, 0, 720, 720, BG, 0);
    lv_obj_add_event_cb(remote_page, remote_deleted, LV_EVENT_DELETE, NULL);
    remote_settings = box(remote_page, 0, 0, 720, 720, BG, 0);
    label(remote_settings, "Remote access", 32, 22, body_font(), TEXT);
    back_button(remote_settings, remote_close);
    lv_obj_t *card = box(remote_settings, 32, 80, 656, 122, CARD, 20);
    remote_state = label(card, "", 20, 20, body_font(), TEXT);
    remote_status = label(card, "", 20, 69, small_font(), MUTED);
    lv_obj_set_width(remote_status, px(616));
    remote_toggle = action_button(card, "", 448, 12, 188, 54, remote_click, 0, BORDER, TEXT);
    label(remote_settings, "Relay server", 32, 228, small_font(), MUTED);
    panel_remote_view_t view;
    panel_remote_view(&view);
    remote_server = lv_textarea_create(remote_settings);
    lv_obj_set_pos(remote_server, px(32), px(256));
    lv_obj_set_size(remote_server, px(656), px(60));
    lv_textarea_set_one_line(remote_server, true);
    lv_textarea_set_max_length(remote_server, 255);
    lv_textarea_set_text(remote_server, view.server[0] ? view.server : PANEL_REMOTE_SERVER);
    remote_pair_button = action_button(remote_settings, "Pair phone", 32, 340, 656, 66, remote_click, 1, WATER, BG);
    for (unsigned i = 0; i < PANEL_REMOTE_PHONES; ++i) {
        remote_phone[i] = label(remote_settings, "", 32, 462 + i * 82, body_font(), TEXT);
        lv_obj_set_width(remote_phone[i], px(454));
        lv_label_set_long_mode(remote_phone[i], LV_LABEL_LONG_SCROLL);
        remote_action[i] = action_button(remote_settings, "Remove", 506, 442 + i * 82, 182, 62, remote_click, 3 + i, CARD, TEXT);
    }
    remote_keyboard = lv_keyboard_create(remote_settings);
    lv_obj_set_pos(remote_keyboard, 0, px(430));
    lv_obj_set_size(remote_keyboard, px(720), px(290));
    lv_keyboard_set_textarea(remote_keyboard, remote_server);
    lv_obj_add_flag(remote_keyboard, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(remote_keyboard, remote_key_ready, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(remote_keyboard, remote_key_ready, LV_EVENT_CANCEL, NULL);
    lv_obj_add_event_cb(remote_server, remote_focus, LV_EVENT_CLICKED, NULL);
    remote_timer = lv_timer_create(remote_refresh, 500, NULL);
    remote_refresh(NULL);
}

// The console holds the same display lock as other external LVGL callers.
bool panel_gui_remote_pair(bool open)
{
    if (!open) {
        if (remote_page) remote_close(NULL);
        return true;
    }
    open_remote(NULL);
    remote_refresh(NULL);
    if (remote_scan || remote_wait_until) return true;
    if (lv_obj_has_state(remote_pair_button, LV_STATE_DISABLED)) return false;
    lv_obj_send_event(remote_pair_button, LV_EVENT_CLICKED, NULL);
    return remote_scan || remote_wait_until;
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
#if defined(ESP_PLATFORM) || defined(PANEL_DESKTOP)
    action_button(settings_overlay,"Remote access",32,646,220,52,open_remote,0,CARD,TEXT);
#endif
    settings_message = label(settings_overlay, "", 32, 646, small_font(), MUTED);
    lv_obj_set_width(settings_message, px(656));
#if defined(ESP_PLATFORM) || defined(PANEL_DESKTOP)
    lv_obj_set_x(settings_message, px(268));
    lv_obj_set_width(settings_message, px(420));
#endif
    lv_obj_add_flag(settings_message, LV_OBJ_FLAG_HIDDEN);
    settings_keyboard = address_keyboard(settings_overlay, settings_host, settings_keyboard_done);
}

static void close_fault(lv_event_t *event)
{
    (void)event;
    fault_ui.confirm_until = 0;
    lv_obj_delete(fault_ui.page);
    fault_ui.page = NULL;
}

static void fault_action(lv_event_t *event)
{
    lv_obj_t *button = lv_event_get_current_target(event);
    uint64_t now = panel_now_ms();
    if (button == fault_ui.reset) {
        fault_ui.rejected = false;
        fault_ui.confirm_until = now + 30000;
    } else {
        if (button == fault_ui.confirm && now < fault_ui.confirm_until)
            fault_ui.rejected = !panel_control_reset_fault(fault_ui.id, fault_ui.session);
        fault_ui.confirm_until = 0;
    }
    refresh(NULL);
}

static void open_fault(lv_event_t *event)
{
    if (fault_ui.page) return;
    lv_obj_t *page = fault_ui.page = box(lv_screen_active(), 0, 0, 720, 720, BG, 0);
    lv_obj_add_flag(page, LV_OBJ_FLAG_CLICKABLE);
    label(page, "Heat pump fault", 32, 22, compact ? &lv_font_montserrat_24 : &lv_font_montserrat_32, TEXT);
    lv_obj_t *card = box(page, 32, 84, 656, 202, CARD, 20);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, close_fault, LV_EVENT_CLICKED, NULL);
    centered(card, "Reported by HeishaMon", 19, small_font(), MUTED);
    fault_ui.code = centered(card, "", 62, compact ? &lv_font_montserrat_32 : &lv_font_montserrat_48, 0xF18B86);
    fault_ui.seen = centered(card, "", 144, body_font(), TEXT);
    centered(page, "Before resetting, check for faults", 315, body_font(), HEAT);
    centered(page, "Check the Panasonic app, the heat pump display\nand your thermostat.", 353, small_font(), TEXT);
    fault_ui.status = centered(page, "", 427, body_font(), TEXT);
    fault_ui.hint = centered(page, "", 466, small_font(), MUTED);
    // Separate confirmation from the initial tap so a double tap cannot reset the pump.
    fault_ui.reset = action_button(page, "Reset controller", 32, 606, 656, 82, fault_action, 0, BORDER, TEXT);
    fault_ui.cancel = action_button(page, "Cancel", 32, 525, 310, 68, fault_action, 0, BORDER, TEXT);
    fault_ui.confirm = action_button(page, "Confirm reset", 378, 525, 310, 68, fault_action, 0, 0xF18B86, BG);
    fault_ui.rejected = false;
    if (event) refresh(NULL);
}

static void refresh_fault(const panel_hm_snapshot_t *state, const panel_cv_command_snapshot_t *command)
{
    bool reported = state->error_known && strcmp(state->error, "No error");
    lv_obj_set_flag(fault_label, LV_OBJ_FLAG_CLICKABLE, reported);
    if (!fault_ui.page && state->fault_id && fault_ui.id != state->fault_id &&
        !settings_overlay && !details_overlay && !tank_overlay && !cv_overlay && !mqtt_overlay)
        open_fault(NULL);
    if (!fault_ui.page) return;
    if (fault_ui.id != state->fault_id || fault_ui.session != state->mqtt_generation) {
        fault_ui.confirm_until = 0;
        fault_ui.rejected = false;
        fault_ui.id = state->fault_id;
        fault_ui.session = state->mqtt_generation;
    }
    if (state->error_known && !state->error_replay && !reported) {
        close_fault(NULL);
        return;
    }
    bool pending = command->reset_status == RESET_QUEUED || command->reset_status == RESET_WAITING;
    bool connected = state->live_mqtt_feedback && command->available;
    bool allowed = state->fault_id && connected && !command->busy && !pending;
    if (!allowed || panel_now_ms() >= fault_ui.confirm_until) fault_ui.confirm_until = 0;
    bool confirm = fault_ui.confirm_until != 0;
    set_text(fault_ui.code, reported ? state->error : "--");
    char seen[64] = "";
    if (state->fault_id) {
        time_t first = (time_t)state->fault_since_utc;
        struct tm local;
        if (!first || !localtime_r(&first, &local) ||
            !strftime(seen, sizeof(seen), "First seen  %Y-%m-%d  %H:%M:%S", &local))
            snprintf(seen, sizeof(seen), "First seen  -  Waiting for clock");
    }
    set_text(fault_ui.seen, seen);
    const char *status = !state->fault_id ? "Waiting for pump status" :
        !connected ? "Waiting for MQTT" :
        pending ? "Waiting for the controller to respond" :
        command->busy ? "Another command is in progress" :
        confirm ? "Reset the Panasonic heat pump controller?" :
        fault_ui.rejected ? "Reset not sent" :
        command->reset_status == RESET_UNCONFIRMED ? "Reset unconfirmed" : "Resolve the cause first";
    set_text(fault_ui.status, status);
    set_text(fault_ui.hint, !state->fault_id ? "A current fault reading is required to reset." :
        pending ? "The code stays visible until the pump clears it." :
        confirm ? "The pump may resume operation.\nOnly continue if the cause has been resolved." :
        "If the fault persists or returns, contact your installer.");
    lv_obj_set_flag(fault_ui.reset, LV_OBJ_FLAG_HIDDEN, confirm);
    lv_obj_set_state(fault_ui.reset, LV_STATE_DISABLED, !allowed);
    lv_obj_set_style_opa(fault_ui.reset, allowed ? LV_OPA_COVER : LV_OPA_40, 0);
    lv_obj_set_flag(fault_ui.cancel, LV_OBJ_FLAG_HIDDEN, !confirm);
    lv_obj_set_flag(fault_ui.confirm, LV_OBJ_FLAG_HIDDEN, !confirm);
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

static void thermostat(lv_obj_t *parent, int x, int y, panel_schedule_kind_t kind, bool home)
{
    thermostat_view_t *view = home ? &home_cards[kind] : &detail_views[kind];
    bool tank = kind == PANEL_PLAN_TANK;
    uint32_t accent = tank ? WATER : HEAT;
    lv_obj_t *card = box(parent, x, y, 318, 344, CARD, 26);
    if (home) {
        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(card, tank ? open_tank : open_cv, LV_EVENT_CLICKED, NULL);
    }
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(BORDER), 0);
    equipment_icon(card, tank, accent);
    view->power = function_power_button(card, tank);
    label(card, tank ? "TANK" : "CV", 82, compact ? 26 : 29,
          compact ? &lv_font_montserrat_20 : &lv_font_montserrat_26, TEXT);

    /* Read-only temperature indication; this arc never sends a setpoint. */
    lv_obj_t *arc = lv_arc_create(card);
    lv_obj_remove_style_all(arc);
    lv_obj_set_pos(arc, px(52), px(64));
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
    centered(card, tank ? "WATER" : "ROOM", 106, small_font(), accent);
    view->current = centered(card, "--", 130,
             compact ? &lv_font_montserrat_32 : &lv_font_montserrat_48, TEXT);
    centered(card, "°C", 184, body_font(), MUTED);
    view->status = centered(card, "Awaiting data", 212, small_font(), MUTED);

    const int controls_y = 256;
    if (!tank) cv_target_buttons(card, 318, controls_y);
    else tank_buttons(card, 318, controls_y, view->tank_buttons);
    view->target = target_readout(card, 318, controls_y);
    view->next_change = centered(card, "", 308, small_font(), accent);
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
    schedule_preview(PANEL_PLAN_CV);
    schedule_preview(PANEL_PLAN_TANK);
    for (int kind = 0; kind < PANEL_PLAN_COUNT; ++kind) {
        bool tank = kind == PANEL_PLAN_TANK;
        panel_hm_reading_t current = tank ? field[PANEL_HM_TANK_TEMP] : room_view.temperature;
        char current_text[32];
        format_reading(current_text, sizeof(current_text), current, "", tank ? 2 : 1);
        if (current.known && tank) {
            size_t length = strlen(current_text);
            while (length > 2 && current_text[length - 1] == '0' && current_text[length - 2] != '.') current_text[--length] = '\0';
        }
        panel_hm_reading_t target = room_target;
        if (tank) target = (panel_hm_reading_t){.known = true, .value = command.tank_target};
        format_reading(text, sizeof(text), target, " °C", 1);
        const char *status = panel_card_status(&state, &command, tank);
        if (tank ? tank_target_save_failed : cv_target_save_failed) status = "Cannot save target";
        bool on = tank ? command.tank_on : command.cv_on;
        bool supported = tank || (field[PANEL_HM_MODE].value == 0 || field[PANEL_HM_MODE].value == 3 || field[PANEL_HM_MODE].value == 4);
        bool enabled = command.available && command.functions_known && state.mqtt_status == PANEL_HM_LIVE &&
            !command.cv_busy && supported && (tank || master.master);
        uint32_t accent = tank ? WATER : HEAT;
        thermostat_view_t *cards[] = {&home_cards[kind], &detail_views[kind]};
        for (int n = 0; n < 2; ++n) {
            thermostat_view_t *view = cards[n];
            if (!view->power) continue;
            set_text(view->current, current_text);
            set_text(view->target, text);
            set_text(view->status, status);
            if (tank) {
                for (int i = 0; i < 2; ++i) {
                    int next = command.tank_target + (i ? 1 : -1);
                    bool can_adjust =
                        next >= PANEL_TANK_TARGET_MIN && next <= PANEL_TANK_TARGET_MAX;
                    if (can_adjust) lv_obj_remove_state(view->tank_buttons[i], LV_STATE_DISABLED);
                    else lv_obj_add_state(view->tank_buttons[i], LV_STATE_DISABLED);
                    lv_obj_set_style_opa(view->tank_buttons[i], can_adjust ? LV_OPA_COVER : LV_OPA_40, 0);
                }
            }
            lv_obj_set_style_arc_opa(view->arc,
                current.known ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_INDICATOR);
            lv_arc_set_range(view->arc, 0, tank ? 1000 : 400);
            lv_arc_set_value(view->arc, current.known ? (int)(current.value * 10) : 0);
            lv_obj_set_style_bg_color(view->power, lv_color_hex(on ? tank ? 0x203D47 : 0x3C332E : CARD), 0);
            lv_obj_set_style_border_color(view->power, lv_color_hex(on ? accent : BORDER), 0);
            lv_obj_set_style_text_color(lv_obj_get_child(view->power, 0), lv_color_hex(on ? accent : MUTED), 0);
            if (on) lv_obj_add_state(view->power, LV_STATE_CHECKED);
            else lv_obj_remove_state(view->power, LV_STATE_CHECKED);
            if (enabled) lv_obj_remove_state(view->power, LV_STATE_DISABLED);
            else lv_obj_add_state(view->power, LV_STATE_DISABLED);
            lv_obj_set_style_opa(view->power, enabled ? LV_OPA_COVER : LV_OPA_40, 0);
        }
    }
    if (tank_overlay) {
        format_reading(text, sizeof(text), field[PANEL_HM_TANK_TARGET], " °C", 0); set_text(tank_pump_target, text);
        if (field[PANEL_HM_TANK_DELTA].known) snprintf(text, sizeof(text), "%.0f °C", command.tank_target + (double)field[PANEL_HM_TANK_DELTA].value);
        else snprintf(text, sizeof(text), "-- °C");
        set_text(tank_threshold, text);
        bool reached = field[PANEL_HM_TANK_TEMP].known && field[PANEL_HM_TANK_TEMP].value >= command.tank_target;
        set_text(tank_cycle, !command.functions_known ? "Waiting for pump status" : !command.tank_on ? "Tank is Off" :
            panel_sterilizing(&state) ? "Sterilization active" :
            field[PANEL_HM_FORCE_DHW].known && field[PANEL_HM_FORCE_DHW].value ? "Force DHW active" :
            !command.tank_control ? "Pump controls the tank target" :
            !field[PANEL_HM_COMPRESSOR].known || !field[PANEL_HM_VALVE].known ? "Waiting for pump status" :
            !command.tank_heating ? "Waiting for the reheat threshold" :
            reached ? "Waiting for tank heating to stop" : "Heating to the UI target");
        bool forced = field[PANEL_HM_FORCE_DHW].known && field[PANEL_HM_FORCE_DHW].value == 1;
        bool available = command.available && !command.busy && field[PANEL_HM_FORCE_DHW].known &&
                         panel_force_dhw_allowed(&state, !forced);
        show_switch(force_dhw_switch, forced);
        if (available) lv_obj_remove_state(force_dhw_switch, LV_STATE_DISABLED);
        else lv_obj_add_state(force_dhw_switch, LV_STATE_DISABLED);
        lv_obj_set_style_opa(force_dhw_switch, available ? LV_OPA_COVER : LV_OPA_40, 0);
        show_switch(tank_control_switch, command.tank_control);
        set_text(tank_command_message, tank_control_save_failed ? "Cannot save setting; check storage and try again" : command.message);
    }
    if (cv_overlay) {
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
        const panel_hm_field_t control_fields[] = {PANEL_HM_POWERFUL, PANEL_HM_QUIET, PANEL_HM_ZONE_REQUEST};
        for (unsigned i = 0; i < 3; ++i) {
            panel_hm_reading_t reading = field[control_fields[i]];
            if (!reading.known) snprintf(text, sizeof(text), "--");
            else if (i == 0) snprintf(text, sizeof(text), reading.value == 0 ? "Off" : "%d min", (int)reading.value * 30);
            else if (i == 1) snprintf(text, sizeof(text), reading.value == 0 ? "Off" : "Level %d", (int)reading.value);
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
    refresh_fault(&state, &command);
    if (details_status) {
        if (!fault) snprintf(text, sizeof(text), "%s | %s", connections[0], connections[1]);
        set_text(details_status, text);
        lv_obj_set_style_text_color(details_status, lv_color_hex(fault ? 0xF18B86 : MUTED), 0);
    }
    refresh_details(&state);
}

static void reset_screen(void)
{
    memset(&fault_ui, 0, sizeof(fault_ui));
#ifdef PANEL_RADIO_UI
    wifi_overlay = ble_overlay = wifi_next = host_choices = NULL;
    discovering_host = false;
    setup_active = checking_host = importing_broker = false;
#endif
    if (refresh_timer) { lv_timer_delete(refresh_timer); refresh_timer = NULL; }
    schedule_overlay = cv_overlay = cv_message = cv_command_message = NULL;
    detail_views[PANEL_PLAN_CV] = (thermostat_view_t){0};
    settings_overlay = NULL;
    tank_overlay = tank_cycle = tank_pump_target = tank_threshold = tank_command_message = NULL;
    tank_control_switch = NULL;
    tank_control_save_failed = false;
    detail_views[PANEL_PLAN_TANK] = (thermostat_view_t){0};
    memset(home_cards, 0, sizeof(home_cards));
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
    lv_obj_set_ext_click_area(fault_label, px(10));
    lv_obj_set_style_text_decor(fault_label, LV_TEXT_DECOR_UNDERLINE, 0);
    lv_obj_add_event_cb(fault_label, open_fault, LV_EVENT_CLICKED, NULL);
    compressor_label = label(screen, "Compressor -- Hz", 32, 130, small_font(), MUTED);
    power_label = label(screen, "In -- W / Out -- W", 370, 130, small_font(), MUTED);
    thermostat(screen, 32, 178, PANEL_PLAN_CV, true);
    thermostat(screen, 370, 178, PANEL_PLAN_TANK, true);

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

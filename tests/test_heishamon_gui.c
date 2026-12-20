#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL.h>
#include "lvgl.h"
#include "panel_gui.h"
#include "panel_heishamon.h"
#include "panel_time.h"
#include "panel_settings.h"
#include "panel_schedule.h"
#include "panel_control.h"
#include "panel_wifi_setup.h"
static uint32_t typing_time;
static uint32_t gui_ticks(void) { return SDL_GetTicks() + typing_time; }
static const char *discovered_ip;
void panel_settings_discover_host(void) { discovered_ip = NULL; }
bool panel_settings_discovery_result(char ip[16])
{
    if (!discovered_ip) return false;
    strcpy(ip, discovered_ip);
    return true;
}
static panel_wifi_view_t wifi;
void panel_wifi_snapshot(panel_wifi_view_t *view) { *view = wifi; }
void panel_wifi_scan(void)
{
    wifi.count = 1;
    wifi.networks[0] = (panel_wifi_network_t){"Example Wi-Fi", -56};
    ++wifi.scan_id;
}
bool panel_wifi_connect(const char *ssid, const char *password)
{
    assert(!strcmp(ssid, "Example Wi-Fi"));
    if (strlen(password) < 8) return false;
    assert(!strcmp(password, "test-only"));
    strcpy(wifi.ssid, ssid);
    strcpy(wifi.ip, "192.0.2.5");
    return true;
}
extern bool panel_master_test_allowed;
extern unsigned panel_master_test_count;

bool panel_mqtt_broker_publish_prevention(bool enabled) { (void)enabled; return true; }
bool panel_mqtt_broker_publish_tank_goal(int value) { (void)value; return true; }
/* GUI tests do not run a broker or send pump commands. */
bool panel_mqtt_broker_publish_command(const char *topic, const char *payload,
                                       uint64_t deadline_ms, uint64_t mqtt_generation)
{
    (void)topic; (void)payload; (void)deadline_ms; (void)mqtt_generation;
    assert(!"GUI test must not publish pump commands");
    return false;
}

bool panel_mqtt_broker_publish_owned_command(const char *topic, const char *payload,
                                             uint64_t deadline, uint64_t generation)
{ return panel_mqtt_broker_publish_command(topic, payload, deadline, generation); }

bool panel_mqtt_broker_publish_tank_function_command(const char *topic, const char *payload,
                                                     uint64_t deadline, uint64_t generation)
{ return panel_mqtt_broker_publish_command(topic, payload, deadline, generation); }

bool panel_mqtt_broker_publish_target(const char *topic, int tenths)
{
    (void)topic; (void)tenths;
    return true; /* Isolated GUI probe: no actual MQTT connection. */
}

static lv_obj_t *find_text(lv_obj_t *root, const char *text)
{
    if(lv_obj_check_type(root, &lv_label_class) && !strcmp(lv_label_get_text(root), text)) return root;
    for(uint32_t i = 0; i < lv_obj_get_child_count(root); ++i) {
        lv_obj_t *found = find_text(lv_obj_get_child(root, i), text);
        if(found) return found;
    }
    return NULL;
}
static lv_obj_t *find_type(lv_obj_t *root, const lv_obj_class_t *type)
{
    if (lv_obj_check_type(root, type)) return root;
    for (uint32_t i = 0; i < lv_obj_get_child_count(root); ++i) {
        lv_obj_t *found = find_type(lv_obj_get_child(root, i), type);
        if (found) return found;
    }
    return NULL;
}
static void assert_visible_controls(lv_obj_t *root, const lv_area_t *screen)
{
    if (lv_obj_get_child_count(root))
        assert(!lv_obj_has_flag(root, LV_OBJ_FLAG_SCROLLABLE));
    if (lv_obj_has_flag(root, LV_OBJ_FLAG_CLICKABLE)) {
        lv_area_t bounds;
        lv_obj_get_coords(root, &bounds);
        assert(bounds.x1 >= screen->x1 && bounds.y1 >= screen->y1);
        assert(bounds.x2 <= screen->x2 && bounds.y2 <= screen->y2);
        lv_obj_t *parent = lv_obj_get_parent(root);
        if (parent) {
            lv_area_t container;
            lv_obj_get_coords(parent, &container);
            assert(bounds.x1 >= container.x1 && bounds.y1 >= container.y1);
            assert(bounds.x2 <= container.x2 && bounds.y2 <= container.y2);
        }
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(root); ++i)
        assert_visible_controls(lv_obj_get_child(root, i), screen);
}

static void assert_back_position(lv_obj_t *root, int size)
{
    lv_obj_t *text = find_text(root, "Back"); assert(text);
    lv_obj_update_layout(root);
    lv_area_t bounds; lv_obj_get_coords(lv_obj_get_parent(text), &bounds);
    assert(bounds.x1 > size * 3 / 4 && bounds.y1 < size / 10);
}

static lv_obj_t *assert_power_in_reading_card(lv_obj_t *root)
{
    lv_obj_t *icon = find_text(root, LV_SYMBOL_POWER); assert(icon);
    lv_obj_t *button = lv_obj_get_parent(icon);
    lv_obj_t *card = lv_obj_get_parent(button);
    assert(find_type(card, &lv_arc_class));
    assert(!find_type(card, &lv_switch_class));
    lv_obj_update_layout(root);
    lv_area_t bounds, container; lv_obj_get_coords(button, &bounds); lv_obj_get_coords(card, &container);
    assert(bounds.x1 > container.x1 + (container.x2 - container.x1) * 2 / 3);
    assert(bounds.y1 >= container.y1 && bounds.y2 < container.y1 + (container.y2 - container.y1) / 4);
    assert(bounds.x2 <= container.x2);
    return button;
}

static void assert_matching_cards(lv_obj_t *home, lv_obj_t *detail)
{
    assert(lv_obj_get_class(home) == lv_obj_get_class(detail));
    assert(lv_obj_get_width(home) == lv_obj_get_width(detail));
    assert(lv_obj_get_height(home) == lv_obj_get_height(detail));
    assert(lv_obj_has_state(home, LV_STATE_DISABLED) == lv_obj_has_state(detail, LV_STATE_DISABLED));
    assert(lv_obj_has_state(home, LV_STATE_CHECKED) == lv_obj_has_state(detail, LV_STATE_CHECKED));
    if (lv_obj_check_type(home, &lv_label_class))
        assert(!strcmp(lv_label_get_text(home), lv_label_get_text(detail)));
    if (lv_obj_check_type(home, &lv_arc_class))
        assert(lv_arc_get_value(home) == lv_arc_get_value(detail));
    assert(lv_obj_get_child_count(home) == lv_obj_get_child_count(detail));
    for (uint32_t i = 0; i < lv_obj_get_child_count(home); ++i) {
        lv_obj_t *a = lv_obj_get_child(home, i), *b = lv_obj_get_child(detail, i);
        assert(lv_obj_get_x(a) == lv_obj_get_x(b) && lv_obj_get_y(a) == lv_obj_get_y(b));
        assert_matching_cards(a, b);
    }
}

static void assert_target_between_buttons(lv_obj_t *card, const char *value)
{
    lv_obj_t *minus = find_text(card, "-"), *plus = find_text(card, "+"), *target = find_text(card, value);
    assert(minus && plus && target);
    lv_obj_update_layout(card);
    lv_area_t left, right, number;
    lv_obj_get_coords(lv_obj_get_parent(minus), &left);
    lv_obj_get_coords(lv_obj_get_parent(plus), &right);
    lv_obj_get_coords(target, &number);
    assert(number.x1 > left.x2 && number.x2 < right.x1);
    assert(number.y1 >= left.y1 && number.y2 <= left.y2);
}

static void address_press(lv_obj_t *keyboard, const char *key)
{
    assert(lv_obj_is_visible(keyboard));
    for (uint32_t i = 0; ; ++i) {
        const char *text = lv_buttonmatrix_get_button_text(keyboard, i);
        assert(text);
        if (strcmp(text, key)) continue;
        lv_buttonmatrix_set_selected_button(keyboard, i);
        lv_obj_send_event(keyboard, LV_EVENT_VALUE_CHANGED, NULL);
        return;
    }
}

static void click_text(lv_obj_t *screen, const char *text)
{
    lv_obj_t *found = find_text(screen, text);
    assert(found);
    lv_obj_send_event(lv_obj_get_parent(found), LV_EVENT_CLICKED, NULL);
}

static lv_point_t pointer_point;
static bool pointer_pressed;
static void read_pointer(lv_indev_t *device, lv_indev_data_t *data)
{
    (void)device; data->point = pointer_point; data->state = pointer_pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
static void tap_button(lv_indev_t *pointer, lv_obj_t *button)
{
    lv_obj_update_layout(lv_screen_active());
    lv_area_t bounds; lv_obj_get_coords(button, &bounds);
    pointer_point.x = (bounds.x1 + bounds.x2) / 2; pointer_point.y = (bounds.y1 + bounds.y2) / 2;
    pointer_pressed = true; lv_indev_read(pointer);
    pointer_pressed = false; lv_indev_read(pointer);
}

static void receive(const char *topic, const char *value)
{
    char full[160];
    snprintf(full, sizeof(full), "panasonic_heat_pump/%s", topic);
    assert(panel_heishamon_receive(full, value, strlen(value), panel_now_ms()));
}
static void refresh(void)
{
    SDL_Delay(1050);
    lv_timer_handler();
}
// Every slot matches the current target. The preview must still show all three rows.
static void assert_repeated_targets(lv_obj_t *page, lv_obj_t *home, const char *temperature)
{
    lv_obj_t *summary = lv_obj_get_parent(find_text(page, "Schedules"));
    unsigned matches = 0;
    for (uint32_t i = 0; i < lv_obj_get_child_count(summary); ++i) {
        lv_obj_t *child = lv_obj_get_child(summary, i);
        if (lv_obj_check_type(child, &lv_label_class) && !strcmp(lv_label_get_text(child), temperature)) ++matches;
    }
    assert(matches == 3 && find_text(summary, "07:00") && find_text(summary, "08:00"));
    assert(strstr(lv_label_get_text(lv_obj_get_child(home, -1)), temperature));
    lv_obj_update_layout(page);
    assert_matching_cards(home, lv_obj_get_parent(find_type(page, &lv_arc_class)));
}

static void screenshot(lv_display_t *display, const char *path)
{
    int size = lv_display_get_horizontal_resolution(display);
    lv_refr_now(display);
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, size, size, 32, SDL_PIXELFORMAT_ARGB8888);
    assert(surface);
    assert(SDL_RenderReadPixels(lv_sdl_window_get_renderer(display), NULL, SDL_PIXELFORMAT_ARGB8888,
                                surface->pixels, surface->pitch) == 0);
    assert(SDL_SaveBMP(surface, path) == 0);
    SDL_FreeSurface(surface);
}
int main(int argc, char **argv)
{
    assert(argc == 2 || argc == 3);
    int size = atoi(argv[1]);
    assert(SDL_Init(SDL_INIT_VIDEO) == 0);
    lv_init();
    lv_display_t *display = lv_sdl_window_create(size, size);
    lv_tick_set_cb(gui_ticks);
    assert(panel_heishamon_configure("panasonic_heat_pump", 360000));
    panel_settings_init();
    panel_gui_start();
    lv_obj_t *screen = lv_screen_active();
    lv_indev_t *pointer = lv_indev_create(); lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(pointer, display); lv_indev_set_read_cb(pointer, read_pointer);
    lv_obj_t *setup = lv_obj_get_parent(find_text(screen, "Wi-Fi"));
    assert(find_text(setup, "Step 1 of 3") && !find_text(screen, "Back"));
    assert(!find_text(screen, "TANK") && !lv_obj_is_visible(find_text(setup, "Next")));
    click_text(setup, "Next");
    assert(!find_text(screen, "Step 2 of 3"));
    assert(find_text(setup, "-56 dBm"));
    const char *wifi_path = getenv("HEISHA_WIFI_SCREENSHOT");
    if (wifi_path && *wifi_path) screenshot(display, wifi_path);
    tap_button(pointer, lv_obj_get_parent(find_text(setup, "Example Wi-Fi")));
    lv_obj_t *wifi_keyboard = find_type(setup, &lv_keyboard_class);
    assert(lv_obj_is_visible(wifi_keyboard));
    lv_obj_t *password = lv_keyboard_get_textarea(wifi_keyboard);
    assert(lv_textarea_get_password_mode(password));
    lv_obj_t *connect = lv_obj_get_parent(find_text(setup, "Connect"));
    tap_button(pointer, connect);
    assert(find_text(setup, "Use 8-63 password bytes or a 64-digit hexadecimal key."));
    lv_obj_t *extra = lv_obj_get_child(lv_obj_get_parent(wifi_keyboard), 0);
    lv_buttonmatrix_set_selected_button(extra, 10);
    lv_obj_send_event(extra, LV_EVENT_VALUE_CHANGED, NULL);
    assert(!strcmp(lv_textarea_get_text(password), "^"));
    lv_textarea_set_text(password, "test-");
    for (int i = 0; i < 90; ++i) {
        typing_time += 1000;
        lv_timer_handler();
    }
    assert(!wifi.ssid[0] && !strcmp(lv_textarea_get_text(password), "test-"));
    assert(lv_obj_is_visible(wifi_keyboard));
    lv_textarea_add_text(password, "only");
    tap_button(pointer, connect);
    assert(!*lv_textarea_get_text(password));
    assert(find_text(setup, "Connected to Example Wi-Fi   192.0.2.5"));
    wifi.save_failed = true;
    click_text(setup, "Next");
    assert(!find_text(screen, "Step 2 of 3"));
    wifi.save_failed = false;
    tap_button(pointer, lv_obj_get_parent(find_text(setup, "Next")));
    assert(find_text(screen, "Step 2 of 3") && !find_text(screen, "TANK"));
    const char *choices[] = { "heishamon.local", "192.168.100.123" };
    for (int i = 0; i < 2; ++i) {
        assert(find_text(screen, "Looking for heishamon.local..."));
        discovered_ip = choices[1];
        typing_time += 1100;
        lv_timer_handler();
        assert(find_text(screen, "HeishaMon found. Use the name or IP address?"));
        lv_obj_t *field = find_type(screen, &lv_textarea_class);
        assert(!*lv_textarea_get_text(field));
        tap_button(pointer, lv_obj_get_parent(find_text(screen, choices[i])));
        assert(!strcmp(lv_textarea_get_text(field), choices[i]));
        panel_settings_snapshot_t saved;
        panel_settings_snapshot(&saved);
        assert(!*saved.host && !find_text(screen, "Step 3 of 3"));
        click_text(screen, "Back");
        click_text(screen, "Next");
    }
    lv_textarea_set_text(find_type(screen, &lv_textarea_class), "custom.local");
    discovered_ip = choices[1];
    typing_time += 1100;
    lv_timer_handler();
    assert(!find_text(screen, choices[1]));
    assert(!strcmp(lv_textarea_get_text(find_type(screen, &lv_textarea_class)), "custom.local"));
    click_text(screen, "Back");
    click_text(screen, "Next");
    discovered_ip = "";
    typing_time += 1100;
    lv_timer_handler();
    assert(find_text(screen, "HeishaMon not found. Enter an IP address or hostname."));
    click_text(screen, "Connect");
    assert(!find_text(screen, "MQTT settings"));
    lv_obj_t *host = find_type(screen, &lv_textarea_class);
    lv_textarea_set_text(host, "invalid/path");
    click_text(screen, "Connect");
    assert(find_text(screen, "Enter an IP address or hostname, optionally with :port"));
    const char *installer_host = getenv("HEISHA_TEST_HEISHAMON_HOST");
    assert(installer_host);
    lv_textarea_set_text(host, installer_host);
    panel_heishamon_http_result(true, panel_now_ms());
    click_text(screen, "Connect");
    typing_time += 1100;
    lv_timer_handler();
    assert(!find_text(screen, "MQTT settings"));
    panel_heishamon_http_result(false, panel_now_ms());
    typing_time += 1100;
    lv_timer_handler();
    assert(!find_text(screen, "MQTT settings"));
    // A late response must not advance after the user edits the address or goes back.
    lv_textarea_set_text(host, "other.local");
    panel_heishamon_http_result(true, panel_now_ms());
    typing_time += 1100;
    lv_timer_handler();
    assert(find_text(screen, "Step 2 of 3"));
    lv_textarea_set_text(host, installer_host);
    click_text(screen, "Connect");
    click_text(screen, "Back");
    panel_heishamon_http_result(true, panel_now_ms());
    typing_time += 1100;
    lv_timer_handler();
    assert(find_text(screen, "Step 1 of 3") && !find_text(screen, "MQTT settings"));
    // An interrupted setup has an address but no committed broker choice.
    panel_settings_init();
    panel_gui_start();
    assert(find_text(screen, "Step 1 of 3") && !find_text(screen, "TANK"));
    click_text(screen, "Next");
    host = find_type(screen, &lv_textarea_class);
    assert(!strcmp(lv_textarea_get_text(host), installer_host));
    click_text(screen, "Connect");
    assert(panel_settings_start());
    // The test server rejects the first request. No second tap should be needed.
    for (int attempt = 0; attempt < 150 && !find_text(screen, "Cannot read HeishaMon. Retrying automatically..."); ++attempt) {
        SDL_Delay(20);
        typing_time += 1100;
        lv_timer_handler();
    }
    assert(find_text(screen, "Cannot read HeishaMon. Retrying automatically..."));
    assert(find_text(screen, "Step 2 of 3"));
    for (int attempt = 0; attempt < 450 && !find_text(screen, "Step 3 of 3"); ++attempt) {
        SDL_Delay(20);
        typing_time += 1100;
        lv_timer_handler();
    }
    assert(find_text(screen, "Step 3 of 3") && !find_text(screen, "TANK"));
    lv_obj_t *broker = lv_obj_get_parent(find_text(screen, "MQTT settings"));
    lv_obj_t *mode = find_type(broker, &lv_dropdown_class);
    lv_obj_t *address = find_type(broker, &lv_textarea_class);
    assert(lv_dropdown_get_selected(mode) == 0 && !*lv_textarea_get_text(address));
    lv_obj_t *broker_keyboard = find_type(broker, &lv_keyboard_class);
    for (int lookup = 0; lookup < 4; ++lookup) {
        if (lookup == 1) {
            tap_button(pointer, address);
            assert(lv_obj_is_visible(broker_keyboard));
        }
        tap_button(pointer, lv_obj_get_parent(find_text(broker, "Use HeishaMon broker")));
        assert(!lv_obj_is_visible(broker_keyboard));
        for (int attempt = 0; attempt < 120 && find_text(broker, "Reading broker from HeishaMon..."); ++attempt) {
            SDL_Delay(20);
            typing_time += 1100;
            lv_timer_handler();
        }
        assert(lv_dropdown_get_selected(mode) == 1 && lv_obj_is_visible(address));
        assert(!strcmp(lv_textarea_get_text(address), lookup == 3 ? "broker.local:1883" : "192.0.2.44:1884"));
        if (lookup == 1 || lookup == 2)
            assert(find_text(broker, "No usable broker found. Enter the address manually."));
        panel_settings_snapshot_t before_finish;
        panel_settings_snapshot(&before_finish);
        assert(!before_finish.broker_configured && !*before_finish.mqtt_address);
    }
    panel_settings_stop();
    lv_textarea_set_text(address, "");
    click_text(broker, "Finish setup");
    assert(find_text(broker, "Enter a broker IP address or hostname, optionally with :port"));
    lv_textarea_set_text(address, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa."
                                  "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
    click_text(broker, "Finish setup");
    assert(find_text(broker, "Broker address including port is too long"));
    lv_textarea_set_text(address, "broker.local:1883");
    lv_obj_send_event(address, LV_EVENT_READY, NULL);
    panel_settings_snapshot_t saved;
    panel_settings_snapshot(&saved);
    assert(!saved.broker_configured && !find_text(screen, "TANK"));
    if (size == 480) {
        lv_dropdown_set_selected(mode, 0);
        lv_obj_send_event(mode, LV_EVENT_VALUE_CHANGED, NULL);
    }
    tap_button(pointer, lv_obj_get_parent(find_text(broker, "Finish setup")));
    assert(find_text(screen, "Heisha Panel"));
    assert(find_text(screen, "TANK") && !find_text(screen, "Step 3 of 3"));
    panel_settings_init();
    panel_settings_snapshot(&saved);
    assert(saved.broker_configured && saved.mqtt_external == (size == 720));
    assert(!strcmp(saved.host, installer_host));
    assert(!strcmp(saved.mqtt_address, "broker.local:1883"));
    assert(panel_settings_save_mqtt(false, ""));
    panel_gui_start();
    assert(!find_text(screen, "Wi-Fi"));
    lv_obj_t *initial_tank = lv_obj_get_parent(find_text(screen, "TANK"));
    assert(!find_text(initial_tank, "Hot water"));
    assert(find_text(initial_tank, "55.0 °C"));
    assert_target_between_buttons(initial_tank, "55.0 °C");
    tap_button(pointer, lv_obj_get_parent(find_text(initial_tank, "+")));
    assert(find_text(initial_tank, "56.0 °C"));
    tap_button(pointer, lv_obj_get_parent(find_text(initial_tank, "-")));
    assert(find_text(initial_tank, "55.0 °C"));
    assert(panel_settings_save_tank_target(48));
    assert(find_text(screen, "Waiting for HeishaMon"));
    receive("LWT", "Online");
    receive("main/Main_Outlet_Temp", "32.25");
    receive("main/Main_Target_Temp", "32");
    receive("main/DHW_Temp", "46");
    receive("main/DHW_Target_Temp", "48");
    receive("main/Outside_Temp", "7");
    receive("main/Pump_Flow", "17.2");
    receive("main/Heatpump_State", "1");
    receive("main/Compressor_Freq", "38");
    receive("main/Defrosting_State", "0");
    receive("main/Operating_Mode_State", "4");
    receive("main/ThreeWay_Valve_State", "0");
    receive("main/Heat_Power_Consumption", "1200");
    receive("main/Heat_Power_Production", "4800");
    refresh();
    assert(!find_text(screen, "32.25") && find_text(screen, "ROOM") && find_text(screen, "46.0"));
    assert(!find_text(screen, "32.0 °C") && find_text(screen, "48.0 °C"));
    assert(find_text(screen, "7.0 °C") && find_text(screen, "17.2 l/min"));
    assert(find_text(screen, "4.0") && find_text(screen, "Heating"));
    assert(find_text(screen, "Compressor 38 Hz"));
    assert(find_text(screen, "In 1200 W / Out 4800 W"));
    assert(find_text(screen, "MQTT connected"));
    assert(find_text(screen, "Waiting for HeishaMon"));
    receive("main/Operations_Hours", "622");
    receive("main/Operations_Counter", "445");
    receive("main/Room_Heater_Operations_Hours", "0");
    receive("main/DHW_Heater_Operations_Hours", "0");
    receive("main/Water_Pressure", "1.66");
    receive("main/Main_Inlet_Temp", "28.5");
    receive("main/Room_Thermostat_Temp", "20");
    receive("main/Heating_Mode", "0");
    receive("main/Z1_Heat_Request_Temp", "-5");
    lv_obj_t *details = lv_obj_get_parent(find_text(screen, LV_SYMBOL_LIST));
    lv_obj_send_event(details, LV_EVENT_CLICKED, NULL);
    assert(find_text(screen, "Heat pump details"));
    assert_back_position(lv_obj_get_parent(find_text(screen, "Heat pump details")), size);
    assert(find_text(screen, "622 h") && find_text(screen, "445"));
    assert(find_text(screen, "0 h") && find_text(screen, "1.66 bar"));
    assert(find_text(screen, "3.75 °C") && find_text(screen, "20.0 °C"));
    assert(find_text(screen, "-5 K") && find_text(screen, "Weather curve"));
    assert(find_text(screen, "Legacy data"));
    assert(find_text(screen, "Installation settings"));
    assert(!find_text(screen, "Learned curve offsets"));
    assert(!find_text(screen, "Learned flow minimum"));
    assert(find_text(screen, "Zone 1 sensor"));
    if (installer_host) {
        assert(panel_settings_save_host(installer_host));
        assert(panel_settings_start());
        panel_hm_snapshot_t settings;
        // Wait for the complete HTTP refresh, including the individual TOP111 request.
        const uint64_t deadline = panel_now_ms() + 5000;
        do {
            panel_heishamon_snapshot(panel_now_ms(), &settings);
            if (settings.fields[PANEL_HM_ZONE_SENSOR].known && settings.http_status == PANEL_HM_LIVE) break;
            SDL_Delay(20);
        } while (panel_now_ms() < deadline);
        assert(settings.http_status == PANEL_HM_LIVE);
        assert(settings.fields[PANEL_HM_ZONE_SENSOR].known && settings.fields[PANEL_HM_ZONE_SENSOR].value == 0);
        panel_settings_stop();
        refresh();
        assert(find_text(screen, "Water temperature"));
        assert(find_text(screen, "MQTT connected") && find_text(screen, "HeishaMon connected"));
        assert(!find_text(screen, "CURVE OFFSET") && !find_text(screen, "-5"));
        assert(find_text(screen, "Flow temperature") && find_text(screen, "32.25 °C"));
        receive("main/Z1_Heat_Request_Temp", "-4");
        refresh();
        assert(!find_text(screen, "-4") && find_text(screen, "-4 K"));
        receive("main/Heating_Mode", "1");
        receive("main/Z1_Heat_Request_Temp", "35");
        refresh();
        assert(!find_text(screen, "CURVE OFFSET") && !find_text(screen, "32.25"));
        receive("main/Heating_Mode", "0");
        receive("main/Z1_Heat_Request_Temp", "-5");
    }
    receive("main/Operations_Counter", "446");
    receive("extra/Heat_Power_Consumption_Extra", "1256");
    receive("extra/Heat_Power_Production_Extra", "2556");
    receive("main/Heat_Power_Consumption", "-200");
    receive("main/Room_Thermostat_Temp", "127");
    refresh();
    assert(find_text(screen, "446") && !find_text(screen, "445"));
    assert(find_text(screen, "Extra data") && find_text(screen, "1256 W"));
    assert(find_text(screen, "2556 W") && !find_text(screen, "127.0 °C"));
    if (argc == 3) {
        screenshot(display, argv[2]);
        lv_obj_scroll_to_view(find_text(screen, "Curve correction"), LV_ANIM_OFF);
        char path[512];
        snprintf(path, sizeof(path), "%s.installation.bmp", argv[2]);
        screenshot(display, path);
    }
    lv_obj_send_event(lv_obj_get_parent(find_text(screen, "Back")), LV_EVENT_CLICKED, NULL);
    assert(!find_text(screen, "Heat pump details"));
    lv_obj_t *gear_icon = find_text(screen, LV_SYMBOL_SETTINGS);
    lv_obj_t *settings_button = lv_obj_get_parent(gear_icon);
    lv_obj_update_layout(settings_button);
    int32_t icon_x = lv_obj_get_x(gear_icon), icon_y = lv_obj_get_y(gear_icon);
    panel_master_test_count = 2;
    refresh();
    lv_obj_t *count_label = find_text(settings_button, "2");
    assert(count_label && !lv_obj_has_flag(count_label, LV_OBJ_FLAG_HIDDEN));
    lv_obj_update_layout(settings_button);
    assert(lv_obj_get_x(gear_icon) == icon_x && lv_obj_get_y(gear_icon) == icon_y);
    assert(lv_obj_get_x(count_label) > lv_obj_get_width(settings_button) / 2);
    assert(lv_obj_get_y(count_label) < lv_obj_get_height(settings_button) / 4);
    if (argc == 3) {
        char path[512];
        snprintf(path, sizeof(path), "%s.home.bmp", argv[2]);
        screenshot(display, path);
    }
    panel_master_test_count = 1;
    refresh();
    assert(lv_obj_has_flag(count_label, LV_OBJ_FLAG_HIDDEN));
    lv_obj_update_layout(settings_button);
    assert(lv_obj_get_x(gear_icon) == icon_x && lv_obj_get_y(gear_icon) == icon_y);
    assert(panel_heishamon_receive("sensors/living_room/temperature", "19.6", 4, panel_now_ms()));
    click_text(screen, "TANK");
    lv_obj_t *tank_settings = lv_obj_get_child(screen, -1);
    assert(find_text(tank_settings, "Prevent unnecessary tank heating"));
    lv_obj_t *prevention = find_type(lv_obj_get_parent(find_text(tank_settings, "Tank control")), &lv_switch_class);
    assert(prevention && !lv_obj_has_state(prevention, LV_STATE_CHECKED));
    tap_button(pointer, prevention);
    assert(lv_obj_has_state(prevention, LV_STATE_CHECKED));
    tap_button(pointer, prevention);
    assert(!lv_obj_has_state(prevention, LV_STATE_CHECKED));
    tap_button(pointer, prevention);
    click_text(tank_settings, "Back");
    // Settings must remain usable while background labels update.
    lv_obj_t *gear = lv_obj_get_parent(find_text(screen, LV_SYMBOL_SETTINGS));
    lv_obj_send_event(gear, LV_EVENT_CLICKED, NULL);
    tap_button(pointer, lv_obj_get_parent(find_text(screen, "Wi-Fi")));
    setup = lv_obj_get_parent(find_text(screen, "Connected to Example Wi-Fi   192.0.2.5"));
    assert(!strcmp(lv_textarea_get_text(find_type(setup, &lv_textarea_class)), wifi.ssid));
    tap_button(pointer, lv_obj_get_parent(find_text(setup, "Back")));
    lv_obj_t *input = NULL;
    lv_obj_t *overlay = lv_obj_get_parent(find_text(screen, "HeishaMon IP / hostname"));
    for (uint32_t i = 0; i < lv_obj_get_child_count(overlay); ++i) {
        lv_obj_t *child = lv_obj_get_child(overlay, i);
        if (lv_obj_check_type(child, &lv_textarea_class)) input = child;
    }
    assert_back_position(overlay, size);
    assert(!find_text(overlay, "Prevent unnecessary tank heating"));
    assert(find_text(overlay, "Powerful (90 min)") && find_text(overlay, "1.0 °C"));
    lv_obj_t *stop_row = lv_obj_get_parent(find_text(overlay, "Powerful off"));
    assert(find_text(stop_row, "0.5 °C"));
    tap_button(pointer, lv_obj_get_parent(find_text(stop_row, "-")));
    assert(find_text(stop_row, "0.4 °C"));
    tap_button(pointer, lv_obj_get_parent(find_text(stop_row, "+")));
    assert(find_text(stop_row, "0.5 °C"));
    tap_button(pointer, lv_obj_get_parent(find_text(stop_row, "+")));
    assert(find_text(stop_row, "0.6 °C"));
    lv_obj_t *start_row = lv_obj_get_parent(find_text(overlay, "Powerful (90 min)"));
    lv_obj_t *start = find_type(start_row, &lv_switch_class), *stop = find_type(stop_row, &lv_switch_class);
    assert(start && stop && lv_obj_has_state(start, LV_STATE_CHECKED) && lv_obj_has_state(stop, LV_STATE_CHECKED));
    tap_button(pointer, start);
    assert(!lv_obj_has_state(start, LV_STATE_CHECKED) && lv_obj_has_state(stop, LV_STATE_CHECKED));
    tap_button(pointer, stop);
    assert(!lv_obj_has_state(start, LV_STATE_CHECKED) && !lv_obj_has_state(stop, LV_STATE_CHECKED));
    tap_button(pointer, start);
    assert(lv_obj_has_state(start, LV_STATE_CHECKED) && !lv_obj_has_state(stop, LV_STATE_CHECKED));
    tap_button(pointer, lv_obj_get_parent(find_text(overlay, "+")));
    assert(find_text(overlay, "1.5 °C"));
    tap_button(pointer, lv_obj_get_parent(find_text(overlay, "-")));
    assert(find_text(overlay, "1.0 °C"));
    click_text(overlay, "+");
    assert(!find_text(overlay, "Save"));
    lv_obj_t *dropdown = NULL;
    for (uint32_t i = 0; i < lv_obj_get_child_count(overlay); ++i) {
        lv_obj_t *child = lv_obj_get_child(overlay, i);
        if (!dropdown && lv_obj_check_type(child, &lv_dropdown_class)) dropdown = child;
    }
    assert(dropdown && strstr(lv_dropdown_get_options(dropdown), "sensors/living_room/temperature"));
    lv_dropdown_set_selected(dropdown, 1);
    lv_obj_send_event(dropdown, LV_EVENT_VALUE_CHANGED, NULL);
    assert(panel_heishamon_receive("sensors/bedroom/temperature", "18", 2, panel_now_ms()));
    const char *meter_topic = "sensors/switchbot_AABBCCDDEEFF/temperature";
    panel_meter_t meter = {217, 46, 88, -63};
    assert(panel_room_meter_receive(meter_topic, &meter, panel_now_ms()));
    refresh();
    assert(strstr(lv_dropdown_get_options(dropdown), "sensors/bedroom/temperature"));
    assert(lv_dropdown_get_selected(dropdown) == 1);
    assert(strstr(lv_dropdown_get_options(dropdown), "Meter Plus AABBCCDDEEFF  RH 46%  Bat 88%  -63 dBm"));
    const char *remote = "sensors/switchbot_112233445566/temperature";
    assert(panel_heishamon_receive_mqtt(remote, "18.5", 4, panel_now_ms(), true));
    lv_obj_t *bluetooth = lv_obj_get_parent(find_text(overlay, "Bluetooth"));
    tap_button(pointer, bluetooth);
    lv_obj_t *sharing = lv_obj_get_parent(find_text(screen, "SwitchBot Meter Plus"));
    lv_obj_t *local_row = lv_obj_get_parent(find_text(sharing, "AABBCCDDEEFF"));
    lv_obj_t *remote_row = lv_obj_get_parent(find_text(sharing, "112233445566"));
    lv_obj_t *check = find_type(local_row, &lv_checkbox_class);
    lv_obj_t *use = lv_obj_get_child(local_row, -1);
    lv_obj_t *remote_use = lv_obj_get_child(remote_row, -1);
    assert(find_text(remote_row, "18.5 °C   MQTT"));
    assert(check && !lv_obj_has_state(check, LV_STATE_CHECKED));
    assert(!lv_obj_has_state(use, LV_STATE_CHECKED));
    assert(lv_obj_has_state(find_type(remote_row, &lv_checkbox_class), LV_STATE_DISABLED));
    tap_button(pointer, use);
    assert(lv_obj_has_state(use, LV_STATE_CHECKED) && !lv_obj_has_state(check, LV_STATE_CHECKED));
    assert(lv_dropdown_get_selected(dropdown) == 3);
    tap_button(pointer, check);
    assert(lv_obj_has_state(check, LV_STATE_CHECKED));
    if (wifi_path && *wifi_path) {
        char path[512];
        snprintf(path, sizeof(path), "%s.ble.bmp", wifi_path);
        SDL_Delay(300);
        lv_timer_handler();
        screenshot(display, path);
    }
    panel_meter_t advertisement = {217, 46, PANEL_BATTERY_UNKNOWN, -86};
    assert(panel_room_meter_receive(meter_topic, &advertisement, panel_now_ms()));
    typing_time += 1100;
    lv_timer_handler();
    assert(find_text(local_row, "21.7 °C   RH 46%  Bat --  -86 dBm"));
    uint64_t radio_time = panel_now_ms();
    assert(panel_heishamon_receive_mqtt(meter_topic, "18.5", 4, radio_time + 11000, false));
    typing_time += 1100;
    lv_timer_handler();
    assert(find_text(local_row, "18.5 °C   MQTT"));
    tap_button(pointer, remote_use);
    assert(lv_obj_has_state(remote_use, LV_STATE_CHECKED) && !lv_obj_has_state(use, LV_STATE_CHECKED));
    assert(lv_obj_has_state(check, LV_STATE_CHECKED) && lv_dropdown_get_selected(dropdown) == 4);
    tap_button(pointer, remote_use);
    assert(lv_dropdown_get_selected(dropdown) == 0);
    panel_room_snapshot_t expired;
    panel_room_snapshot(radio_time + 72000, &expired);
    typing_time += 1100;
    lv_timer_handler();
    assert(!find_text(sharing, "112233445566"));
    assert(find_text(sharing, "AABBCCDDEEFF") && find_text(sharing, "Waiting for data"));
    assert(panel_room_meter_receive(meter_topic, &meter, panel_now_ms()));
    typing_time += 1100;
    lv_timer_handler();
    tap_button(pointer, lv_obj_get_parent(find_text(sharing, "Back")));
    tap_button(pointer, bluetooth);
    sharing = lv_obj_get_parent(find_text(screen, "SwitchBot Meter Plus"));
    check = find_type(sharing, &lv_checkbox_class);
    assert(lv_obj_has_state(check, LV_STATE_CHECKED));
    tap_button(pointer, check);
    assert(!lv_obj_has_state(check, LV_STATE_CHECKED));
    tap_button(pointer, lv_obj_get_parent(find_text(sharing, "Back")));
    lv_dropdown_set_selected(dropdown, 3);
    lv_obj_send_event(dropdown, LV_EVENT_VALUE_CHANGED, NULL);
    panel_room_snapshot_t selected_meter;
    panel_room_snapshot(panel_now_ms(), &selected_meter);
    assert(!strcmp(selected_meter.selected, meter_topic) && selected_meter.temperature.known);
    assert(fabsf(selected_meter.temperature.value - 21.7f) < 0.001f);
    lv_dropdown_set_selected(dropdown, 1);
    lv_obj_send_event(dropdown, LV_EVENT_VALUE_CHANGED, NULL);
    assert(input && !strcmp(lv_textarea_get_text(input), installer_host ? installer_host : ""));
    lv_obj_t *keyboard = find_type(overlay, &lv_keyboard_class);
    lv_obj_send_event(input, LV_EVENT_FOCUSED, NULL);
    assert(lv_keyboard_get_mode(keyboard) == LV_KEYBOARD_MODE_USER_1);
    address_press(keyboard, "abc");
    lv_obj_send_event(input, LV_EVENT_CLICKED, NULL);
    assert(lv_keyboard_get_mode(keyboard) == LV_KEYBOARD_MODE_USER_2);
    assert(!strcmp(lv_textarea_get_text(input), installer_host ? installer_host : ""));
    lv_textarea_set_text(input, "");
    address_press(keyboard, "ABC");
    address_press(keyboard, "E");
    address_press(keyboard, "S");
    address_press(keyboard, "P");
    address_press(keyboard, "abc");
    for (const char *p = "32-s3.local:1883"; *p; ++p)
        address_press(keyboard, (char[]){*p, 0});
    assert(!strcmp(lv_textarea_get_text(input), "ESP32-s3.local:1883"));
    assert(lv_keyboard_get_mode(keyboard) == LV_KEYBOARD_MODE_USER_2);
    address_press(keyboard, LV_SYMBOL_CLOSE);
    lv_textarea_set_text(input, "http://heishamon.local/");
    lv_obj_send_event(input, LV_EVENT_FOCUSED, NULL);
    assert(lv_keyboard_get_mode(keyboard) == LV_KEYBOARD_MODE_USER_2);
    lv_obj_send_event(keyboard, LV_EVENT_READY, NULL);
    assert(lv_obj_has_flag(keyboard, LV_OBJ_FLAG_HIDDEN));
    assert(!strcmp(lv_textarea_get_text(input), "heishamon.local"));
    panel_cv_command_snapshot_t saved_control;
    panel_room_control_input_t saved_room;
    panel_settings_snapshot_t settings;
    panel_settings_snapshot(&settings);
    assert(!strcmp(settings.host, "heishamon.local"));
    panel_control_snapshot(&saved_control);
    assert(saved_control.tank_control);
    lv_textarea_set_text(input, "unfinished.local");
    lv_obj_send_event(keyboard, LV_EVENT_CANCEL, NULL);
    assert(!strcmp(lv_textarea_get_text(input), "heishamon.local"));
    panel_room_snapshot_t room;
    panel_room_snapshot(panel_now_ms(), &room);
    assert(!strcmp(room.selected, "sensors/living_room/temperature") && room.temperature.known);
    const char *settings_screenshot = getenv("HEISHA_SETTINGS_SCREENSHOT");
    if (settings_screenshot && *settings_screenshot) {
        screenshot(display, settings_screenshot);
        lv_dropdown_open(dropdown);
        char list_path[512];
        snprintf(list_path, sizeof(list_path), "%s.list.bmp", settings_screenshot);
        screenshot(display, list_path);
        lv_dropdown_close(dropdown);
    }
    panel_settings_init(); // Simulate reading the persisted address at startup.
    panel_settings_snapshot(&settings);
    assert(settings.powerful_threshold_tenths == 15 && settings.powerful_stop_tenths == 6);
    assert(settings.powerful_start_enabled && !settings.powerful_stop_enabled);
    assert(!strcmp(settings.host, "heishamon.local"));
    panel_control_snapshot(&saved_control);
    assert(saved_control.tank_control);
    panel_room_snapshot(panel_now_ms(), &room);
    assert(!strcmp(room.selected, "sensors/living_room/temperature"));
    lv_textarea_set_text(input, "https://bad.example");
    lv_obj_send_event(input, LV_EVENT_READY, NULL);
    assert(find_text(screen, "Enter an IP address or hostname, optionally with :port"));
    lv_textarea_set_text(input, "");
    lv_obj_send_event(input, LV_EVENT_READY, NULL);
    panel_settings_snapshot(&settings);
    assert(!*settings.host);
    receive("main/Error", "H72");
    receive("main/Main_Outlet_Temp", "35.5");
    refresh();
    assert(find_text(screen, "Settings") && !find_text(screen, "Flow 35.50 °C"));
    assert(find_text(screen, "19.6") && find_text(screen, "ROOM"));
    assert(!find_text(screen, "Room target") && !find_text(screen, "Tank target"));
    assert(find_text(screen, "Heat pump fault: H72"));
    lv_obj_t *back = lv_obj_get_parent(find_text(screen, "Back"));
    lv_obj_send_event(back, LV_EVENT_CLICKED, NULL);
    assert(!find_text(screen, "Settings")); // Saved settings leave without a question.
    panel_control_broker_tick();
    char fault_value[16];
    assert(panel_fault_sync(panel_now_ms(), 1800000000000ULL, fault_value));
    refresh();
    lv_obj_t *fault_page = lv_obj_get_child(screen, -1);
    assert(find_text(fault_page, "H72") && find_text(fault_page, "Reset controller"));
    assert(!find_text(fault_page, "Back"));
    const char *checks = "Check the Panasonic app, the heat pump display\nand your thermostat.";
    assert(find_text(fault_page, "Before resetting, check for faults"));
    assert(find_text(fault_page, checks));
    if (settings_screenshot && *settings_screenshot) {
        char path[512];
        snprintf(path, sizeof(path), "%s.fault.bmp", settings_screenshot);
        screenshot(display, path);
    }
    click_text(fault_page, "Reset controller");
    assert(find_text(fault_page, "Reset the Panasonic heat pump controller?"));
    assert(find_text(fault_page, checks));
    lv_obj_update_layout(fault_page);
    lv_obj_t *hint = find_text(fault_page, "The pump may resume operation.\nOnly continue if the cause has been resolved.");
    lv_obj_t *confirm = lv_obj_get_parent(find_text(fault_page, "Confirm reset"));
    lv_obj_t *reset_button = lv_obj_get_parent(find_text(fault_page, "Reset controller"));
    assert(lv_obj_get_y(confirm) + lv_obj_get_height(confirm) < lv_obj_get_y(reset_button));
    assert(hint && lv_obj_get_y(hint) + lv_obj_get_height(hint) < lv_obj_get_y(confirm));
    if (settings_screenshot && *settings_screenshot) {
        char path[512];
        snprintf(path, sizeof(path), "%s.confirm.bmp", settings_screenshot);
        screenshot(display, path);
    }
    lv_obj_t *cancel = lv_obj_get_parent(find_text(fault_page, "Cancel"));
    assert(!lv_obj_has_flag(cancel, LV_OBJ_FLAG_HIDDEN));
    assert(!lv_obj_has_flag(confirm, LV_OBJ_FLAG_HIDDEN));
    assert(lv_obj_has_flag(reset_button, LV_OBJ_FLAG_HIDDEN));
    click_text(fault_page, "Cancel");
    assert(lv_obj_has_flag(cancel, LV_OBJ_FLAG_HIDDEN));
    assert(lv_obj_has_flag(confirm, LV_OBJ_FLAG_HIDDEN));
    assert(!lv_obj_has_flag(reset_button, LV_OBJ_FLAG_HIDDEN));
    panel_control_snapshot(&saved_control);
    assert(saved_control.reset_status == RESET_IDLE);
    click_text(fault_page, "Reset controller");
    click_text(fault_page, "H72");
    refresh();
    assert(!find_text(screen, "Reset controller"));
    lv_obj_send_event(find_text(screen, "Heat pump fault: H72"), LV_EVENT_CLICKED, NULL);
    fault_page = lv_obj_get_child(screen, -1);
    assert(lv_obj_has_flag(lv_obj_get_parent(find_text(fault_page, "Confirm reset")), LV_OBJ_FLAG_HIDDEN));
    click_text(fault_page, "Reset controller");
    receive("main/Error", "F12");
    refresh();
    assert(find_text(fault_page, "F12"));
    assert(lv_obj_has_flag(lv_obj_get_parent(find_text(fault_page, "Confirm reset")), LV_OBJ_FLAG_HIDDEN));
    receive("main/Error", "No error");
    refresh();
    assert(!find_text(screen, "Reset controller") && !find_text(screen, "Heat pump fault: F12"));
    panel_control_broker_stopped();
    click_text(screen, "+");
    panel_room_control_input(&saved_room);
    assert(saved_room.target.known && saved_room.target.value == 20.5f);
    assert(find_text(screen, "20.5 °C") && !find_text(screen, "Back"));
    click_text(screen, "-");
    assert(find_text(screen, "20.0 °C") && !find_text(screen, "Back"));
    click_text(screen, "CV");
    lv_obj_t *expanded = lv_obj_get_child(screen, lv_obj_get_child_count(screen) - 1);
    assert(!find_text(expanded, "Room target") && find_text(expanded, "19.6"));
    assert_back_position(expanded, size);
    assert_power_in_reading_card(expanded);
    assert(!find_text(expanded, "TANK"));
    assert(!find_text(expanded, "Room temperature"));
    lv_obj_t *small_cv = lv_obj_get_parent(find_text(screen, "CV"));
    assert(!find_text(small_cv, "Room temperature"));
    assert_matching_cards(small_cv, lv_obj_get_parent(find_text(expanded, "CV")));
    assert_target_between_buttons(small_cv, "20.0 °C");
    assert_target_between_buttons(expanded, "20.0 °C");
    lv_obj_t *small_arc = find_type(small_cv, &lv_arc_class);
    lv_obj_t *large_arc = find_type(expanded, &lv_arc_class);
    assert(small_arc && large_arc);
    assert(find_text(expanded, "Comfort") && find_text(expanded, "Efficiency"));
    assert(find_text(expanded, "Powerful") && find_text(expanded, "Quiet"));
    assert(find_text(expanded, "Curve shift") && find_text(expanded, "Schedules"));
    lv_obj_update_layout(expanded);
    lv_area_t expanded_bounds;
    lv_obj_get_coords(expanded, &expanded_bounds);
    assert_visible_controls(expanded, &expanded_bounds);
    lv_obj_t *adjust = lv_obj_get_parent(find_text(expanded, "+"));
    assert(lv_obj_get_parent(adjust) == lv_obj_get_parent(large_arc));
    lv_area_t arc_bounds, adjust_bounds;
    lv_obj_get_coords(large_arc, &arc_bounds);
    lv_obj_get_coords(adjust, &adjust_bounds);
    assert(adjust_bounds.y1 > arc_bounds.y1 + lv_obj_get_height(large_arc) * 85 / 100);

    assert(lv_obj_has_state(lv_obj_get_parent(find_text(expanded, "Comfort")), LV_STATE_DISABLED));
    assert(lv_arc_get_value(small_arc) == lv_arc_get_value(large_arc));
    assert(lv_arc_get_min_value(small_arc) == lv_arc_get_min_value(large_arc));
    assert(lv_arc_get_max_value(small_arc) == lv_arc_get_max_value(large_arc));
    assert(!find_text(expanded, "Water target") && !find_text(expanded, "35.5"));
    click_text(expanded, "+");
    assert(find_text(expanded, "20.5 °C"));
    assert(!find_text(expanded, "Save") && !find_text(expanded, "Unsaved changes"));
    panel_room_control_input(&saved_room);
    assert(saved_room.target.known && saved_room.target.value == 20.5f);
    click_text(expanded, "Back");
    assert(!find_text(screen, "Back") && !find_text(screen, "Unsaved changes"));
    assert(find_text(screen, "20.5 °C"));
    assert(!find_text(screen, "Save"));
    click_text(screen, "CV");
    expanded = lv_obj_get_child(screen, lv_obj_get_child_count(screen) - 1);
    assert(find_text(expanded, "20.5 °C"));
    if (settings_screenshot && *settings_screenshot) {
        char expanded_path[512];
        snprintf(expanded_path, sizeof(expanded_path), "%s.expanded.bmp", settings_screenshot);
        screenshot(display, expanded_path);
    }
    click_text(expanded, "+");
    click_text(expanded, "Back");
    click_text(screen, "CV");
    expanded = lv_obj_get_child(screen, lv_obj_get_child_count(screen) - 1);
    assert(find_text(expanded, "21.0 °C"));
    click_text(expanded, "-");
    click_text(expanded, "Back");
    panel_settings_init();
    panel_room_control_input(&saved_room);
    assert(saved_room.target.known && saved_room.target.value == 20.5f);

    if (settings_screenshot && *settings_screenshot) {
        char home_path[512];
        snprintf(home_path, sizeof(home_path), "%s.room.bmp", settings_screenshot);
        screenshot(display, home_path);
    }
    assert(panel_heishamon_receive("sensors/living_room/temperature", "bad", 3, panel_now_ms()));
    refresh();
    assert(find_text(screen, "ROOM") && !find_text(screen, "19.6"));
    assert(!find_text(screen, "Flow 35.50 °C") && !find_text(screen, "35.5")); // No fallback to water temperature.
    assert(panel_heishamon_receive("sensors/living_room/temperature", "19.6", 4, panel_now_ms()));
    lv_obj_send_event(gear, LV_EVENT_CLICKED, NULL);
    overlay = lv_obj_get_parent(find_text(screen, "HeishaMon IP / hostname"));
    input = find_type(overlay, &lv_textarea_class);
    dropdown = find_type(overlay, &lv_dropdown_class);
    assert(input && dropdown && find_text(overlay, "1.5 °C"));
    lv_textarea_set_text(input, "invalid/host");
    click_text(screen, "Back");
    assert(find_text(screen, "Settings") && !find_text(screen, "Unsaved changes"));
    assert(find_text(screen, "Enter an IP address or hostname, optionally with :port"));
    panel_settings_snapshot(&settings);
    assert(!*settings.host); // Invalid input never replaces the saved value.
    lv_textarea_set_text(input, "");
    click_text(screen, "Back");
    assert(!find_text(screen, "Settings"));
    lv_obj_send_event(gear, LV_EVENT_CLICKED, NULL);
    overlay = lv_obj_get_parent(find_text(screen, "HeishaMon IP / hostname"));
    input = find_type(overlay, &lv_textarea_class);
    dropdown = find_type(overlay, &lv_dropdown_class);
    lv_textarea_set_text(input, "changed.local");
    panel_settings_snapshot(&settings);
    assert(!*settings.host); // Typing does not reconnect or persist partial text.
    lv_obj_send_event(input, LV_EVENT_DEFOCUSED, NULL);
    panel_settings_snapshot(&settings);
    assert(!strcmp(settings.host, "changed.local"));
    lv_dropdown_set_selected(dropdown, 0);
    lv_obj_send_event(dropdown, LV_EVENT_VALUE_CHANGED, NULL);
    panel_room_snapshot(panel_now_ms(), &room);
    assert(!*room.selected); // Selections apply without leaving the screen.
    lv_textarea_set_text(input, "saved.local");
    click_text(screen, "Back");
    assert(!find_text(screen, "Settings"));
    panel_settings_snapshot(&settings);
    assert(!strcmp(settings.host, "saved.local"));
    lv_obj_send_event(gear, LV_EVENT_CLICKED, NULL);
    click_text(screen, "Back");
    assert(!find_text(screen, "Settings"));
    receive("LWT", "Offline");
    refresh();
    assert(find_text(screen, "MQTT offline"));
    assert(!find_text(screen, "35.5") && !find_text(screen, "46.0"));
    assert(!find_text(screen, "4.0"));
    lv_obj_send_event(details, LV_EVENT_CLICKED, NULL);
    assert(!find_text(screen, "Water temperature"));
    assert(!find_text(screen, "622 h") && !find_text(screen, "446"));
    assert(find_text(screen, "-- h"));
    lv_obj_send_event(lv_obj_get_parent(find_text(screen, "Back")), LV_EVENT_CLICKED, NULL);
    // Reinitializing the GUI must not leave a timer referencing deleted objects.
    panel_gui_start();
    refresh();
    assert(find_text(screen, "MQTT offline"));
    // Discover, select and follow an external thermostat target.
    const char *listen = "sensors/living_room/target_temperature";
    assert(panel_heishamon_receive(listen, "21.6", 4, panel_now_ms()));
    assert(panel_heishamon_receive("sensors/bedroom/target_temperature", "18", 2, panel_now_ms()));
    gear = lv_obj_get_parent(find_text(screen, LV_SYMBOL_SETTINGS));
    lv_obj_send_event(gear, LV_EVENT_CLICKED, NULL);
    overlay = lv_obj_get_parent(find_text(screen, "Room target topic"));
    lv_obj_t *listen_dropdown = NULL;
    for (uint32_t i = 0; i < lv_obj_get_child_count(overlay); ++i) {
        lv_obj_t *child = lv_obj_get_child(overlay, i);
        if (lv_obj_check_type(child, &lv_dropdown_class) &&
            strstr(lv_dropdown_get_options(child), listen)) listen_dropdown = child;
    }
    assert(listen_dropdown);
    lv_dropdown_set_selected(listen_dropdown, 1);
    lv_obj_send_event(listen_dropdown, LV_EVENT_VALUE_CHANGED, NULL);
    panel_target_snapshot(&room);
    assert(!strcmp(room.selected, listen));
    if (settings_screenshot && *settings_screenshot) screenshot(display, settings_screenshot);
    click_text(screen, "Back");
    refresh();
    assert(find_text(screen, "21.6 °C"));
    click_text(screen, "CV");
    expanded = lv_obj_get_child(screen, lv_obj_get_child_count(screen) - 1);
    assert(find_text(expanded, "21.6 °C"));
    assert(panel_heishamon_receive(listen, "22.5", 4, panel_now_ms()));
    refresh();
    assert(find_text(expanded, "22.5 °C"));
    click_text(expanded, "+");
    assert(panel_heishamon_receive(listen, "23.5", 4, panel_now_ms()));
    refresh();
    assert(find_text(expanded, "23.5 °C"));
    assert(!find_text(expanded, "Unsaved changes"));
    click_text(expanded, "Back");
    assert(panel_heishamon_receive(listen, "24", 2, panel_now_ms()));
    refresh();
    assert(find_text(screen, "24.0 °C"));
    assert(panel_heishamon_receive(listen, "bad", 3, panel_now_ms()));
    refresh();
    assert(!find_text(screen, "24.0 °C"));
    panel_settings_init();
    panel_target_snapshot(&room);
    assert(!strcmp(room.selected, listen));
    assert(panel_settings_save_target_topic(""));
    assert(panel_heishamon_receive(listen, "25", 2, panel_now_ms()));
    refresh();
    assert(find_text(screen, "23.0 °C") && !find_text(screen, "25.0 °C"));
    // A valid automatic setup is visible; manual CV switches cannot fight it.
    receive("LWT", "Online");
    receive("main/Operating_Mode_State", "4");
    receive("main/Heatpump_State", "1");
    receive("main/Defrosting_State", "0");
    receive("main/Error", "No error");
    assert(panel_room_select("sensors/automatic/temperature"));
    assert(panel_heishamon_receive("sensors/automatic/temperature", "19", 2, panel_now_ms()));
    assert(panel_settings_save_room_target(190));
    panel_control_broker_tick(); // Equality: the publish stub must never be reached.
    refresh();
    assert(!find_text(screen, "Room target"));
    click_text(screen, "CV");
    expanded = lv_obj_get_child(screen, lv_obj_get_child_count(screen) - 1);
    assert(!find_text(expanded, "Space heating"));
    assert(find_text(expanded, "Heating control") && find_text(expanded, "Set up a week"));
    tap_button(pointer, lv_obj_get_parent(find_text(expanded, "Schedules")));
    lv_obj_t *plan = lv_obj_get_child(expanded, lv_obj_get_child_count(expanded)-1);
    assert(find_text(plan, "+ Add time"));
    click_text(plan, "Mon");
    click_text(plan, "+ Add time");
    assert(find_text(plan, "07") && find_text(plan, "00"));
    click_text(plan, "Room target");
    click_text(plan, "Save");
    assert(find_text(plan, "Check at least one setting"));
    click_text(plan, "Room target");
    click_text(plan, "30 min");
    assert(lv_obj_has_state(lv_obj_get_parent(find_text(plan, "1")), LV_STATE_DISABLED));
    click_text(plan, "Comfort");
    click_text(plan, "- 0.5");
    assert(find_text(plan, "18.5 °C"));
    click_text(plan, "+ 0.5");
    click_text(plan, "+ 0.5");
    assert(find_text(plan, "19.5 °C"));
    if (settings_screenshot && *settings_screenshot) {
        char path[512]; snprintf(path, sizeof(path), "%s.edit.bmp", settings_screenshot);
        screenshot(display, path);
    }
    click_text(plan, "- 0.5");
    click_text(plan, "Save");
    assert(find_text(plan, "07:00"));
    click_text(plan, "+ Add time");
    click_text(plan, "-");
    click_text(plan, "Save");
    assert(find_text(plan, "This time already exists"));
    click_text(plan, "+");
    click_text(plan, "Save");
    click_text(plan, "Copy day");
    click_text(plan, "All days");
    click_text(plan, "Copy & replace");
    click_text(plan, "Sun");
    click_text(plan, "07:00");
    click_text(plan, "Save");
    assert(find_text(plan, "Only this one") && find_text(plan, "All copies"));
    click_text(plan, "All copies");
    assert(find_text(plan, "08:00"));
    assert(find_text(lv_obj_get_parent(find_text(plan, "07:00")), "Mon Tue Wed Thu Fri Sat Sun"));
    click_text(plan, "08:00");
    click_text(plan, "Delete");
    click_text(plan, "Delete");
    assert(!find_text(plan, "08:00"));
    click_text(plan, "07:00");
    click_text(plan, "+ 0.5");
    click_text(plan, "Save");
    assert(find_text(plan, "Only this one") && find_text(plan, "All copies"));
    if (settings_screenshot && *settings_screenshot) {
        char path[512]; snprintf(path, sizeof(path), "%s.copies.bmp", settings_screenshot);
        screenshot(display, path);
    }
    click_text(plan, "Back");
    assert(find_text(plan, "19.5 °C"));
    click_text(plan, "Save");
    click_text(plan, "Only this one");
    assert(!find_text(plan, "Mon Tue Wed Thu Fri Sat Sun"));
    click_text(plan, "07:00");
    click_text(plan, "- 0.5");
    click_text(plan, "Save");
    assert(find_text(plan, "07:00") && !find_text(plan, "All copies"));
    click_text(plan, "Mon");
    click_text(plan, "07:00");
    click_text(plan, "+ 0.5");
    click_text(plan, "Save");
    click_text(plan, "All copies");
    panel_schedule_t linked;
    panel_settings_schedule(PANEL_PLAN_CV, &linked);
    assert(find_text(lv_obj_get_parent(find_text(plan, "07:00")), "Mon Tue Wed Thu Fri Sat"));
    assert(linked.days[5].slots[0].options == 0x201);
    assert(linked.days[5].slots[0].tenths == 195 && linked.days[6].slots[0].tenths == 190);
    click_text(plan, "07:00");
    click_text(plan, "- 0.5");
    click_text(plan, "Save");
    click_text(plan, "All copies");
    tap_button(pointer, find_type(plan, &lv_switch_class));
    panel_schedule_t week;
    panel_settings_schedule(PANEL_PLAN_CV, &week);
    assert(week.enabled && week.days[6].count == 1 && week.days[0].count == 2);
    if (settings_screenshot && *settings_screenshot) {
        char path[512]; snprintf(path, sizeof(path), "%s.schedule.bmp", settings_screenshot);
        screenshot(display, path);
    }
    click_text(plan, "Back");
    refresh();
    assert_repeated_targets(expanded, lv_obj_get_parent(find_text(screen, "CV")), "19.0 °C");
    lv_obj_t *cv_power = assert_power_in_reading_card(expanded);
    assert(cv_power && !lv_obj_has_state(cv_power, LV_STATE_DISABLED));
    // A Heat-only stop changes power while the operating mode stays Heat.
    receive("main/Operating_Mode_State", "0");
    receive("main/Heatpump_State", "0");
    refresh();
    assert(!lv_obj_has_state(cv_power, LV_STATE_CHECKED));
    receive("main/Heatpump_State", "1");
    refresh();
    assert(lv_obj_has_state(cv_power, LV_STATE_CHECKED));
    receive("main/Operating_Mode_State", "4");
    refresh();
    assert(!lv_obj_has_state(lv_obj_get_parent(find_text(expanded, "+")), LV_STATE_DISABLED));
    if (settings_screenshot && *settings_screenshot) {
        char automatic_path[512];
        snprintf(automatic_path, sizeof(automatic_path), "%s.auto.bmp", settings_screenshot);
        screenshot(display, automatic_path);
    }
    receive("main/Z1_Sensor_Settings", "2");
    receive("main/Z1_Heat_Request_Temp", "17");
    refresh();
    assert(find_text(expanded, "Panasonic room target") && find_text(expanded, "17 °C"));
    assert(find_text(expanded, "19.0 °C"));
    assert(lv_obj_has_flag(lv_obj_get_parent(find_text(expanded, "+1 K")), LV_OBJ_FLAG_HIDDEN));
    lv_obj_t *auto_switch = find_type(lv_obj_get_parent(find_text(expanded, "Auto")), &lv_switch_class);
    assert(auto_switch && lv_obj_has_flag(auto_switch, LV_OBJ_FLAG_HIDDEN));
    receive("main/Z1_Sensor_Settings", "0");
    receive("main/Heating_Mode", "0");
    receive("main/Z1_Heat_Request_Temp", "-4");
    refresh();
    assert(find_text(expanded, "Curve shift"));
    assert(!lv_obj_has_flag(lv_obj_get_parent(find_text(expanded, "+1 K")), LV_OBJ_FLAG_HIDDEN));
    assert(!lv_obj_has_flag(auto_switch, LV_OBJ_FLAG_HIDDEN) && !lv_obj_has_state(auto_switch, LV_STATE_CHECKED));
    tap_button(pointer, auto_switch);
    assert(lv_obj_has_state(auto_switch, LV_STATE_CHECKED));
    assert(lv_obj_has_state(lv_obj_get_parent(find_text(expanded, "+1 K")), LV_STATE_DISABLED));
    tap_button(pointer, auto_switch);
    assert(!lv_obj_has_state(auto_switch, LV_STATE_CHECKED));
    click_text(expanded, "+1 K");
    assert(!lv_obj_has_state(lv_obj_get_parent(find_text(expanded, "+1 K")), LV_STATE_DISABLED));
    assert(!lv_obj_has_state(lv_obj_get_parent(find_text(expanded, "-1 K")), LV_STATE_DISABLED));
    click_text(expanded, "+1 K");
    assert(find_text(expanded, "-4 K / set -2 K"));
    for (int i = 0; i < 7; ++i) click_text(expanded, "+1 K");
    assert(find_text(expanded, "-4 K / set +5 K"));
    assert(lv_obj_has_state(lv_obj_get_parent(find_text(expanded, "+1 K")), LV_STATE_DISABLED));
    assert(!lv_obj_has_state(lv_obj_get_parent(find_text(expanded, "-1 K")), LV_STATE_DISABLED));
    panel_control_broker_stopped();
    lv_obj_t *settings_symbol = find_text(screen, LV_SYMBOL_SETTINGS);
    lv_obj_t *list_symbol = find_text(screen, LV_SYMBOL_LIST);
    assert(lv_color_eq(lv_obj_get_style_text_color(list_symbol, 0), lv_color_hex(0xF3AF73)));
    assert(lv_color_eq(lv_obj_get_style_text_color(settings_symbol, 0), lv_color_hex(0xF3AF73)));
    panel_master_test_allowed = false;
    panel_master_test_count = 3;
    panel_control_broker_tick();
    refresh();
    lv_obj_t *follower_count = find_text(lv_obj_get_parent(settings_symbol), "3");
    assert(follower_count && !lv_obj_has_flag(follower_count, LV_OBJ_FLAG_HIDDEN));
    assert(lv_color_eq(lv_obj_get_style_text_color(list_symbol, 0), lv_color_hex(0xF0F5F5)));
    assert(lv_color_eq(lv_obj_get_style_text_color(settings_symbol, 0), lv_color_hex(0xF0F5F5)));
    assert(!find_text(expanded, "CV follower") && !find_text(expanded, "CV master"));
    assert(lv_obj_has_state(cv_power, LV_STATE_DISABLED));
    assert(!lv_obj_has_state(lv_obj_get_parent(find_text(expanded, "+1 K")), LV_STATE_DISABLED));
    click_text(expanded, "Back");
    lv_obj_t *home_cv = lv_obj_get_parent(find_text(screen, "CV"));
    lv_obj_t *next_change = lv_obj_get_child(home_cv, -1);
    assert(strstr(lv_label_get_text(next_change), LV_SYMBOL_RIGHT "  19.0 °C"));
    lv_obj_update_layout(home_cv);
    lv_area_t change_rect, plus_rect, card_rect;
    lv_obj_get_coords(next_change, &change_rect);
    lv_obj_get_coords(lv_obj_get_parent(find_text(home_cv, "+")), &plus_rect);
    lv_obj_get_coords(home_cv, &card_rect);
    assert(change_rect.y1 > plus_rect.y2 && change_rect.y2 < card_rect.y2);
    if (settings_screenshot && *settings_screenshot) {
        char path[512]; snprintf(path, sizeof(path), "%s.next.bmp", settings_screenshot);
        screenshot(display, path);
    }
    week.enabled = false;
    assert(panel_settings_save_schedule(PANEL_PLAN_CV, &week));
    refresh();
    assert(!strcmp(lv_label_get_text(next_change), "Schedules paused"));
    lv_obj_t *tank_card = lv_obj_get_parent(find_text(screen, "TANK"));
    assert(!*lv_label_get_text(lv_obj_get_child(tank_card, -1)));
    assert(find_text(tank_card, "+") && find_text(tank_card, "-"));
    assert(!lv_obj_has_state(lv_obj_get_parent(find_text(tank_card, "+")), LV_STATE_DISABLED));
    receive("main/DHW_Target_Temp", "48");
    receive("main/DHW_Temp", "46");
    refresh();
    assert(!lv_obj_has_state(lv_obj_get_parent(find_text(tank_card, "+")), LV_STATE_DISABLED));
    click_text(tank_card, "+");
    assert(find_text(tank_card, "49.0 °C") && !find_text(tank_card, "Tank target"));
    click_text(tank_card, "+");
    click_text(tank_card, "-");
    assert(find_text(tank_card, "49.0 °C"));
    panel_control_broker_stopped();
    refresh();
    assert(find_text(tank_card, "49.0 °C"));
    receive("main/DHW_Heat_Delta", "-8");
    panel_control_broker_tick(); // Follower: goal state may publish, pump commands may not.
    refresh();
    assert(!find_type(screen, &lv_switch_class));
    assert(find_text(lv_obj_get_parent(find_text(screen, "CV")), LV_SYMBOL_POWER));
    lv_obj_t *home_power = lv_obj_get_parent(find_text(tank_card, LV_SYMBOL_POWER));
    lv_obj_update_layout(screen);
    lv_area_t home_bounds, home_power_bounds; lv_obj_get_coords(tank_card, &home_bounds); lv_obj_get_coords(home_power, &home_power_bounds);
    assert(home_power_bounds.x1 > home_bounds.x1 + (home_bounds.x2 - home_bounds.x1) * 2 / 3);
    assert(home_power_bounds.y2 < home_bounds.y1 + (home_bounds.y2 - home_bounds.y1) / 4);
    uint32_t child_count = lv_obj_get_child_count(screen);
    assert(!lv_obj_has_state(home_power, LV_STATE_DISABLED));
    tap_button(pointer, home_power);
    panel_cv_command_snapshot_t home_request; panel_control_snapshot(&home_request);
    assert(home_request.cv_busy && home_request.tank_on && lv_obj_get_child_count(screen) == child_count);
    panel_control_broker_stopped(); panel_control_broker_tick();
    click_text(screen, "TANK");
    lv_obj_t *tank_page = lv_obj_get_child(screen, lv_obj_get_child_count(screen) - 1);
    assert(find_text(tank_page, "Force DHW"));
    receive("main/Force_DHW_State", "0");
    receive("main/Sterilization_State", "1");
    refresh();
    assert(find_text(tank_page, "Sterilization active"));
    receive("main/Sterilization_State", "0");
    refresh();
    assert(find_text(tank_page, "Tank control") && find_text(tank_page, "Pump target"));
    assert_back_position(tank_page, size);
    assert(!find_text(tank_page, "Hot water"));
    assert_matching_cards(tank_card, lv_obj_get_parent(find_text(tank_page, "TANK")));
    assert(find_text(tank_page, "Set up a week"));
    tap_button(pointer, lv_obj_get_parent(find_text(tank_page, "Schedules")));
    plan = lv_obj_get_child(tank_page, -1);
    assert(find_text(plan, "TANK schedules"));
    click_text(plan, "Mon");
    click_text(plan, "+ Add time");
    assert(!find_text(plan, "Off") && !find_text(plan, "On"));
    click_text(plan, "Force DHW");
    click_text(plan, "Force DHW");
    click_text(plan, "Tank target");
    click_text(plan, "Save");
    assert(find_text(plan, "Check at least one setting"));
    click_text(plan, "Tank target");
    click_text(plan, "Force DHW");
    if (settings_screenshot && *settings_screenshot) {
        char path[512]; snprintf(path, sizeof(path), "%s.force.bmp", settings_screenshot);
        screenshot(display, path);
    }
    assert(find_text(plan, "Tank target") && find_text(plan, "49 °C"));
    click_text(plan, "- 1");
    assert(find_text(plan, "48 °C"));
    click_text(plan, "+ 1");
    click_text(plan, "+ 1");
    assert(find_text(plan, "50 °C"));
    click_text(plan, "- 1");
    click_text(plan, "Save");
    click_text(plan, "+ Add time");
    click_text(plan, "Save");
    click_text(plan, "Copy day");
    click_text(plan, "All days");
    click_text(plan, "Copy & replace");
    click_text(plan, "07:00");
    click_text(plan, "+ 1");
    click_text(plan, "Save");
    assert(find_text(plan, "Only this one") && find_text(plan, "All copies"));
    click_text(plan, "Back");
    click_text(plan, "Back");
    tap_button(pointer, find_type(plan, &lv_switch_class));
    panel_settings_schedule(PANEL_PLAN_TANK, &week);
    assert(find_text(lv_obj_get_parent(find_text(plan, "07:00")), "Mon Tue Wed Thu Fri Sat Sun"));
    assert(week.days[6].slots[0].options == PLAN_ON);
    assert(week.enabled && week.days[6].count == 2 && week.days[6].slots[0].tenths == 490);
    panel_settings_schedule(PANEL_PLAN_CV, &week);
    assert(!week.enabled && week.days[6].count == 1 && week.days[6].slots[0].tenths == 190);
    if (settings_screenshot && *settings_screenshot) {
        char path[512]; snprintf(path, sizeof(path), "%s.tank-week.bmp", settings_screenshot);
        screenshot(display, path);
    }
    click_text(plan, "07:00");
    click_text(plan, "Save");
    assert(find_text(plan, "Only this one") && find_text(plan, "All copies"));
    click_text(plan, "Only this one");
    panel_settings_schedule(PANEL_PLAN_TANK, &week);
    assert(!week.days[0].slots[0].group && week.days[0].slots[0].tenths == 490);
    assert(week.days[0].slots[0].options == PLAN_ON);
    assert(panel_schedule_group_days(&week, week.days[1].slots[0].group) == 126);
    assert(panel_schedule_group_days(&week, week.days[0].slots[1].group) == 127);
    click_text(plan, "Back");
    refresh();
    assert_repeated_targets(tank_page, tank_card, "49 °C");
    assert(!strcmp(lv_label_get_text(next_change), "Schedules paused"));
    lv_obj_t *tank_power = assert_power_in_reading_card(tank_page);
    assert(find_text(tank_page, "49.0 °C"));
    assert_target_between_buttons(tank_page, "49.0 °C");
    tap_button(pointer, lv_obj_get_parent(find_text(tank_page, "+")));
    assert(find_text(tank_page, "50.0 °C"));
    tap_button(pointer, lv_obj_get_parent(find_text(tank_page, "-")));
    assert(find_text(tank_page, "49.0 °C"));
    lv_obj_update_layout(tank_page);
    lv_area_t tank_bounds; lv_obj_get_coords(tank_page, &tank_bounds);
    assert_visible_controls(tank_page, &tank_bounds);
    assert(!lv_obj_has_state(tank_power, LV_STATE_DISABLED));
    if (settings_screenshot && *settings_screenshot) {
        char tank_path[512]; snprintf(tank_path, sizeof(tank_path), "%s.tank.bmp", settings_screenshot);
        screenshot(display, tank_path);
    }
    receive("main/ThreeWay_Valve_State", "1");
    receive("main/Compressor_Freq", "39");
    receive("main/DHW_Temp", "41");
    panel_control_broker_tick(); refresh();
    assert(find_text(tank_page, "Heating to the UI target"));
    receive("main/DHW_Temp", "49");
    panel_control_broker_tick(); refresh();
    assert(find_text(tank_page, "Waiting for tank heating to stop"));
    receive("main/Compressor_Freq", "0");
    panel_control_broker_tick(); refresh();
    assert(find_text(tank_page, "Waiting for the reheat threshold"));
    tap_button(pointer, tank_power);
    panel_cv_command_snapshot_t tank_request; panel_control_snapshot(&tank_request);
    assert(tank_request.cv_busy && tank_request.tank_on); // No optimistic pump state.
    panel_control_broker_stopped();
    tap_button(pointer, lv_obj_get_parent(find_text(tank_page, "Back")));
    assert(!find_text(screen, "Tank control"));
    if (settings_screenshot && *settings_screenshot) {
        char path[512]; snprintf(path, sizeof(path), "%s.tank-home.bmp", settings_screenshot);
        screenshot(display, path);
    }
    panel_settings_schedule(PANEL_PLAN_TANK, &week);
    week.enabled = false;
    assert(panel_settings_save_schedule(PANEL_PLAN_TANK, &week));
    refresh();
    assert(find_text(home_cv, "Schedules paused") && find_text(tank_card, "Schedules paused"));
    if (settings_screenshot && *settings_screenshot) {
        char path[512]; snprintf(path, sizeof(path), "%s.paused.bmp", settings_screenshot);
        screenshot(display, path);
    }
    week.enabled = true;
    assert(panel_settings_save_schedule(PANEL_PLAN_TANK, &week));
    refresh();
    assert(!find_text(tank_card, "Schedules paused") && find_text(home_cv, "Schedules paused"));
    click_text(screen, LV_SYMBOL_SETTINGS);
    click_text(screen, "MQTT");
    lv_obj_t *mqtt_page = lv_obj_get_parent(find_text(screen, "MQTT settings"));
    lv_obj_t *mqtt_dropdown = find_type(mqtt_page, &lv_dropdown_class);
    lv_obj_t *mqtt_input = find_type(mqtt_page, &lv_textarea_class);
    assert_back_position(mqtt_page, size);
    assert(mqtt_dropdown && mqtt_input && lv_obj_has_flag(mqtt_input, LV_OBJ_FLAG_HIDDEN));
    lv_dropdown_set_selected(mqtt_dropdown, 1);
    lv_obj_send_event(mqtt_dropdown, LV_EVENT_VALUE_CHANGED, NULL);
    assert(!lv_obj_has_flag(mqtt_input, LV_OBJ_FLAG_HIDDEN));
    lv_obj_send_event(mqtt_input, LV_EVENT_READY, NULL);
    assert(find_text(mqtt_page, "Enter a broker IP address or hostname, optionally with :port"));
    panel_settings_snapshot(&settings);
    assert(!settings.mqtt_external);
    lv_obj_t *broker_keys = find_type(mqtt_page, &lv_keyboard_class);
    lv_obj_send_event(mqtt_input, LV_EVENT_CLICKED, NULL);
    for (const char *p = "192.0.2.10:3456789"; *p; ++p)
        address_press(broker_keys, (char[]){*p, 0});
    address_press(broker_keys, LV_SYMBOL_BACKSPACE);
    assert(!strcmp(lv_textarea_get_text(mqtt_input), "192.0.2.10:345678"));
    address_press(broker_keys, LV_SYMBOL_CLOSE);
    assert(!*lv_textarea_get_text(mqtt_input));
    lv_dropdown_set_selected(mqtt_dropdown, 1);
    lv_obj_send_event(mqtt_dropdown, LV_EVENT_VALUE_CHANGED, NULL);
    lv_textarea_set_text(mqtt_input, "localhost:4138");
    lv_obj_send_event(mqtt_input, LV_EVENT_CLICKED, NULL);
    address_press(broker_keys, "1#");
    address_press(broker_keys, "3");
    assert(!strcmp(lv_textarea_get_text(mqtt_input), "localhost:41383"));
    panel_settings_snapshot(&settings);
    assert(!settings.mqtt_external);
    assert(!find_text(mqtt_page, "Save"));
    address_press(broker_keys, LV_SYMBOL_OK);
    panel_settings_snapshot(&settings);
    assert(settings.mqtt_external && !strcmp(settings.mqtt_address, "localhost:41383"));
    unsigned mqtt_revision = settings.mqtt_revision;
    lv_obj_send_event(mqtt_input, LV_EVENT_DEFOCUSED, NULL);
    panel_settings_snapshot(&settings);
    assert(settings.mqtt_revision == mqtt_revision);
    if (settings_screenshot && *settings_screenshot) {
        char mqtt_path[512];
        snprintf(mqtt_path, sizeof(mqtt_path), "%s.mqtt.bmp", settings_screenshot);
        screenshot(display, mqtt_path);
    }
    lv_dropdown_set_selected(mqtt_dropdown, 0);
    lv_obj_send_event(mqtt_dropdown, LV_EVENT_VALUE_CHANGED, NULL);
    click_text(mqtt_page, "Back");
    assert(!find_text(screen, "MQTT settings"));
    click_text(screen, "MQTT");
    mqtt_page = lv_obj_get_parent(find_text(screen, "MQTT settings"));
    mqtt_dropdown = find_type(mqtt_page, &lv_dropdown_class);
    assert(lv_dropdown_get_selected(mqtt_dropdown) == 0);
    mqtt_input = find_type(mqtt_page, &lv_textarea_class);
    lv_textarea_set_text(mqtt_input, "invalid/path");
    lv_dropdown_set_selected(mqtt_dropdown, 0);
    lv_obj_send_event(mqtt_dropdown, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_send_event(mqtt_input, LV_EVENT_READY, NULL);
    panel_settings_snapshot(&settings);
    assert(!settings.mqtt_external);
    click_text(mqtt_page, "Back");
    assert(!find_text(screen, "MQTT settings"));
    lv_deinit();
    SDL_Quit();
    puts("Live GUI readings, settings, fault, and offline updates passed.");
    return 0;
}

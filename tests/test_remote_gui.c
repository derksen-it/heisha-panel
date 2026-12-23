// Isolated LVGL test. Never opens a real relay or displays a live invitation.
#include "panel_time.h"
#include <stdbool.h>
static bool test_clock_ready;
#define panel_utc_now_ms() (test_clock_ready ? 1704067200000ULL : 0ULL)
#include "panel_gui.c"
#include <assert.h>
#include <stdlib.h>

static panel_remote_view_t model;
void panel_remote_view(panel_remote_view_t *view) { *view = model; }
bool panel_remote_enable(const char *server) {
    assert(!strcmp(server, PANEL_REMOTE_SERVER));
    model.enabled = true;
    return true;
}
bool panel_remote_disable(void) { model.enabled = false; return true; }
bool panel_remote_pair(char *code, size_t capacity) {
    assert(model.enabled && capacity >= 401);
    memset(code, 'x', 400);
    code[400] = 0;
    model.active = model.inviting = true;
    return true;
}
void panel_remote_cancel_pair(void) { model.active = model.inviting = false; }
bool panel_remote_remove(unsigned phone) { (void)phone; abort(); }

static lv_point_t position;
static bool pressed;
static void read_touch(lv_indev_t *device, lv_indev_data_t *data) {
    (void)device;
    data->point = position;
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}
static void tap(lv_indev_t *pointer, lv_obj_t *obj) {
    lv_obj_update_layout(lv_screen_active());
    lv_area_t bounds;
    lv_obj_get_coords(obj, &bounds);
    position.x = (bounds.x1 + bounds.x2) / 2;
    position.y = (bounds.y1 + bounds.y2) / 2;
    pressed = true; lv_indev_read(pointer);
    pressed = false; lv_indev_read(pointer);
}
int main(int argc, char **argv) {
    assert(argc == 2);
    screen_size = atoi(argv[1]);
    compact = screen_size == 480;
    lv_init();
    lv_display_t *display = lv_display_create(screen_size, screen_size);
    lv_indev_t *pointer = lv_indev_create();
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(pointer, display);
    lv_indev_set_read_cb(pointer, read_touch);
    open_remote(NULL);
    assert(!strcmp(lv_label_get_text(remote_state), "Disabled"));
    tap(pointer, remote_toggle);
    assert(!strcmp(lv_label_get_text(remote_state), "Enabled"));
    assert(!strcmp(lv_label_get_text(lv_obj_get_child(remote_toggle,0)), "Disable"));
    assert(strstr(lv_label_get_text(remote_status), "Waiting for clock"));
    tap(pointer, remote_pair_button);
    assert(remote_wait_until && !remote_scan && !model.inviting);
    tap(pointer, remote_pair_button);
    assert(!remote_wait_until);
    test_clock_ready = true;
    remote_refresh(NULL);
    assert(!remote_scan && !strcmp(lv_label_get_text(remote_status), "Ready to pair"));
    test_clock_ready = false;
    tap(pointer, remote_pair_button);
    remote_wait_until = panel_now_ms();
    remote_refresh(NULL);
    assert(!remote_wait_until && !remote_scan);
    tap(pointer, remote_pair_button);
    test_clock_ready = true;
    remote_refresh(NULL);
    assert(!remote_wait_until);
    assert(remote_scan && lv_obj_has_flag(remote_settings, LV_OBJ_FLAG_HIDDEN));
    assert(lv_obj_has_flag(remote_code_card, LV_OBJ_FLAG_HIDDEN));
    model.connected = true;
    remote_refresh(NULL);
    assert(!lv_obj_has_flag(remote_code_card, LV_OBJ_FLAG_HIDDEN));
    assert(strstr(lv_label_get_text(remote_scan_status), "Scan to pair"));
    tap(pointer, lv_obj_get_child(remote_scan, 2));
    assert(!remote_scan && !model.inviting && !lv_obj_has_flag(remote_settings, LV_OBJ_FLAG_HIDDEN));
    tap(pointer, remote_pair_button);
    model.paired[0] = true;
    model.inviting = false;
    remote_refresh(NULL);
    assert(!remote_scan && !lv_obj_has_flag(remote_settings, LV_OBJ_FLAG_HIDDEN));
    assert(!strcmp(lv_label_get_text(remote_phone[0]), "Phone 1: Paired"));
    assert(!strcmp(lv_label_get_text(remote_phone[1]), "Phone 2: Not paired"));
    strcpy(model.names[0], "Pixel 8a");
    remote_refresh(NULL);
    assert(!strcmp(lv_label_get_text(remote_phone[0]), "Phone 1: Pixel 8a"));
    strcpy(model.names[0], "A very long phone name that must fit on one row");
    remote_refresh(NULL);
    lv_obj_update_layout(remote_settings);
    assert(lv_obj_get_x(remote_phone[0]) + lv_obj_get_width(remote_phone[0]) < lv_obj_get_x(remote_action[0]));
    assert(!lv_obj_has_flag(remote_action[0], LV_OBJ_FLAG_HIDDEN));
    assert(lv_obj_has_flag(remote_action[1], LV_OBJ_FLAG_HIDDEN));
    assert(!strcmp(lv_label_get_text(lv_obj_get_child(remote_action[0],0)), "Remove"));
    assert(panel_gui_remote_pair(true) && remote_scan);
    assert(panel_gui_remote_pair(false) && !remote_page && !model.inviting);
    open_remote(NULL);
    assert(model.paired[0]);
    tap(pointer, remote_toggle);
    assert(!model.enabled && model.paired[0]);
    remote_close(NULL);
    assert(!remote_page && !remote_timer);
    printf("Remote access on %d px passed.\n", screen_size);
}

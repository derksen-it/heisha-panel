#include "panel_screenshot.h"
#include "lvgl.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static bool write_file(void *file, const void *data, size_t size) { return fwrite(data, 1, size, file) == size; }
static bool reject(void *context, const void *data, size_t size) { (void)context; (void)data; (void)size; return false; }
static void block(lv_obj_t *screen, int y, int width, int height, uint32_t color)
{
    lv_obj_t *object = lv_obj_create(screen);
    lv_obj_remove_style_all(object);
    lv_obj_set_pos(object, 0, y);
    lv_obj_set_size(object, width, height);
    lv_obj_set_style_bg_color(object, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
}
int main(int argc, char **argv)
{
    assert(argc == 3);
    unsigned side = (unsigned)atoi(argv[1]);
    lv_init();
    lv_display_t *display = lv_display_create(side, side);
    assert(display);
    lv_obj_t *screen = lv_screen_active();
    lv_obj_remove_style_all(screen);
    block(screen, 0, side, side, 0xff0000);
    block(screen, side / 3, side, side / 3, 0x00ff00);
    block(screen, 2 * (side / 3), side, side - 2 * (side / 3), 0x0000ff);
    for (unsigned i = 0; i < 3; ++i) {
        panel_screenshot_t image;
        assert(panel_screenshot_capture(&image));
        assert(image.width == side && image.height == side);
        assert(!panel_screenshot_write(&image, reject, NULL));
        if (i == 0) {
            FILE *file = fopen(argv[2], "wb"); assert(file);
            assert(panel_screenshot_write(&image, write_file, file));
            assert((size_t)ftell(file) == panel_screenshot_size(&image));
            assert(!fclose(file));
        }
        panel_screenshot_free(&image);
        assert(!image.pixels);
    }
    lv_deinit();
    return 0;
}

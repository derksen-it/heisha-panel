#include <android/bitmap.h>
#include <jni.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "panel_gui.h"
#include "panel_screenshot.h"
#include "panel_heishamon.h"
#include "panel_mqtt_desktop.h"
#include "panel_settings.h"
#include "panel_time.h"

/* One LVGL display per process. All rendering and input run on Android's UI
 * thread, even when Android replaces the Activity and its Bitmap. */
enum { SIDE = 720 };
static uint16_t frame[SIDE][SIDE] __attribute__((aligned(64)));
static bool dirty, initialized;
static lv_indev_t *pointer;
static lv_point_t point;
static bool pressed;

static uint32_t ticks(void) { return (uint32_t)panel_now_ms(); }

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void)area;
    (void)pixels;
    dirty = true;
    lv_display_flush_ready(display);
}

static void read_touch(lv_indev_t *device, lv_indev_data_t *data)
{
    (void)device;
    data->point = point;
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

JNIEXPORT jint JNICALL Java_org_heisha_panel_Panel_init(JNIEnv *env, jclass type, jstring path)
{
    (void)type;
    dirty = true;
    if (initialized) return SIDE;
    const char *file = (*env)->GetStringUTFChars(env, path, NULL);
    if (!file) return 0;
    int result = setenv("HEISHA_SETTINGS_FILE", file, 1);
    (*env)->ReleaseStringUTFChars(env, path, file);
    if (result || !panel_heishamon_configure(PANEL_HEISHAMON_DEFAULT_PREFIX,
                                            PANEL_HEISHAMON_DEFAULT_STALE_MS)) return 0;
    lv_init();
    lv_tick_set_cb(ticks);
    lv_display_t *display = lv_display_create(SIDE, SIDE);
    if (!display) {
        lv_deinit();
        return 0;
    }
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, frame, NULL, sizeof(frame), LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(display, flush);
    pointer = lv_indev_create();
    if (!pointer) {
        lv_deinit();
        return 0;
    }
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(pointer, read_touch);
    panel_settings_init();
    panel_gui_start();
    initialized = true;
    return SIDE;
}

JNIEXPORT void JNICALL Java_org_heisha_panel_Panel_touch(JNIEnv *env, jclass type, jint x, jint y,
                                                         jboolean down, jboolean cancel)
{
    (void)env;
    (void)type;
    if (cancel) lv_indev_reset(pointer, NULL);
    point.x = x;
    point.y = y;
    pressed = down;
    /* Drain every transition, including taps shorter than the polling interval. */
    lv_indev_read(pointer);
}

JNIEXPORT jboolean JNICALL Java_org_heisha_panel_Panel_render(JNIEnv *env, jclass type, jobject bitmap)
{
    (void)type;
    lv_timer_handler();
    if (!dirty) return JNI_FALSE;
    AndroidBitmapInfo info;
    void *pixels;
    if (AndroidBitmap_getInfo(env, bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS ||
        info.width != SIDE || info.height != SIDE || info.format != ANDROID_BITMAP_FORMAT_RGB_565 ||
        AndroidBitmap_lockPixels(env, bitmap, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS) return JNI_FALSE;
    for (int y = 0; y < SIDE; ++y)
        memcpy((uint8_t *)pixels + y * info.stride, frame[y], sizeof(frame[y]));
    AndroidBitmap_unlockPixels(env, bitmap);
    dirty = false;
    return JNI_TRUE;
}

/* Serialized by the service executor. Never join network workers on the UI thread. */
JNIEXPORT jboolean JNICALL Java_org_heisha_panel_Panel_start(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    if (!panel_settings_start()) return JNI_FALSE;
    if (panel_mqtt_desktop_start() == 0) return JNI_TRUE;
    panel_settings_stop();
    return JNI_FALSE;
}

JNIEXPORT void JNICALL Java_org_heisha_panel_Panel_stop(JNIEnv *env, jclass type)
{
    (void)env;
    (void)type;
    panel_mqtt_desktop_stop();
    panel_settings_stop();
}

/* Invoked on Android's UI thread, alongside render and input. */
typedef struct { JNIEnv *env; jbyteArray bytes; jsize offset; } screenshot_output_t;
static bool screenshot_copy(void *context, const void *data, size_t size)
{
    screenshot_output_t *output = context;
    (*output->env)->SetByteArrayRegion(output->env, output->bytes, output->offset,
                                      (jsize)size, data);
    output->offset += (jsize)size;
    return !(*output->env)->ExceptionCheck(output->env);
}
JNIEXPORT jbyteArray JNICALL Java_org_heisha_panel_Panel_screenshot(JNIEnv *env, jclass type)
{
    (void)type;
    if (!initialized) return NULL;
    panel_screenshot_t image;
    if (!panel_screenshot_capture(&image)) return NULL;
    screenshot_output_t output = {.env = env};
    output.bytes = (*env)->NewByteArray(env, (jsize)panel_screenshot_size(&image));
    bool ok = output.bytes && panel_screenshot_write(&image, screenshot_copy, &output);
    panel_screenshot_free(&image);
    if (!ok) {
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        return NULL;
    }
    return output.bytes;
}

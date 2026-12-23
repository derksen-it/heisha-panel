#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define IRAM_ATTR
#define ESP_OK 0
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(p) assert(++*(p) == 1)
#define portEXIT_CRITICAL(p) assert(--*(p) == 0)
#define portENTER_CRITICAL_ISR portENTER_CRITICAL
#define portEXIT_CRITICAL_ISR portEXIT_CRITICAL
#define portENTER_CRITICAL_SAFE portENTER_CRITICAL
#define portEXIT_CRITICAL_SAFE portEXIT_CRITICAL
typedef int portMUX_TYPE, esp_err_t, esp_lcd_panel_handle_t, esp_lcd_rgb_panel_event_data_t;
typedef int gdma_channel_handle_t, lv_display_t, lv_event_t;
typedef bool (*esp_lcd_rgb_panel_vsync_cb_t)(int, const int *, void *);
typedef struct { esp_lcd_rgb_panel_vsync_cb_t on_vsync; } esp_lcd_rgb_panel_event_callbacks_t;
static char output[256];
#define ESP_LOGI(tag, ...) snprintf(output, sizeof(output), __VA_ARGS__)
static int64_t us;
static int64_t esp_timer_get_time(void) { return us; }
static int gdma_reset(int channel) { return channel; }
enum { LV_EVENT_REFR_START, LV_EVENT_REFR_READY };
static int lv_event_get_code(int *e) { return *e; }
static int *lv_display_get_default(void) { return NULL; }
static void (*events[2])(int *);
#define lv_display_add_event_cb(d,cb,i,p) ((void)(d), events[i] = (cb))
#include "panel_display_diag.c"

static esp_lcd_rgb_panel_vsync_cb_t vsync;
int __real_esp_lcd_rgb_panel_register_event_callbacks(int panel,
    const esp_lcd_rgb_panel_event_callbacks_t *cb, void *ctx)
{
    assert(panel == 7 && ctx == &us);
    vsync = cb->on_vsync;
    return ESP_OK;
}
static bool forward(int panel, const int *event, void *ctx)
{
    assert(panel == 7 && event == NULL && ctx == &us && lock == 0);
    return true;
}
int main(void)
{
    esp_lcd_rgb_panel_event_callbacks_t cb = {.on_vsync = forward};
    assert(__wrap_esp_lcd_rgb_panel_register_event_callbacks(7, &cb, &us) == ESP_OK);
    assert(panel_display_dma_reset(0) == ESP_OK);
    panel_display_diag_start();
    for (int i = 1; i <= 600; i++) {
        us = i * 16666;
        assert(vsync(7, NULL, &us));
        if (i % 60 == 0) panel_display_diag_poll(i / 60 * 1000);
        if (i < 600) assert(!output[0]);
    }
    assert(strstr(output, "vsync=600 max_gap_us=16666 gaps=0") && strstr(output, "dma_resets=0"));
    int begin = LV_EVENT_REFR_START, end = LV_EVENT_REFR_READY;
    events[begin](&begin);
    us += 32000;
    events[end](&end);
    assert(vsync(7, NULL, &us));
    assert(panel_display_dma_reset(1) == 1 && panel_display_dma_reset(0) == ESP_OK);
    panel_display_diag_poll(11000);
    assert(strstr(output, "vsync=1 max_gap_us=32000 gaps=1 last_gap_ms=10031"));
    assert(strstr(output, "dma_resets=1 last_reset_ms=10031 refreshes=1 max_refresh_us=32000"));
    panel_display_diag_poll(12000);
    assert(strstr(output, "vsync=0 max_gap_us=0 gaps=0") && strstr(output, "dma_resets=0"));
    puts("S3 display counters, callback forwarding and reporting intervals passed.");
}

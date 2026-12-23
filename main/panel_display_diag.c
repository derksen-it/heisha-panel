// ESP32-S3 RGB display diagnostics. Never print or allocate in an interrupt.
#include "panel_display_diag.h"
#include "esp_attr.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_log.h"
#include "esp_private/gdma.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "lvgl.h"

typedef struct {
    unsigned frames, gaps, max_gap_us, resets, draws, max_draw_us;
    int64_t last_gap_us, last_reset_us;
} display_stats_t;

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static display_stats_t stats;
static esp_lcd_rgb_panel_vsync_cb_t original_vsync;
static int64_t previous_us;
static bool started;

// At 60 Hz one interval is about 16.6 ms. A late interrupt can also be
// caused by scheduling latency, so count gaps separately from DMA resets.
static bool IRAM_ATTR measure_vsync(esp_lcd_panel_handle_t panel,
                                   const esp_lcd_rgb_panel_event_data_t *event, void *ctx)
{
    const int64_t now = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&lock);
    if (previous_us) {
        const unsigned gap = (unsigned)(now - previous_us);
        if (gap > stats.max_gap_us) stats.max_gap_us = gap;
        if (gap > 25000) {
            ++stats.gaps;
            stats.last_gap_us = now;
        }
    }
    previous_us = now;
    ++stats.frames;
    portEXIT_CRITICAL_ISR(&lock);
    return original_vsync && original_vsync(panel, event, ctx);
}

esp_err_t __real_esp_lcd_rgb_panel_register_event_callbacks(esp_lcd_panel_handle_t panel,
    const esp_lcd_rgb_panel_event_callbacks_t *callbacks, void *ctx);

esp_err_t __wrap_esp_lcd_rgb_panel_register_event_callbacks(esp_lcd_panel_handle_t panel,
    const esp_lcd_rgb_panel_event_callbacks_t *callbacks, void *ctx)
{
    // One onboard panel. Preserve the LVGL callback, context and yield result.
    esp_lcd_rgb_panel_event_callbacks_t copy = *callbacks;
    original_vsync = copy.on_vsync;
    copy.on_vsync = measure_vsync;
    return __real_esp_lcd_rgb_panel_register_event_callbacks(panel, &copy, ctx);
}

esp_err_t IRAM_ATTR panel_display_dma_reset(gdma_channel_handle_t channel)
{
    // The RGB driver also resets DMA during initial display setup.
    esp_err_t result = gdma_reset(channel);
    portENTER_CRITICAL_SAFE(&lock);
    if (started && result == ESP_OK) {
        ++stats.resets;
        stats.last_reset_us = esp_timer_get_time();
    }
    portEXIT_CRITICAL_SAFE(&lock);
    return result;
}

static void refresh_event(lv_event_t *event)
{
    static int64_t start_us;
    if (lv_event_get_code(event) == LV_EVENT_REFR_START) {
        start_us = esp_timer_get_time();
    } else if (start_us) {
        unsigned duration = (unsigned)(esp_timer_get_time() - start_us);
        start_us = 0;
        portENTER_CRITICAL(&lock);
        ++stats.draws;
        if (duration > stats.max_draw_us) stats.max_draw_us = duration;
        portEXIT_CRITICAL(&lock);
    }
}

static uint64_t since_ms;
void panel_display_diag_start(void)
{
    lv_display_t *display = lv_display_get_default();
    lv_display_add_event_cb(display, refresh_event, LV_EVENT_REFR_START, NULL);
    lv_display_add_event_cb(display, refresh_event, LV_EVENT_REFR_READY, NULL);
    since_ms = esp_timer_get_time() / 1000;
    portENTER_CRITICAL(&lock);
    stats = (display_stats_t){0};
    previous_us = 0;
    started = true;
    portEXIT_CRITICAL(&lock);
}

void panel_display_diag_poll(uint64_t now_ms)
{
    const uint64_t elapsed = now_ms - since_ms;
    if (elapsed < 1000) return;
    portENTER_CRITICAL(&lock);
    if (elapsed < 10000 && !stats.resets && !stats.gaps && stats.frames) {
        portEXIT_CRITICAL(&lock);
        return;
    }
    const display_stats_t sample = stats;
    stats = (display_stats_t){0};
    portEXIT_CRITICAL(&lock);
    since_ms = now_ms;
    ESP_LOGI("panel_display", "window_ms=%u vsync=%u max_gap_us=%u gaps=%u last_gap_ms=%u "
             "dma_resets=%u last_reset_ms=%u refreshes=%u max_refresh_us=%u",
             (unsigned)elapsed, sample.frames, sample.max_gap_us, sample.gaps,
             (unsigned)(sample.last_gap_us / 1000), sample.resets, (unsigned)(sample.last_reset_us / 1000),
             sample.draws, sample.max_draw_us);
}

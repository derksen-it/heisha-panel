#pragma once
#include <stdint.h>

// Start under the LVGL lock. Poll from the supervisor, independent of LVGL.
void panel_display_diag_start(void);
void panel_display_diag_poll(uint64_t now_ms);

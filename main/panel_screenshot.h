#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
  uint8_t *pixels;
  uint32_t width, height, stride;
} panel_screenshot_t;
typedef bool (*panel_screenshot_writer_t)(void *context, const void *data,
                                          size_t size);

/* Capture must run on the LVGL thread or while holding the display lock.
 * The independent image may be streamed and freed after releasing that lock. */
bool panel_screenshot_capture(panel_screenshot_t *image);
void panel_screenshot_free(panel_screenshot_t *image);
size_t panel_screenshot_size(const panel_screenshot_t *image);
bool panel_screenshot_write(const panel_screenshot_t *image,
                            panel_screenshot_writer_t writer, void *context);

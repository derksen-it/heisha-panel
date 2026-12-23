#define _POSIX_C_SOURCE 200112L
#include "panel_screenshot.h"
#include "lvgl.h"
#include <stdlib.h>
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

bool panel_screenshot_capture(panel_screenshot_t *image) {
  memset(image, 0, sizeof(*image));
  lv_obj_t *screen = lv_screen_active();
  if (!screen)
    return false;
  lv_obj_update_layout(screen);
  uint32_t width = lv_obj_get_width(screen), height = lv_obj_get_height(screen);
  if (!width || !height || width > 720 || height > 720)
    return false;
  uint32_t stride = lv_draw_buf_width_to_stride(width, LV_COLOR_FORMAT_RGB565);
  size_t bytes = (size_t)stride * height;
#ifdef ESP_PLATFORM
  uint8_t *pixels = heap_caps_aligned_alloc(
      LV_DRAW_BUF_ALIGN, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
  uint8_t *pixels = NULL;
  size_t alignment =
      LV_DRAW_BUF_ALIGN < sizeof(void *) ? sizeof(void *) : LV_DRAW_BUF_ALIGN;
  if (posix_memalign((void **)&pixels, alignment, bytes))
    return false;
#endif
  if (!pixels)
    return false;
  lv_draw_buf_t buffer;
  bool ok = lv_draw_buf_init(&buffer, width, height, LV_COLOR_FORMAT_RGB565,
                             stride, pixels, bytes) == LV_RESULT_OK &&
            lv_snapshot_take_to_draw_buf(screen, LV_COLOR_FORMAT_RGB565,
                                         &buffer) == LV_RESULT_OK;
  if (!ok) {
    free(pixels);
    return false;
  }
  *image = (panel_screenshot_t){pixels, width, height, buffer.header.stride};
  return true;
}
void panel_screenshot_free(panel_screenshot_t *image) {
  free(image->pixels);
  memset(image, 0, sizeof(*image));
}
static uint32_t row_size(const panel_screenshot_t *image) {
  return (image->width * 2 + 3) & ~3u;
}
size_t panel_screenshot_size(const panel_screenshot_t *image) {
  return 66 + (size_t)row_size(image) * image->height;
}
static void little32(uint8_t *out, uint32_t value) {
  for (unsigned i = 0; i < 4; ++i)
    out[i] = (uint8_t)(value >> (8 * i));
}
bool panel_screenshot_write(const panel_screenshot_t *image,
                            panel_screenshot_writer_t writer, void *context) {
  if (!image || !image->pixels || !image->width || !image->height ||
      image->width > 720 || image->height > 720 ||
      image->stride < image->width * 2)
    return false;
  /* Windows BMP, top-down RGB565 with explicit channel masks. */
  uint8_t header[66] = {'B', 'M'};
  little32(header + 2, (uint32_t)panel_screenshot_size(image));
  little32(header + 10, sizeof(header));
  little32(header + 14, 40);
  little32(header + 18, image->width);
  little32(header + 22, (uint32_t) - (int32_t)image->height);
  header[26] = 1;
  header[28] = 16;
  little32(header + 30, 3);
  little32(header + 34, row_size(image) * image->height);
  little32(header + 54, 0xf800);
  little32(header + 58, 0x07e0);
  little32(header + 62, 0x001f);
  if (!writer(context, header, sizeof(header)))
    return false;
  const uint8_t padding[3] = {0};
  size_t width_bytes = image->width * 2, pad = row_size(image) - width_bytes;
  for (uint32_t y = 0; y < image->height; ++y) {
    if (!writer(context, image->pixels + y * image->stride, width_bytes) ||
        (pad && !writer(context, padding, pad)))
      return false;
  }
  return true;
}

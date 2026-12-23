#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "panel_remote.h"
#include "panel_time.h"
#include "panel_wifi.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static atomic_bool running;
static pthread_mutex_t lifecycle = PTHREAD_MUTEX_INITIALIZER;
static uint8_t input[PANEL_REMOTE_PACKET];
static size_t input_size;
static void events(void *arg, esp_event_base_t base, int32_t id, void *event) {
  (void)arg;
  (void)base;
  if (id == WEBSOCKET_EVENT_CONNECTED) {
    panel_remote_connected(true);
    ESP_LOGI("panel_remote", "WSS connected; encrypted sessions only");
  } else if (id == WEBSOCKET_EVENT_DISCONNECTED ||
             id == WEBSOCKET_EVENT_ERROR) {
    panel_remote_connected(false);
    input_size = 0;
  } else if (id == WEBSOCKET_EVENT_DATA) {
    esp_websocket_event_data_t *data = event;
    if (data->op_code != 2 || !data->fin || data->payload_len < 20 ||
        data->payload_len > (int)sizeof(input) || data->payload_offset < 0 ||
        data->data_len < 0)
      return;
    if (data->payload_offset == 0)
      input_size = 0;
    if ((size_t)data->payload_offset != input_size ||
        (size_t)data->data_len > sizeof(input) - input_size) {
      input_size = 0;
      return;
    }
    memcpy(input + input_size, data->data_ptr, data->data_len);
    input_size += (size_t)data->data_len;
    if (input_size == (size_t)data->payload_len) {
      panel_remote_receive(input, input_size);
      input_size = 0;
    }
  }
}
static void worker(void *arg) {
  (void)arg;
  unsigned backoff = 1;
  char url[324];
  uint8_t *packet = heap_caps_malloc(PANEL_REMOTE_PACKET,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!packet) {
    atomic_store(&running, false);
    vTaskDeleteWithCaps(NULL);
    return;
  }
  for (;;) {
    pthread_mutex_lock(&lifecycle);
    if (!panel_remote_endpoint(url, sizeof(url))) {
      heap_caps_free(packet);
      atomic_store(&running, false);
      pthread_mutex_unlock(&lifecycle);
      vTaskDeleteWithCaps(NULL);
      return;
    }
    pthread_mutex_unlock(&lifecycle);
    if (panel_wifi_state() != PANEL_WIFI_CONNECTED) {
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }
    esp_websocket_client_config_t config = {.uri = url,
                                            .crt_bundle_attach =
                                                esp_crt_bundle_attach,
                                            .disable_auto_reconnect = true,
                                            .network_timeout_ms = 5000,
                                            .task_stack = 16384,
                                            .buffer_size = 1024,
                                            .ping_interval_sec = 20,
                                            .pingpong_timeout_sec = 10};
    esp_websocket_client_handle_t client = esp_websocket_client_init(&config);
    if (client) {
      esp_websocket_register_events(client, WEBSOCKET_EVENT_ANY, events, NULL);
      esp_websocket_client_start(client);
      uint64_t deadline = panel_now_ms() + 10000;
      bool established = false;
      while (panel_wifi_state() == PANEL_WIFI_CONNECTED) {
        char current[324];
        if (!panel_remote_endpoint(current, sizeof(current)) ||
            strcmp(current, url))
          break;
        if (esp_websocket_client_is_connected(client)) {
          established = true;
          backoff = 1;
          size_t n = panel_remote_next(packet, PANEL_REMOTE_PACKET);
          if (n && esp_websocket_client_send_bin(client, (char *)packet, n,
                                                 pdMS_TO_TICKS(2000)) != (int)n)
            break;
        } else if (established || panel_now_ms() > deadline)
          break;
        vTaskDelay(pdMS_TO_TICKS(50));
      }
      esp_websocket_client_stop(client);
      esp_websocket_client_destroy(client);
    }
    panel_remote_connected(false);
    if (!panel_remote_endpoint(url, sizeof(url)))
      continue;
    unsigned delay = backoff * 1000 + esp_random() % 501;
    ESP_LOGI("panel_remote", "Disconnected; retry in %u ms", delay);
    uint64_t until = panel_now_ms() + delay;
    while (panel_now_ms() < until) {
      char current[324];
      if (!panel_remote_endpoint(current, sizeof(current)))
        break;
      vTaskDelay(pdMS_TO_TICKS(100));
    }
    backoff = backoff < 15 ? backoff * 2 : 30;
  }
}
bool panel_remote_platform_start(void) {
  char url[324];
  if (!panel_remote_endpoint(url, sizeof(url)))
    return true;
  pthread_mutex_lock(&lifecycle);
  if (atomic_exchange(&running, true)) {
    pthread_mutex_unlock(&lifecycle);
    return true;
  }
  /* The library may include private URLs in its own diagnostics. */
  esp_log_level_set("WEBSOCKET_CLIENT", ESP_LOG_NONE);
  esp_log_level_set("websocket_client", ESP_LOG_NONE);
  esp_log_level_set("TRANSPORT_WS", ESP_LOG_NONE);
  esp_log_level_set("transport_ws", ESP_LOG_NONE);
  BaseType_t result =
      xTaskCreateWithCaps(worker, "panel_remote", 16384, NULL, 3, NULL,
                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (result != pdPASS)
    atomic_store(&running, false);
  pthread_mutex_unlock(&lifecycle);
  return result == pdPASS;
}
#if CONFIG_HEISHA_REMOTE_CONSOLE
#include "bsp/esp-bsp.h"
#include "panel_gui.h"
#include "panel_memory.h"
/* Physical USB administration only. */
static void console(void *arg) {
  (void)arg;
  char line[320];
  size_t used = 0;
  bool overflow = false;
  for (;;) {
    int ch = fgetc(stdin);
    if (ch == EOF) {
      clearerr(stdin);
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }
    if (ch != '\n' && ch != '\r') {
      if (ch == 0 || used + 1 >= sizeof(line))
        overflow = true;
      else if (!overflow)
        line[used++] = (char)ch;
      continue;
    }
    if (overflow) {
      used = 0;
      overflow = false;
      puts("REMOTE_RESULT 0");
      continue;
    }
    line[used] = 0;
    used = 0;
    if (!line[0])
      continue;
    if (!strncmp(line, "remote enable ", 14))
      printf("REMOTE_RESULT %d\n", panel_remote_enable(line + 14));
    else if (!strcmp(line, "remote pair") || !strcmp(line, "remote close")) {
      bool ok = bsp_display_lock(1000);
      if (ok) {
        ok = panel_gui_remote_pair(!strcmp(line, "remote pair"));
        bsp_display_unlock();
      }
      printf("REMOTE_RESULT %d\n", ok);
#if CONFIG_HEISHA_REMOTE_CONSOLE_EXPORT
    } else if (!strcmp(line, "remote export") && panel_utc_now_ms()) {
      char qr[PANEL_REMOTE_QR];
      if (panel_remote_pair(qr, sizeof(qr)))
        printf("REMOTE_QR %s\n", qr);
      else
        puts("REMOTE_RESULT 0");
      memset(qr, 0, sizeof(qr));
#endif
    } else if (!strncmp(line, "remote remove ", 14)) {
      unsigned n;
      if (sscanf(line + 14, "%u", &n) == 1)
        printf("REMOTE_RESULT %d\n", n > 0 && panel_remote_remove(n - 1));
    } else if (!strcmp(line, "remote disable")) {
      printf("REMOTE_RESULT %d\n", panel_remote_disable());
#if CONFIG_IDF_TARGET_ESP32S3
    } else if (!strcmp(line, "remote stacks")) {
      panel_memory_request_stacks();
      puts("REMOTE_RESULT 1");
#endif
    } else if (!strcmp(line, "remote status")) {
      panel_remote_view_t view;
      panel_remote_view(&view);
      printf(
          "REMOTE_STATUS enabled=%d connected=%d sessions=%u paired=%d%d%d clock=%d inviting=%d\n",
          view.enabled, view.connected, view.sessions, view.paired[0],
          view.paired[1], view.paired[2], panel_utc_now_ms() != 0, view.inviting);
    } else if (!strncmp(line, "remote ", 7)) {
      puts("REMOTE_RESULT 0");
    }
    fflush(stdout);
  }
}
void panel_remote_console_start(void) {
  xTaskCreateWithCaps(console, "local_console", 16384, NULL, 1, NULL,
                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

#endif

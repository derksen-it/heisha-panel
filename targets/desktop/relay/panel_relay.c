#define _POSIX_C_SOURCE 200809L
#include "panel_relay.h"
#include "panel_remote.h"
#include "panel_time.h"
#include <libwebsockets.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static pthread_t worker;
static pthread_mutex_t lifecycle = PTHREAD_MUTEX_INITIALIZER;
static atomic_bool stopping, running;
static bool started, online, failed;
static struct lws *socket_handle;
static struct lws_context *active_context;
static uint8_t input[PANEL_REMOTE_PACKET];
static size_t input_size;

static int callback(struct lws *socket, enum lws_callback_reasons reason,
                    void *user, void *data, size_t size) {
  (void)user;
  switch (reason) {
  case LWS_CALLBACK_CLIENT_ESTABLISHED:
    online = true;
    panel_remote_connected(true);
    fprintf(stderr, "Remote relay connected; encrypted sessions only\n");
    break;
  case LWS_CALLBACK_CLIENT_CONNECTION_ERROR:
    fprintf(stderr, "Remote relay connection failed; HTTP status=%u\n",
            lws_http_client_http_response(socket));
    failed = true;
    online = false;
    socket_handle = NULL;
    break;
  case LWS_CALLBACK_CLIENT_CLOSED:
    failed = true;
    online = false;
    socket_handle = NULL;
    break;
  case LWS_CALLBACK_CLIENT_RECEIVE:
    if (lws_is_first_fragment(socket))
      input_size = 0;
    if (!lws_frame_is_binary(socket) || size > sizeof(input) - input_size) {
      input_size = 0;
      return -1;
    }
    memcpy(input + input_size, data, size);
    input_size += size;
    if (lws_is_final_fragment(socket) &&
        !lws_remaining_packet_payload(socket)) {
      panel_remote_receive(input, input_size);
      input_size = 0;
    }
    break;
  case LWS_CALLBACK_CLIENT_WRITEABLE: {
    uint8_t buffer[LWS_PRE + PANEL_REMOTE_PACKET];
    size_t n = panel_remote_next(buffer + LWS_PRE, PANEL_REMOTE_PACKET);
    if (n && lws_write(socket, buffer + LWS_PRE, n, LWS_WRITE_BINARY) != (int)n)
      return -1;
    if (n)
      fprintf(stderr, "Remote relay TX encrypted frame; bytes=%zu\n", n);
    break;
  }
  default:
    break;
  }
  return 0;
}
static const struct lws_protocols protocols[] = {
    {.name = "hp-secure", .callback = callback, .rx_buffer_size = 1024}, {0}};
static lws_sorted_usec_list_t wake;
static void wakeup(lws_sorted_usec_list_t *timer) { (void)timer; }
static const lws_retry_bo_t idle = {.secs_since_valid_ping = 20,
                                    .secs_since_valid_hangup = 35};
static void *run(void *arg) {
  (void)arg;
  unsigned backoff = 1, random_state = (unsigned)panel_now_ms();
  lws_set_log_level(0, NULL);
  for (;;) {
    char url[324];
    pthread_mutex_lock(&lifecycle);
    bool enabled =
        !atomic_load(&stopping) && panel_remote_endpoint(url, sizeof(url));
    if (!enabled)
      atomic_store(&running, false);
    pthread_mutex_unlock(&lifecycle);
    if (!enabled)
      break;
    struct lws_context_creation_info info = {0};
    info.port = CONTEXT_PORT_NO_LISTEN;
    info.protocols = protocols;
    info.options = LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT;
    info.timeout_secs = 8;
    info.fd_limit_per_thread = 8;
    struct lws_context *context = lws_create_context(&info);
    if (context) {
      pthread_mutex_lock(&lifecycle);
      active_context = context;
      pthread_mutex_unlock(&lifecycle);
      char parsed[324];
      strcpy(parsed, url);
      const char *scheme, *host, *path;
      int port;
      if (lws_parse_uri(parsed, &scheme, &host, &port, &path)) {
        pthread_mutex_lock(&lifecycle);
        active_context = NULL;
        atomic_store(&running, false);
        pthread_mutex_unlock(&lifecycle);
        lws_context_destroy(context);
        break;
      }
      char request[68];
      snprintf(request, sizeof(request), "/%s", path);
      struct lws_client_connect_info connect = {0};
      connect.context = context;
      connect.address = host;
      connect.host = host;
      connect.path = request;
      connect.port = port;
      connect.local_protocol_name = protocols[0].name;
      connect.ssl_connection = LCCSCF_USE_SSL;
      connect.alpn = "http/1.1";
      connect.pwsi = &socket_handle;
      connect.retry_and_idle_policy = &idle;
      failed = online = false;
      input_size = 0;
      if (!lws_client_connect_via_info(&connect))
        failed = true;
      while (!atomic_load(&stopping) && !failed) {
        char current[324];
        if (!panel_remote_endpoint(current, sizeof(current)) ||
            strcmp(current, url))
          break;
        if (online) {
          backoff = 1;
          lws_callback_on_writable(socket_handle);
        }
        lws_sul_schedule(context, 0, &wake, wakeup, 100 * LWS_US_PER_MS);
        if (lws_service(context, 100) < 0)
          break;
      }
      pthread_mutex_lock(&lifecycle);
      active_context = NULL;
      pthread_mutex_unlock(&lifecycle);
      lws_sul_cancel(&wake);
      lws_context_destroy(context);
    }
    panel_remote_connected(false);
    if (atomic_load(&stopping) || !panel_remote_endpoint(url, sizeof(url)))
      continue;
    unsigned delay = backoff * 1000 + rand_r(&random_state) % 501;
    fprintf(stderr, "Remote relay disconnected; retry=%u ms\n", delay);
    uint64_t until = panel_now_ms() + delay;
    while (!atomic_load(&stopping) && panel_now_ms() < until) {
      char current[324];
      if (!panel_remote_endpoint(current, sizeof(current)))
        break;
      struct timespec pause = {.tv_nsec = 100000000};
      nanosleep(&pause, NULL);
    }
    backoff = backoff < 15 ? backoff * 2 : 30;
  }
  panel_remote_connected(false);
  fprintf(stderr, "Remote relay worker stopped\n");
  return NULL;
}
bool panel_remote_platform_start(void) {
  pthread_mutex_lock(&lifecycle);
  if (atomic_load(&running)) {
    pthread_mutex_unlock(&lifecycle);
    return true;
  }
  if (started)
    pthread_join(worker, NULL);
  atomic_store(&stopping, false);
  atomic_store(&running, true);
  int result = pthread_create(&worker, NULL, run, NULL);
  started = result == 0;
  if (result)
    atomic_store(&running, false);
  pthread_mutex_unlock(&lifecycle);
  return !result;
}
void panel_relay_stop(void) {
  pthread_mutex_lock(&lifecycle);
  atomic_store(&stopping, true);
  if (active_context)
    lws_cancel_service(active_context);
  bool join = started;
  pthread_mutex_unlock(&lifecycle);
  if (join)
    pthread_join(worker, NULL);
  pthread_mutex_lock(&lifecycle);
  started = false;
  atomic_store(&running, false);
  pthread_mutex_unlock(&lifecycle);
}

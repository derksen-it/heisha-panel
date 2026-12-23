#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define PANEL_REMOTE_PHONES 3
#define PANEL_REMOTE_PACKET 2112
#define PANEL_REMOTE_QR 768
#define PANEL_REMOTE_SERVER "wss://relay.heishapanel.net"
typedef struct {
  bool enabled, active, connected, paired[PANEL_REMOTE_PHONES],
      pending[PANEL_REMOTE_PHONES];
  unsigned sessions;
  char server[256];
} panel_remote_view_t;
void panel_remote_init(void);
bool panel_remote_enable(const char *server);
bool panel_remote_start_if_needed(void);
bool panel_remote_disable(void);
bool panel_remote_pair(char *qr, size_t capacity);
bool panel_remote_approve(unsigned phone);
bool panel_remote_remove(unsigned phone);
void panel_remote_view(panel_remote_view_t *view);
/* Network worker only: one WSS socket, bounded multiplexed phone sessions. */
bool panel_remote_endpoint(char *url, size_t capacity);
void panel_remote_connected(bool connected);
void panel_remote_receive(const uint8_t *packet, size_t size);
size_t panel_remote_next(uint8_t *packet, size_t capacity);
/* Platform worker runs only during pairing or with approved phones. */
#if CONFIG_HEISHA_REMOTE_CONSOLE
void panel_remote_console_start(void);
#endif
bool panel_remote_platform_start(void);
bool panel_settings_relay_load(char *json, size_t capacity);
bool panel_settings_relay_save(const char *json);

#define _POSIX_C_SOURCE 200809L
#include "panel_relay.h"
#include "panel_remote.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Isolated private storage and readings; actual production transport/manager.
 */
static char saved[1536];
bool panel_settings_relay_load(char *out, size_t cap) {
  if (strlen(saved) >= cap)
    return false;
  strcpy(out, saved);
  return true;
}
bool panel_settings_relay_save(const char *text) {
  if (strlen(text) >= sizeof(saved))
    return false;
  strcpy(saved, text);
  return true;
}
static int room_target = 205;
bool panel_relay_snapshot(uint64_t now, char *out, size_t cap,
                          panel_offer_t *offer, int32_t result) {
  (void)now;
  int n = snprintf(out, cap,
      "{\"type\":\"heisha-panel.cv\",\"version\":1,\"room_target\":%.1f,"
      "\"control_seq\":%u,\"control_result\":%d}",
      room_target / 10.0, offer->sequence, result);
  return n > 0 && (size_t)n < cap;
}
unsigned panel_relay_execute(uint64_t now, const panel_offer_t *offer, unsigned action, int *value) {
  (void)now; (void)offer;
  if (action != REMOTE_ROOM_TARGET || *value != 5) return RELAY_LIMIT;
  room_target += *value;
  *value = room_target;
  return RELAY_OK;
}
bool panel_relay_apply(uint64_t now, const panel_offer_t *offer,
                       unsigned action, int value) {
  (void)now;
  (void)offer;
  if (action != REMOTE_ROOM_TARGET || value != 210)
    return false;
  room_target = value;
  return true;
}
int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  setvbuf(stdout, NULL, _IONBF, 0);
  panel_remote_init();
  if (!panel_remote_enable(argv[1]))
    return 2;
  puts("READY");
  char line[32], qr[PANEL_REMOTE_QR];
  while (fgets(line, sizeof(line), stdin)) {
    if (!strcmp(line, "quit\n"))
      break;
    if (!strcmp(line, "pair\n")) {
      assert(panel_remote_pair(qr, sizeof(qr)));
      puts(qr);
    }
  }
  panel_relay_stop();
  return 0;
}

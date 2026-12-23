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
  if (!saved[0] || strlen(saved) >= cap)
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
bool panel_relay_snapshot(uint64_t now, char *out, size_t cap) {
  (void)now;
  const char *json =
      "{\"type\":\"heisha-panel.cv\",\"version\":1,\"room_target\":20.5}";
  if (strlen(json) >= cap)
    return false;
  strcpy(out, json);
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
    } else if (!strcmp(line, "approve\n")) {
      assert(panel_remote_approve(0));
      puts("APPROVED");
    }
  }
  panel_relay_stop();
  return 0;
}

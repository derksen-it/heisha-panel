#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Wire IDs are also bit positions in the snapshot's controls mask.
enum {
  REMOTE_ROOM_TARGET, REMOTE_TANK_GOAL, REMOTE_CV_POWER, REMOTE_TANK_POWER, REMOTE_POWERFUL, REMOTE_QUIET,
  REMOTE_CURVE_SHIFT, REMOTE_CURVE_AUTO, REMOTE_HEATING_CONTROL, REMOTE_FORCE_DHW, REMOTE_CONTROL_COUNT
};
typedef struct {
  uint32_t sequence, mask;
  uint64_t issued, mqtt_generation;
  bool request_phone_name;
} panel_offer_t;

bool panel_relay_snapshot(uint64_t now, char *out, size_t capacity,
                          panel_offer_t *offer, int32_t result);
bool panel_relay_apply(uint64_t now, const panel_offer_t *offer,
                       unsigned action, int value);

// C2 result codes, shared with the mobile client. For relative actions the
// panel returns the absolute setpoint it actually requested.
enum {
  // Code 1 was used by older firmware. Keep the remaining wire IDs stable.
  RELAY_OK = 0, RELAY_EXPIRED = 2, RELAY_BUSY, RELAY_OFFLINE,
  RELAY_FOLLOWER, RELAY_LIMIT, RELAY_AUTO, RELAY_UNAVAILABLE, RELAY_FAILED, RELAY_OVERFLOW,
  RELAY_UNSUPPORTED = 11
};
unsigned panel_relay_execute(uint64_t now, const panel_offer_t *offer,
                             unsigned action, int *value);

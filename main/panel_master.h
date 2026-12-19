#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    bool master;
    unsigned online_count;
    uint64_t generation;
    char self[33], owner[33];
} panel_master_snapshot_t;

#ifdef PANEL_DESKTOP
/* Process-local startup option. Set before the MQTT worker starts. */
void panel_master_require_solo(void);
#endif
/* One boot identity; reconnecting never creates a new startup claim. */
bool panel_master_init(void);
/* A deliberate broker/mode change is a new join; reconnects are not. */
void panel_master_join(void);
void panel_master_snapshot(panel_master_snapshot_t *snapshot);
bool panel_master_can_heat(void);
/* Network lifecycle: call on the service worker, never the GUI thread. */
void panel_master_tick(const char *host, int port);
void panel_master_stop(void);
/* Presence uses the regular MQTT connection, independent of the CV lease. */
void panel_presence_tick(void);
void panel_presence_reset(void);
void panel_master_receive(const char *topic, const void *payload, size_t length, bool retained);
/* The fixed-ID ownership connection sends CV and autonomous tank commands. */
bool panel_master_queue_cv(const char *topic, const char *payload,
                           uint64_t deadline_ms, uint64_t mqtt_generation);

/* Cancel a queued CV command, including dispatch delayed by a heartbeat. */
void panel_master_cancel_cv(void);

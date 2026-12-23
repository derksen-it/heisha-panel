#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Desktop verified-WSS worker for the shared remote session manager. */
void panel_relay_stop(void);
bool panel_relay_snapshot(uint64_t now_ms, char *output, size_t capacity);

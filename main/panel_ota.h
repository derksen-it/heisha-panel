#pragma once

#include "esp_err.h"

// Starts the background network/update supervisor; does not block the GUI.
esp_err_t panel_ota_start(int nvs_removed);
void panel_ota_gui_heartbeat(void);

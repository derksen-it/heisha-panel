#ifndef PANEL_GUI_H
#define PANEL_GUI_H
#include <stdbool.h>

/* Call after display initialization, with the platform's LVGL lock held. */
void panel_gui_start(void);
bool panel_gui_remote_pair(bool open);

#endif

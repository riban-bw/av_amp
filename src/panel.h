// Front panel: ST7789 display, EC11 encoder and two keys, driving the menu UI.
#pragma once

#include <stdbool.h>

void panel_init(void);    // after audio is running; takes ~300 ms (display reset)
void panel_task(void);    // call from the core-0 loop
bool panel_present(void);

#ifndef DESK_COMPANION_OTA_UI_H
#define DESK_COMPANION_OTA_UI_H

#include "Desk_Companion_graphics_port.h"
#include "desk_companion_ota_port.h"

bool desk_ota_ui_open(const graphics_port_t *graphics);
void desk_ota_ui_progress(desk_ota_progress_stage_t stage, unsigned percent, void *context);
void desk_ota_ui_error(const char *reason);
void desk_ota_ui_close(void);
void desk_ota_ui_boot_result(const graphics_port_t *graphics);

#endif

#pragma once

/* 固件升级 (OTA) dialogs of the settings sheet.
 *
 * A modal on the top layer with three stages:
 *   1. file picker - folders and *.bin files of the SD card (starts in
 *      /sdcard/firmware when that folder exists, else in /sdcard);
 *   2. confirmation - target chip, file and the version inside the image
 *      (ota_service_check_file() rejects a file for the other chip here);
 *   3. progress - bar + percentage while ota_service writes the image; the
 *      panel (or the co-processor + panel) reboots when it is done.
 */

#include <stdbool.h>
#include "lvgl.h"
#include "ota_service.h"

#ifdef __cplusplus
extern "C" {
#endif

void ui_ota_open(ota_target_t target);
void ui_ota_close(void);
bool ui_ota_is_open(void);

#ifdef __cplusplus
}
#endif

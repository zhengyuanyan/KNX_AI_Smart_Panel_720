/*
 * Firmware upgrade (OTA) of the panel and of the ESP32-PICO-D4 co-processor,
 * driven from the 固件升级 card of the settings sheet.
 *
 * Both chips use an A/B partition layout (ota_0 / ota_1 + otadata), so an
 * upgrade never bricks the device: the new image is written to the slot that
 * is not running, that slot becomes the boot partition and the chip reboots;
 * the image then confirms itself (esp_ota_mark_app_valid_cancel_rollback()),
 * and if it never does (or it crashes before) the bootloader rolls back to
 * the previous slot on the next reset.
 *
 *   ESP32-P4 (this chip) : the .bin is read from the SD card and written with
 *                         esp_ota_begin/write/end + esp_ota_set_boot_partition,
 *                         then the panel reboots.
 *   ESP32-PICO-D4 (CP)   : the .bin (the app image, e.g. eh_cp_wifi_bt_audio.bin)
 *                         is streamed over the ESP-Hosted SDIO link with the CP
 *                         OTA RPC (esp_hosted_cp_ota_begin/write/end/activate);
 *                         the co-processor switches its own boot partition and
 *                         reboots, the panel reboots as well to bring the link
 *                         up cleanly.
 *
 * The worker task runs from a PSRAM stack (like the LVGL / KNX tasks): it only
 * reads the SD card and streams over SDIO. The panel image is handed to a
 * small internal-RAM helper task for the esp_ota_*() calls, because writing the
 * internal flash disables the cache and with it the whole PSRAM.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    OTA_TARGET_P4 = 0,   /* the panel itself (ESP32-P4) */
    OTA_TARGET_PICO = 1, /* the ESP32-PICO-D4 co-processor */
} ota_target_t;

typedef enum {
    OTA_STATE_IDLE = 0,
    OTA_STATE_WRITING,
    OTA_STATE_DONE,   /* written and activated; the chip reboots in a moment */
    OTA_STATE_FAILED, /* see ota_service_message() */
} ota_state_t;

/* Validates a firmware file on the SD card before anything is written: it must
 * be an ESP app image for the requested target (chip id and app descriptor
 * project name are checked). On success `version` receives the app version
 * string of the file (may be ""). Returns ESP_ERR_INVALID_ARG for a file of the
 * other target, ESP_ERR_NOT_FOUND when it cannot be opened, ESP_ERR_INVALID_SIZE
 * / ESP_FAIL for anything that is not a valid image. */
esp_err_t ota_service_check_file(ota_target_t target, const char *path, char *version, size_t version_len);

/* Starts the upgrade from `path` (SD card) in the background. Returns
 * ESP_ERR_INVALID_STATE while another upgrade is running. */
esp_err_t ota_service_start(ota_target_t target, const char *path);

ota_state_t ota_service_state(void);
ota_target_t ota_service_target(void);
/* 0..100 while writing. */
int ota_service_percent(void);
/* Human readable state / failure reason (Chinese), never NULL. */
const char *ota_service_message(void);
bool ota_service_busy(void);

/* Boot: logs the running partition and confirms the image (A/B rollback). */
void ota_service_confirm_boot(void);

/* Running partition label ("ota_0" / "ota_1"), "" when unknown. */
const char *ota_service_running_partition(void);

#ifdef __cplusplus
}
#endif

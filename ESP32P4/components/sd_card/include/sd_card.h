/*
 * SD card slot of the ESP32-P4 panel (SDMMC slot 0, 4 bit).
 *
 * Wiring (Kconfig, components/sd_card/Kconfig.projbuild):
 *   SD CLK  = GPIO43, SD CMD = GPIO44, SD DAT0..DAT3 = GPIO39..GPIO42
 *   (the native SDMMC slot 0 pins of the P4; slot 1 is the ESP-Hosted SDIO
 *   link to the ESP32-PICO-D4 co-processor)
 *   CD (card detect, low when a card is inserted) = GPIO45
 *   VDD: LDO_VO4 -> VDD_IO_5 (pin 85), card switched by the MOSFET on GPIO46
 *   (low = powered)
 *
 * The card is mounted as a FAT filesystem at SD_CARD_MOUNT_POINT ("/sdcard").
 * Mounting is driven by the caller: sd_card_is_present() tells whether a card
 * is in the slot, sd_card_mount() brings the power rail up and mounts it and
 * sd_card_unmount() releases it again (safe to call when not mounted).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SD_CARD_MOUNT_POINT "/sdcard"

/* Configures the power enable and card detect GPIOs. */
esp_err_t sd_card_init(void);

/* True while a card is in the slot (card detect GPIO). */
bool sd_card_is_present(void);
bool sd_card_is_mounted(void);

/* Powers the card, initialises it and mounts the FAT filesystem. Failing
 * attempts are spaced out (SD_CARD_RETRY_MS) and capped (SD_CARD_MAX_ATTEMPTS)
 * per insertion, so the socket is not power cycled forever. */
esp_err_t sd_card_mount(void);
void sd_card_unmount(void);

/* Allows the next sd_card_mount() attempt again after the cap was reached
 * (the user asked for it, e.g. by tapping 文件夹). */
void sd_card_retry_reset(void);

/* Erases the card and writes a fresh FAT filesystem with the official
 * esp_vfs_fat_sdcard_format() (it unmounts the volume, formats and mounts it
 * back); a card whose FAT is too damaged to mount is mounted once with
 * format_if_mount_failed set instead, which is the official repair flow of
 * esp_vfs_fat_sdmmc_mount(). Blocks the caller for as long as the card needs
 * (tens of seconds for a large card), so it must run from a worker task, not
 * from the UI. */
esp_err_t sd_card_format(void);

/* Capacity of the mounted card from esp_vfs_fat_info() (0 when not mounted). */
uint32_t sd_card_size_mb(void);
uint32_t sd_card_free_mb(void);

#ifdef __cplusplus
}
#endif

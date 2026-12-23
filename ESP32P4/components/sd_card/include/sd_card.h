/*
 * SD card slot of the ESP32-P4 panel (SPI mode).
 *
 * Wiring (Kconfig, components/sd_card/Kconfig.projbuild):
 *   SD CMD (DI)  = GPIO44 -> SPI MOSI
 *   SD DAT0 (DO) = GPIO39 -> SPI MISO
 *   SD CLK       = GPIO43 -> SPI SCLK
 *   SD DAT3      = GPIO42 -> SPI CS
 *   CD (card detect, low when a card is inserted) = GPIO45
 *   power enable = GPIO46
 *
 * SPI and not SDMMC: the P4 SDMMC host controller has one clock divider for
 * both slots and slot 1 is the ESP-Hosted SDIO link to the co-processor, so
 * the card would knock out Wi-Fi / Bluetooth (see sd_card.c).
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

/* Erases the card and writes a fresh FAT32 filesystem (partition table + one
 * volume, two FATs), then mounts it. Writes exactly the same blocks FatFs's
 * f_mkfs() produces, nothing else - normal operation stays read-only. Blocks
 * for as long as the card needs (tens of seconds for a large card), so it must
 * run from a worker task, not from the UI. */
esp_err_t sd_card_format(void);

/* FatFS capacity of the mounted card (0 when not mounted). */
uint32_t sd_card_size_mb(void);
uint32_t sd_card_free_mb(void);

#ifdef __cplusplus
}
#endif

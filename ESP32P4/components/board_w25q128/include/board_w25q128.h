#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_flash.h"

#ifdef __cplusplus
extern "C" {
#endif

/* External W25Q128 SPI NOR flash (16 MB, 128 Mbit) used for the font files and
 * the audio assets. The driver reads the JEDEC ID and the capacity from the
 * chip, so a W25Q64 (8 MB) of the previous board revision also works.
 *
 * Wiring (W25Q128 pin -> ESP32-P4 GPIO, same footprint as the W25Q64):
 *   pin 1 /CS   -> GPIO7  (external 10K pull-up)
 *   pin 2 DO    -> GPIO10 (MISO)
 *   pin 3 /WP   -> GPIO11 (driven high, single-SPI mode)
 *   pin 5 DI    -> GPIO8  (MOSI)
 *   pin 6 CLK   -> GPIO9  (SCLK)
 *   pin 7 /HOLD -> GPIO6  (driven high, single-SPI mode)
 */
esp_err_t board_w25q128_init(void);
bool board_w25q128_is_ready(void);
esp_flash_t *board_w25q128_flash(void);
uint32_t board_w25q128_size(void);

#ifdef __cplusplus
}
#endif

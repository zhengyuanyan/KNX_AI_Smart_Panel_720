#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_flash.h"

#ifdef __cplusplus
extern "C" {
#endif

/* External W25Q64 SPI NOR flash (8 MB) used for the font files.
 *
 * Wiring (W25Q64 pin -> ESP32-P4 GPIO):
 *   pin 1 /CS   -> GPIO7  (external 10K pull-up)
 *   pin 2 DO    -> GPIO10 (MISO)
 *   pin 3 /WP   -> GPIO11 (driven high, single-SPI mode)
 *   pin 5 DI    -> GPIO8  (MOSI)
 *   pin 6 CLK   -> GPIO9  (SCLK)
 *   pin 7 /HOLD -> GPIO6  (driven high, single-SPI mode)
 */
esp_err_t board_w25q64_init(void);
bool board_w25q64_is_ready(void);
esp_flash_t *board_w25q64_flash(void);
uint32_t board_w25q64_size(void);

#ifdef __cplusplus
}
#endif

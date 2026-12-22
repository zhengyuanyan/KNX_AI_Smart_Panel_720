#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_mipi_dsi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BOARD_FL7702NI_WIDTH  720
#define BOARD_FL7702NI_HEIGHT 720

typedef struct {
    esp_lcd_panel_handle_t panel;
    esp_lcd_panel_io_handle_t io;
    esp_lcd_dsi_bus_handle_t dsi_bus;
    uint16_t width;
    uint16_t height;
} board_fl7702ni_t;

esp_err_t board_fl7702ni_init(board_fl7702ni_t *board);
esp_err_t board_fl7702ni_power_set(bool on);
esp_err_t board_fl7702ni_backlight_set(uint8_t percent);
esp_err_t board_fl7702ni_backlight_on(bool on);

#ifdef __cplusplus
}
#endif

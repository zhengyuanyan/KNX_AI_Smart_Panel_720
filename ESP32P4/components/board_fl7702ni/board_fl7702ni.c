#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "board_fl7702ni.h"
#include "fl7702ni_init_cmds.h"

static const char *TAG = "board_fl7702ni";

#define FL7702NI_LDO_CHAN       3
#define FL7702NI_LDO_VOLTAGE_MV 2500
#define FL7702NI_DSI_DATA_LANES 2 /* ESP32-P4 MIPI DSI supports up to 2 data lanes */

#define FL7702NI_HSYNC_PULSE_WIDTH 60
#define FL7702NI_HSYNC_BACK_PORCH  120
#define FL7702NI_HSYNC_FRONT_PORCH 106
#define FL7702NI_VSYNC_PULSE_WIDTH 4
#define FL7702NI_VSYNC_BACK_PORCH  20
#define FL7702NI_VSYNC_FRONT_PORCH 20

static esp_ldo_channel_handle_t s_ldo_chan;
static bool s_backlight_pwm_ready;
static bool s_backlight_on;

static esp_err_t backlight_pwm_init(void)
{
#if CONFIG_BOARD_LCD_BL_GPIO >= 0
    ledc_timer_config_t timer_cfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = CONFIG_BOARD_LCD_BL_PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer_cfg), TAG, "configure backlight timer failed");

    ledc_channel_config_t channel_cfg = {
        .gpio_num = CONFIG_BOARD_LCD_BL_GPIO,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel_cfg), TAG, "configure backlight channel failed");
    s_backlight_pwm_ready = true;
#else
    s_backlight_pwm_ready = false;
#endif
    return ESP_OK;
}

esp_err_t board_fl7702ni_backlight_set(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
#if CONFIG_BOARD_LCD_BL_GPIO >= 0
    if (!s_backlight_pwm_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t duty = (uint32_t)percent * 1023U / 100U;
#if CONFIG_BOARD_LCD_BL_ON_LEVEL == 0
    duty = 1023U - duty;
#endif
    ESP_RETURN_ON_ERROR(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty), TAG, "set backlight duty failed");
    ESP_RETURN_ON_ERROR(ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0), TAG, "update backlight duty failed");
    s_backlight_on = (percent > 0);
    return ESP_OK;
#else
    s_backlight_on = (percent > 0);
    return ESP_OK;
#endif
}

esp_err_t board_fl7702ni_backlight_on(bool on)
{
    return board_fl7702ni_backlight_set(on ? 100 : 0);
}

static esp_err_t lcd_power_init(void)
{
#if CONFIG_BOARD_LCD_PWR_GPIO >= 0
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_BOARD_LCD_PWR_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io), TAG, "configure LCD power GPIO failed");
    ESP_RETURN_ON_ERROR(board_fl7702ni_power_set(false), TAG, "turn off LCD power failed");
    vTaskDelay(pdMS_TO_TICKS(10));
    return board_fl7702ni_power_set(true);
#else
    return ESP_OK;
#endif
}

esp_err_t board_fl7702ni_power_set(bool on)
{
#if CONFIG_BOARD_LCD_PWR_GPIO >= 0
    int level = on ? CONFIG_BOARD_LCD_PWR_ON_LEVEL : !CONFIG_BOARD_LCD_PWR_ON_LEVEL;
    return gpio_set_level(CONFIG_BOARD_LCD_PWR_GPIO, level);
#else
    (void)on;
    return ESP_OK;
#endif
}

static esp_err_t lcd_reset(void)
{
#if CONFIG_BOARD_LCD_RST_GPIO >= 0
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_BOARD_LCD_RST_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io), TAG, "configure LCD reset GPIO failed");
    gpio_set_level(CONFIG_BOARD_LCD_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(CONFIG_BOARD_LCD_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(CONFIG_BOARD_LCD_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(120));
#else
    vTaskDelay(pdMS_TO_TICKS(10));
#endif
    return ESP_OK;
}

static esp_err_t fl7702ni_send_init_sequence(esp_lcd_panel_io_handle_t io)
{
    const uint8_t *params = fl7702ni_init_params_data();
    for (size_t i = 0; i < fl7702ni_init_cmds_count; i++) {
        const fl7702ni_init_cmd_t *cmd = &fl7702ni_init_cmds[i];
        const uint8_t *cmd_params = cmd->param_len ? (params + cmd->params_offset) : NULL;
        esp_err_t err = esp_lcd_panel_io_tx_param(io, cmd->cmd, cmd_params, cmd->param_len);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "init command 0x%02X failed: %s", cmd->cmd, esp_err_to_name(err));
            return err;
        }
        if (cmd->delay_ms) {
            vTaskDelay(pdMS_TO_TICKS(cmd->delay_ms));
        }
    }
    return ESP_OK;
}

esp_err_t board_fl7702ni_init(board_fl7702ni_t *board)
{
    ESP_RETURN_ON_FALSE(board != NULL, ESP_ERR_INVALID_ARG, TAG, "board is NULL");
    memset(board, 0, sizeof(*board));

    if (s_ldo_chan == NULL) {
        esp_ldo_channel_config_t ldo_cfg = {
            .chan_id = FL7702NI_LDO_CHAN,
            .voltage_mv = FL7702NI_LDO_VOLTAGE_MV,
        };
        ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &s_ldo_chan), TAG, "acquire MIPI DSI PHY LDO failed");
    }

    ESP_RETURN_ON_ERROR(lcd_power_init(), TAG, "init LCD power failed");
    vTaskDelay(pdMS_TO_TICKS(20));

    ESP_RETURN_ON_ERROR(backlight_pwm_init(), TAG, "init backlight failed");
    ESP_RETURN_ON_ERROR(board_fl7702ni_backlight_set(0), TAG, "turn off backlight failed");
    ESP_RETURN_ON_ERROR(lcd_reset(), TAG, "reset LCD failed");

    esp_lcd_dsi_bus_config_t bus_cfg = {
        .bus_id = 0,
        .num_data_lanes = FL7702NI_DSI_DATA_LANES,
        .phy_clk_src = MIPI_DSI_PHY_PLLREF_CLK_SRC_DEFAULT,
        .lane_bit_rate_mbps = CONFIG_BOARD_DSI_LANE_BITRATE_MBPS,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_cfg, &board->dsi_bus), TAG, "create DSI bus failed");

    esp_lcd_dbi_io_config_t dbi_cfg = {
        .virtual_channel = 0,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_dbi(board->dsi_bus, &dbi_cfg, &board->io), TAG, "create DBI IO failed");

    esp_lcd_dpi_panel_config_t dpi_cfg = {
        .virtual_channel = 0,
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_DEFAULT,
        .dpi_clock_freq_mhz = CONFIG_BOARD_DPI_CLK_MHZ,
        .in_color_format = LCD_COLOR_FMT_RGB888,
        .out_color_format = LCD_COLOR_FMT_RGB888,
        .num_fbs = 1,
        .video_burst_type = MIPI_DSI_VIDEO_BURST_WITH_SYNC_PULSES,
        .video_timing = {
            .h_size = BOARD_FL7702NI_WIDTH,
            .v_size = BOARD_FL7702NI_HEIGHT,
            .hsync_back_porch = FL7702NI_HSYNC_BACK_PORCH,
            .hsync_pulse_width = FL7702NI_HSYNC_PULSE_WIDTH,
            .hsync_front_porch = FL7702NI_HSYNC_FRONT_PORCH,
            .vsync_back_porch = FL7702NI_VSYNC_BACK_PORCH,
            .vsync_pulse_width = FL7702NI_VSYNC_PULSE_WIDTH,
            .vsync_front_porch = FL7702NI_VSYNC_FRONT_PORCH,
        },
        .flags = {
            .disable_lp = false,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_dpi(board->dsi_bus, &dpi_cfg, &board->panel), TAG, "create DPI panel failed");

    /* Copy LVGL draw buffers into the DPI frame buffer with the DMA2D engine
     * instead of a CPU memcpy; falls back to CPU copy if unavailable. */
    esp_err_t dma2d_err = esp_lcd_dpi_panel_enable_dma2d(board->panel);
    if (dma2d_err != ESP_OK) {
        ESP_LOGW(TAG, "enable DPI DMA2D copy failed: %s (using CPU copy)", esp_err_to_name(dma2d_err));
    }

    ESP_RETURN_ON_ERROR(fl7702ni_send_init_sequence(board->io), TAG, "send FL7702NI init sequence failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(board->panel), TAG, "start MIPI DPI video mode failed");

    board->width = BOARD_FL7702NI_WIDTH;
    board->height = BOARD_FL7702NI_HEIGHT;
    ESP_LOGI(TAG, "FL7702NI %ux%u RGB888 DSI initialized (DPI %d MHz, lanes=2, %d Mbps)",
             board->width, board->height, CONFIG_BOARD_DPI_CLK_MHZ, CONFIG_BOARD_DSI_LANE_BITRATE_MBPS);
    ESP_LOGI(TAG, "LCD power GPIO=%d active_level=%d, reset GPIO=%d, backlight GPIO=%d",
             CONFIG_BOARD_LCD_PWR_GPIO, CONFIG_BOARD_LCD_PWR_ON_LEVEL,
             CONFIG_BOARD_LCD_RST_GPIO, CONFIG_BOARD_LCD_BL_GPIO);
    return ESP_OK;
}

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "board_touch_ft5x06.h"
#include "board_fl7702ni.h"

static const char *TAG = "board_touch";

/* FT6336U register map, ported from Arduino-FT6336U (aselectroworks) */
#define FT6336U_REG_DEVICE_MODE 0x00
#define FT6336U_REG_TD_STATUS   0x02
#define FT6336U_REG_P1_XH       0x03
#define FT6336U_REG_CHIP_ID     0xA3

#define TOUCH_ADDR              CONFIG_BOARD_TOUCH_ADDR
#define TOUCH_RESET_DELAY_MS    500
#define TOUCH_READ_RETRIES      3
#define TOUCH_RECOVER_POLLS     50
#define TOUCH_SCL_STRETCH_POLLS 2000
#define TOUCH_I2C_HALF_US       ((500000 / CONFIG_BOARD_TOUCH_I2C_FREQ_HZ) > 0 ? \
                                 (500000 / CONFIG_BOARD_TOUCH_I2C_FREQ_HZ) : 1)

static volatile bool s_available;
static portMUX_TYPE s_state_lock = portMUX_INITIALIZER_UNLOCKED;
static board_touch_state_t s_state;
static int16_t s_last_x;
static int16_t s_last_y;

static void touch_transform(int32_t raw_x, int32_t raw_y, int16_t *out_x, int16_t *out_y)
{
    int32_t x = raw_x;
    int32_t y = raw_y;
#if CONFIG_BOARD_TOUCH_SWAP_XY
    int32_t tmp = x;
    x = y;
    y = tmp;
#endif
#if CONFIG_BOARD_TOUCH_MIRROR_X
    x = (BOARD_FL7702NI_WIDTH - 1) - x;
#endif
#if CONFIG_BOARD_TOUCH_MIRROR_Y
    y = (BOARD_FL7702NI_HEIGHT - 1) - y;
#endif
    if (x < 0) {
        x = 0;
    } else if (x >= BOARD_FL7702NI_WIDTH) {
        x = BOARD_FL7702NI_WIDTH - 1;
    }
    if (y < 0) {
        y = 0;
    } else if (y >= BOARD_FL7702NI_HEIGHT) {
        y = BOARD_FL7702NI_HEIGHT - 1;
    }
    *out_x = (int16_t)x;
    *out_y = (int16_t)y;
}

static void touch_set_state(int16_t x, int16_t y, bool pressed, uint8_t points)
{
    portENTER_CRITICAL(&s_state_lock);
    s_state.x = x;
    s_state.y = y;
    s_state.pressed = pressed;
    s_state.points = points;
    portEXIT_CRITICAL(&s_state_lock);
}

/* Software I2C bit-bang, mirrors the Arduino Wire sequence used by Arduino-FT6336U:
 * register write without STOP, delay, repeated START, read, STOP. */
static inline void touch_sda_set(int level)
{
    gpio_set_level(CONFIG_BOARD_TOUCH_I2C_SDA, level);
}

static inline void touch_scl_set(int level)
{
    gpio_set_level(CONFIG_BOARD_TOUCH_I2C_SCL, level);
}

static inline int touch_sda_get(void)
{
    return gpio_get_level(CONFIG_BOARD_TOUCH_I2C_SDA);
}

static inline void touch_i2c_delay(void)
{
    esp_rom_delay_us(TOUCH_I2C_HALF_US);
}

static bool touch_scl_wait_high(void)
{
    for (int i = 0; i < TOUCH_SCL_STRETCH_POLLS; i++) {
        if (gpio_get_level(CONFIG_BOARD_TOUCH_I2C_SCL)) {
            return true;
        }
        esp_rom_delay_us(1);
    }
    return false;
}

static void touch_i2c_start(void)
{
    touch_sda_set(1);
    touch_scl_set(1);
    touch_scl_wait_high();
    touch_i2c_delay();
    touch_sda_set(0);
    touch_i2c_delay();
    touch_scl_set(0);
    touch_i2c_delay();
}

static void touch_i2c_stop(void)
{
    touch_sda_set(0);
    touch_i2c_delay();
    touch_scl_set(1);
    touch_scl_wait_high();
    touch_i2c_delay();
    touch_sda_set(1);
    touch_i2c_delay();
}

static bool touch_i2c_write_byte(uint8_t data)
{
    for (int bit = 7; bit >= 0; bit--) {
        touch_sda_set((data >> bit) & 0x01);
        touch_i2c_delay();
        touch_scl_set(1);
        if (!touch_scl_wait_high()) {
            return false;
        }
        touch_i2c_delay();
        touch_scl_set(0);
        touch_i2c_delay();
    }

    touch_sda_set(1);
    touch_i2c_delay();
    touch_scl_set(1);
    if (!touch_scl_wait_high()) {
        return false;
    }
    touch_i2c_delay();
    bool ack = (touch_sda_get() == 0);
    touch_scl_set(0);
    touch_i2c_delay();
    return ack;
}

static uint8_t touch_i2c_read_byte(bool ack)
{
    uint8_t data = 0;
    touch_sda_set(1);
    for (int bit = 7; bit >= 0; bit--) {
        touch_i2c_delay();
        touch_scl_set(1);
        touch_scl_wait_high();
        touch_i2c_delay();
        data = (uint8_t)((data << 1) | (touch_sda_get() ? 0x01 : 0x00));
        touch_scl_set(0);
        touch_i2c_delay();
    }

    touch_sda_set(ack ? 0 : 1);
    touch_i2c_delay();
    touch_scl_set(1);
    touch_scl_wait_high();
    touch_i2c_delay();
    touch_scl_set(0);
    touch_sda_set(1);
    touch_i2c_delay();
    return data;
}

/* Reads one or more consecutive registers. */
static bool touch_read_regs(uint8_t reg, uint8_t *buf, size_t len)
{
    touch_i2c_start();
    bool ok = touch_i2c_write_byte((uint8_t)(TOUCH_ADDR << 1)) && touch_i2c_write_byte(reg);
    if (ok) {
        vTaskDelay(pdMS_TO_TICKS(CONFIG_BOARD_TOUCH_REG_DELAY_MS));
        touch_i2c_start();
        ok = touch_i2c_write_byte((uint8_t)((TOUCH_ADDR << 1) | 0x01));
        if (ok) {
            for (size_t i = 0; i < len; i++) {
                buf[i] = touch_i2c_read_byte(i + 1 < len);
            }
        }
    }
    touch_i2c_stop();
    return ok;
}

static bool touch_read_reg(uint8_t reg, uint8_t *value)
{
    return touch_read_regs(reg, value, 1);
}

/* Releases a bus stuck by an interrupted slave transaction. */
static void touch_i2c_bus_recover(void)
{
    touch_sda_set(1);
    touch_scl_set(1);
    for (int i = 0; i < 9; i++) {
        touch_i2c_delay();
        touch_scl_set(0);
        touch_i2c_delay();
        touch_scl_set(1);
    }
    touch_i2c_delay();
    touch_i2c_stop();
}

static void touch_hw_reset(void)
{
#if CONFIG_BOARD_TOUCH_RST_GPIO >= 0
    gpio_set_level(CONFIG_BOARD_TOUCH_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(CONFIG_BOARD_TOUCH_RST_GPIO, 1);
#endif
    vTaskDelay(pdMS_TO_TICKS(TOUCH_RESET_DELAY_MS));
}

/* Reads TD_STATUS + first touch point in one burst (regs 0x02..0x06) so each
 * scan only needs a single register-write/read turnaround. */
static bool touch_scan(uint8_t *points, uint8_t *event, uint16_t *raw_x, uint16_t *raw_y)
{
    uint8_t d[5] = {0};
    if (!touch_read_regs(FT6336U_REG_TD_STATUS, d, sizeof(d))) {
        return false;
    }
    *points = d[0] & 0x0F;
    if (*points == 0) {
        *event = 0;
        return true;
    }
    *event = d[1] >> 6;
    *raw_x = (uint16_t)(((d[1] & 0x0F) << 8) | d[2]);
    *raw_y = (uint16_t)(((d[3] & 0x0F) << 8) | d[4]);
    return true;
}

static void touch_poll_task(void *arg)
{
    (void)arg;
    uint32_t error_count = 0;
    while (1) {
        uint8_t points = 0;
        uint8_t event = 0;
        uint16_t raw_x = 0;
        uint16_t raw_y = 0;
        bool ok = false;

        for (int attempt = 0; attempt < TOUCH_READ_RETRIES; attempt++) {
            ok = touch_scan(&points, &event, &raw_x, &raw_y);
            if (ok) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(2));
        }

        if (!ok) {
            error_count++;
            if ((error_count % 25U) == 1U) {
                ESP_LOGW(TAG, "touch read failed (consecutive %u)", (unsigned)error_count);
            }
            touch_set_state(s_last_x, s_last_y, false, 0);
            if (error_count >= TOUCH_RECOVER_POLLS) {
                ESP_LOGW(TAG, "touch controller unresponsive, resetting bus and chip");
                touch_i2c_bus_recover();
                touch_hw_reset();
                uint8_t status = 0;
                if (touch_read_reg(FT6336U_REG_TD_STATUS, &status)) {
                    ESP_LOGI(TAG, "touch controller recovered (TD_STATUS=0x%02X)", status);
                } else {
                    ESP_LOGW(TAG, "touch controller recovery failed");
                }
                error_count = 0;
            }
        } else {
            error_count = 0;
            if (points > 0) {
                int16_t x = 0;
                int16_t y = 0;
                touch_transform((int32_t)raw_x, (int32_t)raw_y, &x, &y);
                bool pressed = (event != 1);
                if (pressed) {
                    s_last_x = x;
                    s_last_y = y;
                }
                touch_set_state(x, y, pressed, points);
            } else {
                touch_set_state(s_last_x, s_last_y, false, 0);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(CONFIG_BOARD_TOUCH_POLL_MS));
    }
}

esp_err_t board_touch_init(void)
{
#if CONFIG_BOARD_TOUCH_RST_GPIO >= 0
    gpio_config_t rst_cfg = {
        .pin_bit_mask = 1ULL << CONFIG_BOARD_TOUCH_RST_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&rst_cfg), TAG, "configure touch reset GPIO failed");
#endif

#if CONFIG_BOARD_TOUCH_INT_GPIO >= 0
    gpio_config_t int_cfg = {
        .pin_bit_mask = 1ULL << CONFIG_BOARD_TOUCH_INT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&int_cfg), TAG, "configure touch INT GPIO failed");
#endif

    gpio_config_t bus_cfg = {
        .pin_bit_mask = (1ULL << CONFIG_BOARD_TOUCH_I2C_SDA) | (1ULL << CONFIG_BOARD_TOUCH_I2C_SCL),
        .mode = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&bus_cfg), TAG, "configure touch I2C GPIO failed");
    touch_sda_set(1);
    touch_scl_set(1);
    vTaskDelay(pdMS_TO_TICKS(1));
    if (!touch_sda_get() || !gpio_get_level(CONFIG_BOARD_TOUCH_I2C_SCL)) {
        ESP_LOGW(TAG, "touch I2C bus not idle high (SDA=%d SCL=%d)",
                 touch_sda_get(), gpio_get_level(CONFIG_BOARD_TOUCH_I2C_SCL));
    }

    touch_hw_reset();

    uint8_t chip_id = 0;
    if (touch_read_reg(FT6336U_REG_CHIP_ID, &chip_id)) {
        ESP_LOGI(TAG, "FT6336U chip ID (0x%02X) = 0x%02X", FT6336U_REG_CHIP_ID, chip_id);
    } else {
        ESP_LOGW(TAG, "FT6336U no response at 0x%02X", CONFIG_BOARD_TOUCH_ADDR);
    }

    s_last_x = BOARD_FL7702NI_WIDTH / 2;
    s_last_y = BOARD_FL7702NI_HEIGHT / 2;
    touch_set_state(s_last_x, s_last_y, false, 0);
    s_available = true;

    BaseType_t ok = xTaskCreate(touch_poll_task, "touch_poll", 2048, NULL, 5, NULL);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "FT6336U touch initialized at 0x%02X, soft I2C %d Hz (SDA=%d SCL=%d INT=%d RST=%d)",
             CONFIG_BOARD_TOUCH_ADDR, CONFIG_BOARD_TOUCH_I2C_FREQ_HZ, CONFIG_BOARD_TOUCH_I2C_SDA,
             CONFIG_BOARD_TOUCH_I2C_SCL, CONFIG_BOARD_TOUCH_INT_GPIO, CONFIG_BOARD_TOUCH_RST_GPIO);
    return ESP_OK;
}

bool board_touch_is_available(void)
{
    return s_available;
}

void board_touch_get_state(board_touch_state_t *state)
{
    if (state == NULL) {
        return;
    }
    portENTER_CRITICAL(&s_state_lock);
    *state = s_state;
    portEXIT_CRITICAL(&s_state_lock);
}

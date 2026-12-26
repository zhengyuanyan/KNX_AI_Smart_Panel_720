/* DRV2605 vibration driver, see haptic.h. */
#include <cstdint>
#include <system_error>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "drv2605.hpp"

#include "board_es8389.h"
#include "haptic.h"

static const char *TAG = "haptic";

#define NVS_NS         "panel"
#define NVS_KEY_ON     "haptic_on"
#define NVS_KEY_INT    "haptic_int"
#define NVS_KEY_EFF    "haptic_eff"
#define NVS_KEY_MOTOR  "haptic_motor"
#define NVS_STACK      2048 /* internal RAM */
#define SAVE_DELAY_MS  400
#define NOTIFY_SAVE    0x01
#define I2C_TIMEOUT_MS 100
#define EN_SETTLE_MS   10

#define REG_STATUS 0x00

typedef struct {
    uint8_t id; /* waveform number of the DRV2605 ROM library */
    const char *name;
} haptic_effect_t;

/* The ROM library has 123 waveforms; these are the ones that feel different
 * from each other on a phone-sized actuator. The same numbers exist in the ERM
 * and in the LRA library, so the list does not change with the 振动电机. */
static const haptic_effect_t s_effects[] = {
    {1, "强烈点击"},  {4, "清脆点击"},   {7, "柔和碰撞"},  {10, "双击"},
    {12, "三击"},     {13, "柔和蜂鸣"},  {14, "强烈蜂鸣"}, {15, "短提醒"},
    {16, "长提醒"},   {24, "尖锐轻点"},  {47, "蜂鸣"},     {52, "强脉冲"},
    {58, "过渡点击"}, {64, "过渡低鸣"},  {118, "长蜂鸣"},  {119, "平滑轻鸣"},
};

static const char *s_motor_names[] = {"偏心转子（ECM）", "线性马达（LRA）"};

static bool s_inited;
static bool s_ready;
static bool s_enabled = true;
static uint8_t s_intensity = CONFIG_HAPTIC_DEFAULT_INTENSITY;
static int s_effect;
static haptic_motor_t s_motor = HAPTIC_MOTOR_ECM;
static i2c_master_dev_handle_t s_dev;
static TaskHandle_t s_nvs_task;

/* ---------------- DRV2605 over the shared codec bus ---------------- */

static bool i2c_write(uint8_t address, const uint8_t *data, size_t len)
{
    (void)address;
    if (s_dev == NULL) {
        return false;
    }
    return i2c_master_transmit(s_dev, data, len, I2C_TIMEOUT_MS) == ESP_OK;
}

static bool i2c_read_register(uint8_t address, uint8_t reg, uint8_t *data, size_t len)
{
    (void)address;
    if (s_dev == NULL) {
        return false;
    }
    return i2c_master_transmit_receive(s_dev, &reg, 1, data, len, I2C_TIMEOUT_MS) == ESP_OK;
}

/* espp::Drv2605 keeps the motor type, the waveform library and the two drive
 * registers (RATEDV / CLAMPV, where the 振动强度 ends up) behind its protected
 * interface, so the panel drives it through this thin subclass. */
class HapticDrv : public espp::Drv2605 {
public:
    using espp::Drv2605::Drv2605;

    bool use_library(bool lra, std::error_code &ec)
    {
        return select_library(lra ? Library::LRA : Library::ERM_0, ec);
    }

    bool use_waveform(uint8_t id, std::error_code &ec)
    {
        return set_waveform(0, static_cast<Waveform>(id), ec) && set_waveform(1, Waveform::END, ec);
    }

    /* Open loop for an ECM so the amplitude follows OD_CLAMP; the LRA runs
     * closed loop on RATEDV, which is what keeps it at resonance. */
    bool use_open_loop(bool open, std::error_code &ec)
    {
        if (open) {
            set_bits_in_register((uint8_t)Register::CONTROL3, 0x20, ec);
        } else {
            clear_bits_in_register((uint8_t)Register::CONTROL3, 0x20, ec);
        }
        return !ec;
    }

    bool set_drive(uint8_t value, std::error_code &ec)
    {
        write_u8_to_register((uint8_t)Register::RATEDV, value, ec);
        if (ec) {
            return false;
        }
        write_u8_to_register((uint8_t)Register::CLAMPV, value, ec);
        return !ec;
    }

    bool busy(std::error_code &ec)
    {
        return (read_u8_from_register((uint8_t)Register::START, ec) & 0x01) != 0;
    }
};

static HapticDrv *s_drv;

/* ---------------- NVS ---------------- */

static void save_now(void)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NS, NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    nvs_set_u8(handle, NVS_KEY_ON, s_enabled ? 1 : 0);
    nvs_set_u8(handle, NVS_KEY_INT, s_intensity);
    nvs_set_u8(handle, NVS_KEY_EFF, (uint8_t)s_effect);
    nvs_set_u8(handle, NVS_KEY_MOTOR, (uint8_t)s_motor);
    nvs_commit(handle);
    nvs_close(handle);
}

static void nvs_task(void *arg)
{
    (void)arg;
    for (;;) {
        xTaskNotifyWait(0, NOTIFY_SAVE, NULL, portMAX_DELAY);
        /* The strength slider writes on every step: let it settle first and
         * swallow the notifications that arrived meanwhile. */
        vTaskDelay(pdMS_TO_TICKS(SAVE_DELAY_MS));
        xTaskNotifyWait(0, NOTIFY_SAVE, NULL, 0);
        save_now();
    }
}

static void save_async(void)
{
    if (s_nvs_task != NULL) {
        xTaskNotify(s_nvs_task, NOTIFY_SAVE, eSetBits);
    }
}

static void load_settings(void)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NS, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    uint8_t value = 0;
    if (nvs_get_u8(handle, NVS_KEY_ON, &value) == ESP_OK) {
        s_enabled = value != 0;
    }
    if (nvs_get_u8(handle, NVS_KEY_INT, &value) == ESP_OK && value <= 100) {
        s_intensity = value;
    }
    if (nvs_get_u8(handle, NVS_KEY_EFF, &value) == ESP_OK && value < haptic_effect_count()) {
        s_effect = value;
    }
    if (nvs_get_u8(handle, NVS_KEY_MOTOR, &value) == ESP_OK && value <= HAPTIC_MOTOR_LRA) {
        s_motor = (haptic_motor_t)value;
    }
    nvs_close(handle);
}

/* ---------------- driver ---------------- */

static void en_set(bool on)
{
    if (CONFIG_HAPTIC_DRV2605_EN_GPIO < 0) {
        return;
    }
    bool high = on ? (CONFIG_HAPTIC_DRV2605_EN_LEVEL != 0) : (CONFIG_HAPTIC_DRV2605_EN_LEVEL == 0);
    gpio_set_level((gpio_num_t)CONFIG_HAPTIC_DRV2605_EN_GPIO, high ? 1 : 0);
}

static void drv_destroy(void)
{
    if (s_drv != NULL) {
        delete s_drv;
        s_drv = NULL;
    }
    s_ready = false;
}

static uint8_t drive_level(void)
{
    uint32_t level = (uint32_t)s_intensity * CONFIG_HAPTIC_DRIVE_MAX / 100;
    return level > 255 ? 255 : (uint8_t)level;
}

/* (Re)creates the espp driver: espp::Drv2605 initializes the chip from its
 * constructor (standby off, internal trigger, motor type), the rest of the
 * configuration is applied right after. */
static void drv_create(void)
{
    drv_destroy();
    if (s_dev == NULL) {
        return;
    }
    std::error_code ec;
    uint8_t status = 0;
    if (!i2c_read_register(CONFIG_HAPTIC_DRV2605_I2C_ADDR, REG_STATUS, &status, 1)) {
        ESP_LOGW(TAG, "no DRV2605 at 0x%02X: vibration unavailable", CONFIG_HAPTIC_DRV2605_I2C_ADDR);
        return;
    }
    uint8_t id = (status >> 5) & 0x07;
    if (id != 3 && id != 7) {
        ESP_LOGW(TAG, "unexpected DRV2605 STATUS 0x%02X (device id %u): vibration unavailable", status,
                 (unsigned)id);
        return;
    }

    const bool lra = s_motor == HAPTIC_MOTOR_LRA;
    espp::Drv2605::Config cfg;
    cfg.device_address = CONFIG_HAPTIC_DRV2605_I2C_ADDR;
    cfg.write = i2c_write;
    cfg.read_register = i2c_read_register;
    cfg.motor_type = lra ? espp::Drv2605::MotorType::LRA : espp::Drv2605::MotorType::ERM;
    cfg.auto_init = true;
    cfg.log_level = espp::Logger::Verbosity::WARN;
    s_drv = new HapticDrv(cfg);
    if (s_drv == NULL) {
        return;
    }

    s_drv->use_library(lra, ec);
    s_drv->use_open_loop(!lra, ec);
    s_drv->set_drive(drive_level(), ec);
    s_drv->use_waveform(s_effects[s_effect].id, ec);
    if (ec) {
        ESP_LOGW(TAG, "DRV2605 configuration failed: %s", ec.message().c_str());
        drv_destroy();
        return;
    }
    s_ready = true;
    ESP_LOGI(TAG, "DRV2605 ready: %s, effect %d (%s), strength %u%% (drive %u/%d)", s_motor_names[s_motor],
             s_effect, s_effects[s_effect].name, (unsigned)s_intensity, (unsigned)drive_level(),
             CONFIG_HAPTIC_DRIVE_MAX);
}

esp_err_t haptic_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    load_settings();

    if (CONFIG_HAPTIC_DRV2605_EN_GPIO >= 0) {
        gpio_config_t io = {};
        io.pin_bit_mask = 1ULL << CONFIG_HAPTIC_DRV2605_EN_GPIO;
        io.mode = GPIO_MODE_OUTPUT;
        io.pull_up_en = GPIO_PULLUP_DISABLE;
        io.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io.intr_type = GPIO_INTR_DISABLE;
        gpio_config(&io);
        en_set(false);
    }

    i2c_master_bus_handle_t bus = board_es8389_i2c_bus();
    if (bus == NULL) {
        ESP_LOGE(TAG, "no codec I2C bus: vibration unavailable");
        return ESP_ERR_INVALID_STATE;
    }
    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = CONFIG_HAPTIC_DRV2605_I2C_ADDR;
    dev_cfg.scl_speed_hz = CONFIG_HAPTIC_DRV2605_I2C_SPEED_KHZ * 1000;
    esp_err_t err = i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "DRV2605 I2C device: %s", esp_err_to_name(err));
        s_dev = NULL;
        return err;
    }

    if (xTaskCreate(nvs_task, "haptic_nvs", NVS_STACK, NULL, 3, &s_nvs_task) != pdPASS) {
        ESP_LOGW(TAG, "NVS task creation failed: the vibration settings will not persist");
        s_nvs_task = NULL;
    }

    s_inited = true;
    if (s_enabled) {
        en_set(true);
        vTaskDelay(pdMS_TO_TICKS(EN_SETTLE_MS));
        drv_create();
    } else {
        ESP_LOGI(TAG, "vibration disabled (DRV2605 powered down)");
    }
    return ESP_OK;
}

bool haptic_is_ready(void)
{
    return s_ready;
}

bool haptic_enabled(void)
{
    return s_enabled;
}

void haptic_set_enabled(bool on)
{
    if (s_enabled == on) {
        return;
    }
    s_enabled = on;
    if (on) {
        en_set(true);
        vTaskDelay(pdMS_TO_TICKS(EN_SETTLE_MS));
        drv_create();
    } else {
        drv_destroy();
        en_set(false);
    }
    save_async();
}

uint8_t haptic_intensity(void)
{
    return s_intensity;
}

void haptic_set_intensity(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    if (s_intensity == percent) {
        return;
    }
    s_intensity = percent;
    if (s_drv != NULL) {
        std::error_code ec;
        s_drv->set_drive(drive_level(), ec);
    }
    save_async();
}

haptic_motor_t haptic_motor(void)
{
    return s_motor;
}

void haptic_set_motor(haptic_motor_t motor)
{
    if (motor != HAPTIC_MOTOR_ECM && motor != HAPTIC_MOTOR_LRA) {
        return;
    }
    if (s_motor == motor) {
        return;
    }
    s_motor = motor;
    if (s_enabled) {
        drv_create();
    }
    save_async();
}

const char *haptic_motor_name(haptic_motor_t motor)
{
    if (motor != HAPTIC_MOTOR_ECM && motor != HAPTIC_MOTOR_LRA) {
        return "";
    }
    return s_motor_names[motor];
}

int haptic_effect_count(void)
{
    return (int)(sizeof(s_effects) / sizeof(s_effects[0]));
}

const char *haptic_effect_name(int index)
{
    if (index < 0 || index >= haptic_effect_count()) {
        return "";
    }
    return s_effects[index].name;
}

int haptic_effect_index(void)
{
    return s_effect;
}

void haptic_set_effect(int index)
{
    if (index < 0 || index >= haptic_effect_count() || index == s_effect) {
        return;
    }
    s_effect = index;
    if (s_drv != NULL) {
        std::error_code ec;
        s_drv->use_waveform(s_effects[s_effect].id, ec);
    }
    save_async();
}

void haptic_play(void)
{
    if (!s_inited || !s_enabled || s_drv == NULL || s_intensity == 0) {
        return;
    }
    std::error_code ec;
    if (s_drv->busy(ec)) {
        return;
    }
    s_drv->start(ec);
}


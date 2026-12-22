/* KNX service implementation on top of the vendored OpenKNX/knx V2.4.0 stack
 * (Bau07B0 = TP1 device) and the OpenKNX/tpuart 1.1.0 TPUart driver.
 *
 * The stack owns the bus, the ETS device programming and the group object
 * table. This file exposes a small C API (knx_service.h) and binds
 * application fields to KNX group objects (KO) with the application level
 * DPT codec from knx_dpt.c.
 *
 * All heavy KNX stack work (facade construction, readMemory(), start(),
 * loop()) runs in the dedicated "knx_stack" task with a 8 KB stack, because
 * the stack uses deep call chains with sizeable stack buffers and app_main
 * only has the default (3.5 KB) task stack. The stack of that task lives in
 * PSRAM (see knx_service_start): all flash access it needs (the ETS memory
 * image on LittleFS) is done by EspIdfPlatform through a helper task with an
 * internal RAM stack, because PSRAM cannot be accessed while the flash cache
 * is disabled. */

#include <cstdio>
#include <cstring>

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "sdkconfig.h"

#include "knx.h" /* KnxFacade + esp_idf_platform.h (ESP_PLATFORM branch) */
#include "esp_idf_platform.h"
#include "tpuart_espidf.h"

#include "knx_dpt.h"
#include "knx_service.h"

static const char *TAG = "knx_service";

/* Device identity, matching the OpenKNXproducer project KNX_Smart_Panel_720.xml
 * (ApplicationProgram Id="M-00FA_A-AD04-04-0000"). */
#define KNX_DEVICE_MANUFACTURER_ID 0x00FA
#define KNX_DEVICE_OPENKNX_ID 0xAD
#define KNX_DEVICE_APP_NUMBER 0x04
#define KNX_DEVICE_APP_VERSION 0x04
#define KNX_DEVICE_VERSION 0x0040 /* PID_VERSION: 5 bit revision, 5 bit major, 6 bit minor */
#define KNX_DEVICE_ORDER_NUMBER "KNX_Smart_Panel_720"

#define KNX_TASK_PERIOD_MS 1
#define KNX_TASK_STACK_SIZE 8192

namespace {

struct GoBinding {
    uint16_t ko;
    bool used;
    bool dpt_valid;
    knx_dpt_t dpt;
    knx_service_go_cb_t on_update;
    void *user_data;
};

/* The application binds a few dozen objects out of the up to 2048 objects of
 * the ETS application, so the bindings are kept as a compact list instead of
 * an array indexed by KO number. */
GoBinding s_bindings[KNX_KO_BINDINGS_MAX];
int s_binding_count = 0;
SemaphoreHandle_t s_lock = nullptr;
TaskHandle_t s_task = nullptr;
KnxFacade<EspIdfPlatform, Bau07B0> *s_knx = nullptr;
TpuartEspIdf *s_iface = nullptr;
bool s_inited = false;
volatile bool s_started = false;
/* Set once the stack task created the facade, loaded the ETS memory and
 * enabled the data link layer. Guards every access to s_knx. */
volatile bool s_ready = false;
/* Measured in knxTask: the task stack is in PSRAM (see knx_service_start). */
volatile bool s_stack_in_psram = false;
/* Optional emulated parameter memory (see knx_param_set_override). */
const uint8_t *s_param_override = nullptr;
size_t s_param_override_len = 0;

inline void lock()
{
    if (s_lock != nullptr) {
        xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    }
}

inline void unlock()
{
    if (s_lock != nullptr) {
        xSemaphoreGiveRecursive(s_lock);
    }
}

int groupObjectCount()
{
    if (!s_ready || !s_knx->configured()) {
        return 0;
    }
    return (int)s_knx->bau().groupObjectTable().entryCount();
}

bool koAvailable(uint16_t ko)
{
    return ko >= 1 && (int)ko <= groupObjectCount();
}

void formatOwnAddress(uint16_t addr, char *buf, size_t len)
{
    snprintf(buf, len, "%u.%u.%u", (unsigned)((addr >> 12) & 0x0F), (unsigned)((addr >> 8) & 0x0F),
             (unsigned)(addr & 0xFF));
}

/* Returns the binding of KO number `ko` (call with the lock held) or nullptr. */
GoBinding *findBinding(uint16_t ko)
{
    for (int i = 0; i < s_binding_count; i++) {
        if (s_bindings[i].used && s_bindings[i].ko == ko) {
            return &s_bindings[i];
        }
    }
    return nullptr;
}

/* Decodes all group objects bound by the application whose commFlag was set to
 * Updated by a bus telegram and forwards the value to the registered callback. */
void dispatchUpdates()
{
    if (!s_ready || !s_knx->configured()) {
        return;
    }
    int count = (int)s_knx->bau().groupObjectTable().entryCount();
    for (int i = 0; i < s_binding_count; i++) {
        GoBinding &b = s_bindings[i];
        if (!b.used || !b.dpt_valid || (int)b.ko > count) {
            continue;
        }
        GroupObject &go = s_knx->getGroupObject(b.ko);
        if (go.commFlag() != Updated) {
            continue;
        }
        knx_value_t value;
        bool ok = knx_dpt_decode(&b.dpt, go.valueRef(), (uint8_t)go.valueSize(), &value) == ESP_OK;
        go.commFlag(Ok);
        if (ok && b.on_update != nullptr) {
            b.on_update(b.ko, &value, b.user_data);
        }
    }
}

/* Runs on the dedicated KNX task: builds the facade, loads the ETS memory,
 * starts the stack and then pumps knx.loop(). */
/* ---------------- transceiver SAVE pin (bus power loss) ---------------- */

#if CONFIG_KNX_TPUART_SAVE_GPIO >= 0
bool s_save_pin_ready = false;
int s_save_pin_level = 1; /* 1 = inactive (bus power ok), 0 = save / power loss */

void initSavePin()
{
    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ULL << CONFIG_KNX_TPUART_SAVE_GPIO;
    cfg.mode = GPIO_MODE_INPUT;
    cfg.pull_up_en = GPIO_PULLUP_ENABLE;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&cfg) != ESP_OK) {
        ESP_LOGW(TAG, "SAVE GPIO%d config failed", CONFIG_KNX_TPUART_SAVE_GPIO);
        return;
    }
    s_save_pin_level = gpio_get_level((gpio_num_t)CONFIG_KNX_TPUART_SAVE_GPIO);
    s_save_pin_ready = true;
    ESP_LOGI(TAG, "KNX SAVE input on GPIO%d (level=%d, active low)", CONFIG_KNX_TPUART_SAVE_GPIO, s_save_pin_level);
}

/* Polled from the KNX task: the transceiver pulls SAVE low shortly before the
 * KNX bus supply collapses, giving the device a window to stop the TPUart and
 * store the configuration memory; when SAVE is released the TPUart resumes. */
void processSavePin()
{
    if (!s_save_pin_ready) {
        return;
    }
    int level = gpio_get_level((gpio_num_t)CONFIG_KNX_TPUART_SAVE_GPIO);
    if (level == s_save_pin_level) {
        return;
    }
    s_save_pin_level = level;
    TpUartDataLinkLayer *dll = s_knx->bau().getDataLinkLayer();
    if (level == 0) {
        ESP_LOGW(TAG, "SAVE active: KNX bus power loss, stopping TPUart and saving configuration memory");
        if (dll != nullptr) {
            dll->stop(true);
        }
        if (s_knx->configured()) {
            s_knx->writeMemory();
        }
    } else {
        ESP_LOGI(TAG, "SAVE released: KNX bus power restored, resuming TPUart");
        if (dll != nullptr) {
            dll->stop(false);
        }
    }
}
#else
void initSavePin()
{
}
void processSavePin()
{
}
#endif

/* ---------------- KNX programming button (Prog) + programming LED ---------------- */

#define KNX_PROG_DEBOUNCE_MS 30

#if CONFIG_KNX_PROG_BUTTON_GPIO >= 0
bool s_prog_btn_ready = false;
int s_prog_btn_raw = 1;
int s_prog_btn_level = 1; /* debounced level: 1 = released, 0 = pressed */
uint32_t s_prog_btn_changed_ms = 0;
#endif
bool s_prog_mode_last = false;

void updateProgLed(bool on)
{
#if CONFIG_KNX_PROG_LED_GPIO >= 0
    gpio_set_level((gpio_num_t)CONFIG_KNX_PROG_LED_GPIO, on ? 0 : 1); /* active low */
#else
    (void)on;
#endif
}

void initProgPins()
{
#if CONFIG_KNX_PROG_LED_GPIO >= 0
    gpio_config_t led_cfg = {};
    led_cfg.pin_bit_mask = 1ULL << CONFIG_KNX_PROG_LED_GPIO;
    led_cfg.mode = GPIO_MODE_OUTPUT;
    led_cfg.pull_up_en = GPIO_PULLUP_DISABLE;
    led_cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    led_cfg.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&led_cfg) == ESP_OK) {
        updateProgLed(false);
        ESP_LOGI(TAG, "KNX programming LED on GPIO%d (active low)", CONFIG_KNX_PROG_LED_GPIO);
    } else {
        ESP_LOGW(TAG, "programming LED GPIO%d config failed", CONFIG_KNX_PROG_LED_GPIO);
    }
#endif
#if CONFIG_KNX_PROG_BUTTON_GPIO >= 0
    gpio_config_t btn_cfg = {};
    btn_cfg.pin_bit_mask = 1ULL << CONFIG_KNX_PROG_BUTTON_GPIO;
    btn_cfg.mode = GPIO_MODE_INPUT;
    btn_cfg.pull_up_en = GPIO_PULLUP_ENABLE;
    btn_cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    btn_cfg.intr_type = GPIO_INTR_DISABLE;
    if (gpio_config(&btn_cfg) == ESP_OK) {
        s_prog_btn_raw = s_prog_btn_level = gpio_get_level((gpio_num_t)CONFIG_KNX_PROG_BUTTON_GPIO);
        s_prog_btn_changed_ms = 0;
        s_prog_btn_ready = true;
        ESP_LOGI(TAG, "KNX programming button input on GPIO%d (level=%d, active low)", CONFIG_KNX_PROG_BUTTON_GPIO,
                 s_prog_btn_level);
    } else {
        ESP_LOGW(TAG, "programming button GPIO%d config failed", CONFIG_KNX_PROG_BUTTON_GPIO);
    }
#endif
    s_prog_mode_last = s_knx->progMode();
    updateProgLed(s_prog_mode_last);
}

/* Polled from the KNX task: debounce the programming button (active low) and
 * toggle the KNX programming mode on a press; mirror progMode() on the LED. */
void processProgPins()
{
    bool toggled = false;
#if CONFIG_KNX_PROG_BUTTON_GPIO >= 0
    if (s_prog_btn_ready) {
        int raw = gpio_get_level((gpio_num_t)CONFIG_KNX_PROG_BUTTON_GPIO);
        if (raw != s_prog_btn_raw) {
            s_prog_btn_raw = raw;
            s_prog_btn_changed_ms = millis();
        } else if (raw != s_prog_btn_level && (uint32_t)(millis() - s_prog_btn_changed_ms) >= KNX_PROG_DEBOUNCE_MS) {
            s_prog_btn_level = raw;
            if (raw == 0) {
                s_knx->progMode(!s_knx->progMode());
                toggled = true;
                ESP_LOGI(TAG, "programming button pressed: KNX programming mode %s", s_knx->progMode() ? "ON" : "OFF");
            }
        }
    }
#endif
    bool mode = s_knx->progMode();
    if (toggled || mode != s_prog_mode_last) {
        s_prog_mode_last = mode;
        updateProgLed(mode);
        if (!toggled) {
            ESP_LOGI(TAG, "KNX programming mode %s", mode ? "ON" : "OFF");
        }
    }
}

void knxTask(void *arg)
{
    (void)arg;
    const uint8_t hardwareType[LEN_HARDWARE_TYPE] = {0x00, 0x00, KNX_DEVICE_OPENKNX_ID, KNX_DEVICE_APP_NUMBER,
                                                     KNX_DEVICE_APP_VERSION, 0x00};

    lock();
    s_knx = new KnxFacade<EspIdfPlatform, Bau07B0>();
    s_iface = new TpuartEspIdf(CONFIG_KNX_TPUART_RX_GPIO, CONFIG_KNX_TPUART_TX_GPIO, CONFIG_KNX_TPUART_UART_PORT);
    if (s_knx == nullptr || s_iface == nullptr) {
        unlock();
        ESP_LOGE(TAG, "out of memory creating KNX stack");
        s_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }
    s_knx->platform().interface(s_iface);

    s_knx->manufacturerId(KNX_DEVICE_MANUFACTURER_ID);
    s_knx->hardwareType(hardwareType);
    s_knx->version(KNX_DEVICE_VERSION);
    s_knx->orderNumber((const uint8_t *)KNX_DEVICE_ORDER_NUMBER);
    s_knx->ledPin((uint32_t)-1);
    s_knx->buttonPin(-1);

    /* Load the ETS configuration (address/association/group object table and
     * parameters) from the emulated EEPROM. */
    s_knx->readMemory();
    s_knx->hardwareType(hardwareType);
    s_knx->version(KNX_DEVICE_VERSION);

    char pa[16];
    formatOwnAddress(s_knx->individualAddress(), pa, sizeof(pa));
    bool configured = s_knx->configured();
    ESP_LOGI(TAG, "OpenKNX/knx V2.4.0 loaded: mask=0x%04X PA=%s configured=%d (%s)", (unsigned)0x07B0, pa,
             configured ? 1 : 0, configured ? "ETS application loaded" : "not configured: ETS must program the device");

    /* knx.start() enables the TP1 data link layer (initialises the TPUart). */
    s_knx->start();
    initSavePin();
    initProgPins();
    s_ready = true;
#if CONFIG_KNX_TPUART_CHIP_NCN5120
    const char *chip = "NCN5120/5121/5130";
#else
    const char *chip = "TP-UART-2/+";
#endif
    volatile uint32_t stack_probe = 0;
    s_stack_in_psram = esp_ptr_external_ram((void *)&stack_probe);
    ESP_LOGI(TAG, "started: stack=%s, %s, chip=%s, UART%d TX=%d RX=%d SAVE=%d online=%d, task stack in %s RAM",
             KNX_STACK_NAME, KNX_STACK_TPUART_VERSION, chip, CONFIG_KNX_TPUART_UART_PORT, CONFIG_KNX_TPUART_TX_GPIO,
             CONFIG_KNX_TPUART_RX_GPIO, CONFIG_KNX_TPUART_SAVE_GPIO, s_knx->enabled() ? 1 : 0,
             esp_ptr_external_ram((void *)&stack_probe) ? "PSRAM" : "internal");
    unlock();

    while (s_started) {
        lock();
        s_knx->loop();
        processSavePin();
        processProgPins();
        dispatchUpdates();
        unlock();
        vTaskDelay(pdMS_TO_TICKS(KNX_TASK_PERIOD_MS));
    }
    s_task = nullptr;
    vTaskDeleteWithCaps(nullptr);
}

} /* namespace */

extern "C" {

esp_err_t knx_service_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateRecursiveMutex();
    if (s_lock == nullptr) {
        return ESP_ERR_NO_MEM;
    }
    memset(s_bindings, 0, sizeof(s_bindings));
    s_binding_count = 0;
    s_inited = true;
    ESP_LOGI(TAG, "service prepared: %s + %s", KNX_STACK_NAME, KNX_STACK_TPUART_VERSION);
    return ESP_OK;
}

esp_err_t knx_service_start(void)
{
    if (!s_inited) {
        esp_err_t err = knx_service_init();
        if (err != ESP_OK) {
            return err;
        }
    }
    if (s_started) {
        return ESP_OK;
    }
    s_started = true;
    /* PSRAM stack: the internal RAM is needed for DMA buffers and for the flash
     * cache friendly allocations, the KNX task only needs its stack while
     * running (PSRAM is accessible whenever the flash cache is enabled). */
    if (xTaskCreateWithCaps(knxTask, "knx_stack", KNX_TASK_STACK_SIZE, nullptr, 5, &s_task,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGW(TAG, "cannot create the KNX task in PSRAM, using internal RAM");
        if (xTaskCreate(knxTask, "knx_stack", KNX_TASK_STACK_SIZE, nullptr, 5, &s_task) != pdPASS) {
            s_started = false;
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

void knx_service_stop(void)
{
    s_started = false;
    if (s_ready) {
        lock();
        s_knx->enabled(false);
        unlock();
    }
}

bool knx_service_configured(void)
{
    if (!s_ready) {
        return false;
    }
    lock();
    bool configured = s_knx->configured();
    unlock();
    return configured;
}

void knx_param_set_override(const uint8_t *data, size_t len)
{
    s_param_override = data;
    s_param_override_len = (data != nullptr) ? len : 0;
}

bool knx_param_read(uint16_t addr, void *out, size_t len)
{
    if (out == nullptr || len == 0) {
        return false;
    }
    if (s_param_override != nullptr) {
        if ((size_t)addr + len > s_param_override_len) {
            return false;
        }
        memcpy(out, s_param_override + addr, len);
        return true;
    }
    if (!s_ready) {
        return false;
    }
    if ((uint32_t)addr + (uint32_t)len > KNX_PARAM_MEMORY_MAX) {
        return false;
    }
    lock();
    bool ok = false;
    if (s_knx->configured()) {
        const uint8_t *data = s_knx->paramData(addr);
        if (data != nullptr) {
            memcpy(out, data, len);
            ok = true;
        }
    }
    unlock();
    return ok;
}

const uint8_t *knx_param_data(uint16_t addr, size_t len)
{
    if (len == 0) {
        return nullptr;
    }
    if (s_param_override != nullptr) {
        if ((size_t)addr + len > s_param_override_len) {
            return nullptr;
        }
        return s_param_override + addr;
    }
    if (!s_ready) {
        return nullptr;
    }
    if ((uint32_t)addr + (uint32_t)len > KNX_PARAM_MEMORY_MAX) {
        return nullptr;
    }
    lock();
    const uint8_t *data = nullptr;
    if (s_knx->configured()) {
        data = s_knx->paramData(addr);
    }
    unlock();
    return data;
}

bool knx_service_online(void)
{
    if (!s_ready) {
        return false;
    }
    lock();
    bool online = s_knx->enabled();
    unlock();
    return online;
}

uint16_t knx_service_own_addr(void)
{
    if (!s_ready) {
        return 0xFFFF;
    }
    return s_knx->individualAddress();
}

bool knx_service_prog_mode(void)
{
    if (!s_ready) {
        return false;
    }
    return s_knx->progMode();
}

void knx_service_set_prog_mode(bool on)
{
    if (!s_ready) {
        return;
    }
    lock();
    s_knx->progMode(on);
    unlock();
}

void knx_service_toggle_prog_mode(void)
{
    if (!s_ready) {
        return;
    }
    lock();
    s_knx->toggleProgMode();
    unlock();
}

int knx_service_group_object_count(void)
{
    if (!s_ready) {
        return 0;
    }
    lock();
    int count = groupObjectCount();
    unlock();
    return count;
}

void knx_service_get_status(knx_service_status_t *out)
{
    if (out == nullptr) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->stack = KNX_STACK_NAME;
    if (!s_ready) {
        return;
    }
    lock();
    out->configured = s_knx->configured();
    out->online = s_knx->enabled();
    out->own_addr = s_knx->individualAddress();
    out->prog_mode = s_knx->progMode();
    out->group_object_count = groupObjectCount();
    if (out->online) {
        TPUart::Statistics &stats = s_knx->bau().getDataLinkLayer()->getTPUart().getStatistics();
        out->rx_frames = stats.getRxFrames();
        out->tx_frames = stats.getTxFrames();
    }
    unlock();
}

esp_err_t knx_go_bind(uint16_t ko, const knx_dpt_t *dpt, knx_service_go_cb_t on_update, void *user_data)
{
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    if (ko == 0 || ko >= KNX_KO_MAX || dpt == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    GoBinding *b = findBinding(ko);
    if (b == nullptr) {
        if (s_binding_count >= KNX_KO_BINDINGS_MAX) {
            unlock();
            ESP_LOGE(TAG, "binding table full (%d), cannot bind KO %u", KNX_KO_BINDINGS_MAX, (unsigned)ko);
            return ESP_ERR_NO_MEM;
        }
        b = &s_bindings[s_binding_count++];
        memset(b, 0, sizeof(*b));
        b->ko = ko;
    }
    b->used = true;
    b->dpt = *dpt;
    b->on_update = on_update;
    b->user_data = user_data;
    b->dpt_valid = knx_dpt_is_supported(dpt);
    bool dpt_valid = b->dpt_valid;
    unlock();
    if (!dpt_valid) {
        char text[16];
        knx_dpt_format(dpt, text, sizeof(text));
        ESP_LOGW(TAG, "KO %u bound with unsupported DPT %s (values will not be exchanged with the bus)", (unsigned)ko,
                 text);
    }
    return ESP_OK;
}

int knx_go_binding_count(void)
{
    return s_binding_count;
}

esp_err_t knx_go_write(uint16_t ko, const knx_value_t *value)
{
    if (!s_inited || ko == 0 || ko >= KNX_KO_MAX || value == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    lock();
    GoBinding *b = findBinding(ko);
    if (b == nullptr || !b->used || !b->dpt_valid) {
        unlock();
        return ESP_ERR_INVALID_STATE;
    }
    if (!koAvailable(ko)) {
        unlock();
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t buf[KNX_TELEGRAM_DATA_MAX];
    uint8_t len = 0;
    esp_err_t err = knx_dpt_encode(&b->dpt, value, buf, sizeof(buf), &len);
    if (err != ESP_OK) {
        unlock();
        return err;
    }
    GroupObject &go = s_knx->getGroupObject(ko);
    if (go.valueSize() < len) {
        unlock();
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(go.valueRef(), buf, len);
    go.objectWritten();
    unlock();
    return ESP_OK;
}

bool knx_go_read(uint16_t ko, knx_value_t *out)
{
    if (!s_inited || ko == 0 || ko >= KNX_KO_MAX || out == nullptr || !s_ready) {
        return false;
    }
    lock();
    GoBinding *b = findBinding(ko);
    if (b == nullptr || !b->used || !b->dpt_valid || !koAvailable(ko)) {
        unlock();
        return false;
    }
    GroupObject &go = s_knx->getGroupObject(ko);
    bool ok = false;
    if (go.initialized()) {
        ok = knx_dpt_decode(&b->dpt, go.valueRef(), (uint8_t)go.valueSize(), out) == ESP_OK;
    }
    unlock();
    return ok;
}

esp_err_t knx_go_request_read(uint16_t ko)
{
    if (!s_inited || ko == 0 || ko >= KNX_KO_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    lock();
    if (!koAvailable(ko)) {
        unlock();
        return ESP_ERR_INVALID_STATE;
    }
    s_knx->getGroupObject(ko).requestObjectRead();
    unlock();
    return ESP_OK;
}

bool knx_service_selftest(void)
{
    bool ok = knx_dpt_selftest();
    if (!s_inited) {
        ESP_LOGE(TAG, "self-test: KNX service not initialized");
        return false;
    }
    if (!s_ready) {
        ESP_LOGW(TAG, "self-test: KNX stack task still starting");
    }
    char pa[16];
    uint16_t own = knx_service_own_addr();
    formatOwnAddress(own, pa, sizeof(pa));
    knx_service_status_t st;
    knx_service_get_status(&st);
    uint32_t eeprom_size = 0;
    if (s_ready) {
        eeprom_size = s_knx->platform().eepromSize();
        if (s_knx->platform().eepromBuffer() == nullptr) {
            ESP_LOGE(TAG, "self-test: no KNX configuration memory");
            ok = false;
        }
    }
    ESP_LOGI(TAG, "self-test %s: stack=%s %s PA=%s configured=%d online=%d KOs=%d EEPROM=%u bytes",
             ok ? "PASSED" : "FAILED", KNX_STACK_NAME, KNX_STACK_TPUART_VERSION, pa, st.configured ? 1 : 0,
             st.online ? 1 : 0, st.group_object_count, (unsigned)eeprom_size);
    return ok;
}

bool knx_service_stack_in_psram(void)
{
    return s_stack_in_psram;
}

} /* extern "C" */

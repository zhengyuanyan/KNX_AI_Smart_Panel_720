#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs.h"
#include "board_es8389.h"
#include "touch_sound.h"

static const char *TAG = "touch_sound";

#define NVS_NS        "panel"
#define NVS_KEY_ON    "touch_snd"
#define NVS_KEY_VOL   "touch_vol"
#define TASK_STACK    3072 /* internal RAM: it also writes NVS */
#define TASK_PRIO     4
#define MIN_GAP_MS    60 /* ignore retriggers while a click is still sounding */

#define NOTIFY_PLAY   BIT0
#define NOTIFY_SAVE   BIT1

static TaskHandle_t s_task;
static volatile bool s_enabled = true;
static volatile uint8_t s_volume = 60;
static volatile TickType_t s_last_play;
static bool s_inited;

static void sound_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t flags = 0;
        xTaskNotifyWait(0, NOTIFY_PLAY | NOTIFY_SAVE, &flags, portMAX_DELAY);
        if (flags & NOTIFY_PLAY) {
            board_es8389_play_click(s_volume);
        }
        if (flags & NOTIFY_SAVE) {
            nvs_handle_t handle;
            if (nvs_open(NVS_NS, NVS_READWRITE, &handle) == ESP_OK) {
                nvs_set_u8(handle, NVS_KEY_ON, s_enabled ? 1 : 0);
                nvs_set_u8(handle, NVS_KEY_VOL, s_volume);
                nvs_commit(handle);
                nvs_close(handle);
            }
        }
    }
}

static void load_settings(void)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NS, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    uint8_t on = 0;
    uint8_t vol = 0;
    if (nvs_get_u8(handle, NVS_KEY_ON, &on) == ESP_OK) {
        s_enabled = on != 0;
    }
    if (nvs_get_u8(handle, NVS_KEY_VOL, &vol) == ESP_OK && vol <= 100) {
        s_volume = vol;
    }
    nvs_close(handle);
}

static void save_async(void)
{
    if (s_task != NULL) {
        xTaskNotify(s_task, NOTIFY_SAVE, eSetBits);
    }
}

esp_err_t touch_sound_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    load_settings();
    if (xTaskCreate(sound_task, "touch_sound", TASK_STACK, NULL, TASK_PRIO, &s_task) != pdPASS) {
        ESP_LOGE(TAG, "task creation failed: touch sound off");
        s_task = NULL;
        s_enabled = false;
        return ESP_ERR_NO_MEM;
    }
    s_inited = true;
    ESP_LOGI(TAG, "ready: %s, volume %u%% (TC8002D keyed on per click)", s_enabled ? "on" : "off",
             (unsigned)s_volume);
    return ESP_OK;
}

void touch_sound_play(void)
{
    if (!s_inited || !s_enabled || s_volume == 0) {
        return;
    }
    TickType_t now = xTaskGetTickCount();
    if (s_last_play != 0 && (now - s_last_play) < pdMS_TO_TICKS(MIN_GAP_MS)) {
        return;
    }
    s_last_play = now;
    xTaskNotify(s_task, NOTIFY_PLAY, eSetBits);
}

void touch_sound_set_enabled(bool on)
{
    if (s_enabled == on) {
        return;
    }
    s_enabled = on;
    save_async();
}

bool touch_sound_enabled(void)
{
    return s_enabled;
}

void touch_sound_set_volume(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    if (s_volume == percent) {
        return;
    }
    s_volume = percent;
    save_async();
}

uint8_t touch_sound_volume(void)
{
    return s_volume;
}

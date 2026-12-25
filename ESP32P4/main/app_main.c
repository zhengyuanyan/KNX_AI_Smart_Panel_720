#include "freertos/FreeRTOS.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "nvs_flash.h"
#include "board_fl7702ni.h"
#include "board_touch_ft5x06.h"
#include "sys_storage.h"
#include "font_storage.h"
#include "ui_core.h"
#include "ui_nav.h"
#include "ui_pages.h"
#include "knx_service.h"
#include "firmware_version.h"
#include "device_model.h"
#include "wifi_hosted.h"
#include "bt_audio.h"
#include "weather_service.h"
#include "audio_manager.h"
#include "mp3_player.h"
#include "touch_sound.h"
#include "haptic.h"
#include "panel_log.h"
#include "ota_service.h"

static const char *TAG = "app_main";

/* The Wi-Fi and Bluetooth switches are stored in NVS, so after a reboot or
 * power cycle the panel comes back in the state it was left in: Wi-Fi
 * reconnects to the stored access point and Bluetooth connects automatically
 * to a paired device that is online. Runs in the background (the co-processor
 * bring-up blocks for a couple of seconds). */
static void radio_restore_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(2000));
    if (wifi_hosted_wifi_saved_enabled()) {
        esp_err_t err = wifi_hosted_wifi_start();
        ESP_LOGI(TAG, "Wi-Fi restored from the last session: %s", esp_err_to_name(err));
    }
    if (bt_audio_saved_enabled()) {
        esp_err_t err = bt_audio_restore();
        ESP_LOGI(TAG, "Bluetooth restored from the last session: %s", esp_err_to_name(err));
    }
    /* Let Bluedroid and the Wi-Fi host finish their allocations first. */
    vTaskDelay(pdMS_TO_TICKS(3000));
    ESP_LOGI(TAG, "heap after radios: internal %u B free (largest %u B), PSRAM %u B free",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    vTaskDelete(NULL);
}

/* Runs after the UI is up so boot logs stay readable; reports the KNX service
 * state and exercises the device model. */
static void knx_selftest_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(500));
    bool ok = knx_service_selftest();
    knx_service_status_t st;
    knx_service_get_status(&st);
    ESP_LOGI(TAG, "KNX self-test %s: %s, configured=%d online=%d PA=%u.%u.%u KOs=%d rx=%u tx=%u", ok ? "PASSED" : "FAILED",
             st.stack, st.configured ? 1 : 0, st.online ? 1 : 0, (unsigned)((st.own_addr >> 12) & 0x0F),
             (unsigned)((st.own_addr >> 8) & 0x0F), (unsigned)(st.own_addr & 0xFF), st.group_object_count,
             (unsigned)st.rx_frames, (unsigned)st.tx_frames);
    bool dm_ok = device_model_selftest();
    ESP_LOGI(TAG, "Device model self-test %s", dm_ok ? "PASSED" : "FAILED");
    vTaskDelete(NULL);
}

/* Local time zone of the status bar clock, from the ETS parameter "Time
 * difference from Universal Time (UTC+)" of the Coordinates location setting
 * block (device_model). POSIX TZ strings count the offset the other way round:
 * UTC+8 is "UTC-8", UTC-3:30 is "UTC3:30". No daylight saving rule is applied. */
static void apply_timezone(void)
{
    int16_t minutes = dm_ui_timezone_minutes();
    int16_t abs_min = (int16_t)(minutes < 0 ? -minutes : minutes);
    char tz[24];
    snprintf(tz, sizeof(tz), "UTC%c%d", minutes < 0 ? '+' : '-', (int)(abs_min / 60));
    if (abs_min % 60 != 0) {
        size_t len = strlen(tz);
        snprintf(tz + len, sizeof(tz) - len, ":%02d", (int)(abs_min % 60));
    }
    setenv("TZ", tz, 1);
    tzset();
    ESP_LOGI(TAG, "time zone from the device model: UTC%+d:%02d (TZ=%s)", minutes / 60,
             (int)(abs_min % 60), tz);
}

void ui_task_list_prewarm(void); /* gui/ui_pages/ui_task_list.h */

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* Log output: console (串口日志) and /sdcard/log (本地日志), both switches in
     * the settings sheet. Installed first so the boot log is captured too. */
    panel_log_init();

    ESP_LOGI(TAG, "PSRAM initialized=%d size=%u bytes", (int)esp_psram_is_initialized(),
             (unsigned)esp_psram_get_size());

    err = sys_storage_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LittleFS unavailable, UI will use fallback font: %s", esp_err_to_name(err));
    }

    /* Font files live on the external W25Q128 (LittleFS); on first boot they are
     * provisioned from the internal resource partition mounted above. */
    err = font_storage_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "W25Q128 font storage unavailable, UI will use fallback font: %s", esp_err_to_name(err));
    }

    static board_fl7702ni_t board;
    err = board_fl7702ni_init(&board);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "board init failed: %s", esp_err_to_name(err));
        ESP_ERROR_CHECK(err);
    }

    err = board_touch_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "FT6336U touch init failed: %s", esp_err_to_name(err));
    }

    /* The KNX service and the device model generated from KNX_Smart_Panel_720.xml
     * are needed before the pages are built: every page renders the model. */
    bool knx_ok = false;
    err = knx_service_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "KNX service init failed: %s", esp_err_to_name(err));
    } else {
        knx_ok = true;
        err = device_model_load_xml();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "device model load failed: %s", esp_err_to_name(err));
        }
        apply_timezone(); /* the clock of the status bar follows the ETS parameter */
    }

    ESP_ERROR_CHECK(ui_core_init(&board));
    ESP_ERROR_CHECK(ui_nav_init());
    ESP_ERROR_CHECK(ui_pages_init());
    ESP_ERROR_CHECK(ui_nav_goto("home", NULL));
    ui_nav_set_knx_online(false);
    ui_nav_set_wifi(false);
    /* Measure the stack sizes of the tasks while nothing else is going on: the
     * heap lookup walks the whole heap, doing it once per second later adds a
     * PSRAM burst that the display scanout cannot afford. */
    ui_core_lock();
    ui_task_list_prewarm();
    ui_core_unlock();

    if (knx_ok) {
        err = knx_service_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "KNX service start failed: %s", esp_err_to_name(err));
        }
        ui_nav_set_knx_online(knx_service_online());
        xTaskCreate(knx_selftest_task, "knx_selftest", 4096, NULL, 3, NULL);
    }

    /* Wi-Fi and Bluetooth come from the ESP32-PICO-D4 co-processor (ESP-Hosted
     * over SDIO). It stays powered off (EN low) until the panel settings switch
     * Wi-Fi or Bluetooth on; wifi_hosted_init() only parks its EN line. */
    err = wifi_hosted_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "co-processor power control not initialised: %s", esp_err_to_name(err));
    }
    if (xTaskCreate(radio_restore_task, "radio_restore", 6144, NULL, 3, NULL) != pdPASS) {
        ESP_LOGW(TAG, "radio restore task not started");
    }

    /* Open-Meteo weather of the home page card: waits for the Wi-Fi connection
     * in the background and refreshes every 15 minutes. */
    err = weather_service_start();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "weather service not started: %s", esp_err_to_name(err));
    }

    /* Home page music card: ES8389 speaker / Bluetooth A2DP output and the MP3
     * player of the SD card (all buffers and task stacks in PSRAM). */
    err = audio_manager_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "audio manager not ready: %s", esp_err_to_name(err));
    }
    err = touch_sound_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "touch sound not ready: %s", esp_err_to_name(err));
    }
    /* DRV2605 vibration of the 触控感知 card: shares the codec I2C bus, so it
     * comes up after the audio manager. */
    err = haptic_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "vibration not ready: %s", esp_err_to_name(err));
    }
    err = mp3_player_start();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MP3 player not started: %s", esp_err_to_name(err));
    }

    // Give the LVGL task time to render the first frame before turning on the panel backlight.
    vTaskDelay(pdMS_TO_TICKS(100));
    ui_core_backlight_set(80);

    /* A/B OTA: the image that was just installed over OTA boots in "pending
     * verify"; confirm it now that the UI is up (a no-op on a normal boot). If a
     * new image never gets here the bootloader rolls back on the next reset. */
    ota_service_confirm_boot();

    ESP_LOGI(TAG, "Phase 3 boot complete, fw=%s touch=%s knx=%s", FIRMWARE_VERSION,
             board_touch_is_available() ? "ready" : "unavailable",
             knx_service_online() ? "online" : "offline");
    ESP_LOGI(TAG, "heap: internal %u B free (largest block %u B), PSRAM %u B free (largest block %u B)",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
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
#include "device_registry.h"
#include "knx_capability.h"
#include "wifi_hosted.h"
#include "bt_audio.h"
#include "weather_service.h"
#include "audio_manager.h"
#include "mp3_player.h"
#include "touch_sound.h"
#include "haptic.h"
#include "panel_log.h"
#include "ota_service.h"
#include "claw_adapter.h"
#include "claw_console.h"
#include "voice_capability.h"

static const char *TAG = "app_main";

/* ESP-Claw adapter (docs/esp_claw/). Phase 1 = Agent Host lifecycle; Phase 2
 * adds the online LLM endpoint (NVS) and the serial chat console. Nothing here
 * may break KNX control or the UI. */
static claw_adapter_t *s_claw;
static volatile uint32_t s_claw_events;

static void claw_event_log_cb(const claw_event_t *evt, void *user_data)
{
    (void)user_data;
    s_claw_events++;
    /* Streaming fragments are only rendered, not logged: one line per token
     * would drown the console. */
    if (evt->type != CLAW_EVENT_TEXT_DELTA) {
        ESP_LOGI(TAG, "claw event type=%d session=%u turn=%u req=%u err=%d text=%s", (int)evt->type,
                 (unsigned)evt->session_id, (unsigned)evt->turn_id, (unsigned)evt->request_id, evt->error_code,
                 evt->text != NULL ? evt->text : "-");
    }
    claw_console_on_event(evt);
    voice_capability_on_agent_event(evt);
}

/* Boot self-test: agent initializes, session is created, and the whole agent can
 * be stopped and started again. The "你好" submit only runs while no LLM endpoint
 * is configured (an unbound agent refuses it, which proves the call path without
 * spending tokens on every boot). */
static void claw_selftest_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1500));
    ESP_LOGI(TAG, "claw selftest: start");
    esp_err_t err = claw_adapter_start(s_claw);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "claw selftest FAIL: start: %s", esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    uint32_t first = claw_adapter_session_id(s_claw);
    char summary[192] = "";
    claw_adapter_llm_summary(s_claw, summary, sizeof(summary));
    ESP_LOGI(TAG, "claw selftest: started, session %u, events %u, LLM %s (%s)", (unsigned)first,
             (unsigned)s_claw_events, claw_adapter_llm_ready(s_claw) ? "ready" : "unbound", summary);

    if (claw_adapter_llm_ready(s_claw)) {
        ESP_LOGI(TAG, "claw selftest: LLM configured, skipping the submit probe (串口里直接对话)");
    } else {
        /* Unbound agent: submitting is expected to fail - only log what the
         * official ABI answers, it proves the call path is wired. */
        err = claw_adapter_submit(s_claw, "你好");
        ESP_LOGI(TAG, "claw selftest: submit (no LLM bound) -> %s", esp_err_to_name(err));
    }

    /* session destroy + create */
    err = claw_adapter_session_create(s_claw);
    uint32_t second = claw_adapter_session_id(s_claw);
    ESP_LOGI(TAG, "claw selftest: session re-create -> %s (id %u)", esp_err_to_name(err), (unsigned)second);

    /* agent stop + start again */
    err = claw_adapter_stop(s_claw);
    ESP_LOGI(TAG, "claw selftest: stop -> %s, started=%d", esp_err_to_name(err), (int)claw_adapter_is_started(s_claw));
    vTaskDelay(pdMS_TO_TICKS(300));
    err = claw_adapter_start(s_claw);
    uint32_t third = claw_adapter_session_id(s_claw);
    ESP_LOGI(TAG, "claw selftest: restart -> %s (session %u, started=%d)", esp_err_to_name(err), (unsigned)third,
             (int)claw_adapter_is_started(s_claw));

    if (err == ESP_OK && third != 0) {
        ESP_LOGI(TAG, "claw selftest PASSED: agent lifecycle ok (sessions %u -> %u -> %u), events %u, dropped %u",
                 (unsigned)first, (unsigned)second, (unsigned)third, (unsigned)s_claw_events,
                 (unsigned)claw_adapter_dropped_events(s_claw));
    } else {
        ESP_LOGE(TAG, "claw selftest FAIL: restart: %s", esp_err_to_name(err));
    }
    /* The agent is up now: start the voice assistant when ETS enabled it. */
    if (voice_capability_enabled()) {
        esp_err_t verr = voice_capability_start();
        if (verr != ESP_OK) {
            ESP_LOGW(TAG, "voice assistant not started: %s", esp_err_to_name(verr));
        }
    } else {
        ESP_LOGI(TAG, "voice assistant disabled (ETS Voice_assistant_enable = 0, /voice on to enable)");
    }
    }
    vTaskDelete(NULL);
}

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

/* Execution from PSRAM (CONFIG_SPIRAM_XIP_FROM_PSRAM, which ESP-Claw needs) makes
 * the internal heap hand out the 18 KB "startup stack" region the bootloader
 * leaves behind (0x4FFBAFC0..0x4FFBFBB0, the L2MEM the ROM used as its stack)
 * before any other internal RAM, because SOC_MEMORY_TYPE_L2MEM matches
 * MALLOC_CAP_INTERNAL at the highest priority. Every panic seen with the option
 * on read an object that the heap had placed there (esp_timer handles, PPA
 * transactions: MEPC in the code, MTVAL = object + 4). Holding the region from
 * the first line of app_main keeps those objects in the 298 KB RETENT_RAM heap
 * instead: 22 of 22 boots were clean, 3 of 9 panicked without it. */
#define BOOT_STACK_REGION_START 0x4FFBAFC0U
#define BOOT_STACK_REGION_END   0x4FFBFBB0U
#define BOOT_STACK_BLOCK_SIZE   512
/* Small-allocation threshold used after the drivers are initialised (see the
 * call in app_main): everything above 512 B comes from PSRAM. */
#define CLAW_TURN_EXTMEM_THRESHOLD 512

static void boot_stack_region_reserve(void)
{
    static void *reserved[64];
    size_t count = 0;
    while (count < (sizeof(reserved) / sizeof(reserved[0]))) {
        void *block = heap_caps_malloc(BOOT_STACK_BLOCK_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (block == NULL) {
            break;
        }
        if ((uintptr_t)block < BOOT_STACK_REGION_START || (uintptr_t)block >= BOOT_STACK_REGION_END) {
            heap_caps_free(block);
            break;
        }
        memset(block, 0, BOOT_STACK_BLOCK_SIZE);
        reserved[count++] = block;
    }
    ESP_LOGI(TAG, "reserved %u x %u B of the bootloader stack region (internal %u B free)",
             (unsigned)count, (unsigned)BOOT_STACK_BLOCK_SIZE,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

void app_main(void)
{
    boot_stack_region_reserve();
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
        /* PDF section 8: the device registry is the Agent's view of the ETS
         * configuration (device names, rooms, group objects, DPT, permissions). */
        if (device_registry_init() != ESP_OK) {
            ESP_LOGW(TAG, "device registry not built: the KNX tools will have no devices");
        }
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
    if (xTaskCreateWithCaps(radio_restore_task, "radio_restore", 6144, NULL, 3, NULL,
                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS) {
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

    /* Every driver is initialised by now, so the small-allocation threshold can
     * drop to 512 B: from here on malloc() prefers PSRAM for anything bigger.
     * An agent turn allocates ~65 KB of small blocks while it runs; with the
     * 4 KB boot threshold that ate the internal heap down to 15-23 KB and the
     * panel stopped receiving - the esp_hosted RX copies, the lwIP pbufs and
     * the TLS records starved, so DNS queries went out but no answer came back
     * ("getaddrinfo() returns 202" from esp-tls, ESP_ERR_HTTP_CONNECT behind it).
     * Doing the switch at runtime keeps the boot-time driver structures - the
     * PPA client/engine spinlocks the completion ISR takes, esp_lcd panel IO -
     * in internal RAM: with the threshold at 512 B from the start the panel
     * panicked in ppa_transaction_done_cb on every boot. */
    heap_caps_malloc_extmem_enable(CLAW_TURN_EXTMEM_THRESHOLD);
    ESP_LOGI(TAG, "allocation threshold lowered to %u B: internal %u B free",
             (unsigned)CLAW_TURN_EXTMEM_THRESHOLD,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

    /* ESP-Claw AI agent: create the adapter, start the serial chat console and
     * run the lifecycle self-test in the background. A failure only disables the
     * AI feature - KNX control, the UI and the audio path are untouched. */
    err = claw_adapter_create(&s_claw);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ESP-Claw adapter not created: %s (AI disabled, panel keeps working)", esp_err_to_name(err));
        s_claw = NULL;
    } else {
        claw_adapter_register_callback(s_claw, claw_event_log_cb, NULL);
        /* LLM endpoint of the ETS parameters (General page, "AI model setting"):
         * an installer can pick the provider and type the API key in ETS. The
         * stored NVS record is used while the device has no ETS download. */
        char ets_summary[192];
        if (claw_adapter_llm_apply_ets(s_claw) == ESP_OK) {
            claw_adapter_llm_ets_summary(ets_summary, sizeof(ets_summary));
            ESP_LOGI(TAG, "claw LLM from ETS parameters: %s", ets_summary);
        }
        if (claw_adapter_llm_ets_selftest()) {
            ESP_LOGI(TAG, "claw ETS LLM parameter self-test PASSED");
        } else {
            ESP_LOGW(TAG, "claw ETS LLM parameter self-test FAILED");
        }
        /* PDF sections 7/8/14 Phase 3: KNX capability. The tools are the Lua
         * module "knx" (the Agent calls them from lua_exec) plus the
         * knx_control Skill that documents them. Register before the agent
         * starts (claw_selftest_task calls claw_adapter_start). */
        if (knx_capability_init() == ESP_OK) {
            esp_err_t cap_err = knx_capability_register_lua(claw_adapter_lua_runtime(s_claw),
                                                            claw_adapter_system_skills_dir());
            if (cap_err == ESP_OK) {
                ESP_LOGI(TAG, "KNX capability ready: %d tool(s), skill knx_control", knx_capability_tool_count());
                if (knx_capability_selftest()) {
                    ESP_LOGI(TAG, "KNX capability self-test PASSED");
                } else {
                    ESP_LOGW(TAG, "KNX capability self-test FAILED");
                }
            } else {
                ESP_LOGW(TAG, "KNX capability not registered: %s", esp_err_to_name(cap_err));
            }
        } else {
            ESP_LOGW(TAG, "KNX capability not initialised (AI can chat, but not control KNX)");
        }
        /* PDF section 9 / Phase 4: voice assistant (ESP-SR wake word, offline
         * fixed commands, online ASR + TTS). Init only creates the worker and
         * loads the settings; the capture/AFE task is started by the selftest
         * task once the agent is up. */
        if (voice_capability_init() == ESP_OK) {
            voice_capability_set_adapter(s_claw);
        } else {
            ESP_LOGW(TAG, "voice assistant not initialised");
        }
        if (claw_console_start(s_claw) != ESP_OK) {
            ESP_LOGW(TAG, "claw console not started");
        }
        if (xTaskCreateWithCaps(claw_selftest_task, "claw_selftest", 6144, NULL, 3, NULL,
                                MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS) {
            ESP_LOGW(TAG, "claw selftest task not started");
        }
    }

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

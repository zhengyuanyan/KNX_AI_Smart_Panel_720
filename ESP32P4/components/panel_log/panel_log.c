#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <dirent.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"
#include "sd_card.h"
#include "panel_log.h"

static const char *TAG = "panel_log";

#define NVS_NS        "panel"
#define NVS_KEY_LOCAL "log_sd"
#define NVS_KEY_UART  "log_uart"

#define RING_SIZE     (32 * 1024)     /* PSRAM ring buffer of formatted lines */
#define LOG_LINE_MAX  256             /* one line, longer ones are truncated */
#define MAX_FILE_SIZE (1024 * 1024)   /* rotate after 1 MB */
#define MAX_FILES     8               /* panel_1.log .. panel_8.log, reused */
#define WRITER_STACK  (6 * 1024)      /* PSRAM */
#define NVS_STACK     2048            /* internal RAM */
#define WRITER_PRIO   2
#define FLUSH_MS      500
#define WRITE_PER_RUN 4096            /* bytes handed to the card per cycle */
#define NOTIFY_SAVE   BIT0

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static uint8_t *s_ring;
static size_t s_head; /* next free byte (monotonic) */
static size_t s_tail; /* oldest byte (monotonic) */
static uint32_t s_dropped;
static TaskHandle_t s_writer;
static TaskHandle_t s_nvs_task;
static volatile bool s_local;       /* 本地日志, off unless switched on */
static volatile bool s_uart = true; /* 串口日志, on by default */
static bool s_inited;

static char s_path[64] = "";
static uint32_t s_slot;
static uint32_t s_file_size;

static size_t ring_used(void)
{
    size_t used;
    portENTER_CRITICAL(&s_lock);
    used = s_head - s_tail;
    portEXIT_CRITICAL(&s_lock);
    return used;
}

static void ring_push(const char *data, size_t len)
{
    if (s_ring == NULL || len == 0) {
        return;
    }
    portENTER_CRITICAL(&s_lock);
    if (len > RING_SIZE - (s_head - s_tail)) {
        s_dropped += (uint32_t)len; /* drop whole lines, the file stays readable */
    } else {
        for (size_t i = 0; i < len; i++) {
            s_ring[(s_head + i) % RING_SIZE] = (uint8_t)data[i];
        }
        s_head += len;
    }
    portEXIT_CRITICAL(&s_lock);
}

static size_t ring_pop(uint8_t *dst, size_t max)
{
    size_t n;
    portENTER_CRITICAL(&s_lock);
    size_t used = s_head - s_tail;
    n = used < max ? used : max;
    for (size_t i = 0; i < n; i++) {
        dst[i] = s_ring[(s_tail + i) % RING_SIZE];
    }
    s_tail += n;
    portEXIT_CRITICAL(&s_lock);
    return n;
}

/* Bluedroid prints this on every L2CAP un-congestion while an A2DP stream runs:
 * AVDT flushes its pending media packets from inside the congestion callback,
 * where L2CAP refuses to transmit (the packets go out on the next TX-complete
 * instead). Harmless, but at ~10 lines per second it floods the console and
 * would fill the SD log too, so the message is dropped completely.
 * The text is a literal of the stack's own format string, so it can be matched
 * without formatting (no cost for every other log line). */
static bool log_is_noise(const char *fmt)
{
    return strstr(fmt, "l2cab is_cong_cback_context") != NULL;
}

/* The hook every ESP_LOG line of the firmware passes through. It must stay
 * cheap and allocation free: it runs in whichever task logged. */
static int log_hook(const char *fmt, va_list args)
{
    if (log_is_noise(fmt)) {
        return 0;
    }
    va_list copy;
    va_copy(copy, args);
    int written = 0;
    if (s_uart) {
        written = vprintf(fmt, args);
    }
    if (s_local && s_writer != NULL && xTaskGetCurrentTaskHandle() != s_writer) {
        char line[LOG_LINE_MAX];
        int n = vsnprintf(line, sizeof(line), fmt, copy);
        if (n > 0) {
            if (n >= (int)sizeof(line)) {
                n = (int)sizeof(line) - 1;
            }
            ring_push(line, (size_t)n);
            if (!s_uart) {
                written = n;
            }
        }
    }
    va_end(copy);
    return written;
}

/* ---------------- SD card writer ---------------- */

static void slot_use(uint32_t idx)
{
    s_slot = idx;
    snprintf(s_path, sizeof(s_path), "%s/panel_%u.log", PANEL_LOG_DIR, (unsigned)idx);
    struct stat st;
    s_file_size = (stat(s_path, &st) == 0 && st.st_size > 0) ? (uint32_t)st.st_size : 0;
}

/* Next slot in the round robin; the file it replaces is the oldest one. */
static void slot_advance(void)
{
    uint32_t idx = (s_slot % MAX_FILES) + 1;
    char path[sizeof(s_path)];
    snprintf(path, sizeof(path), "%s/panel_%u.log", PANEL_LOG_DIR, (unsigned)idx);
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size >= MAX_FILE_SIZE) {
        remove(path);
    }
    slot_use(idx);
}

/* Continues the newest file in the folder, so a reboot keeps one log running. */
static bool slot_open(void)
{
    if (mkdir(PANEL_LOG_DIR, 0775) != 0 && errno != EEXIST) {
        return false;
    }
    if (s_path[0] != '\0') {
        return true;
    }
    uint32_t best = 0;
    DIR *dir = opendir(PANEL_LOG_DIR);
    if (dir != NULL) {
        struct dirent *e;
        while ((e = readdir(dir)) != NULL) {
            unsigned idx = 0;
            if (sscanf(e->d_name, "panel_%u.log", &idx) == 1 && idx >= 1 && idx <= MAX_FILES &&
                idx > best) {
                best = idx;
            }
        }
        closedir(dir);
    }
    if (best == 0) {
        slot_use(1);
    } else {
        slot_use(best);
        if (s_file_size >= MAX_FILE_SIZE) {
            slot_advance();
        }
    }
    return true;
}

static void flush_to_sd(void)
{
    if (!s_local || s_ring == NULL || !sd_card_is_mounted()) {
        s_path[0] = '\0'; /* card gone or switch off: scan the folder again next time */
        return;
    }
    if (ring_used() == 0) {
        return;
    }
    if (!slot_open()) {
        static uint32_t last_warn;
        uint32_t now = xTaskGetTickCount() * portTICK_PERIOD_MS;
        if (now - last_warn > 30000) {
            last_warn = now;
            ESP_LOGW(TAG, "cannot use %s, local log paused", PANEL_LOG_DIR);
        }
        return;
    }
    FILE *f = fopen(s_path, "ab");
    if (f == NULL) {
        s_path[0] = '\0'; /* card removed or write protected: retry next cycle */
        return;
    }
    if (s_dropped > 0) {
        uint32_t dropped;
        portENTER_CRITICAL(&s_lock);
        dropped = s_dropped;
        s_dropped = 0;
        portEXIT_CRITICAL(&s_lock);
        int n = fprintf(f, "[panel_log] %u bytes of log dropped, PSRAM buffer full\n",
                        (unsigned)dropped);
        if (n > 0) {
            s_file_size += (uint32_t)n;
        }
    }
    uint8_t chunk[1024];
    size_t total = 0;
    bool ok = true;
    while (total < WRITE_PER_RUN) {
        size_t n = ring_pop(chunk, sizeof(chunk));
        if (n == 0) {
            break;
        }
        if (fwrite(chunk, 1, n, f) != n) {
            ok = false; /* card pulled while writing */
            break;
        }
        total += n;
        s_file_size += (uint32_t)n;
    }
    if (fclose(f) != 0) {
        ok = false;
    }
    if (!ok) {
        s_path[0] = '\0';
        return;
    }
    if (s_file_size >= MAX_FILE_SIZE) {
        slot_advance();
    }
}

static void writer_task(void *arg)
{
    (void)arg;
    for (;;) {
        flush_to_sd();
        vTaskDelay(pdMS_TO_TICKS(FLUSH_MS));
    }
}

/* ---------------- settings ---------------- */

/* Saving to flash disables the cache (PSRAM included), so the NVS write runs in
 * its own tiny internal RAM task. */
static void nvs_task(void *arg)
{
    (void)arg;
    for (;;) {
        xTaskNotifyWait(0, NOTIFY_SAVE, NULL, portMAX_DELAY);
        nvs_handle_t handle;
        if (nvs_open(NVS_NS, NVS_READWRITE, &handle) != ESP_OK) {
            continue;
        }
        nvs_set_u8(handle, NVS_KEY_LOCAL, s_local ? 1 : 0);
        nvs_set_u8(handle, NVS_KEY_UART, s_uart ? 1 : 0);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

static void load_settings(void)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NS, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    uint8_t on = 0;
    if (nvs_get_u8(handle, NVS_KEY_LOCAL, &on) == ESP_OK) {
        s_local = on != 0;
    }
    if (nvs_get_u8(handle, NVS_KEY_UART, &on) == ESP_OK) {
        s_uart = on != 0;
    }
    nvs_close(handle);
}

static void save_async(void)
{
    if (s_nvs_task != NULL) {
        xTaskNotify(s_nvs_task, NOTIFY_SAVE, eSetBits);
    }
}

esp_err_t panel_log_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    load_settings();
    s_ring = heap_caps_malloc(RING_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_ring == NULL) {
        ESP_LOGW(TAG, "no PSRAM for the log buffer: local log unavailable");
        s_local = false;
    }
    esp_log_set_vprintf(log_hook);
    if (s_ring != NULL &&
        xTaskCreateWithCaps(writer_task, "panel_log", WRITER_STACK, NULL, WRITER_PRIO, &s_writer,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGW(TAG, "log writer task creation failed: local log unavailable");
        s_writer = NULL;
        s_local = false;
    }
    if (xTaskCreate(nvs_task, "panel_nvs", NVS_STACK, NULL, WRITER_PRIO, &s_nvs_task) != pdPASS) {
        ESP_LOGW(TAG, "NVS task creation failed: the log switches will not persist");
        s_nvs_task = NULL;
    }
    s_inited = true;
    ESP_LOGI(TAG, "ready: serial log %s, local log %s (%s, %u KB PSRAM buffer, %u files of 1 MB)",
             s_uart ? "on" : "off", s_local ? "on" : "off", PANEL_LOG_DIR, (unsigned)(RING_SIZE / 1024),
             (unsigned)MAX_FILES);
    return ESP_OK;
}

void panel_log_set_local(bool on)
{
    if (s_local == on) {
        return;
    }
    s_local = on;
    if (!on) {
        s_path[0] = '\0';
    }
    ESP_LOGI(TAG, "local log (SD card) %s", on ? "on" : "off");
    save_async();
}

bool panel_log_local(void)
{
    return s_local;
}

void panel_log_set_uart(bool on)
{
    if (s_uart == on) {
        return;
    }
    if (on) {
        s_uart = true;
        ESP_LOGI(TAG, "serial log on");
    } else {
        ESP_LOGI(TAG, "serial log off");
        s_uart = false;
    }
    save_async();
}

bool panel_log_uart(void)
{
    return s_uart;
}

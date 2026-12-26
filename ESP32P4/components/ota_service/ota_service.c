/* Firmware upgrade of the panel and of the ESP32-PICO-D4 co-processor, see
 * ota_service.h. */
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_app_format.h"
#include "esp_app_desc.h"
#include "esp_hosted.h"

#include "ota_service.h"

static const char *TAG = "ota_service";

#define OTA_TASK_STACK   12288 /* PSRAM: file I/O and the SDIO link only */
#define OTA_TASK_PRIO    4
/* The panel image is written by a helper task with an internal RAM stack: the
 * esp_ota_*() calls disable the flash cache, and PSRAM (this task's stack) is
 * not accessible while they run. Its buffer is internal RAM for the same
 * reason: esp_ota_write() hands the pointer straight to the flash driver. */
#define OTA_FLASH_STACK  4096
#define OTA_READ_CHUNK   4096
#define OTA_REBOOT_MS    1500 /* pause after DONE so the UI can show 100 % */
#define OTA_UI_SETTLE_MS 300  /* see the comment in ota_task() */

/* The two apps that can be installed from the settings sheet, by the project
 * name of their app descriptor (esp_app_desc_t.project_name). */
#define OTA_P4_PROJECT    "knx_smart_panel_720"
#define OTA_PICO_PROJECT  "eh_cp_wifi_bt_audio"

typedef struct {
    ota_target_t target;
    char path[256];
} ota_job_t;

static volatile ota_state_t s_state = OTA_STATE_IDLE;
static volatile ota_target_t s_target = OTA_TARGET_P4;
static volatile int s_percent;
static char s_message[96] = "";
static volatile bool s_busy;
static char s_running_partition[16] = "";

bool ota_service_busy(void)
{
    return s_busy;
}

ota_state_t ota_service_state(void)
{
    return s_state;
}

ota_target_t ota_service_target(void)
{
    return s_target;
}

int ota_service_percent(void)
{
    return s_percent;
}

const char *ota_service_message(void)
{
    return s_message;
}

const char *ota_service_running_partition(void)
{
    return s_running_partition;
}

static void set_message(const char *text)
{
    snprintf(s_message, sizeof(s_message), "%s", text != NULL ? text : "");
}

static void set_failed(const char *why)
{
    set_message(why);
    s_state = OTA_STATE_FAILED;
    s_busy = false;
    ESP_LOGE(TAG, "OTA failed: %s", why);
}

/* ---------------- file inspection ---------------- */

static uint16_t target_chip_id(ota_target_t target)
{
    return target == OTA_TARGET_PICO ? (uint16_t)ESP_CHIP_ID_ESP32 : (uint16_t)ESP_CHIP_ID_ESP32P4;
}

static const char *target_project(ota_target_t target)
{
    return target == OTA_TARGET_PICO ? OTA_PICO_PROJECT : OTA_P4_PROJECT;
}

esp_err_t ota_service_check_file(ota_target_t target, const char *path, char *version, size_t version_len)
{
    if (version != NULL && version_len > 0) {
        version[0] = '\0';
    }
    if (path == NULL || path[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        ESP_LOGW(TAG, "cannot open %s", path);
        return ESP_ERR_NOT_FOUND;
    }
    const size_t need = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
    uint8_t head[sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t)];
    size_t got = fread(head, 1, need, f);
    fclose(f);
    if (got < need) {
        ESP_LOGW(TAG, "%s: too short (%u bytes)", path, (unsigned)got);
        return ESP_ERR_INVALID_SIZE;
    }

    const esp_image_header_t *hdr = (const esp_image_header_t *)head;
    if (hdr->magic != ESP_IMAGE_HEADER_MAGIC) {
        ESP_LOGW(TAG, "%s: not an ESP app image (magic 0x%02x)", path, hdr->magic);
        return ESP_FAIL;
    }
    if ((uint16_t)hdr->chip_id != target_chip_id(target)) {
        ESP_LOGW(TAG, "%s: image is for chip 0x%04x, target %d wants 0x%04x", path, (unsigned)hdr->chip_id,
                 (int)target, (unsigned)target_chip_id(target));
        return ESP_ERR_INVALID_ARG;
    }

    const esp_app_desc_t *desc =
        (const esp_app_desc_t *)(head + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t));
    if (desc->magic_word != ESP_APP_DESC_MAGIC_WORD) {
        ESP_LOGW(TAG, "%s: app descriptor magic 0x%08x", path, (unsigned)desc->magic_word);
        return ESP_FAIL;
    }
    char project[sizeof(desc->project_name) + 1];
    memcpy(project, desc->project_name, sizeof(desc->project_name));
    project[sizeof(desc->project_name)] = '\0';
    if (strcmp(project, target_project(target)) != 0) {
        ESP_LOGW(TAG, "%s: project \"%s\", target %d wants \"%s\"", path, project, (int)target,
                 target_project(target));
        return ESP_ERR_INVALID_ARG;
    }
    if (version != NULL && version_len > 0) {
        char ver[sizeof(desc->version) + 1];
        memcpy(ver, desc->version, sizeof(desc->version));
        ver[sizeof(desc->version)] = '\0';
        snprintf(version, version_len, "%s", ver);
    }
    ESP_LOGI(TAG, "%s: %s %s (%s)", path, project, version != NULL ? version : "", desc->date);
    return ESP_OK;
}

/* ---------------- flash helper (internal RAM) ---------------- */

/* esp_ota_begin/write/end/set_boot_partition run from a task whose stack is in
 * internal RAM, requested synchronously by the PSRAM OTA task. */

typedef enum {
    OTA_FLASH_NONE = 0,
    OTA_FLASH_BEGIN,
    OTA_FLASH_WRITE,
    OTA_FLASH_END,
    OTA_FLASH_ABORT,
    OTA_FLASH_SET_BOOT,
} ota_flash_op_t;

typedef struct {
    ota_flash_op_t op;
    size_t size;         /* BEGIN: image size, WRITE: byte count */
    const uint8_t *data; /* WRITE */
    esp_err_t result;
} ota_flash_job_t;

static TaskHandle_t s_flash_task;
static SemaphoreHandle_t s_flash_done;
static ota_flash_job_t s_flash_job;
static const esp_partition_t *s_flash_part;
static esp_ota_handle_t s_flash_handle;

static void ota_flash_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        ota_flash_op_t op = s_flash_job.op;
        if (op == OTA_FLASH_NONE) {
            xSemaphoreGive(s_flash_done); /* answers ota_flash_stop() */
            break;
        }
        esp_err_t err = ESP_OK;
        switch (op) {
        case OTA_FLASH_BEGIN:
            s_flash_part = esp_ota_get_next_update_partition(NULL);
            if (s_flash_part == NULL) {
                err = ESP_ERR_NOT_FOUND;
                break;
            }
            ESP_LOGI(TAG, "panel update: %.1f KB -> %s (0x%x)", (double)s_flash_job.size / 1024.0,
                     s_flash_part->label, (unsigned)s_flash_part->address);
            err = esp_ota_begin(s_flash_part, s_flash_job.size, &s_flash_handle);
            break;
        case OTA_FLASH_WRITE:
            err = esp_ota_write(s_flash_handle, s_flash_job.data, s_flash_job.size);
            break;
        case OTA_FLASH_END:
            err = esp_ota_end(s_flash_handle);
            break;
        case OTA_FLASH_ABORT:
            esp_ota_abort(s_flash_handle);
            break;
        case OTA_FLASH_SET_BOOT:
            err = esp_ota_set_boot_partition(s_flash_part);
            if (err == ESP_OK) {
                ESP_LOGI(TAG, "panel update written to %s, boot partition set", s_flash_part->label);
            }
            break;
        default:
            break;
        }
        s_flash_job.result = err;
        xSemaphoreGive(s_flash_done);
    }
    ESP_LOGI(TAG, "flash task done, %u B of its stack left", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    vTaskDelete(NULL);
}

static esp_err_t ota_flash_start(void)
{
    if (s_flash_done == NULL) {
        s_flash_done = xSemaphoreCreateBinary();
        if (s_flash_done == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (s_flash_task == NULL &&
        xTaskCreate(ota_flash_task, "ota_flash", OTA_FLASH_STACK, NULL, OTA_TASK_PRIO, &s_flash_task) != pdPASS) {
        s_flash_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static void ota_flash_stop(void)
{
    if (s_flash_task != NULL) {
        s_flash_job.op = OTA_FLASH_NONE;
        xTaskNotifyGive(s_flash_task);
        xSemaphoreTake(s_flash_done, portMAX_DELAY); /* wait until it left the job loop */
        s_flash_task = NULL;
    }
}

static esp_err_t ota_flash_call(ota_flash_op_t op, size_t size, const uint8_t *data)
{
    s_flash_job.op = op;
    s_flash_job.size = size;
    s_flash_job.data = data;
    s_flash_job.result = ESP_OK;
    xTaskNotifyGive(s_flash_task);
    xSemaphoreTake(s_flash_done, portMAX_DELAY);
    return s_flash_job.result;
}

/* ---------------- the upgrade itself ---------------- */

static esp_err_t ota_flash_p4(FILE *f, long size)
{
    esp_err_t err = ota_flash_start();
    if (err != ESP_OK) {
        set_failed("无法创建写 flash 的任务");
        return err;
    }

    err = ota_flash_call(OTA_FLASH_BEGIN, (size_t)size, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin: %s", esp_err_to_name(err));
        set_failed(err == ESP_ERR_NOT_FOUND ? "没有可写的 OTA 分区" : "无法开始写入 OTA 分区");
        goto out;
    }

    uint8_t *buf = heap_caps_malloc(OTA_READ_CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        ota_flash_call(OTA_FLASH_ABORT, 0, NULL);
        set_failed("内存不足");
        err = ESP_ERR_NO_MEM;
        goto out;
    }

    long written = 0;
    while (written < size) {
        size_t n = fread(buf, 1, OTA_READ_CHUNK, f);
        if (n == 0) {
            break;
        }
        err = ota_flash_call(OTA_FLASH_WRITE, n, buf);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write: %s", esp_err_to_name(err));
            break;
        }
        written += (long)n;
        s_percent = (int)((written * 100) / size);
    }
    heap_caps_free(buf);
    if (err != ESP_OK || written != size) {
        ota_flash_call(OTA_FLASH_ABORT, 0, NULL);
        set_failed("写入 OTA 分区失败");
        err = ESP_FAIL;
        goto out;
    }

    err = ota_flash_call(OTA_FLASH_END, 0, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end: %s", esp_err_to_name(err));
        set_failed("固件校验失败");
        goto out;
    }
    err = ota_flash_call(OTA_FLASH_SET_BOOT, 0, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition: %s", esp_err_to_name(err));
        set_failed("无法设置启动分区");
    }

out:
    ota_flash_stop();
    return err;
}

static esp_err_t ota_flash_pico(FILE *f, long size)
{
    /* The CP OTA RPC carries the image in chunks; the limit is the smallest
     * hosted transport (SDIO) minus the RPC envelope. The chunks are copied by
     * esp_hosted_cp_ota_write(), so the buffer can live in PSRAM (nothing here
     * touches the internal flash). */
    size_t chunk = EH_HOST_CP_OTA_CHUNK_MAX;
    if (chunk > OTA_READ_CHUNK) {
        chunk = OTA_READ_CHUNK;
    }
    ESP_LOGI(TAG, "PICO update: %.1f KB, %u byte chunks over ESP-Hosted", (double)size / 1024.0, (unsigned)chunk);

    esp_err_t err = esp_hosted_cp_ota_begin();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hosted_cp_ota_begin: %s", esp_err_to_name(err));
        set_failed("协处理器无响应（先打开 Wi-Fi 或蓝牙）");
        return err;
    }

    uint8_t *buf = heap_caps_malloc(chunk, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = heap_caps_malloc(chunk, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (buf == NULL) {
        set_failed("内存不足");
        return ESP_ERR_NO_MEM;
    }

    long written = 0;
    while (written < size) {
        size_t n = fread(buf, 1, chunk, f);
        if (n == 0) {
            break;
        }
        err = esp_hosted_cp_ota_write(buf, (uint32_t)n);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_hosted_cp_ota_write at %ld: %s", written, esp_err_to_name(err));
            break;
        }
        written += (long)n;
        s_percent = (int)((written * 100) / size);
    }
    heap_caps_free(buf);
    if (err != ESP_OK || written != size) {
        set_failed("传输出错");
        return ESP_FAIL;
    }

    err = esp_hosted_cp_ota_end();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hosted_cp_ota_end: %s", esp_err_to_name(err));
        set_failed("协处理器固件校验失败");
        return err;
    }
    err = esp_hosted_cp_ota_activate();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hosted_cp_ota_activate: %s", esp_err_to_name(err));
        set_failed("无法激活协处理器新固件");
        return err;
    }
    ESP_LOGW(TAG, "PICO update activated: the co-processor switches its boot slot and reboots");
    return ESP_OK;
}

static void ota_task(void *arg)
{
    ota_job_t *job = (ota_job_t *)arg;
    s_target = job->target;
    s_percent = 0;
    set_message("正在读取固件文件…");
    /* Let the progress dialog finish the repaint that the stage switch started
     * before the flash erase begins: the cache (and with it PSRAM) is
     * unavailable while the flash is written, and PPA transfers that are in
     * flight at that moment are lost, which leaves stale pixels on the panel. */
    vTaskDelay(pdMS_TO_TICKS(OTA_UI_SETTLE_MS));

    FILE *f = fopen(job->path, "rb");
    if (f == NULL) {
        set_failed("无法打开固件文件");
        heap_caps_free(job);
        vTaskDeleteWithCaps(NULL);
        return;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) {
        fclose(f);
        set_failed("固件文件是空的");
        heap_caps_free(job);
        vTaskDeleteWithCaps(NULL);
        return;
    }

    esp_err_t err = job->target == OTA_TARGET_PICO ? ota_flash_pico(f, size) : ota_flash_p4(f, size);
    fclose(f);

    if (err == ESP_OK) {
        s_percent = 100;
        s_state = OTA_STATE_DONE;
        s_busy = false;
        set_message(job->target == OTA_TARGET_PICO ? "协处理器升级完成，正在重启…" : "升级完成，正在重启…");
        ESP_LOGI(TAG, "OTA done (%s), restarting", job->target == OTA_TARGET_PICO ? "PICO" : "P4");
        ESP_LOGI(TAG, "ota task %u B of its stack left", (unsigned)uxTaskGetStackHighWaterMark(NULL));
        heap_caps_free(job);
        vTaskDelay(pdMS_TO_TICKS(OTA_REBOOT_MS));
        esp_restart();
    }
    ESP_LOGI(TAG, "ota task done, %u B of its stack left", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    heap_caps_free(job);
    vTaskDeleteWithCaps(NULL);
}

esp_err_t ota_service_start(ota_target_t target, const char *path)
{
    if (s_busy) {
        return ESP_ERR_INVALID_STATE;
    }
    if (path == NULL || path[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    ota_job_t *job = heap_caps_calloc(1, sizeof(*job), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (job == NULL) {
        return ESP_ERR_NO_MEM;
    }
    job->target = target;
    snprintf(job->path, sizeof(job->path), "%s", path);

    s_target = target;
    s_percent = 0;
    s_state = OTA_STATE_WRITING;
    s_busy = true;
    set_message("准备升级…");

    /* PSRAM stack: the worker only reads the SD card (panel image) or streams
     * over SDIO (co-processor image), neither of which disables the flash
     * cache. Anything that has to touch the internal flash is done by the
     * internal RAM helper task of ota_flash_p4(). */
    if (xTaskCreateWithCaps(ota_task, "ota", OTA_TASK_STACK, job, OTA_TASK_PRIO, NULL,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        heap_caps_free(job);
        set_failed("无法创建升级任务");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void ota_service_confirm_boot(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (running != NULL) {
        snprintf(s_running_partition, sizeof(s_running_partition), "%.*s", (int)(sizeof(s_running_partition) - 1),
                 running->label);
    }
    /* "pending verify" only after an OTA; a no-op on a normal boot. */
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGI(TAG, "booted from %s, image confirmed: %s", s_running_partition[0] != '\0' ? s_running_partition : "?",
             esp_err_to_name(err));
}

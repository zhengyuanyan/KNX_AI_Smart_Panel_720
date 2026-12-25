/* Firmware upgrade of the panel and of the ESP32-PICO-D4 co-processor, see
 * ota_service.h. */
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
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

#define OTA_TASK_STACK   8192 /* internal RAM: the flash is written here */
#define OTA_TASK_PRIO    4
#define OTA_READ_CHUNK   4096 /* internal RAM read buffer */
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

/* ---------------- the upgrade itself ---------------- */

static esp_err_t ota_flash_p4(FILE *f, long size)
{
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (part == NULL) {
        set_failed("没有可写的 OTA 分区");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "P4 update: %.1f KB -> %s (0x%x)", (double)size / 1024.0, part->label, (unsigned)part->address);

    esp_ota_handle_t handle = 0;
    esp_err_t err = esp_ota_begin(part, (size_t)size, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin: %s", esp_err_to_name(err));
        set_failed("无法开始写入 OTA 分区");
        return err;
    }

    uint8_t *buf = heap_caps_malloc(OTA_READ_CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        esp_ota_abort(handle);
        set_failed("内存不足");
        return ESP_ERR_NO_MEM;
    }

    long written = 0;
    while (written < size) {
        size_t n = fread(buf, 1, OTA_READ_CHUNK, f);
        if (n == 0) {
            break;
        }
        err = esp_ota_write(handle, buf, n);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write: %s", esp_err_to_name(err));
            break;
        }
        written += (long)n;
        s_percent = (int)((written * 100) / size);
    }
    heap_caps_free(buf);
    if (err != ESP_OK || written != size) {
        esp_ota_abort(handle);
        set_failed("写入 OTA 分区失败");
        return ESP_FAIL;
    }

    err = esp_ota_end(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end: %s", esp_err_to_name(err));
        set_failed("固件校验失败");
        return err;
    }
    err = esp_ota_set_boot_partition(part);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition: %s", esp_err_to_name(err));
        set_failed("无法设置启动分区");
        return err;
    }
    ESP_LOGI(TAG, "P4 update written to %s, boot partition set", part->label);
    return ESP_OK;
}

static esp_err_t ota_flash_pico(FILE *f, long size)
{
    /* The CP OTA RPC carries the image in chunks; the limit is the smallest
     * hosted transport (SDIO) minus the RPC envelope. */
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

    uint8_t *buf = heap_caps_malloc(chunk, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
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
        free(job);
        vTaskDelete(NULL);
        return;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) {
        fclose(f);
        set_failed("固件文件是空的");
        free(job);
        vTaskDelete(NULL);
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
        free(job);
        vTaskDelay(pdMS_TO_TICKS(OTA_REBOOT_MS));
        esp_restart();
    }
    free(job);
    vTaskDelete(NULL);
}

esp_err_t ota_service_start(ota_target_t target, const char *path)
{
    if (s_busy) {
        return ESP_ERR_INVALID_STATE;
    }
    if (path == NULL || path[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    ota_job_t *job = calloc(1, sizeof(*job));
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

    /* Internal RAM stack: esp_ota_write() disables the flash cache (PSRAM too). */
    if (xTaskCreate(ota_task, "ota", OTA_TASK_STACK, job, OTA_TASK_PRIO, NULL) != pdPASS) {
        free(job);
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

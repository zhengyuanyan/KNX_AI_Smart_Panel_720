#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "font_manager.h"
#include "font_storage.h"

static const char *TAG = "font_manager";
static lv_fs_drv_t s_fs_drv;
static bool s_initialized;

/* Small per-open-file read-ahead window. Glyph bitmaps are read from the W25Q64
 * on demand; nothing else is cached in RAM (no font/glyph cache). */
#define FM_FS_CACHE_SIZE FONT_STORAGE_FILE_CACHE_SIZE

static void *fs_open_cb(lv_fs_drv_t *drv, const char *path, lv_fs_mode_t mode)
{
    (void)drv;
    if ((mode & LV_FS_MODE_WR) != 0) {
        ESP_LOGW(TAG, "font storage is read-only: %s", path);
        return NULL;
    }
    font_storage_file_t *file = font_storage_open(path);
    if (file == NULL) {
        ESP_LOGW(TAG, "open failed: %s", path);
    }
    return file;
}

static lv_fs_res_t fs_close_cb(lv_fs_drv_t *drv, void *file_p)
{
    (void)drv;
    if (file_p == NULL) {
        return LV_FS_RES_INV_PARAM;
    }
    font_storage_close((font_storage_file_t *)file_p);
    return LV_FS_RES_OK;
}

static lv_fs_res_t fs_read_cb(lv_fs_drv_t *drv, void *file_p, void *buf, uint32_t btr, uint32_t *br)
{
    (void)drv;
    if (file_p == NULL || buf == NULL || br == NULL) {
        return LV_FS_RES_INV_PARAM;
    }
    *br = (uint32_t)font_storage_read((font_storage_file_t *)file_p, buf, btr);
    return LV_FS_RES_OK;
}

static lv_fs_res_t fs_seek_cb(lv_fs_drv_t *drv, void *file_p, uint32_t pos, lv_fs_whence_t whence)
{
    (void)drv;
    if (file_p == NULL) {
        return LV_FS_RES_INV_PARAM;
    }
    font_storage_seek_origin_t origin = FONT_STORAGE_SEEK_SET;
    if (whence == LV_FS_SEEK_CUR) {
        origin = FONT_STORAGE_SEEK_CUR;
    } else if (whence == LV_FS_SEEK_END) {
        origin = FONT_STORAGE_SEEK_END;
    }
    return font_storage_seek((font_storage_file_t *)file_p, (int32_t)pos, origin) ? LV_FS_RES_OK : LV_FS_RES_UNKNOWN;
}

static lv_fs_res_t fs_tell_cb(lv_fs_drv_t *drv, void *file_p, uint32_t *pos_p)
{
    (void)drv;
    if (file_p == NULL || pos_p == NULL) {
        return LV_FS_RES_INV_PARAM;
    }
    *pos_p = (uint32_t)font_storage_tell((font_storage_file_t *)file_p);
    return LV_FS_RES_OK;
}

esp_err_t font_manager_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }
    lv_fs_drv_init(&s_fs_drv);
    s_fs_drv.letter = FONT_MANAGER_DRIVE[0];
    s_fs_drv.cache_size = FM_FS_CACHE_SIZE;
    s_fs_drv.open_cb = fs_open_cb;
    s_fs_drv.close_cb = fs_close_cb;
    s_fs_drv.read_cb = fs_read_cb;
    s_fs_drv.seek_cb = fs_seek_cb;
    s_fs_drv.tell_cb = fs_tell_cb;
    lv_fs_drv_register(&s_fs_drv);
    s_initialized = true;
    if (font_storage_is_ready()) {
        ESP_LOGI(TAG, "LVGL drive %s -> W25Q64 LittleFS (on-demand glyph reads, %uB read-ahead)",
                 FONT_MANAGER_DRIVE, (unsigned)FM_FS_CACHE_SIZE);
    } else {
        ESP_LOGW(TAG, "LVGL drive %s registered but font storage (W25Q64) is not ready", FONT_MANAGER_DRIVE);
    }
    return ESP_OK;
}

lv_font_t *font_manager_load(const char *path)
{
    if (path == NULL) {
        return NULL;
    }
    lv_binfont_dsc_t dsc = {
        .path = path,
        .buffer = NULL,
        .buffer_size = 0,
        .dynamic_glyph_load = true,
    };
    lv_font_t *font = lv_binfont_create_ex(&dsc);
    if (font == NULL) {
        ESP_LOGE(TAG, "load bin font failed: %s", path);
        return NULL;
    }
    ESP_LOGI(TAG, "bin font loaded: %s (dynamic glyph load from W25Q64)", path);
    return font;
}

void font_manager_unload(lv_font_t *font)
{
    if (font != NULL) {
        lv_binfont_destroy(font);
    }
}

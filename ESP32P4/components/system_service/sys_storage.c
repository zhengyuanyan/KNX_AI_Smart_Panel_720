#include "esp_littlefs.h"
#include "esp_log.h"
#include "sys_storage.h"

static const char *TAG = "sys_storage";

esp_err_t sys_storage_init(void)
{
    esp_vfs_littlefs_conf_t conf = {
        .base_path = SYS_STORAGE_BASE_PATH,
        .partition_label = SYS_STORAGE_PARTITION_LABEL,
        .format_if_mount_failed = true,
        .dont_mount = false,
    };
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mount LittleFS failed: %s", esp_err_to_name(err));
        return err;
    }

    size_t total = 0;
    size_t used = 0;
    if (esp_littlefs_info(SYS_STORAGE_PARTITION_LABEL, &total, &used) == ESP_OK) {
        ESP_LOGI(TAG, "LittleFS mounted at %s: %u/%u bytes used", SYS_STORAGE_BASE_PATH,
                 (unsigned)used, (unsigned)total);
    } else {
        ESP_LOGI(TAG, "LittleFS mounted at %s", SYS_STORAGE_BASE_PATH);
    }
    return ESP_OK;
}

esp_err_t sys_storage_deinit(void)
{
    return esp_vfs_littlefs_unregister(SYS_STORAGE_PARTITION_LABEL);
}

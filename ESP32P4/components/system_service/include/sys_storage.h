#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SYS_STORAGE_BASE_PATH      "/littlefs"
#define SYS_STORAGE_PARTITION_LABEL "littlefs"

esp_err_t sys_storage_init(void);
esp_err_t sys_storage_deinit(void);

#ifdef __cplusplus
}
#endif

#pragma once

#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FONT_MANAGER_DRIVE "L:"

esp_err_t font_manager_init(void);
lv_font_t *font_manager_load(const char *path);
void font_manager_unload(lv_font_t *font);

#ifdef __cplusplus
}
#endif

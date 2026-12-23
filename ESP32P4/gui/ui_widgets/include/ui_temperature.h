#pragma once

#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_temperature ui_temperature_t;

ui_temperature_t *ui_temperature_create(lv_obj_t *parent, const char *label);
void ui_temperature_set_value(ui_temperature_t *temp, float celsius);
void ui_temperature_set_target(ui_temperature_t *temp, float celsius, bool visible);
void ui_temperature_set_label(ui_temperature_t *temp, const char *label);
void ui_temperature_destroy(ui_temperature_t *temp);

#ifdef __cplusplus
}
#endif

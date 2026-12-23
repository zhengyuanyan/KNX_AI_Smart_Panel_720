#pragma once

#include <stdint.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UI_AQI_GOOD = 0,
    UI_AQI_MODERATE,
    UI_AQI_UNHEALTHY_SENSITIVE,
    UI_AQI_UNHEALTHY,
    UI_AQI_VERY_UNHEALTHY,
    UI_AQI_HAZARDOUS,
} ui_aqi_level_t;

typedef struct ui_air_quality ui_air_quality_t;

ui_aqi_level_t ui_aqi_level_from_value(int32_t aqi);
const char *ui_aqi_level_text(ui_aqi_level_t level);
lv_color_t ui_aqi_level_color(ui_aqi_level_t level);

ui_air_quality_t *ui_air_quality_create(lv_obj_t *parent, const char *title);
void ui_air_quality_set_aqi(ui_air_quality_t *aq, int32_t aqi);
void ui_air_quality_set_details(ui_air_quality_t *aq, const char *details);
void ui_air_quality_set_title(ui_air_quality_t *aq, const char *title);
void ui_air_quality_destroy(ui_air_quality_t *aq);

#ifdef __cplusplus
}
#endif

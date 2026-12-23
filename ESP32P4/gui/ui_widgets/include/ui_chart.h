#pragma once

#include <stdint.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_chart ui_chart_t;

ui_chart_t *ui_chart_create(lv_obj_t *parent, const char *title, uint32_t points,
                            lv_coord_t height, int32_t min, int32_t max);
lv_obj_t *ui_chart_obj(ui_chart_t *chart);
lv_chart_series_t *ui_chart_add_series(ui_chart_t *chart, lv_color_t color);
void ui_chart_push(ui_chart_t *chart, lv_chart_series_t *series, int32_t value);
void ui_chart_set_title(ui_chart_t *chart, const char *title);
void ui_chart_set_range(ui_chart_t *chart, int32_t min, int32_t max);
void ui_chart_clear(ui_chart_t *chart, lv_chart_series_t *series);
void ui_chart_destroy(ui_chart_t *chart);

#ifdef __cplusplus
}
#endif

#pragma once

#include <stdint.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_gauge ui_gauge_t;

/* Circular arc gauge with centered value + unit and caption below. */
ui_gauge_t *ui_gauge_create(lv_obj_t *parent, const char *label, const char *unit,
                            int32_t min, int32_t max, uint16_t size);
void ui_gauge_set_value(ui_gauge_t *gauge, int32_t value);
int32_t ui_gauge_get_value(const ui_gauge_t *gauge);
void ui_gauge_set_label(ui_gauge_t *gauge, const char *label);
void ui_gauge_set_unit(ui_gauge_t *gauge, const char *unit);
void ui_gauge_set_color(ui_gauge_t *gauge, lv_color_t color);
void ui_gauge_destroy(ui_gauge_t *gauge);

#ifdef __cplusplus
}
#endif

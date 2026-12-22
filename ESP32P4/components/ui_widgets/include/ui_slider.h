#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_slider ui_slider_t;
typedef void (*ui_slider_cb_t)(ui_slider_t *slider, int32_t value, void *user_data);

/* Label + value text + touch-friendly horizontal slider. */
ui_slider_t *ui_slider_create(lv_obj_t *parent, const char *icon, const char *label,
                              int32_t min, int32_t max, int32_t value, const char *unit,
                              ui_slider_cb_t cb, void *user_data);
void ui_slider_set_value(ui_slider_t *slider, int32_t value);
int32_t ui_slider_get_value(const ui_slider_t *slider);
void ui_slider_set_range(ui_slider_t *slider, int32_t min, int32_t max);
void ui_slider_set_label(ui_slider_t *slider, const char *label);
void ui_slider_set_unit(ui_slider_t *slider, const char *unit);
void ui_slider_set_enabled(ui_slider_t *slider, bool enabled);
void ui_slider_destroy(ui_slider_t *slider);

#ifdef __cplusplus
}
#endif

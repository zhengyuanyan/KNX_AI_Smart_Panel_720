#pragma once

#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_switch ui_switch_t;
typedef void (*ui_switch_cb_t)(ui_switch_t *sw, bool on, void *user_data);

/* Row with optional icon + label and a large touch-friendly switch. */
ui_switch_t *ui_switch_create(lv_obj_t *parent, const char *icon, const char *label,
                              bool on, ui_switch_cb_t cb, void *user_data);
void ui_switch_set_on(ui_switch_t *sw, bool on);
bool ui_switch_get_on(const ui_switch_t *sw);
void ui_switch_set_label(ui_switch_t *sw, const char *label);
void ui_switch_set_icon(ui_switch_t *sw, const char *icon);
void ui_switch_set_enabled(ui_switch_t *sw, bool enabled);
void ui_switch_destroy(ui_switch_t *sw);

#ifdef __cplusplus
}
#endif

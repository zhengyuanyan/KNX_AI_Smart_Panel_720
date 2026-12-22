#pragma once

#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_status_bar ui_status_bar_t;
typedef void (*ui_status_bar_back_cb_t)(void *user_data);

ui_status_bar_t *ui_status_bar_create(lv_obj_t *parent);
void ui_status_bar_set_time(ui_status_bar_t *bar, const char *time_text, const char *date_text);
void ui_status_bar_set_knx(ui_status_bar_t *bar, bool online);
/* Radio icons, phone style: an icon is shown while its radio is switched on
 * and hidden while it is off; the most recently switched on icon moves to the
 * front of the icon group, the others line up behind it. */
void ui_status_bar_set_wifi(ui_status_bar_t *bar, bool on, bool connected);
void ui_status_bar_set_bt(ui_status_bar_t *bar, bool on, bool connected);
void ui_status_bar_set_title(ui_status_bar_t *bar, const char *title);
void ui_status_bar_set_back_visible(ui_status_bar_t *bar, bool visible);
void ui_status_bar_set_back_cb(ui_status_bar_t *bar, ui_status_bar_back_cb_t cb, void *user_data);
void ui_status_bar_destroy(ui_status_bar_t *bar);

#ifdef __cplusplus
}
#endif

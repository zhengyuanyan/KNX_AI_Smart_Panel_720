#pragma once

#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_NAVIGATION_MAX_ITEMS 8

typedef struct ui_navigation ui_navigation_t;
typedef void (*ui_navigation_cb_t)(int index, void *user_data);

/* Bottom navigation bar with evenly distributed icon+label items. */
ui_navigation_t *ui_navigation_create(lv_obj_t *parent, ui_navigation_cb_t cb, void *user_data);
int ui_navigation_add_item(ui_navigation_t *nav, const char *icon, const char *label);
void ui_navigation_set_active(ui_navigation_t *nav, int index);
int ui_navigation_get_active(const ui_navigation_t *nav);
void ui_navigation_set_item_label(ui_navigation_t *nav, int index, const char *label);
/* Shows / hides the bar; a hidden bar gives its height to the page content. */
void ui_navigation_set_visible(ui_navigation_t *nav, bool visible);
void ui_navigation_destroy(ui_navigation_t *nav);

#ifdef __cplusplus
}
#endif

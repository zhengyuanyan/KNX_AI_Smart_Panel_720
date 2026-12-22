#pragma once

/* Slide down settings & system information sheet, opened by pulling the home
 * page down and closed by swiping it up (phone style control centre). It is
 * built on top of the navigation root, so it covers the whole screen while it
 * is shown. The home page owns the lifetime: it calls attach() on create and
 * detach() on destroy. */

#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Builds the sheet inside `parent` (full screen container, e.g. ui_nav_root()).
 * It starts hidden above the screen. */
void ui_settings_sheet_attach(lv_obj_t *parent);
void ui_settings_sheet_detach(void);

void ui_settings_sheet_show(void);
void ui_settings_sheet_hide(void);
bool ui_settings_sheet_is_visible(void);

#ifdef __cplusplus
}
#endif

#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_card ui_card_t;

/* Rounded container card with an optional title and a flex-column body.
 * width/height accept any LVGL size value (px, LV_PCT(x), LV_SIZE_CONTENT). */
ui_card_t *ui_card_create(lv_obj_t *parent, const char *title, lv_coord_t width, lv_coord_t height);
lv_obj_t *ui_card_obj(ui_card_t *card);
lv_obj_t *ui_card_body(ui_card_t *card);
void ui_card_set_title(ui_card_t *card, const char *title);
void ui_card_destroy(ui_card_t *card);

#ifdef __cplusplus
}
#endif

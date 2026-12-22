#pragma once

#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UI_ICON_SIZE_SMALL = 0, /* 14 px LV_SYMBOL glyph */
    UI_ICON_SIZE_MEDIUM,    /* 24 px LV_SYMBOL glyph */
    UI_ICON_SIZE_LARGE,     /* 40 px LV_SYMBOL glyph */
} ui_icon_size_t;

typedef struct ui_icon ui_icon_t;

ui_icon_t *ui_icon_create(lv_obj_t *parent, const char *symbol, ui_icon_size_t size);
void ui_icon_set_symbol(ui_icon_t *icon, const char *symbol);
void ui_icon_set_color(ui_icon_t *icon, lv_color_t color);
void ui_icon_destroy(ui_icon_t *icon);

#ifdef __cplusplus
}
#endif

#pragma once

#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UI_BUTTON_STYLE_PRIMARY = 0,
    UI_BUTTON_STYLE_SECONDARY,
    UI_BUTTON_STYLE_GHOST,
    UI_BUTTON_STYLE_DANGER,
} ui_button_style_t;

typedef struct ui_button ui_button_t;
typedef void (*ui_button_cb_t)(ui_button_t *button, void *user_data);

/* icon may be an LV_SYMBOL_xxx glyph or NULL; text may be NULL for icon-only buttons. */
ui_button_t *ui_button_create(lv_obj_t *parent, const char *icon, const char *text,
                              ui_button_style_t style, ui_button_cb_t cb, void *user_data);
lv_obj_t *ui_button_obj(ui_button_t *button);
void ui_button_set_text(ui_button_t *button, const char *text);
void ui_button_set_icon(ui_button_t *button, const char *icon);
void ui_button_set_enabled(ui_button_t *button, bool enabled);
void ui_button_destroy(ui_button_t *button);

#ifdef __cplusplus
}
#endif

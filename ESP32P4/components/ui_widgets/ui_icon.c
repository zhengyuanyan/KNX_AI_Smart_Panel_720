#include <stdlib.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_icon.h"

struct ui_icon {
    lv_obj_t *label;
    ui_icon_size_t size;
};

ui_icon_t *ui_icon_create(lv_obj_t *parent, const char *symbol, ui_icon_size_t size)
{
    if (parent == NULL) {
        return NULL;
    }
    ui_icon_t *icon = calloc(1, sizeof(*icon));
    if (icon == NULL) {
        return NULL;
    }
    const ui_theme_t *th = ui_theme_get();
    icon->label = lv_label_create(parent);
    if (icon->label == NULL) {
        free(icon);
        return NULL;
    }
    icon->size = size;
    switch (size) {
    case UI_ICON_SIZE_LARGE:
        lv_obj_add_style(icon->label, &th->text_number, 0);
        break;
    case UI_ICON_SIZE_MEDIUM:
        lv_obj_add_style(icon->label, &th->text_icon, 0);
        break;
    case UI_ICON_SIZE_SMALL:
    default:
        lv_obj_add_style(icon->label, &th->text_icon_small, 0);
        break;
    }
    lv_label_set_text(icon->label, symbol != NULL ? symbol : LV_SYMBOL_DUMMY);
    return icon;
}

void ui_icon_set_symbol(ui_icon_t *icon, const char *symbol)
{
    if (icon == NULL || icon->label == NULL || symbol == NULL) {
        return;
    }
    lv_label_set_text(icon->label, symbol);
}

void ui_icon_set_color(ui_icon_t *icon, lv_color_t color)
{
    if (icon == NULL || icon->label == NULL) {
        return;
    }
    lv_obj_set_style_text_color(icon->label, color, 0);
}

void ui_icon_destroy(ui_icon_t *icon)
{
    if (icon == NULL) {
        return;
    }
    if (icon->label != NULL) {
        lv_obj_delete(icon->label);
    }
    free(icon);
}

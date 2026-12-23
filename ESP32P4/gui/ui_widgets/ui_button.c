#include <stdlib.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_button.h"

struct ui_button {
    lv_obj_t *obj;
    lv_obj_t *icon;
    lv_obj_t *text;
    ui_button_cb_t cb;
    void *user_data;
    ui_button_style_t style;
};

static void button_event_cb(lv_event_t *e)
{
    ui_button_t *btn = (ui_button_t *)lv_event_get_user_data(e);
    if (btn == NULL || lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    if (btn->cb != NULL) {
        btn->cb(btn, btn->user_data);
    }
}

static void button_apply_style(ui_button_t *btn)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_remove_style_all(btn->obj);
    switch (btn->style) {
    case UI_BUTTON_STYLE_SECONDARY:
        lv_obj_add_style(btn->obj, &th->button_secondary, 0);
        lv_obj_add_style(btn->obj, &th->button_secondary_pressed, LV_STATE_PRESSED);
        break;
    case UI_BUTTON_STYLE_GHOST:
        lv_obj_add_style(btn->obj, &th->button_ghost, 0);
        lv_obj_add_style(btn->obj, &th->button_secondary_pressed, LV_STATE_PRESSED);
        break;
    case UI_BUTTON_STYLE_DANGER:
        lv_obj_add_style(btn->obj, &th->button_danger, 0);
        lv_obj_add_style(btn->obj, &th->button_pressed, LV_STATE_PRESSED);
        break;
    case UI_BUTTON_STYLE_PRIMARY:
    default:
        lv_obj_add_style(btn->obj, &th->button, 0);
        lv_obj_add_style(btn->obj, &th->button_pressed, LV_STATE_PRESSED);
        break;
    }
    lv_obj_add_style(btn->obj, &th->button_disabled, LV_STATE_DISABLED);
}

ui_button_t *ui_button_create(lv_obj_t *parent, const char *icon, const char *text,
                              ui_button_style_t style, ui_button_cb_t cb, void *user_data)
{
    if (parent == NULL) {
        return NULL;
    }
    ui_button_t *btn = calloc(1, sizeof(*btn));
    if (btn == NULL) {
        return NULL;
    }
    btn->style = style;
    btn->cb = cb;
    btn->user_data = user_data;

    const ui_theme_t *th = ui_theme_get();
    btn->obj = lv_button_create(parent);
    if (btn->obj == NULL) {
        free(btn);
        return NULL;
    }
    button_apply_style(btn);
    lv_obj_set_size(btn->obj, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(btn->obj, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn->obj, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(btn->obj, false);

    if (icon != NULL) {
        btn->icon = lv_label_create(btn->obj);
        if (btn->icon != NULL) {
            lv_obj_set_style_text_font(btn->icon, th->font.icon, 0);
            lv_label_set_text(btn->icon, icon);
        }
    }
    if (text != NULL) {
        btn->text = lv_label_create(btn->obj);
        if (btn->text != NULL) {
            lv_label_set_text(btn->text, text);
        }
    }
    lv_obj_add_event_cb(btn->obj, button_event_cb, LV_EVENT_CLICKED, btn);
    return btn;
}

lv_obj_t *ui_button_obj(ui_button_t *button)
{
    return button != NULL ? button->obj : NULL;
}

void ui_button_set_text(ui_button_t *button, const char *text)
{
    if (button == NULL || button->obj == NULL || text == NULL) {
        return;
    }
    if (button->text == NULL) {
        button->text = lv_label_create(button->obj);
        if (button->text == NULL) {
            return;
        }
    }
    lv_label_set_text(button->text, text);
}

void ui_button_set_icon(ui_button_t *button, const char *icon)
{
    if (button == NULL || button->obj == NULL || icon == NULL) {
        return;
    }
    const ui_theme_t *th = ui_theme_get();
    if (button->icon == NULL) {
        button->icon = lv_label_create(button->obj);
        if (button->icon == NULL) {
            return;
        }
        lv_obj_set_style_text_font(button->icon, th->font.icon, 0);
        lv_obj_move_to_index(button->icon, 0);
    }
    lv_label_set_text(button->icon, icon);
}

void ui_button_set_enabled(ui_button_t *button, bool enabled)
{
    if (button == NULL || button->obj == NULL) {
        return;
    }
    if (enabled) {
        lv_obj_remove_state(button->obj, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(button->obj, LV_STATE_DISABLED);
    }
}

void ui_button_destroy(ui_button_t *button)
{
    if (button == NULL) {
        return;
    }
    if (button->obj != NULL) {
        lv_obj_delete(button->obj);
    }
    free(button);
}

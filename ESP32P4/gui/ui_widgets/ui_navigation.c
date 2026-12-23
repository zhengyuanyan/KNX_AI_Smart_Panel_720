#include <stdlib.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_navigation.h"

struct nav_item {
    lv_obj_t *btn;
    lv_obj_t *icon;
    lv_obj_t *label;
};

struct ui_navigation {
    lv_obj_t *bar;
    struct nav_item items[UI_NAVIGATION_MAX_ITEMS];
    int count;
    int active;
    ui_navigation_cb_t cb;
    void *user_data;
};

static void nav_item_cb(lv_event_t *e)
{
    ui_navigation_t *nav = (ui_navigation_t *)lv_event_get_user_data(e);
    if (nav == NULL || lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    lv_obj_t *target = lv_event_get_target_obj(e);
    for (int i = 0; i < nav->count; i++) {
        if (nav->items[i].btn == target) {
            if (nav->cb != NULL) {
                nav->cb(i, nav->user_data);
            }
            break;
        }
    }
}

ui_navigation_t *ui_navigation_create(lv_obj_t *parent, ui_navigation_cb_t cb, void *user_data)
{
    if (parent == NULL) {
        return NULL;
    }
    ui_navigation_t *nav = calloc(1, sizeof(*nav));
    if (nav == NULL) {
        return NULL;
    }
    nav->cb = cb;
    nav->user_data = user_data;
    nav->active = -1;

    const ui_theme_t *th = ui_theme_get();
    nav->bar = lv_obj_create(parent);
    if (nav->bar == NULL) {
        free(nav);
        return NULL;
    }
    lv_obj_add_style(nav->bar, &th->nav_bar, 0);
    lv_obj_set_size(nav->bar, LV_PCT(100), th->metrics.nav_bar_h);
    lv_obj_set_flex_flow(nav->bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(nav->bar, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(nav->bar, 6, 0);
    lv_obj_set_scrollable(nav->bar, false);
    return nav;
}

int ui_navigation_add_item(ui_navigation_t *nav, const char *icon, const char *label)
{
    if (nav == NULL || nav->bar == NULL || nav->count >= UI_NAVIGATION_MAX_ITEMS) {
        return -1;
    }
    const ui_theme_t *th = ui_theme_get();
    int idx = nav->count;
    lv_obj_t *btn = lv_button_create(nav->bar);
    if (btn == NULL) {
        return -1;
    }
    lv_obj_remove_style_all(btn);
    lv_obj_add_style(btn, &th->nav_item, 0);
    lv_obj_set_flex_grow(btn, 1);
    lv_obj_set_height(btn, LV_PCT(100));
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(btn, 2, 0);
    lv_obj_set_scrollable(btn, false);

    lv_obj_t *icon_label = lv_label_create(btn);
    if (icon_label != NULL) {
        lv_obj_set_style_text_font(icon_label, th->font.icon, 0);
        lv_label_set_text(icon_label, icon != NULL ? icon : LV_SYMBOL_DUMMY);
    }
    lv_obj_t *text_label = lv_label_create(btn);
    if (text_label != NULL) {
        lv_label_set_text(text_label, label != NULL ? label : "");
        /* Long page names of the ETS application are elided on one line
         * instead of widening the item (the items share the bar width). */
        lv_label_set_long_mode(text_label, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(text_label, LV_PCT(100));
        lv_obj_set_style_text_align(text_label, LV_TEXT_ALIGN_CENTER, 0);
        const lv_font_t *font = lv_obj_get_style_text_font(text_label, LV_PART_MAIN);
        if (font != NULL) {
            lv_obj_set_height(text_label, (lv_coord_t)lv_font_get_line_height(font));
        }
    }
    lv_obj_add_event_cb(btn, nav_item_cb, LV_EVENT_CLICKED, nav);

    nav->items[idx].btn = btn;
    nav->items[idx].icon = icon_label;
    nav->items[idx].label = text_label;
    nav->count++;
    return idx;
}

void ui_navigation_set_active(ui_navigation_t *nav, int index)
{
    if (nav == NULL) {
        return;
    }
    const ui_theme_t *th = ui_theme_get();
    for (int i = 0; i < nav->count; i++) {
        lv_obj_t *btn = nav->items[i].btn;
        if (btn == NULL) {
            continue;
        }
        if (i == index) {
            lv_obj_add_style(btn, &th->nav_item_active, 0);
        } else {
            lv_obj_remove_style(btn, &th->nav_item_active, 0);
        }
    }
    nav->active = index;
}

int ui_navigation_get_active(const ui_navigation_t *nav)
{
    return nav != NULL ? nav->active : -1;
}

void ui_navigation_set_item_label(ui_navigation_t *nav, int index, const char *label)
{
    if (nav == NULL || label == NULL || index < 0 || index >= nav->count) {
        return;
    }
    if (nav->items[index].label != NULL) {
        lv_label_set_text(nav->items[index].label, label);
    }
}

void ui_navigation_set_visible(ui_navigation_t *nav, bool visible)
{
    if (nav == NULL || nav->bar == NULL) {
        return;
    }
    lv_obj_set_hidden(nav->bar, !visible);
}

void ui_navigation_destroy(ui_navigation_t *nav)
{
    if (nav == NULL) {
        return;
    }
    if (nav->bar != NULL) {
        lv_obj_delete(nav->bar);
    }
    free(nav);
}

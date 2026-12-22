#include <stdlib.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_switch.h"

struct ui_switch {
    lv_obj_t *root;
    lv_obj_t *icon;
    lv_obj_t *label;
    lv_obj_t *sw;
    ui_switch_cb_t cb;
    void *user_data;
};

static void switch_event_cb(lv_event_t *e)
{
    ui_switch_t *sw = (ui_switch_t *)lv_event_get_user_data(e);
    if (sw == NULL || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    bool on = lv_obj_has_state(sw->sw, LV_STATE_CHECKED);
    if (sw->cb != NULL) {
        sw->cb(sw, on, sw->user_data);
    }
}

ui_switch_t *ui_switch_create(lv_obj_t *parent, const char *icon, const char *label,
                              bool on, ui_switch_cb_t cb, void *user_data)
{
    if (parent == NULL) {
        return NULL;
    }
    ui_switch_t *sw = calloc(1, sizeof(*sw));
    if (sw == NULL) {
        return NULL;
    }
    sw->cb = cb;
    sw->user_data = user_data;

    const ui_theme_t *th = ui_theme_get();
    sw->root = lv_obj_create(parent);
    if (sw->root == NULL) {
        free(sw);
        return NULL;
    }
    lv_obj_set_size(sw->root, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(sw->root, th->metrics.touch_min, 0);
    lv_obj_set_style_bg_opa(sw->root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(sw->root, 0, 0);
    lv_obj_set_style_shadow_width(sw->root, 0, 0);
    lv_obj_set_style_radius(sw->root, 0, 0);
    lv_obj_set_style_pad_all(sw->root, 0, 0);
    lv_obj_set_style_pad_column(sw->root, 10, 0);
    lv_obj_set_flex_flow(sw->root, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(sw->root, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(sw->root, false);

    lv_obj_t *left = lv_obj_create(sw->root);
    lv_obj_set_size(left, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(left, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(left, 0, 0);
    lv_obj_set_style_shadow_width(left, 0, 0);
    lv_obj_set_style_radius(left, 0, 0);
    lv_obj_set_style_pad_all(left, 0, 0);
    lv_obj_set_style_pad_column(left, 10, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(left, false);

    if (icon != NULL) {
        sw->icon = lv_label_create(left);
        if (sw->icon != NULL) {
            lv_obj_set_style_text_font(sw->icon, th->font.icon, 0);
            lv_obj_set_style_text_color(sw->icon, th->color.primary, 0);
            lv_label_set_text(sw->icon, icon);
        }
    }
    sw->label = lv_label_create(left);
    if (sw->label != NULL) {
        lv_obj_add_style(sw->label, &th->text, 0);
        lv_label_set_text(sw->label, label != NULL ? label : "");
    }

    sw->sw = lv_switch_create(sw->root);
    if (sw->sw != NULL) {
        ui_theme_style_switch(sw->sw);
        if (on) {
            lv_obj_add_state(sw->sw, LV_STATE_CHECKED);
        }
        lv_obj_add_event_cb(sw->sw, switch_event_cb, LV_EVENT_VALUE_CHANGED, sw);
    }
    return sw;
}

void ui_switch_set_on(ui_switch_t *sw, bool on)
{
    if (sw == NULL || sw->sw == NULL) {
        return;
    }
    if (on) {
        lv_obj_add_state(sw->sw, LV_STATE_CHECKED);
    } else {
        lv_obj_remove_state(sw->sw, LV_STATE_CHECKED);
    }
}

bool ui_switch_get_on(const ui_switch_t *sw)
{
    if (sw == NULL || sw->sw == NULL) {
        return false;
    }
    return lv_obj_has_state(sw->sw, LV_STATE_CHECKED);
}

void ui_switch_set_label(ui_switch_t *sw, const char *label)
{
    if (sw == NULL || sw->label == NULL || label == NULL) {
        return;
    }
    lv_label_set_text(sw->label, label);
}

void ui_switch_set_icon(ui_switch_t *sw, const char *icon)
{
    if (sw == NULL || sw->root == NULL || icon == NULL) {
        return;
    }
    const ui_theme_t *th = ui_theme_get();
    if (sw->icon == NULL) {
        sw->icon = lv_label_create(lv_obj_get_child(sw->root, 0));
        if (sw->icon == NULL) {
            return;
        }
        lv_obj_set_style_text_font(sw->icon, th->font.icon, 0);
        lv_obj_set_style_text_color(sw->icon, th->color.primary, 0);
        lv_obj_move_to_index(sw->icon, 0);
    }
    lv_label_set_text(sw->icon, icon);
}

void ui_switch_set_enabled(ui_switch_t *sw, bool enabled)
{
    if (sw == NULL || sw->root == NULL) {
        return;
    }
    if (enabled) {
        lv_obj_remove_state(sw->root, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(sw->root, LV_STATE_DISABLED);
    }
}

void ui_switch_destroy(ui_switch_t *sw)
{
    if (sw == NULL) {
        return;
    }
    if (sw->root != NULL) {
        lv_obj_delete(sw->root);
    }
    free(sw);
}

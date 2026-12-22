#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_slider.h"

struct ui_slider {
    lv_obj_t *root;
    lv_obj_t *icon;
    lv_obj_t *label;
    lv_obj_t *value_label;
    lv_obj_t *slider;
    char unit[12];
    int32_t min;
    int32_t max;
    int32_t value;
    ui_slider_cb_t cb;
    void *user_data;
};

static void value_text_update(ui_slider_t *s)
{
    if (s->value_label == NULL) {
        return;
    }
    char buf[32];
    if (s->unit[0] != '\0') {
        snprintf(buf, sizeof(buf), "%d %s", (int)s->value, s->unit);
    } else {
        snprintf(buf, sizeof(buf), "%d", (int)s->value);
    }
    lv_label_set_text(s->value_label, buf);
}

static void slider_event_cb(lv_event_t *e)
{
    ui_slider_t *s = (ui_slider_t *)lv_event_get_user_data(e);
    if (s == NULL || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    s->value = lv_slider_get_value(s->slider);
    value_text_update(s);
    if (s->cb != NULL) {
        s->cb(s, s->value, s->user_data);
    }
}

ui_slider_t *ui_slider_create(lv_obj_t *parent, const char *icon, const char *label,
                              int32_t min, int32_t max, int32_t value, const char *unit,
                              ui_slider_cb_t cb, void *user_data)
{
    if (parent == NULL) {
        return NULL;
    }
    ui_slider_t *s = calloc(1, sizeof(*s));
    if (s == NULL) {
        return NULL;
    }
    s->cb = cb;
    s->user_data = user_data;
    s->min = min;
    s->max = max;
    s->value = value;
    if (unit != NULL) {
        snprintf(s->unit, sizeof(s->unit), "%s", unit);
    }

    const ui_theme_t *th = ui_theme_get();
    s->root = lv_obj_create(parent);
    if (s->root == NULL) {
        free(s);
        return NULL;
    }
    lv_obj_set_size(s->root, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(s->root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s->root, 0, 0);
    lv_obj_set_style_shadow_width(s->root, 0, 0);
    lv_obj_set_style_radius(s->root, 0, 0);
    lv_obj_set_style_pad_all(s->root, 0, 0);
    /* The knob (UI_SLIDER_KNOB_D) and its shadow are much taller than the
     * UI_SLIDER_TRACK_H track: keep the knob radius plus the shadow room free
     * above the track (row gap to the label row) and below it, so neither the
     * knob nor its shadow is clipped by the card / the widget itself. */
    lv_obj_set_style_pad_row(s->root, UI_SLIDER_KNOB_PAD + UI_SLIDER_KNOB_SHADOW + 2, 0);
    lv_obj_set_style_pad_bottom(s->root, UI_SLIDER_KNOB_PAD + UI_SLIDER_KNOB_SHADOW + 2, 0);
    lv_obj_set_flex_flow(s->root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(s->root, false);

    lv_obj_t *header = lv_obj_create(s->root);
    lv_obj_set_size(header, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(header, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(header, 0, 0);
    lv_obj_set_style_shadow_width(header, 0, 0);
    lv_obj_set_style_radius(header, 0, 0);
    lv_obj_set_style_pad_all(header, 0, 0);
    lv_obj_set_style_pad_column(header, 8, 0);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(header, false);

    lv_obj_t *left = lv_obj_create(header);
    lv_obj_set_size(left, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(left, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(left, 0, 0);
    lv_obj_set_style_shadow_width(left, 0, 0);
    lv_obj_set_style_radius(left, 0, 0);
    lv_obj_set_style_pad_all(left, 0, 0);
    lv_obj_set_style_pad_column(left, 8, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(left, false);

    if (icon != NULL) {
        s->icon = lv_label_create(left);
        if (s->icon != NULL) {
            lv_obj_set_style_text_font(s->icon, th->font.icon, 0);
            lv_obj_set_style_text_color(s->icon, th->color.primary, 0);
            lv_label_set_text(s->icon, icon);
        }
    }
    s->label = lv_label_create(left);
    if (s->label != NULL) {
        lv_obj_add_style(s->label, &th->text, 0);
        lv_label_set_text(s->label, label != NULL ? label : "");
    }

    s->value_label = lv_label_create(header);
    if (s->value_label != NULL) {
        lv_obj_add_style(s->value_label, &th->text, 0);
        value_text_update(s);
    }

    s->slider = lv_slider_create(s->root);
    if (s->slider != NULL) {
        lv_obj_remove_style_all(s->slider);
        lv_obj_add_style(s->slider, &th->slider_track, LV_PART_MAIN);
        lv_obj_add_style(s->slider, &th->slider_indicator, LV_PART_INDICATOR);
        lv_obj_add_style(s->slider, &th->slider_knob, LV_PART_KNOB);
        /* The slider spans the card content width, so its bounds follow the card
         * automatically; the track style shrinks the track by
         * UI_SLIDER_TRACK_PAD at both ends for the knob (and its shadow). */
        lv_obj_set_size(s->slider, LV_PCT(100), UI_SLIDER_TRACK_H);
        lv_obj_set_ext_click_area(s->slider, UI_SLIDER_KNOB_R);
        lv_slider_set_range(s->slider, min, max);
        lv_slider_set_value(s->slider, value, LV_ANIM_OFF);
        lv_obj_add_event_cb(s->slider, slider_event_cb, LV_EVENT_VALUE_CHANGED, s);
    }
    return s;
}

void ui_slider_set_value(ui_slider_t *slider, int32_t value)
{
    if (slider == NULL || slider->slider == NULL) {
        return;
    }
    if (value < slider->min) {
        value = slider->min;
    } else if (value > slider->max) {
        value = slider->max;
    }
    slider->value = value;
    lv_slider_set_value(slider->slider, value, LV_ANIM_OFF);
    value_text_update(slider);
}

int32_t ui_slider_get_value(const ui_slider_t *slider)
{
    return slider != NULL ? slider->value : 0;
}

void ui_slider_set_range(ui_slider_t *slider, int32_t min, int32_t max)
{
    if (slider == NULL || slider->slider == NULL) {
        return;
    }
    slider->min = min;
    slider->max = max;
    lv_slider_set_range(slider->slider, min, max);
    if (slider->value < min) {
        ui_slider_set_value(slider, min);
    } else if (slider->value > max) {
        ui_slider_set_value(slider, max);
    }
}

void ui_slider_set_label(ui_slider_t *slider, const char *label)
{
    if (slider == NULL || slider->label == NULL || label == NULL) {
        return;
    }
    lv_label_set_text(slider->label, label);
}

void ui_slider_set_unit(ui_slider_t *slider, const char *unit)
{
    if (slider == NULL) {
        return;
    }
    snprintf(slider->unit, sizeof(slider->unit), "%s", unit != NULL ? unit : "");
    value_text_update(slider);
}

void ui_slider_set_enabled(ui_slider_t *slider, bool enabled)
{
    if (slider == NULL || slider->root == NULL) {
        return;
    }
    if (enabled) {
        lv_obj_remove_state(slider->root, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(slider->root, LV_STATE_DISABLED);
    }
}

void ui_slider_destroy(ui_slider_t *slider)
{
    if (slider == NULL) {
        return;
    }
    if (slider->root != NULL) {
        lv_obj_delete(slider->root);
    }
    free(slider);
}

#include <stdio.h>
#include <stdlib.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_temperature.h"

struct ui_temperature {
    lv_obj_t *root;
    lv_obj_t *value;
    lv_obj_t *unit;
    lv_obj_t *caption;
    lv_obj_t *target;
    float value_c;
    float target_c;
};

static void temperature_value_update(ui_temperature_t *t)
{
    if (t->value != NULL) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%.1f", (double)t->value_c);
        lv_label_set_text(t->value, buf);
    }
}

static void temperature_target_update(ui_temperature_t *t)
{
    if (t->target != NULL) {
        char buf[40];
        snprintf(buf, sizeof(buf), "目标 %.1f°C", (double)t->target_c);
        lv_label_set_text(t->target, buf);
    }
}

ui_temperature_t *ui_temperature_create(lv_obj_t *parent, const char *label)
{
    if (parent == NULL) {
        return NULL;
    }
    ui_temperature_t *t = calloc(1, sizeof(*t));
    if (t == NULL) {
        return NULL;
    }
    const ui_theme_t *th = ui_theme_get();
    t->root = lv_obj_create(parent);
    if (t->root == NULL) {
        free(t);
        return NULL;
    }
    lv_obj_set_size(t->root, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(t->root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(t->root, 0, 0);
    lv_obj_set_style_shadow_width(t->root, 0, 0);
    lv_obj_set_style_radius(t->root, 0, 0);
    lv_obj_set_style_pad_all(t->root, 0, 0);
    lv_obj_set_style_pad_row(t->root, 2, 0);
    lv_obj_set_flex_flow(t->root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(t->root, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(t->root, false);

    lv_obj_t *row = lv_obj_create(t->root);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_shadow_width(row, 0, 0);
    lv_obj_set_style_radius(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 4, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_scrollable(row, false);

    t->value = lv_label_create(row);
    if (t->value != NULL) {
        lv_obj_add_style(t->value, &th->text_number, 0);
        temperature_value_update(t);
    }
    t->unit = lv_label_create(row);
    if (t->unit != NULL) {
        lv_obj_add_style(t->unit, &th->text_muted, 0);
        lv_label_set_text(t->unit, "°C");
    }
    if (label != NULL) {
        t->caption = lv_label_create(t->root);
        if (t->caption != NULL) {
            lv_obj_add_style(t->caption, &th->text_small, 0);
            lv_label_set_text(t->caption, label);
        }
    }
    t->target = lv_label_create(t->root);
    if (t->target != NULL) {
        lv_obj_add_style(t->target, &th->text_small, 0);
        temperature_target_update(t);
        lv_obj_set_hidden(t->target, true);
    }
    return t;
}

void ui_temperature_set_value(ui_temperature_t *temp, float celsius)
{
    if (temp == NULL) {
        return;
    }
    temp->value_c = celsius;
    temperature_value_update(temp);
}

void ui_temperature_set_target(ui_temperature_t *temp, float celsius, bool visible)
{
    if (temp == NULL) {
        return;
    }
    temp->target_c = celsius;
    temperature_target_update(temp);
    if (temp->target != NULL) {
        if (visible) {
            lv_obj_set_hidden(temp->target, false);
        } else {
            lv_obj_set_hidden(temp->target, true);
        }
    }
}

void ui_temperature_set_label(ui_temperature_t *temp, const char *label)
{
    if (temp == NULL || temp->caption == NULL || label == NULL) {
        return;
    }
    lv_label_set_text(temp->caption, label);
}

void ui_temperature_destroy(ui_temperature_t *temp)
{
    if (temp == NULL) {
        return;
    }
    if (temp->root != NULL) {
        lv_obj_delete(temp->root);
    }
    free(temp);
}

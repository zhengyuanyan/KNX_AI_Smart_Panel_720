#include <stdio.h>
#include <stdlib.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_gauge.h"

struct ui_gauge {
    lv_obj_t *root;
    lv_obj_t *arc;
    lv_obj_t *value_label;
    lv_obj_t *unit_label;
    lv_obj_t *caption;
    int32_t min;
    int32_t max;
    int32_t value;
};

static void value_text_update(ui_gauge_t *g)
{
    if (g->value_label != NULL) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", (int)g->value);
        lv_label_set_text(g->value_label, buf);
    }
}

ui_gauge_t *ui_gauge_create(lv_obj_t *parent, const char *label, const char *unit,
                            int32_t min, int32_t max, uint16_t size)
{
    if (parent == NULL) {
        return NULL;
    }
    ui_gauge_t *g = calloc(1, sizeof(*g));
    if (g == NULL) {
        return NULL;
    }
    g->min = min;
    g->max = max;
    g->value = min;

    const ui_theme_t *th = ui_theme_get();
    g->root = lv_obj_create(parent);
    if (g->root == NULL) {
        free(g);
        return NULL;
    }
    lv_obj_set_size(g->root, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(g->root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(g->root, 0, 0);
    lv_obj_set_style_shadow_width(g->root, 0, 0);
    lv_obj_set_style_radius(g->root, 0, 0);
    lv_obj_set_style_pad_all(g->root, 0, 0);
    lv_obj_set_style_pad_row(g->root, 6, 0);
    lv_obj_set_flex_flow(g->root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(g->root, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(g->root, false);

    g->arc = lv_arc_create(g->root);
    if (g->arc != NULL) {
        lv_obj_remove_style_all(g->arc);
        lv_obj_add_style(g->arc, &th->arc_track, LV_PART_MAIN);
        lv_obj_add_style(g->arc, &th->arc_indicator, LV_PART_INDICATOR);
        lv_obj_set_size(g->arc, size, size);
        lv_arc_set_rotation(g->arc, 135);
        lv_arc_set_bg_angles(g->arc, 0, 270);
        lv_arc_set_range(g->arc, min, max);
        lv_arc_set_value(g->arc, g->value);
        lv_obj_set_clickable(g->arc, false);
        lv_obj_set_scrollable(g->arc, false);

        g->value_label = lv_label_create(g->arc);
        if (g->value_label != NULL) {
            lv_obj_add_style(g->value_label, &th->text_number, 0);
            lv_obj_center(g->value_label);
            value_text_update(g);
        }
        if (unit != NULL) {
            g->unit_label = lv_label_create(g->arc);
            if (g->unit_label != NULL) {
                lv_obj_add_style(g->unit_label, &th->text_small, 0);
                lv_label_set_text(g->unit_label, unit);
                lv_obj_align(g->unit_label, LV_ALIGN_CENTER, 0, 30);
            }
        }
    }
    if (label != NULL) {
        g->caption = lv_label_create(g->root);
        if (g->caption != NULL) {
            lv_obj_add_style(g->caption, &th->text_small, 0);
            lv_label_set_text(g->caption, label);
        }
    }
    return g;
}

void ui_gauge_set_value(ui_gauge_t *gauge, int32_t value)
{
    if (gauge == NULL) {
        return;
    }
    if (value < gauge->min) {
        value = gauge->min;
    } else if (value > gauge->max) {
        value = gauge->max;
    }
    gauge->value = value;
    if (gauge->arc != NULL) {
        lv_arc_set_value(gauge->arc, value);
    }
    value_text_update(gauge);
}

int32_t ui_gauge_get_value(const ui_gauge_t *gauge)
{
    return gauge != NULL ? gauge->value : 0;
}

void ui_gauge_set_label(ui_gauge_t *gauge, const char *label)
{
    if (gauge == NULL || label == NULL) {
        return;
    }
    if (gauge->caption == NULL && gauge->root != NULL) {
        gauge->caption = lv_label_create(gauge->root);
        if (gauge->caption == NULL) {
            return;
        }
        lv_obj_add_style(gauge->caption, &ui_theme_get()->text_small, 0);
    }
    if (gauge->caption != NULL) {
        lv_label_set_text(gauge->caption, label);
    }
}

void ui_gauge_set_unit(ui_gauge_t *gauge, const char *unit)
{
    if (gauge == NULL || unit == NULL || gauge->arc == NULL) {
        return;
    }
    if (gauge->unit_label == NULL) {
        gauge->unit_label = lv_label_create(gauge->arc);
        if (gauge->unit_label == NULL) {
            return;
        }
        lv_obj_add_style(gauge->unit_label, &ui_theme_get()->text_small, 0);
        lv_obj_align(gauge->unit_label, LV_ALIGN_CENTER, 0, 30);
    }
    lv_label_set_text(gauge->unit_label, unit);
}

void ui_gauge_set_color(ui_gauge_t *gauge, lv_color_t color)
{
    if (gauge == NULL || gauge->arc == NULL) {
        return;
    }
    lv_obj_set_style_arc_color(gauge->arc, color, LV_PART_INDICATOR);
}

void ui_gauge_destroy(ui_gauge_t *gauge)
{
    if (gauge == NULL) {
        return;
    }
    if (gauge->root != NULL) {
        lv_obj_delete(gauge->root);
    }
    free(gauge);
}

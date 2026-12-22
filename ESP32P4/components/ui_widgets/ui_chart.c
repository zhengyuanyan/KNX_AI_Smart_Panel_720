#include <stdlib.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_chart.h"

struct ui_chart {
    lv_obj_t *root;
    lv_obj_t *title;
    lv_obj_t *chart;
    int32_t min;
    int32_t max;
};

ui_chart_t *ui_chart_create(lv_obj_t *parent, const char *title, uint32_t points,
                            lv_coord_t height, int32_t min, int32_t max)
{
    if (parent == NULL) {
        return NULL;
    }
    ui_chart_t *c = calloc(1, sizeof(*c));
    if (c == NULL) {
        return NULL;
    }
    c->min = min;
    c->max = max;

    const ui_theme_t *th = ui_theme_get();
    c->root = lv_obj_create(parent);
    if (c->root == NULL) {
        free(c);
        return NULL;
    }
    lv_obj_set_size(c->root, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(c->root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(c->root, 0, 0);
    lv_obj_set_style_shadow_width(c->root, 0, 0);
    lv_obj_set_style_radius(c->root, 0, 0);
    lv_obj_set_style_pad_all(c->root, 0, 0);
    lv_obj_set_style_pad_row(c->root, 6, 0);
    lv_obj_set_flex_flow(c->root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(c->root, false);

    if (title != NULL) {
        c->title = lv_label_create(c->root);
        if (c->title != NULL) {
            lv_obj_add_style(c->title, &th->text_small, 0);
            lv_label_set_text(c->title, title);
        }
    }

    c->chart = lv_chart_create(c->root);
    if (c->chart != NULL) {
        lv_obj_add_style(c->chart, &th->chart, LV_PART_MAIN);
        lv_obj_add_style(c->chart, &th->chart_items, LV_PART_ITEMS);
        lv_obj_set_size(c->chart, LV_PCT(100), height);
        lv_chart_set_type(c->chart, LV_CHART_TYPE_LINE);
        lv_chart_set_point_count(c->chart, points > 0 ? points : 24);
        lv_chart_set_axis_range(c->chart, LV_CHART_AXIS_PRIMARY_Y, min, max);
        lv_chart_set_div_line_count(c->chart, 4, 0);
        lv_chart_set_update_mode(c->chart, LV_CHART_UPDATE_MODE_SHIFT);
        lv_obj_set_clickable(c->chart, false);
        lv_obj_set_scrollable(c->chart, false);
    }
    return c;
}

lv_obj_t *ui_chart_obj(ui_chart_t *chart)
{
    return chart != NULL ? chart->root : NULL;
}

lv_chart_series_t *ui_chart_add_series(ui_chart_t *chart, lv_color_t color)
{
    if (chart == NULL || chart->chart == NULL) {
        return NULL;
    }
    return lv_chart_add_series(chart->chart, color, LV_CHART_AXIS_PRIMARY_Y);
}

void ui_chart_push(ui_chart_t *chart, lv_chart_series_t *series, int32_t value)
{
    if (chart == NULL || chart->chart == NULL || series == NULL) {
        return;
    }
    lv_chart_set_next_value(chart->chart, series, value);
}

void ui_chart_set_title(ui_chart_t *chart, const char *title)
{
    if (chart == NULL || chart->root == NULL || title == NULL) {
        return;
    }
    if (chart->title == NULL) {
        chart->title = lv_label_create(chart->root);
        if (chart->title == NULL) {
            return;
        }
        lv_obj_add_style(chart->title, &ui_theme_get()->text_small, 0);
        lv_obj_move_to_index(chart->title, 0);
    }
    lv_label_set_text(chart->title, title);
}

void ui_chart_set_range(ui_chart_t *chart, int32_t min, int32_t max)
{
    if (chart == NULL || chart->chart == NULL) {
        return;
    }
    chart->min = min;
    chart->max = max;
    lv_chart_set_axis_range(chart->chart, LV_CHART_AXIS_PRIMARY_Y, min, max);
    lv_chart_refresh(chart->chart);
}

void ui_chart_clear(ui_chart_t *chart, lv_chart_series_t *series)
{
    if (chart == NULL || chart->chart == NULL || series == NULL) {
        return;
    }
    lv_chart_set_all_values(chart->chart, series, chart->min);
    lv_chart_refresh(chart->chart);
}

void ui_chart_destroy(ui_chart_t *chart)
{
    if (chart == NULL) {
        return;
    }
    if (chart->root != NULL) {
        lv_obj_delete(chart->root);
    }
    free(chart);
}

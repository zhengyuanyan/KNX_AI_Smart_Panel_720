#include <stdio.h>
#include <stdlib.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_air_quality.h"

struct ui_air_quality {
    lv_obj_t *root;
    lv_obj_t *title;
    lv_obj_t *badge;
    lv_obj_t *value;
    lv_obj_t *details;
    int32_t aqi;
    ui_aqi_level_t level;
};

ui_aqi_level_t ui_aqi_level_from_value(int32_t aqi)
{
    if (aqi <= 50) {
        return UI_AQI_GOOD;
    }
    if (aqi <= 100) {
        return UI_AQI_MODERATE;
    }
    if (aqi <= 150) {
        return UI_AQI_UNHEALTHY_SENSITIVE;
    }
    if (aqi <= 200) {
        return UI_AQI_UNHEALTHY;
    }
    if (aqi <= 300) {
        return UI_AQI_VERY_UNHEALTHY;
    }
    return UI_AQI_HAZARDOUS;
}

const char *ui_aqi_level_text(ui_aqi_level_t level)
{
    switch (level) {
    case UI_AQI_GOOD:
        return "优";
    case UI_AQI_MODERATE:
        return "良";
    case UI_AQI_UNHEALTHY_SENSITIVE:
        return "轻度污染";
    case UI_AQI_UNHEALTHY:
        return "中度污染";
    case UI_AQI_VERY_UNHEALTHY:
        return "重度污染";
    case UI_AQI_HAZARDOUS:
    default:
        return "严重污染";
    }
}

lv_color_t ui_aqi_level_color(ui_aqi_level_t level)
{
    const ui_palette_t *c = &ui_theme_get()->color;
    switch (level) {
    case UI_AQI_GOOD:
        return c->success;
    case UI_AQI_MODERATE:
        return c->warning;
    case UI_AQI_UNHEALTHY_SENSITIVE:
        return c->warning;
    case UI_AQI_UNHEALTHY:
        return c->danger;
    case UI_AQI_VERY_UNHEALTHY:
        return c->danger;
    case UI_AQI_HAZARDOUS:
    default:
        return c->danger;
    }
}

static void air_quality_update(ui_air_quality_t *aq)
{
    if (aq->value != NULL) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", (int)aq->aqi);
        lv_label_set_text(aq->value, buf);
    }
    aq->level = ui_aqi_level_from_value(aq->aqi);
    if (aq->badge != NULL) {
        lv_label_set_text(aq->badge, ui_aqi_level_text(aq->level));
        lv_obj_set_style_bg_color(aq->badge, ui_aqi_level_color(aq->level), 0);
    }
}

ui_air_quality_t *ui_air_quality_create(lv_obj_t *parent, const char *title)
{
    if (parent == NULL) {
        return NULL;
    }
    ui_air_quality_t *aq = calloc(1, sizeof(*aq));
    if (aq == NULL) {
        return NULL;
    }
    const ui_theme_t *th = ui_theme_get();
    aq->root = lv_obj_create(parent);
    if (aq->root == NULL) {
        free(aq);
        return NULL;
    }
    lv_obj_add_style(aq->root, &th->card, 0);
    lv_obj_set_scrollable(aq->root, false);
    lv_obj_set_size(aq->root, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(aq->root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(aq->root, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(aq->root, 8, 0);

    lv_obj_t *header = lv_obj_create(aq->root);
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

    aq->title = lv_label_create(header);
    if (aq->title != NULL) {
        lv_obj_add_style(aq->title, &th->text_small, 0);
        lv_label_set_text(aq->title, title != NULL ? title : "空气质量");
    }
    aq->badge = lv_label_create(header);
    if (aq->badge != NULL) {
        lv_obj_add_style(aq->badge, &th->badge, 0);
        lv_obj_add_style(aq->badge, &th->badge_text, 0);
        lv_label_set_text(aq->badge, "优");
    }

    lv_obj_t *row = lv_obj_create(aq->root);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_shadow_width(row, 0, 0);
    lv_obj_set_style_radius(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 8, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
    lv_obj_set_scrollable(row, false);

    aq->value = lv_label_create(row);
    if (aq->value != NULL) {
        lv_obj_add_style(aq->value, &th->text_number, 0);
        lv_label_set_text(aq->value, "0");
    }
    lv_obj_t *unit = lv_label_create(row);
    if (unit != NULL) {
        lv_obj_add_style(unit, &th->text_small, 0);
        lv_label_set_text(unit, "AQI");
    }

    aq->details = lv_label_create(aq->root);
    if (aq->details != NULL) {
        lv_obj_add_style(aq->details, &th->text_small, 0);
        lv_obj_set_width(aq->details, LV_PCT(100));
        lv_label_set_long_mode(aq->details, LV_LABEL_LONG_MODE_WRAP);
        lv_label_set_text(aq->details, "PM2.5 --  PM10 --  CO2 --");
    }
    air_quality_update(aq);
    return aq;
}

void ui_air_quality_set_aqi(ui_air_quality_t *aq, int32_t aqi)
{
    if (aq == NULL) {
        return;
    }
    aq->aqi = aqi;
    air_quality_update(aq);
}

void ui_air_quality_set_details(ui_air_quality_t *aq, const char *details)
{
    if (aq == NULL || aq->details == NULL || details == NULL) {
        return;
    }
    lv_label_set_text(aq->details, details);
}

void ui_air_quality_set_title(ui_air_quality_t *aq, const char *title)
{
    if (aq == NULL || aq->title == NULL || title == NULL) {
        return;
    }
    lv_label_set_text(aq->title, title);
}

void ui_air_quality_destroy(ui_air_quality_t *aq)
{
    if (aq == NULL) {
        return;
    }
    if (aq->root != NULL) {
        lv_obj_delete(aq->root);
    }
    free(aq);
}

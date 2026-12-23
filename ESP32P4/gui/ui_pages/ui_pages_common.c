#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "ui_core.h"
#include "ui_theme.h"
#include "device_model.h"
#include "knx_dpt.h"
#include "ui_pages_common.h"

#define PG_CARD_PAD 14 /* pg_card() padding, see below */

static bool s_busy;

/* ---------------- automatic sizing / positioning ---------------- */

lv_coord_t pg_content_width(void)
{
    const ui_theme_t *th = ui_theme_get();
    lv_coord_t w = (lv_coord_t)ui_core_hor_res() - 2 * th->metrics.screen_pad;
    return w > 0 ? w : (lv_coord_t)ui_core_hor_res();
}

lv_coord_t pg_card_inner_width(void)
{
    lv_coord_t w = pg_content_width() - 2 * PG_CARD_PAD;
    return w > 0 ? w : pg_content_width();
}

lv_coord_t pg_card_content_width(lv_coord_t card_w)
{
    lv_coord_t w = card_w - 2 * PG_CARD_PAD;
    return w > 0 ? w : card_w;
}

lv_coord_t pg_grid_cell_width(lv_coord_t inner_w, int cols, lv_coord_t gap)
{
    if (cols < 1) {
        cols = 1;
    }
    lv_coord_t w = (inner_w - gap * (cols - 1)) / cols;
    return w > 60 ? w : 60;
}

/* One text line: the label keeps the height of its font so longer texts are
 * elided with "..." instead of wrapping and pushing the layout around. */
static void label_one_line(lv_obj_t *label)
{
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
    const lv_font_t *font = lv_obj_get_style_text_font(label, LV_PART_MAIN);
    if (font != NULL) {
        lv_obj_set_height(label, (lv_coord_t)lv_font_get_line_height(font));
    }
}

void pg_label_fill(lv_obj_t *label)
{
    if (label == NULL) {
        return;
    }
    /* The flex layout gives the label exactly the width that is left next to
     * the fixed widgets of its row, so nothing can leave the card. */
    lv_obj_set_style_min_width(label, 0, 0);
    lv_obj_set_flex_grow(label, 1);
    label_one_line(label);
}

void pg_label_col_fill(lv_obj_t *label)
{
    if (label == NULL) {
        return;
    }
    /* Inside a pg_column() that grows in its row the label spans the whole
     * column width. */
    lv_obj_set_width(label, LV_PCT(100));
    label_one_line(label);
}

void pg_column_fill(lv_obj_t *column)
{
    if (column == NULL) {
        return;
    }
    lv_obj_set_style_min_width(column, 0, 0);
    lv_obj_set_flex_grow(column, 1);
}

bool pg_busy(void)
{
    return s_busy;
}

void pg_busy_set(bool busy)
{
    s_busy = busy;
}

/* ---------------- layout helpers ---------------- */

static lv_obj_t *plain_container(lv_obj_t *parent)
{
    lv_obj_t *obj = lv_obj_create(parent);
    if (obj == NULL) {
        return NULL;
    }
    lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_scrollable(obj, false);
    return obj;
}

lv_obj_t *pg_flat(lv_obj_t *parent)
{
    return plain_container(parent);
}

lv_obj_t *pg_root(lv_obj_t *parent)
{
    lv_obj_t *root = plain_container(parent);
    if (root == NULL) {
        return NULL;
    }
    lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_pad_bottom(root, 6, 0);
    lv_obj_set_style_pad_row(root, 12, 0);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(root, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scrollable(root, true);
    lv_obj_set_scroll_dir(root, LV_DIR_VER);
    return root;
}

lv_obj_t *pg_card(lv_obj_t *parent)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *card = lv_obj_create(parent);
    if (card == NULL) {
        return NULL;
    }
    lv_obj_add_style(card, &th->card, 0);
    lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_all(card, PG_CARD_PAD, 0);
    lv_obj_set_style_pad_row(card, 10, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scrollable(card, false);
    return card;
}

lv_obj_t *pg_row(lv_obj_t *parent)
{
    lv_obj_t *row = plain_container(parent);
    if (row == NULL) {
        return NULL;
    }
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_column(row, 10, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    return row;
}

lv_obj_t *pg_column(lv_obj_t *parent)
{
    lv_obj_t *col = plain_container(parent);
    if (col == NULL) {
        return NULL;
    }
    lv_obj_set_size(col, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_row(col, 2, 0);
    lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    return col;
}

lv_obj_t *pg_row_start(lv_obj_t *parent)
{
    lv_obj_t *row = plain_container(parent);
    if (row == NULL) {
        return NULL;
    }
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_column(row, 12, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    return row;
}

lv_obj_t *pg_label(lv_obj_t *parent, const lv_style_t *style, const char *text)
{
    lv_obj_t *label = lv_label_create(parent);
    if (label == NULL) {
        return NULL;
    }
    if (style != NULL) {
        lv_obj_add_style(label, style, 0);
    }
    lv_label_set_text(label, text != NULL ? text : "");
    return label;
}

lv_obj_t *pg_section(lv_obj_t *parent, const char *title, const char *trailing)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *row = pg_row(parent);
    if (row == NULL) {
        return NULL;
    }
    lv_obj_set_style_pad_hor(row, 4, 0);
    lv_obj_set_style_pad_top(row, 4, 0);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    /* The title takes the space left next to the trailing text and elides, so
     * long section titles stay inside the page. */
    pg_label_fill(pg_label(row, &th->text, title));
    if (trailing != NULL && trailing[0] != '\0') {
        lv_obj_t *right = pg_label(row, &th->text_small, trailing);
        if (right != NULL) {
            lv_obj_set_style_text_align(right, LV_TEXT_ALIGN_RIGHT, 0);
        }
    }
    return row;
}

lv_obj_t *pg_divider(lv_obj_t *parent)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *line = plain_container(parent);
    if (line == NULL) {
        return NULL;
    }
    lv_obj_set_size(line, LV_PCT(100), 2);
    lv_obj_set_style_radius(line, 1, 0);
    lv_obj_set_style_bg_color(line, th->color.outline, 0);
    lv_obj_set_style_bg_opa(line, LV_OPA_COVER, 0);
    return line;
}

lv_obj_t *pg_icon_box(lv_obj_t *parent, const char *glyph, lv_color_t color, lv_coord_t size)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *box = lv_obj_create(parent);
    if (box == NULL) {
        return NULL;
    }
    lv_obj_add_style(box, &th->card_alt, 0);
    lv_obj_set_size(box, size, size);
    lv_obj_set_style_pad_all(box, 0, 0);
    lv_obj_set_style_bg_color(box, color, 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_20, 0);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(box, false);

    lv_obj_t *label = pg_label(box, size >= 52 ? &th->text_title : &th->text, glyph);
    if (label != NULL) {
        lv_obj_set_style_text_color(label, color, 0);
    }
    return box;
}

static void pill_apply(lv_obj_t *pill, bool active)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_remove_style_all(pill);
    lv_obj_add_style(pill, active ? &th->button : &th->button_secondary, 0);
    lv_obj_add_style(pill, active ? &th->button_pressed : &th->button_secondary_pressed, LV_STATE_PRESSED);
    lv_obj_set_style_min_height(pill, 44, 0);
    lv_obj_set_style_min_width(pill, 72, 0);
    lv_obj_set_style_pad_hor(pill, 14, 0);
    lv_obj_set_style_pad_ver(pill, 8, 0);
    lv_obj_set_flex_flow(pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(pill, false);
    lv_obj_t *label = lv_obj_get_child(pill, 0);
    if (label != NULL) {
        lv_obj_set_style_text_color(label, active ? th->color.on_primary : th->color.text, 0);
    }
}

lv_obj_t *pg_pill(lv_obj_t *parent, const char *text, bool active, lv_event_cb_t cb, void *user_data)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *pill = lv_button_create(parent);
    if (pill == NULL) {
        return NULL;
    }
    /* Icon-less button: keep the text centred whatever width the pill gets
     * (content width or a grid cell width). */
    lv_obj_set_flex_flow(pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t *label = pg_label(pill, &th->text, text);
    if (label != NULL) {
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    }
    pill_apply(pill, active);
    if (cb != NULL) {
        lv_obj_add_event_cb(pill, cb, LV_EVENT_CLICKED, user_data);
    }
    return pill;
}

void pg_pill_set_active(lv_obj_t *pill, bool active)
{
    if (pill == NULL) {
        return;
    }
    pill_apply(pill, active);
}

lv_obj_t *pg_switch(lv_obj_t *parent, bool on, lv_event_cb_t cb, void *user_data)
{
    lv_obj_t *sw = lv_switch_create(parent);
    if (sw == NULL) {
        return NULL;
    }
    ui_theme_style_switch(sw);
    if (on) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    }
    if (cb != NULL) {
        lv_obj_add_event_cb(sw, cb, LV_EVENT_VALUE_CHANGED, user_data);
    }
    return sw;
}

void pg_switch_set_on(lv_obj_t *sw, bool on)
{
    if (sw == NULL) {
        return;
    }
    if (on) {
        lv_obj_add_state(sw, LV_STATE_CHECKED);
    } else {
        lv_obj_remove_state(sw, LV_STATE_CHECKED);
    }
}

bool pg_switch_get_on(lv_obj_t *sw)
{
    return sw != NULL && lv_obj_has_state(sw, LV_STATE_CHECKED);
}

lv_obj_t *pg_swatch(lv_obj_t *parent, uint32_t rgb, lv_event_cb_t cb, void *user_data)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *btn = lv_button_create(parent);
    if (btn == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, 46, 46);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(rgb), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_border_color(btn, th->color.outline, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    if (cb != NULL) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    }
    return btn;
}

lv_obj_t *pg_empty(lv_obj_t *parent, const char *glyph, const char *title, const char *hint)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *card = pg_card(parent);
    if (card == NULL) {
        return NULL;
    }
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_ver(card, 24, 0);
    pg_icon_box(card, glyph, th->color.text_muted, 56);
    pg_label(card, &th->text, title);
    if (hint != NULL) {
        lv_obj_t *label = pg_label(card, &th->text_small, hint);
        if (label != NULL) {
            lv_obj_set_style_max_width(label, pg_card_inner_width() - 2 * PG_CARD_PAD, 0);
            lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        }
    }
    return card;
}

/* ---------------- model helpers ---------------- */

const char *pg_kind_glyph(dm_device_kind_t kind)
{
    switch (kind) {
    case DM_KIND_AIR_CONDITIONER:
        return "空";
    case DM_KIND_CURTAIN:
        return "帘";
    case DM_KIND_SCENE_PANEL:
        return "场";
    case DM_KIND_SENSOR:
        return "感";
    case DM_KIND_FLOOR_HEATING:
        return "暖";
    case DM_KIND_SOCKET:
        return "电";
    case DM_KIND_LIGHT:
    case DM_KIND_DIMMER:
    default:
        return "灯";
    }
}

const char *pg_device_glyph(const dm_device_t *dev)
{
    if (dev == NULL) {
        return "设";
    }
    if (dev->glyph[0] != '\0') {
        return dev->glyph;
    }
    return pg_kind_glyph(dev->kind);
}

const char *pg_kind_title(dm_device_kind_t kind)
{
    switch (kind) {
    case DM_KIND_AIR_CONDITIONER:
        return "空调";
    case DM_KIND_CURTAIN:
        return "窗帘";
    case DM_KIND_SCENE_PANEL:
        return "场景面板";
    case DM_KIND_SENSOR:
        return "传感器";
    case DM_KIND_FLOOR_HEATING:
        return "地暖";
    case DM_KIND_SOCKET:
        return "插座";
    case DM_KIND_DIMMER:
        return "调光灯";
    case DM_KIND_LIGHT:
    default:
        return "开关";
    }
}

lv_color_t pg_kind_color(dm_device_kind_t kind)
{
    const ui_theme_t *th = ui_theme_get();
    switch (kind) {
    case DM_KIND_AIR_CONDITIONER:
    case DM_KIND_FLOOR_HEATING:
        return th->color.info;
    case DM_KIND_CURTAIN:
    case DM_KIND_SCENE_PANEL:
        return th->color.primary;
    case DM_KIND_SENSOR:
        return th->color.success;
    case DM_KIND_LIGHT:
    case DM_KIND_DIMMER:
    case DM_KIND_SOCKET:
    default:
        return th->color.warning;
    }
}

bool pg_device_has(const dm_device_t *dev, dm_field_type_t type)
{
    if (dev == NULL || type >= DM_FIELD_COUNT) {
        return false;
    }
    return (dev->field_mask & (1u << (unsigned)type)) != 0;
}

int pg_device_field_at(uint8_t device_id, int index)
{
    int count = 0;
    for (int i = 0; i < dm_field_count(); i++) {
        const dm_field_t *field = dm_field_get((uint8_t)i);
        if (field == NULL || field->device_id != device_id) {
            continue;
        }
        if (count == index) {
            return field->id;
        }
        count++;
    }
    return -1;
}

const char *pg_mode_text(const dm_field_t *field, uint8_t mode, char *buf, size_t len)
{
    if (field != NULL && field->dpt.main == 20 && field->dpt.sub == 102) {
        static const char *names[] = { "自动", "舒适", "待机", "节能", "保护" };
        if (mode < sizeof(names) / sizeof(names[0])) {
            snprintf(buf, len, "%s", names[mode]);
            return buf;
        }
    } else if (field != NULL && field->dpt.main == 20 && field->dpt.sub == 105) {
        static const char *names[] = { "自动", "制热", "预热", "制冷", "预冷", "夜间换气",
                                       "关闭", "测试", "应急制热", "送风", "自然冷却" };
        if (mode < sizeof(names) / sizeof(names[0])) {
            snprintf(buf, len, "%s", names[mode]);
            return buf;
        }
    }
    snprintf(buf, len, "模式 %u", (unsigned)mode);
    return buf;
}

int pg_mode_options(const dm_field_t *field, uint8_t *values, const char **labels, int max)
{
    static const uint8_t hvac_mode_values[] = { 0, 1, 2, 3 };
    static const char *hvac_mode_labels[] = { "自动", "舒适", "待机", "节能" };
    static const uint8_t hvac_ctrl_values[] = { 0, 1, 3, 9 };
    static const char *hvac_ctrl_labels[] = { "自动", "制热", "制冷", "送风" };
    static const uint8_t generic_values[] = { 0, 1 };
    static const char *generic_labels[] = { "自动", "手动" };

    const uint8_t *src_values = generic_values;
    const char **src_labels = generic_labels;
    int count = 2;
    if (field != NULL && field->dpt.main == 20 && field->dpt.sub == 102) {
        src_values = hvac_mode_values;
        src_labels = hvac_mode_labels;
        count = 4;
    } else if (field != NULL && field->dpt.main == 20 && field->dpt.sub == 105) {
        src_values = hvac_ctrl_values;
        src_labels = hvac_ctrl_labels;
        count = 4;
    }
    if (count > max) {
        count = max;
    }
    for (int i = 0; i < count; i++) {
        if (values != NULL) {
            values[i] = src_values[i];
        }
        if (labels != NULL) {
            labels[i] = src_labels[i];
        }
    }
    return count;
}

void pg_color_preset(int index, uint8_t *r, uint8_t *g, uint8_t *b, uint8_t *w)
{
    static const uint8_t presets[PG_COLOR_PRESET_COUNT][4] = {
        { 255, 180, 107, 0 },   /* 暖白 */
        { 0, 0, 0, 255 },       /* 纯白 (RGBW: W 全开) */
        { 244, 67, 54, 0 },     /* 红 */
        { 255, 152, 0, 0 },     /* 橙 */
        { 76, 175, 80, 0 },     /* 绿 */
        { 38, 198, 218, 0 },    /* 青 */
        { 33, 150, 243, 0 },    /* 蓝 */
        { 171, 123, 255, 0 },   /* 紫 */
    };
    if (index < 0 || index >= PG_COLOR_PRESET_COUNT) {
        index = 0;
    }
    if (r != NULL) {
        *r = presets[index][0];
    }
    if (g != NULL) {
        *g = presets[index][1];
    }
    if (b != NULL) {
        *b = presets[index][2];
    }
    if (w != NULL) {
        *w = presets[index][3];
    }
}

void pg_field_text(const dm_field_t *field, char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return;
    }
    if (field == NULL) {
        snprintf(buf, len, "--");
        return;
    }
    knx_value_t v;
    memset(&v, 0, sizeof(v));
    if (!dm_field_get_value(field->id, &v)) {
        snprintf(buf, len, "--");
        return;
    }
    switch (field->type) {
    case DM_FIELD_POWER:
    case DM_FIELD_LOCK:
    case DM_FIELD_ACTIVE:
        snprintf(buf, len, "%s", v.v.boolean ? "开" : "关");
        break;
    case DM_FIELD_LEVEL:
    case DM_FIELD_POSITION:
    case DM_FIELD_FAN:
        snprintf(buf, len, "%u%%", (unsigned)v.v.u8);
        break;
    case DM_FIELD_TARGET_TEMP:
    case DM_FIELD_CURRENT_TEMP:
        snprintf(buf, len, "%.1f °C", (double)v.v.f32);
        break;
    case DM_FIELD_HUMIDITY:
        snprintf(buf, len, "%.0f%%", (double)v.v.f32);
        break;
    case DM_FIELD_PM25:
        snprintf(buf, len, "%u μg/m³", (unsigned)v.v.u16);
        break;
    case DM_FIELD_CO2:
        snprintf(buf, len, "%u ppm", (unsigned)v.v.u16);
        break;
    case DM_FIELD_MODE:
        pg_mode_text(field, v.v.u8, buf, len);
        break;
    case DM_FIELD_SCENE:
        snprintf(buf, len, "场景 %u", (unsigned)v.v.scene.number + 1U);
        break;
    case DM_FIELD_COLOR:
        if (v.type == KNX_VAL_COLOR_RGBW) {
            snprintf(buf, len, "#%02X%02X%02X W%u", (unsigned)v.v.color.r, (unsigned)v.v.color.g,
                     (unsigned)v.v.color.b, (unsigned)v.v.color.w);
        } else {
            snprintf(buf, len, "#%02X%02X%02X", (unsigned)v.v.color.r, (unsigned)v.v.color.g,
                     (unsigned)v.v.color.b);
        }
        break;
    default:
        if (!knx_dpt_value_to_string(&field->dpt, &v, buf, len)) {
            snprintf(buf, len, "--");
        }
        break;
    }
}

void pg_system_text(dm_system_t id, char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return;
    }
    const dm_system_field_t *field = dm_system_get_by_id(id);
    knx_value_t v;
    memset(&v, 0, sizeof(v));
    if (field == NULL || !dm_system_value(id, &v)) {
        snprintf(buf, len, "--");
        return;
    }
    switch (id) {
    case DM_SYS_TIME:
        snprintf(buf, len, "%02u:%02u", (unsigned)v.v.time.hour, (unsigned)v.v.time.minute);
        break;
    case DM_SYS_DATE:
        snprintf(buf, len, "20%02u-%02u-%02u", (unsigned)v.v.date.year, (unsigned)v.v.date.month,
                 (unsigned)v.v.date.day);
        break;
    case DM_SYS_SCREEN_BRIGHTNESS:
        snprintf(buf, len, "%u%%", (unsigned)v.v.u8);
        break;
    case DM_SYS_SCREEN_LOCK:
        snprintf(buf, len, "%s", v.v.boolean ? "已锁定" : "未锁定");
        break;
    case DM_SYS_SCREEN_ON:
        snprintf(buf, len, "%s", v.v.boolean ? "亮屏" : "灭屏");
        break;
    case DM_SYS_PROXIMITY_ENABLE:
        snprintf(buf, len, "%s", v.v.boolean ? "已禁用" : "已启用");
        break;
    case DM_SYS_MAIN_SCENE:
        snprintf(buf, len, "场景 %u", (unsigned)v.v.scene.number + 1U);
        break;
    default:
        if (v.type == KNX_VAL_BOOL) {
            snprintf(buf, len, "%s", v.v.boolean ? "开" : "关");
        } else if (!knx_dpt_value_to_string(&field->dpt, &v, buf, len)) {
            snprintf(buf, len, "--");
        }
        break;
    }
}

static void append_part(char *buf, size_t len, size_t *used, const char *part)
{
    if (part == NULL || part[0] == '\0' || *used + 1 >= len) {
        return;
    }
    int n = snprintf(buf + *used, len - *used, "%s%s", *used > 0 ? " · " : "", part);
    if (n > 0) {
        *used += (size_t)n;
        if (*used >= len) {
            *used = len - 1;
        }
    }
}

void pg_device_state_text(const dm_device_t *dev, char *buf, size_t len, lv_color_t *color)
{
    if (buf == NULL || len == 0) {
        return;
    }
    buf[0] = '\0';
    if (dev == NULL) {
        return;
    }
    const ui_theme_t *th = ui_theme_get();
    if (color != NULL) {
        *color = th->color.text_muted;
    }

    int power_id = dm_field_find(dev->id, DM_FIELD_POWER);
    if (power_id >= 0) {
        knx_value_t v;
        memset(&v, 0, sizeof(v));
        if (dm_field_get_value((uint8_t)power_id, &v)) {
            if (color != NULL) {
                *color = v.v.boolean ? th->color.success : th->color.text_muted;
            }
            size_t used = 0;
            append_part(buf, len, &used, v.v.boolean ? "● 已开启" : "● 已关闭");
        }
    }

    size_t used = strlen(buf);
    char part[32];
    for (int i = 0; i < dm_field_count(); i++) {
        const dm_field_t *field = dm_field_get((uint8_t)i);
        if (field == NULL || field->device_id != dev->id || field->type == DM_FIELD_POWER ||
            field->type == DM_FIELD_LOCK) {
            continue;
        }
        pg_field_text(field, part, sizeof(part));
        if (strcmp(part, "--") == 0) {
            continue;
        }
        append_part(buf, len, &used, part);
    }
    if (buf[0] == '\0') {
        snprintf(buf, len, "暂无数据");
    }
}

void pg_field_number_text(const dm_field_t *field, char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return;
    }
    if (field == NULL) {
        snprintf(buf, len, "--");
        return;
    }
    knx_value_t v;
    memset(&v, 0, sizeof(v));
    if (!dm_field_get_value(field->id, &v)) {
        snprintf(buf, len, "--");
        return;
    }
    switch (field->type) {
    case DM_FIELD_CURRENT_TEMP:
    case DM_FIELD_TARGET_TEMP:
        snprintf(buf, len, "%.1f", (double)v.v.f32);
        break;
    case DM_FIELD_HUMIDITY:
        snprintf(buf, len, "%.0f", (double)v.v.f32);
        break;
    case DM_FIELD_PM25:
        snprintf(buf, len, "%u", (unsigned)v.v.u16);
        break;
    case DM_FIELD_CO2:
        snprintf(buf, len, "%u", (unsigned)v.v.u16);
        break;
    case DM_FIELD_LEVEL:
    case DM_FIELD_POSITION:
    case DM_FIELD_FAN:
        snprintf(buf, len, "%u", (unsigned)v.v.u8);
        break;
    default:
        pg_field_text(field, buf, len);
        break;
    }
}

static void header_switch_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    lv_obj_t *sw = lv_event_get_current_target(e);
    uint8_t device_id = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    dm_set_power(device_id, lv_obj_has_state(sw, LV_STATE_CHECKED));
}

lv_obj_t *pg_device_header(lv_obj_t *parent, uint8_t device_id, lv_obj_t **switch_out)
{
    if (switch_out != NULL) {
        *switch_out = NULL;
    }
    const dm_device_t *dev = dm_device_find(device_id);
    if (dev == NULL) {
        return NULL;
    }
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *row = pg_row_start(parent);
    if (row == NULL) {
        return NULL;
    }
    pg_icon_box(row, pg_device_glyph(dev), pg_kind_color(dev->kind), 44);

    bool with_switch = pg_device_has(dev, DM_FIELD_POWER);
    /* The text column takes the space left next to the icon and the switch /
     * chevron: its width and position follow the layout automatically. */
    lv_obj_t *col = pg_column(row);
    if (col != NULL) {
        pg_column_fill(col);
        lv_obj_t *name = pg_label(col, &th->text, dev->name);
        if (name != NULL) {
            pg_label_col_fill(name);
        }
    }

    char state_text[96];
    lv_color_t state_color;
    pg_device_state_text(dev, state_text, sizeof(state_text), &state_color);
    lv_obj_t *state = NULL;
    if (col != NULL) {
        state = pg_label(col, &th->text_small, state_text);
        if (state != NULL) {
            lv_obj_set_style_text_color(state, state_color, 0);
            pg_label_col_fill(state);
        }
    }

    if (with_switch) {
        bool on = false;
        dm_get_bool(device_id, DM_FIELD_POWER, &on);
        lv_obj_t *sw = pg_switch(row, on, header_switch_cb, (void *)(uintptr_t)device_id);
        if (switch_out != NULL) {
            *switch_out = sw;
        }
    } else {
        lv_obj_t *chevron = pg_label(row, &th->text_icon_small, LV_SYMBOL_RIGHT);
        if (chevron != NULL) {
            lv_obj_set_style_text_font(chevron, th->font.icon, 0);
        }
    }
    return state;
}

void pg_device_refresh(uint8_t device_id, lv_obj_t *state_label, lv_obj_t *sw)
{
    const dm_device_t *dev = dm_device_find(device_id);
    if (dev == NULL) {
        return;
    }
    if (state_label != NULL) {
        char state_text[96];
        lv_color_t state_color;
        pg_device_state_text(dev, state_text, sizeof(state_text), &state_color);
        lv_label_set_text(state_label, state_text);
        lv_obj_set_style_text_color(state_label, state_color, 0);
    }
    if (sw != NULL) {
        bool on = false;
        dm_get_bool(device_id, DM_FIELD_POWER, &on);
        pg_switch_set_on(sw, on);
    }
}

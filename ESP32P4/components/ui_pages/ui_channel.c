#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_widgets.h"
#include "device_model.h"
#include "ui_pages_common.h"
#include "ui_channel.h"

#define CHANNEL_FIELD_MAX 12
#define CHANNEL_SCENE_BUTTONS 8
#define CHANNEL_TEMP_MIN 16.0f
#define CHANNEL_TEMP_MAX 30.0f
#define CHANNEL_TEMP_STEP 0.5f

typedef struct {
    uint8_t field_id;
    dm_field_type_t type;
    lv_obj_t *value;
    lv_obj_t *sw;
    ui_slider_t *slider;
    lv_obj_t *pills[4];
    uint8_t pill_values[4];
    int pill_count;
} channel_field_t;

struct ui_channel {
    uint8_t device_id;
    lv_obj_t *state;
    lv_obj_t *power_sw;
    channel_field_t fields[CHANNEL_FIELD_MAX];
    int field_count;
};

static channel_field_t *field_add(ui_channel_t *ch, uint8_t field_id, dm_field_type_t type)
{
    if (ch->field_count >= CHANNEL_FIELD_MAX) {
        return NULL;
    }
    channel_field_t *entry = &ch->fields[ch->field_count++];
    memset(entry, 0, sizeof(*entry));
    entry->field_id = field_id;
    entry->type = type;
    return entry;
}

static void field_switch_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    lv_obj_t *sw = lv_event_get_current_target(e);
    uint8_t field_id = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    knx_value_t v = knx_value_bool(lv_obj_has_state(sw, LV_STATE_CHECKED));
    dm_field_write(field_id, &v);
}

static void field_slider_cb(ui_slider_t *slider, int32_t value, void *user_data)
{
    (void)slider;
    if (pg_busy()) {
        return;
    }
    uint8_t field_id = (uint8_t)(uintptr_t)user_data;
    knx_value_t v = knx_value_u8((uint8_t)value);
    dm_field_write(field_id, &v);
}

static void field_preset_cb(lv_event_t *e)
{
    if (pg_busy()) {
        return;
    }
    uintptr_t tag = (uintptr_t)lv_event_get_user_data(e);
    uint8_t field_id = (uint8_t)(tag >> 8);
    uint8_t value = (uint8_t)(tag & 0xFF);
    knx_value_t v = knx_value_u8(value);
    dm_field_write(field_id, &v);
}

static void field_temp_cb(lv_event_t *e)
{
    if (pg_busy()) {
        return;
    }
    uintptr_t tag = (uintptr_t)lv_event_get_user_data(e);
    uint8_t field_id = (uint8_t)(tag >> 8);
    int delta = (tag & 0xFF) == 1 ? 1 : -1;
    float target = 24.0f;
    knx_value_t in;
    memset(&in, 0, sizeof(in));
    if (dm_field_get_value(field_id, &in) && in.type == KNX_VAL_FLOAT) {
        target = in.v.f32;
    }
    target += (float)delta * CHANNEL_TEMP_STEP;
    if (target < CHANNEL_TEMP_MIN) {
        target = CHANNEL_TEMP_MIN;
    }
    if (target > CHANNEL_TEMP_MAX) {
        target = CHANNEL_TEMP_MAX;
    }
    knx_value_t out = knx_value_float(target);
    dm_field_write(field_id, &out);
}

static void field_mode_cb(lv_event_t *e)
{
    if (pg_busy()) {
        return;
    }
    uintptr_t tag = (uintptr_t)lv_event_get_user_data(e);
    uint8_t field_id = (uint8_t)(tag >> 8);
    uint8_t mode = (uint8_t)(tag & 0xFF);
    knx_value_t v = knx_value_u8(mode);
    dm_field_write(field_id, &v);
}

static void field_scene_cb(lv_event_t *e)
{
    if (pg_busy()) {
        return;
    }
    uintptr_t tag = (uintptr_t)lv_event_get_user_data(e);
    uint8_t field_id = (uint8_t)(tag >> 8);
    uint8_t scene = (uint8_t)(tag & 0xFF);
    knx_value_t v = knx_value_scene((uint8_t)(scene - 1U), false);
    dm_field_write(field_id, &v);
}

static void field_color_cb(lv_event_t *e)
{
    if (pg_busy()) {
        return;
    }
    uintptr_t tag = (uintptr_t)lv_event_get_user_data(e);
    uint8_t field_id = (uint8_t)(tag >> 8);
    int preset = (int)(tag & 0xFF);
    uint8_t r, g, b, w;
    pg_color_preset(preset, &r, &g, &b, &w);
    const dm_field_t *field = dm_field_get(field_id);
    knx_value_t v = (field != NULL && field->dpt.main == 251) ? knx_value_rgbw(r, g, b, w)
                                                              : knx_value_rgb(r, g, b);
    dm_field_write(field_id, &v);
}

static void build_field(ui_channel_t *ch, lv_obj_t *card, const dm_field_t *field)
{
    const ui_theme_t *th = ui_theme_get();
    channel_field_t *entry = field_add(ch, field->id, field->type);

    switch (field->type) {
    case DM_FIELD_LOCK:
    case DM_FIELD_ACTIVE: {
        lv_obj_t *row = pg_row(card);
        if (row == NULL) {
            return;
        }
        pg_label_fill(pg_label(row, &th->text, field->name));
        lv_obj_t *sw = pg_switch(row, false, field_switch_cb, (void *)(uintptr_t)field->id);
        if (entry != NULL) {
            entry->sw = sw;
        }
        break;
    }
    case DM_FIELD_LEVEL:
    case DM_FIELD_FAN:
    case DM_FIELD_POSITION: {
        ui_slider_t *slider = ui_slider_create(card, NULL, field->name, 0, 100, 0, "%",
                                               field_slider_cb, (void *)(uintptr_t)field->id);
        if (entry != NULL) {
            entry->slider = slider;
        }
        if (field->type == DM_FIELD_POSITION) {
            static const char *labels[3] = { "关闭", "半开", "打开" };
            static const uint8_t values[3] = { 0, 50, 100 };
            lv_obj_t *row = pg_row_start(card);
            if (row == NULL) {
                return;
            }
            lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                                  LV_FLEX_ALIGN_CENTER);
            for (int i = 0; i < 3; i++) {
                pg_pill(row, labels[i], false, field_preset_cb,
                        (void *)(uintptr_t)((((uint32_t)field->id) << 8) | values[i]));
            }
        }
        break;
    }
    case DM_FIELD_TARGET_TEMP: {
        lv_obj_t *row = pg_row(card);
        if (row == NULL) {
            return;
        }
        pg_label_fill(pg_label(row, &th->text, field->name));
        lv_obj_t *controls = pg_row_start(row);
        if (controls == NULL) {
            return;
        }
        lv_obj_set_width(controls, LV_SIZE_CONTENT);
        pg_pill(controls, "-", false, field_temp_cb, (void *)(uintptr_t)(((uint32_t)field->id) << 8));
        lv_obj_t *value = pg_label(controls, &th->text_title, "--");
        if (value != NULL) {
            lv_obj_set_style_min_width(value, pg_grid_cell_width(pg_card_inner_width(), 6, 0), 0);
            lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_CENTER, 0);
            if (entry != NULL) {
                entry->value = value;
            }
        }
        pg_pill(controls, "+", true, field_temp_cb,
                (void *)(uintptr_t)((((uint32_t)field->id) << 8) | 1U));
        break;
    }
    case DM_FIELD_MODE: {
        pg_label(card, &th->text_small, field->name);
        lv_obj_t *row = pg_row_start(card);
        if (row == NULL) {
            return;
        }
        /* Wrap instead of overflowing the card when the ETS mode names are
         * long or the DPT defines more entries. */
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_style_pad_row(row, 8, 0);
        uint8_t values[4] = { 0 };
        const char *labels[4] = { NULL };
        int count = pg_mode_options(field, values, labels, 4);
        for (int i = 0; i < count; i++) {
            lv_obj_t *pill = pg_pill(row, labels[i], false, field_mode_cb,
                                     (void *)(uintptr_t)((((uint32_t)field->id) << 8) | values[i]));
            if (entry != NULL && i < 4) {
                entry->pills[i] = pill;
                entry->pill_values[i] = values[i];
                entry->pill_count = i + 1;
            }
        }
        break;
    }
    case DM_FIELD_SCENE: {
        pg_label(card, &th->text_small, field->name);
        lv_obj_t *grid = pg_flat(card);
        if (grid == NULL) {
            return;
        }
        lv_obj_set_size(grid, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_row(grid, 10, 0);
        lv_obj_set_style_pad_column(grid, 10, 0);
        lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
        /* Four scene buttons per row, cells sized from the card width so the
         * grid never overflows whatever the screen / theme padding is. */
        lv_coord_t cell_w = pg_grid_cell_width(pg_card_inner_width(), 4, 10);
        for (int i = 1; i <= CHANNEL_SCENE_BUTTONS; i++) {
            char text[16];
            snprintf(text, sizeof(text), "场景 %d", i);
            lv_obj_t *pill = pg_pill(grid, text, false, field_scene_cb,
                                     (void *)(uintptr_t)((((uint32_t)field->id) << 8) | (uint32_t)i));
            if (pill != NULL) {
                lv_obj_set_width(pill, cell_w);
            }
        }
        break;
    }
    case DM_FIELD_COLOR: {
        pg_label(card, &th->text_small, field->name);
        lv_obj_t *row = pg_row_start(card);
        if (row == NULL) {
            return;
        }
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        for (int i = 0; i < PG_COLOR_PRESET_COUNT; i++) {
            uint8_t r, g, b, w;
            pg_color_preset(i, &r, &g, &b, &w);
            uint32_t rgb = (w > 0) ? 0xF2F4F8 : (((uint32_t)r << 16) | ((uint32_t)g << 8) | b);
            pg_swatch(row, rgb, field_color_cb,
                      (void *)(uintptr_t)((((uint32_t)field->id) << 8) | (uint32_t)i));
        }
        break;
    }
    default: {
        lv_obj_t *row = pg_row(card);
        if (row == NULL) {
            return;
        }
        pg_label(row, &th->text, field->name);
        lv_obj_t *value = pg_label(row, &th->text, "--");
        if (value != NULL) {
            pg_label_fill(value);
            lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_RIGHT, 0);
        }
        if (entry != NULL) {
            entry->value = value;
        }
        break;
    }
    }
}

ui_channel_t *ui_channel_create(lv_obj_t *card, uint8_t device_id)
{
    const dm_device_t *dev = dm_device_find(device_id);
    if (card == NULL || dev == NULL) {
        return NULL;
    }
    ui_channel_t *ch = calloc(1, sizeof(*ch));
    if (ch == NULL) {
        return NULL;
    }
    ch->device_id = device_id;

    lv_obj_t *sw = NULL;
    ch->state = pg_device_header(card, device_id, &sw);
    ch->power_sw = sw;

    for (int i = 0; i < dm_field_count() && ch->field_count < CHANNEL_FIELD_MAX; i++) {
        const dm_field_t *field = dm_field_get((uint8_t)i);
        if (field == NULL || field->device_id != device_id || field->type == DM_FIELD_POWER) {
            continue;
        }
        build_field(ch, card, field);
    }
    ui_channel_refresh(ch);
    return ch;
}

void ui_channel_refresh(ui_channel_t *ch)
{
    if (ch == NULL) {
        return;
    }
    pg_busy_set(true);
    char buf[48];
    pg_device_refresh(ch->device_id, ch->state, ch->power_sw);
    for (int i = 0; i < ch->field_count; i++) {
        channel_field_t *entry = &ch->fields[i];
        const dm_field_t *field = dm_field_get(entry->field_id);
        knx_value_t v;
        memset(&v, 0, sizeof(v));
        bool valid = dm_field_get_value(entry->field_id, &v);

        if (entry->value != NULL) {
            pg_field_text(field, buf, sizeof(buf));
            lv_label_set_text(entry->value, buf);
        }
        if (entry->sw != NULL) {
            pg_switch_set_on(entry->sw, valid && v.v.boolean);
        }
        if (entry->slider != NULL && valid) {
            ui_slider_set_value(entry->slider,
                                v.type == KNX_VAL_FLOAT ? (int32_t)v.v.f32 : (int32_t)v.v.u8);
        }
        for (int p = 0; p < entry->pill_count; p++) {
            pg_pill_set_active(entry->pills[p], valid && entry->pill_values[p] == v.v.u8);
        }
    }
    pg_busy_set(false);
}

void ui_channel_destroy(ui_channel_t *ch)
{
    if (ch == NULL) {
        return;
    }
    for (int i = 0; i < ch->field_count; i++) {
        if (ch->fields[i].slider != NULL) {
            ui_slider_destroy(ch->fields[i].slider);
            ch->fields[i].slider = NULL;
        }
    }
    free(ch);
}

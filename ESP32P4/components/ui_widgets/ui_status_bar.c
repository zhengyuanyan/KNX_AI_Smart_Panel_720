#include <stdlib.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_status_bar.h"

struct ui_status_bar {
    lv_obj_t *bar;
    lv_obj_t *back;
    lv_obj_t *title;
    lv_obj_t *date;
    lv_obj_t *time;
    lv_obj_t *knx;
    lv_obj_t *icons; /* radio icon group, phone style */
    lv_obj_t *wifi;
    lv_obj_t *bt;
    ui_status_bar_back_cb_t back_cb;
    void *back_user;
    bool knx_online;
    bool wifi_on;
    bool wifi_connected;
    bool bt_on;
    bool bt_connected;
};

static void back_cb(lv_event_t *e)
{
    ui_status_bar_t *bar = (ui_status_bar_t *)lv_event_get_user_data(e);
    if (bar == NULL || lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    if (bar->back_cb != NULL) {
        bar->back_cb(bar->back_user);
    }
}

static void knx_state_update(ui_status_bar_t *bar)
{
    if (bar->knx != NULL) {
        lv_label_set_text(bar->knx, bar->knx_online ? "KNX 在线" : "KNX 离线");
        lv_obj_set_style_text_color(bar->knx, bar->knx_online ? ui_theme_get()->color.success
                                                              : ui_theme_get()->color.text_muted, 0);
    }
}

/* ---------------- radio icons ----------------
 *
 * The built-in LVGL symbol fonts have no Wi-Fi or Bluetooth glyph, so both
 * icons are drawn: Wi-Fi as a dot with two arcs above it, Bluetooth as the
 * classic rune. The icon object background colour style carries the colour
 * used by the draw callback (text when connected, muted otherwise). */

static void wifi_icon_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_current_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t box;
    lv_obj_get_coords(obj, &box);
    lv_color_t color = lv_obj_get_style_bg_color(obj, 0);

    const int32_t cx = box.x1 + lv_area_get_width(&box) / 2;
    const int32_t cy = box.y2 - 5;
    static const int32_t radii[] = {9, 6};
    for (size_t i = 0; i < sizeof(radii) / sizeof(radii[0]); i++) {
        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.base.layer = layer;
        arc.color = color;
        arc.opa = LV_OPA_COVER;
        arc.width = 2;
        arc.center.x = cx;
        arc.center.y = cy;
        arc.radius = (uint16_t)radii[i];
        arc.start_angle = 200;
        arc.end_angle = 340;
        arc.rounded = 1;
        lv_draw_arc(layer, &arc);
    }

    lv_draw_rect_dsc_t dot;
    lv_draw_rect_dsc_init(&dot);
    dot.base.layer = layer;
    dot.bg_color = color;
    dot.bg_opa = LV_OPA_COVER;
    dot.radius = LV_RADIUS_CIRCLE;
    lv_area_t dot_area = {cx - 1, cy - 1, cx + 1, cy + 1};
    lv_draw_rect(layer, &dot, &dot_area);
}

static void bt_icon_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_current_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t box;
    lv_obj_get_coords(obj, &box);
    lv_color_t color = lv_obj_get_style_bg_color(obj, 0);

    const int32_t x0 = box.x1 + (lv_area_get_width(&box) - 20) / 2;
    const int32_t y0 = box.y1 + 1;
    /* The Bluetooth rune, a 20x20 outline of the classic "B". */
    static const int32_t pts[6][2] = {{5, 5}, {15, 15}, {10, 19}, {10, 1}, {15, 5}, {5, 15}};
    for (size_t i = 0; i < (sizeof(pts) / sizeof(pts[0])) - 1; i++) {
        lv_draw_line_dsc_t line;
        lv_draw_line_dsc_init(&line);
        line.base.layer = layer;
        line.color = color;
        line.opa = LV_OPA_COVER;
        line.width = 2;
        line.round_start = 1;
        line.round_end = 1;
        line.p1.x = x0 + pts[i][0];
        line.p1.y = y0 + pts[i][1];
        line.p2.x = x0 + pts[i + 1][0];
        line.p2.y = y0 + pts[i + 1][1];
        lv_draw_line(layer, &line);
    }
}

static lv_obj_t *status_icon_create(lv_obj_t *parent, lv_event_cb_t draw_cb)
{
    lv_obj_t *icon = lv_obj_create(parent);
    if (icon == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(icon);
    lv_obj_set_size(icon, 22, 22);
    lv_obj_set_clickable(icon, false);
    lv_obj_set_hidden(icon, true);
    lv_obj_add_event_cb(icon, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    return icon;
}

/* Phone style: the newest radio icon sits in front of the group (index 0),
 * switched off icons are hidden and released to the back. The order only
 * changes when a radio is switched on or off, not on every status refresh. */
static void radio_icon_apply(lv_obj_t *container, lv_obj_t *icon, bool on, bool connected, bool was_on)
{
    if (icon == NULL) {
        return;
    }
    const ui_theme_t *th = ui_theme_get();
    lv_obj_set_style_bg_color(icon, connected ? th->color.text : th->color.text_muted, 0);
    if (on) {
        if (!was_on) {
            lv_obj_move_to_index(icon, 0);
        }
        lv_obj_set_hidden(icon, false);
    } else {
        lv_obj_set_hidden(icon, true);
        if (was_on && container != NULL) {
            lv_obj_move_to_index(icon, (int32_t)lv_obj_get_child_count(container) - 1);
        }
    }
    lv_obj_invalidate(icon);
}

ui_status_bar_t *ui_status_bar_create(lv_obj_t *parent)
{
    if (parent == NULL) {
        return NULL;
    }
    ui_status_bar_t *bar = calloc(1, sizeof(*bar));
    if (bar == NULL) {
        return NULL;
    }
    const ui_theme_t *th = ui_theme_get();

    bar->bar = lv_obj_create(parent);
    if (bar->bar == NULL) {
        free(bar);
        return NULL;
    }
    lv_obj_add_style(bar->bar, &th->status_bar, 0);
    lv_obj_set_size(bar->bar, LV_PCT(100), th->metrics.status_bar_h);
    lv_obj_set_flex_flow(bar->bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bar->bar, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bar->bar, 12, 0);
    lv_obj_set_scrollable(bar->bar, false);

    bar->back = lv_button_create(bar->bar);
    if (bar->back != NULL) {
        lv_obj_remove_style_all(bar->back);
        lv_obj_add_style(bar->back, &th->button_ghost, 0);
        lv_obj_set_style_min_height(bar->back, 0, 0);
        lv_obj_set_style_pad_all(bar->back, 6, 0);
        lv_obj_set_size(bar->back, 44, 44);
        lv_obj_set_scrollable(bar->back, false);
        lv_obj_t *icon = lv_label_create(bar->back);
        if (icon != NULL) {
            lv_obj_set_style_text_font(icon, th->font.icon, 0);
            lv_label_set_text(icon, LV_SYMBOL_LEFT);
            lv_obj_center(icon);
        }
        lv_obj_set_hidden(bar->back, true);
        lv_obj_add_event_cb(bar->back, back_cb, LV_EVENT_CLICKED, bar);
    }

    bar->title = lv_label_create(bar->bar);
    if (bar->title != NULL) {
        lv_obj_add_style(bar->title, &th->text, 0);
        lv_label_set_text(bar->title, "");
        /* The title takes the width that is left next to the date / time /
         * state icons and elides on one line: the bar can neither overflow nor
         * lose the clock whatever the ETS page names look like. */
        lv_label_set_long_mode(bar->title, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_min_width(bar->title, 0, 0);
        lv_obj_set_flex_grow(bar->title, 1);
        lv_obj_set_height(bar->title, (lv_coord_t)lv_font_get_line_height(th->font.body));
    }

    bar->date = lv_label_create(bar->bar);
    if (bar->date != NULL) {
        lv_obj_add_style(bar->date, &th->text_small, 0);
        lv_label_set_text(bar->date, "");
    }
    bar->time = lv_label_create(bar->bar);
    if (bar->time != NULL) {
        lv_obj_add_style(bar->time, &th->text, 0);
        lv_label_set_text(bar->time, "--:--");
    }
    bar->knx = lv_label_create(bar->bar);
    if (bar->knx != NULL) {
        lv_obj_add_style(bar->knx, &th->text_small, 0);
    }
    bar->icons = lv_obj_create(bar->bar);
    if (bar->icons != NULL) {
        lv_obj_remove_style_all(bar->icons);
        lv_obj_set_size(bar->icons, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(bar->icons, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(bar->icons, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(bar->icons, 6, 0);
        lv_obj_set_clickable(bar->icons, false);
        lv_obj_set_scrollable(bar->icons, false);
        bar->wifi = status_icon_create(bar->icons, wifi_icon_draw_cb);
        bar->bt = status_icon_create(bar->icons, bt_icon_draw_cb);
    }
    knx_state_update(bar);
    ui_status_bar_set_wifi(bar, false, false);
    ui_status_bar_set_bt(bar, false, false);
    return bar;
}

void ui_status_bar_set_time(ui_status_bar_t *bar, const char *time_text, const char *date_text)
{
    if (bar == NULL) {
        return;
    }
    if (bar->time != NULL && time_text != NULL) {
        lv_label_set_text(bar->time, time_text);
    }
    if (bar->date != NULL && date_text != NULL) {
        lv_label_set_text(bar->date, date_text);
    }
}

void ui_status_bar_set_knx(ui_status_bar_t *bar, bool online)
{
    if (bar == NULL) {
        return;
    }
    bar->knx_online = online;
    knx_state_update(bar);
}

void ui_status_bar_set_wifi(ui_status_bar_t *bar, bool on, bool connected)
{
    if (bar == NULL) {
        return;
    }
    bool was_on = bar->wifi_on;
    bar->wifi_on = on;
    bar->wifi_connected = connected;
    radio_icon_apply(bar->icons, bar->wifi, on, connected, was_on);
}

void ui_status_bar_set_bt(ui_status_bar_t *bar, bool on, bool connected)
{
    if (bar == NULL) {
        return;
    }
    bool was_on = bar->bt_on;
    bar->bt_on = on;
    bar->bt_connected = connected;
    radio_icon_apply(bar->icons, bar->bt, on, connected, was_on);
}

void ui_status_bar_set_title(ui_status_bar_t *bar, const char *title)
{
    if (bar == NULL || bar->title == NULL || title == NULL) {
        return;
    }
    lv_label_set_text(bar->title, title);
}

void ui_status_bar_set_back_visible(ui_status_bar_t *bar, bool visible)
{
    if (bar == NULL || bar->back == NULL) {
        return;
    }
    if (visible) {
        lv_obj_set_hidden(bar->back, false);
    } else {
        lv_obj_set_hidden(bar->back, true);
    }
}

void ui_status_bar_set_back_cb(ui_status_bar_t *bar, ui_status_bar_back_cb_t cb, void *user_data)
{
    if (bar == NULL) {
        return;
    }
    bar->back_cb = cb;
    bar->back_user = user_data;
}

void ui_status_bar_destroy(ui_status_bar_t *bar)
{
    if (bar == NULL) {
        return;
    }
    if (bar->bar != NULL) {
        lv_obj_delete(bar->bar);
    }
    free(bar);
}

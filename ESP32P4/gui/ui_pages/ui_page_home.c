/* Home page (id "home"), built from the "Home page" block of the panel
 * configuration (dm_ui_* API: ETS parameter memory when the device is
 * programmed, XML defaults otherwise):
 *   - media row: the Open-Meteo weather card (ui_weather_card) on the left,
 *     the music player card on the right; the home item cards (内部温度,
 *     内部湿度) sit side by side under the weather card, so the three cards of
 *     the left column are exactly as tall as the music card,
 *   - Item 1 / Item 2 "Display function" (HP_IconDisplay): the environment
 *     status shown under the weather card (default: 内部温度, 内部湿度) with the
 *     configured description and unit text,
 *   - "Navigation function setting" Associated_function_1..4: optional quick
 *     access tiles (channel or linked function page).
 * Swiping the home page down opens the settings / system information sheet
 * (ui_settings_sheet); swiping that sheet up hides it again. */
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_nav.h"
#include "ui_event.h"
#include "ui_widgets.h"
#include "device_model.h"
#include "ui_pages_common.h"
#include "ui_settings_sheet.h"
#include "ui_weather_card.h"
#include "ui_music_card.h"
#include "weather_service.h"

#define HOME_TILE_PAD 12 /* tile inner padding */
#define HOME_TILE_ICON 40
#define HOME_MAX_ITEMS 2
#define HOME_MAX_NAV DM_UI_NAV_COUNT
/* Pull-down to open the settings sheet: finger travel and poll period. */
#define HOME_PULL_DISTANCE 80
#define HOME_PULL_POLL_MS 25

/* Tile width of the two column grids: derived from the page content width so
 * the tiles always fill the row, whatever the screen size / theme padding is. */
static lv_coord_t tile_width(void)
{
    return pg_grid_cell_width(pg_content_width(), 2, PG_GRID_GAP);
}

typedef struct {
    lv_obj_t *number;
    uint8_t field_id; /* resolved runtime field id, 0xFF = none */
} home_item_t;

typedef struct {
    lv_obj_t *state;
    lv_obj_t *sw;
    uint8_t device_id;
} home_tile_t;

typedef struct {
    home_item_t items[HOME_MAX_ITEMS];
    int item_count;
    home_tile_t tiles[HOME_MAX_NAV];
    int tile_count;
} home_ctx_t;

static home_ctx_t s_ctx;
static lv_obj_t *s_scroll;
static lv_timer_t *s_pull_timer;
static bool s_pull_pressed;
static bool s_pull_armed;
static bool s_pull_done;
static lv_coord_t s_pull_start_y;

static const char *env_glyph(uint8_t kind)
{
    switch (kind) {
    case 1:
    case 3:
        return "温";
    case 2:
    case 4:
        return "湿";
    case 5:
    case 6:
        return "尘";
    case 7:
        return "气";
    case 8:
        return "碳";
    case 9:
        return "空";
    case 10:
        return "光";
    case 11:
        return "风";
    case 12:
        return "雨";
    default:
        return "感";
    }
}

static lv_color_t env_color(uint8_t kind)
{
    const ui_theme_t *th = ui_theme_get();
    switch (kind) {
    case 1:
    case 3:
        return th->color.warning;
    case 2:
    case 4:
        return th->color.info;
    default:
        return th->color.success;
    }
}

static lv_obj_t *grid_create(lv_obj_t *parent)
{
    lv_obj_t *grid = pg_flat(parent);
    if (grid == NULL) {
        return NULL;
    }
    lv_obj_set_size(grid, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_row(grid, PG_GRID_GAP, 0);
    lv_obj_set_style_pad_column(grid, PG_GRID_GAP, 0);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_set_flex_align(grid, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    return grid;
}

static void tile_switch_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    lv_obj_t *sw = lv_event_get_current_target(e);
    uint8_t device_id = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    dm_set_power(device_id, lv_obj_has_state(sw, LV_STATE_CHECKED));
}

static void tile_click_cb(lv_event_t *e)
{
    uint8_t device_id = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    ui_nav_push("channel", (void *)(uintptr_t)(device_id + 1U));
}

static void page_tile_click_cb(lv_event_t *e)
{
    const char *page_id = (const char *)lv_event_get_user_data(e);
    if (page_id != NULL) {
        ui_nav_open_link(page_id, NULL);
    }
}

static void handle_click_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        ui_settings_sheet_show();
    }
}

static void home_gesture_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_GESTURE_DOWN) {
        ui_settings_sheet_show();
    }
}

/* Pull-down detection: while the finger moves down on the home page (content
 * scrolled to the top) the settings sheet slides in, like a phone. */
static void pull_poll_cb(lv_timer_t *timer)
{
    (void)timer;
    lv_indev_t *indev = lv_indev_active();
    if (indev == NULL) {
        return;
    }
    if (ui_settings_sheet_is_visible()) {
        s_pull_pressed = false;
        s_pull_done = true;
        return;
    }
    lv_point_t point;
    lv_indev_get_point(indev, &point);
    if (lv_indev_get_state(indev) != LV_INDEV_STATE_PRESSED) {
        s_pull_pressed = false;
        s_pull_armed = false;
        s_pull_done = false;
        return;
    }
    if (!s_pull_pressed) {
        s_pull_pressed = true;
        s_pull_start_y = point.y;
        s_pull_done = false;
        s_pull_armed = (s_scroll == NULL) || (lv_obj_get_scroll_top(s_scroll) == 0);
        return;
    }
    if (s_pull_armed && !s_pull_done && (point.y - s_pull_start_y) >= HOME_PULL_DISTANCE) {
        s_pull_done = true;
        ui_settings_sheet_show();
    }
}

/* Finds the runtime field that carries a home item. */
static uint8_t resolve_field(const dm_ui_home_item_t *item)
{
    if (item == NULL || item->device_id == 0xFF || item->field_type >= DM_FIELD_COUNT) {
        return 0xFF;
    }
    int field_id = dm_field_find(item->device_id, (dm_field_type_t)item->field_type);
    return field_id >= 0 ? (uint8_t)field_id : 0xFF;
}

/* One home item tile (内部温度, 内部湿度, ...) of the home page. */
static void env_tile_create(lv_obj_t *parent, const dm_ui_home_item_t *item, lv_coord_t width)
{
    const ui_theme_t *th = ui_theme_get();
    if (parent == NULL || item == NULL) {
        return;
    }
    lv_obj_t *tile = pg_card(parent);
    if (tile == NULL) {
        return;
    }
    lv_obj_set_width(tile, width);
    lv_obj_set_style_pad_all(tile, HOME_TILE_PAD, 0);
    lv_obj_set_style_pad_row(tile, 0, 0);

    lv_obj_t *row = pg_flat(tile);
    if (row == NULL) {
        return;
    }
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_column(row, 10, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    pg_icon_box(row, env_glyph(item->kind), env_color(item->kind), HOME_TILE_ICON);
    lv_obj_t *col = pg_column(row);
    if (col == NULL) {
        return;
    }
    pg_column_fill(col);
    pg_label_col_fill(pg_label(col, &th->text_small, item->name));
    lv_obj_t *value_row = pg_row_start(col);
    lv_obj_t *number = NULL;
    if (value_row != NULL) {
        lv_obj_set_width(value_row, LV_PCT(100));
        lv_obj_set_style_pad_column(value_row, 4, 0);
        lv_obj_set_flex_align(value_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
        number = pg_label(value_row, &th->text_title, "--");
        if (item->unit[0] != '\0') {
            pg_label(value_row, &th->text_small, item->unit);
        }
    }
    if (s_ctx.item_count < HOME_MAX_ITEMS) {
        home_item_t *entry = &s_ctx.items[s_ctx.item_count++];
        entry->number = number;
        entry->field_id = resolve_field(item);
    }
}

/* Left column: the weather card above the home items (内部温度 / 内部湿度 side by
 * side), right column: the music player card. The three cards of the left
 * column are exactly as tall as the music card and the two item cards together
 * are as wide as the weather card. */
static void build_media_row(lv_obj_t *root)
{
    lv_coord_t row_w = pg_content_width();
    lv_coord_t gap = PG_GRID_GAP;
    lv_coord_t weather_w = (row_w - gap) / 2;
    lv_coord_t music_w = row_w - gap - weather_w;

    lv_obj_t *row = pg_flat(root);
    if (row == NULL) {
        return;
    }
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_column(row, gap, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *left = pg_flat(row);
    if (left == NULL) {
        return;
    }
    lv_obj_set_width(left, weather_w);
    lv_obj_set_height(left, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_row(left, gap, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    lv_obj_t *weather = ui_weather_card_create(left, weather_w);
    if (weather != NULL) {
        /* The card is on screen: ask for an update when the cached data is
         * old (weather_service rate-limits the request itself). */
        weather_service_refresh();
    }

    int count = dm_ui_home_item_count();
    if (count > HOME_MAX_ITEMS) {
        count = HOME_MAX_ITEMS;
    }
    lv_obj_t *items = NULL;
    if (count > 0) {
        items = pg_flat(left);
        if (items != NULL) {
            lv_obj_set_size(items, LV_PCT(100), LV_SIZE_CONTENT);
            lv_obj_set_style_pad_column(items, gap, 0);
            lv_obj_set_flex_flow(items, LV_FLEX_FLOW_ROW);
            lv_obj_set_flex_align(items, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
            lv_coord_t item_w = (count >= 2) ? (weather_w - gap) / 2 : weather_w;
            for (int i = 0; i < count; i++) {
                const dm_ui_home_item_t *item = dm_ui_home_item(i);
                if (item == NULL || item->kind == 0) {
                    continue;
                }
                env_tile_create(items, item, item_w);
            }
            if (lv_obj_get_child_count(items) == 0) {
                lv_obj_delete(items);
                items = NULL;
            }
        }
    }

    lv_obj_t *music = ui_music_card_create(row, music_w);
    if (music == NULL || weather == NULL) {
        return;
    }
    /* The music card is the reference: the weather card takes what is left of
     * its height above the item cards (and grows when the music card is taller,
     * e.g. while a track with an artist line is shown). */
    lv_obj_update_layout(row);
    lv_coord_t weather_nat = lv_obj_get_height(weather);
    lv_coord_t music_h = lv_obj_get_height(music);
    lv_coord_t left_h = lv_obj_get_height(left);
    lv_coord_t weather_h = weather_nat + (music_h - left_h);
    if (weather_h < weather_nat) {
        weather_h = weather_nat; /* never clip the weather content */
    }
    lv_obj_set_height(weather, weather_h);
}

static void device_tile_create(lv_obj_t *grid, const dm_device_t *dev)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *tile = pg_card(grid);
    if (tile == NULL) {
        return;
    }
    lv_coord_t tile_w = tile_width();
    lv_obj_set_width(tile, tile_w);
    lv_obj_set_style_pad_all(tile, HOME_TILE_PAD, 0);
    lv_obj_set_style_pad_row(tile, 0, 0);
    lv_obj_set_clickable(tile, true);
    lv_obj_add_event_cb(tile, tile_click_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)dev->id);

    lv_obj_t *row = pg_row_start(tile);
    if (row == NULL) {
        return;
    }
    pg_icon_box(row, pg_device_glyph(dev), pg_kind_color(dev->kind), HOME_TILE_ICON);
    bool with_switch = pg_device_has(dev, DM_FIELD_POWER);
    lv_obj_t *col = pg_column(row);
    lv_obj_t *state = NULL;
    if (col != NULL) {
        pg_column_fill(col);
        pg_label_col_fill(pg_label(col, &th->text, dev->name));
        char state_text[96];
        lv_color_t state_color;
        pg_device_state_text(dev, state_text, sizeof(state_text), &state_color);
        state = pg_label(col, &th->text_small, state_text);
        if (state != NULL) {
            lv_obj_set_style_text_color(state, state_color, 0);
            pg_label_col_fill(state);
        }
    }
    lv_obj_t *sw = NULL;
    if (with_switch) {
        bool on = false;
        dm_get_bool(dev->id, DM_FIELD_POWER, &on);
        sw = pg_switch(row, on, tile_switch_cb, (void *)(uintptr_t)dev->id);
    } else {
        lv_obj_t *chevron = pg_label(row, &th->text_icon_small, LV_SYMBOL_RIGHT);
        if (chevron != NULL) {
            lv_obj_set_style_text_font(chevron, th->font.icon, 0);
        }
    }
    if (s_ctx.tile_count < HOME_MAX_NAV) {
        s_ctx.tiles[s_ctx.tile_count].device_id = dev->id;
        s_ctx.tiles[s_ctx.tile_count].state = state;
        s_ctx.tiles[s_ctx.tile_count].sw = sw;
        s_ctx.tile_count++;
    }
}

static void page_tile_create(lv_obj_t *grid, const dm_ui_page_t *page, const char *page_id)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *tile = pg_card(grid);
    if (tile == NULL) {
        return;
    }
    lv_coord_t tile_w = tile_width();
    lv_obj_set_width(tile, tile_w);
    lv_obj_set_style_pad_all(tile, HOME_TILE_PAD, 0);
    lv_obj_set_style_pad_row(tile, 0, 0);
    lv_obj_set_clickable(tile, true);
    lv_obj_add_event_cb(tile, page_tile_click_cb, LV_EVENT_CLICKED, (void *)page_id);

    lv_obj_t *row = pg_row_start(tile);
    if (row == NULL) {
        return;
    }
    pg_icon_box(row, "页", th->color.primary, HOME_TILE_ICON);
    lv_obj_t *col = pg_column(row);
    if (col == NULL) {
        return;
    }
    pg_column_fill(col);
    pg_label_col_fill(pg_label(col, &th->text, page != NULL ? page->name : ""));
    pg_label(col, &th->text_small, "关联功能页");
    lv_obj_t *chevron = pg_label(row, &th->text_icon_small, LV_SYMBOL_RIGHT);
    if (chevron != NULL) {
        lv_obj_set_style_text_font(chevron, th->font.icon, 0);
    }
}

static void build_navigation_functions(lv_obj_t *root)
{
    int count = 0;
    for (int i = 0; i < DM_UI_NAV_COUNT; i++) {
        if (dm_ui_nav_function(i) != 0) {
            count++;
        }
    }
    if (count == 0) {
        return;
    }
    char trailing[32];
    snprintf(trailing, sizeof(trailing), "%d 项", count);
    pg_section(root, "快捷功能", trailing);
    lv_obj_t *grid = grid_create(root);
    if (grid == NULL) {
        return;
    }
    for (int i = 0; i < DM_UI_NAV_COUNT; i++) {
        uint8_t value = dm_ui_nav_function(i);
        if (value == 0) {
            continue;
        }
        if (value <= 80) {
            const dm_device_t *dev = dm_device_find_channel(value);
            if (dev != NULL) {
                device_tile_create(grid, dev);
            }
        } else {
            int target = (int)value - 81;
            const dm_ui_page_t *page = dm_ui_page(target);
            if (page != NULL) {
                char page_id[8];
                snprintf(page_id, sizeof(page_id), "page%u", (unsigned)page->number);
                page_tile_create(grid, page, page_id);
            }
        }
    }
}

static void refresh_all(void)
{
    pg_busy_set(true);
    char buf[32];
    for (int i = 0; i < s_ctx.item_count; i++) {
        home_item_t *item = &s_ctx.items[i];
        if (item->number == NULL) {
            continue;
        }
        if (item->field_id != 0xFF) {
            pg_field_number_text(dm_field_get(item->field_id), buf, sizeof(buf));
            lv_label_set_text(item->number, buf);
        } else {
            lv_label_set_text(item->number, "--");
        }
    }
    for (int i = 0; i < s_ctx.tile_count; i++) {
        pg_device_refresh(s_ctx.tiles[i].device_id, s_ctx.tiles[i].state, s_ctx.tiles[i].sw);
    }
    pg_busy_set(false);
}

static lv_obj_t *home_create(ui_page_t *page, lv_obj_t *parent)
{
    (void)page;
    memset(&s_ctx, 0, sizeof(s_ctx));
    const ui_theme_t *th = ui_theme_get();

    /* The page root does not scroll itself: the top strip hosts the pull-down
     * handle and the content below scrolls on its own, so swiping down on the
     * handle always reaches the gesture callback. */
    lv_obj_t *root = pg_flat(parent);
    if (root == NULL) {
        return NULL;
    }
    lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(root, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(root, 8, 0);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_gesture_bubble(root, false);
    lv_obj_add_event_cb(root, home_gesture_cb, LV_EVENT_GESTURE_DOWN, NULL);

    lv_obj_t *handle = pg_flat(root);
    if (handle != NULL) {
        lv_obj_set_size(handle, LV_PCT(100), 34);
        lv_obj_set_flex_flow(handle, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(handle, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(handle, 6, 0);
        lv_obj_set_clickable(handle, true);
        lv_obj_add_event_cb(handle, handle_click_cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *icon = pg_label(handle, &th->text_icon_small, LV_SYMBOL_DOWN);
        if (icon != NULL) {
            lv_obj_set_style_text_font(icon, th->font.icon_small, 0);
        }
        pg_label(handle, &th->text_small, "下滑打开设置");
    }

    lv_obj_t *scroll = pg_flat(root);
    if (scroll != NULL) {
        lv_obj_set_width(scroll, LV_PCT(100));
        lv_obj_set_flex_grow(scroll, 1);
        lv_obj_set_style_pad_row(scroll, 12, 0);
        lv_obj_set_style_pad_bottom(scroll, 6, 0);
        lv_obj_set_flex_flow(scroll, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(scroll, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_scrollable(scroll, true);
        lv_obj_set_scroll_dir(scroll, LV_DIR_VER);
        lv_obj_set_scroll_elastic(scroll, false);
        s_scroll = scroll;
    }

    if (scroll != NULL) {
        build_media_row(scroll);
        build_navigation_functions(scroll);
        if (s_ctx.item_count == 0 && s_ctx.tile_count == 0) {
            pg_empty(scroll, "主", "首页未配置显示项",
                     "Home page 参数块中没有配置 Item 1 / Item 2 的显示功能，也没有配置导航关联功能。"
                     "请在 ETS 中设置。");
        }
    }
    refresh_all();

    ui_settings_sheet_attach(ui_nav_root());
    s_pull_pressed = false;
    s_pull_armed = false;
    s_pull_done = false;
    if (s_pull_timer == NULL) {
        s_pull_timer = lv_timer_create(pull_poll_cb, HOME_PULL_POLL_MS, NULL);
    }
    return root;
}

static void home_destroy(ui_page_t *page)
{
    (void)page;
    if (s_pull_timer != NULL) {
        lv_timer_delete(s_pull_timer);
        s_pull_timer = NULL;
    }
    s_scroll = NULL;
    ui_weather_card_destroy();
    ui_music_card_destroy();
    ui_settings_sheet_detach();
    memset(&s_ctx, 0, sizeof(s_ctx));
}

static void home_on_show(ui_page_t *page)
{
    (void)page;
    refresh_all();
    ui_weather_card_refresh();
    ui_music_card_refresh();
    weather_service_refresh();
}

static void home_on_event(ui_page_t *page, const ui_event_t *evt)
{
    (void)page;
    if (evt == NULL) {
        return;
    }
    if (evt->type == UI_EVENT_DEVICE_VALUE || evt->type == UI_EVENT_DEVICE_STATE) {
        refresh_all();
    } else if (evt->type == UI_EVENT_WEATHER) {
        ui_weather_card_refresh();
    } else if (evt->type == UI_EVENT_MUSIC) {
        ui_music_card_refresh();
    }
}

const ui_page_desc_t ui_page_home_desc = {
    .id = "home",
    .title = "首页",
    .icon = LV_SYMBOL_HOME,
    .show_in_nav = true,
    .create = home_create,
    .destroy = home_destroy,
    .on_show = home_on_show,
    .on_event = home_on_event,
};

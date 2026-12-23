/* Function pages (Page module of KNX_Smart_Panel_720.xml).
 *
 * A page is either "单个功能" (Display_mode_of_function_page = 0): the single
 * channel selected by Function_4 gets its full control card, or "多个功能"
 * (display_mode = 1): up to six icons (Icon_1..Icon_6), each pointing at a KNX
 * channel (1..80) or at another function page (81..95). Pages without any
 * configured function / icon show what the XML says instead of inventing
 * controls.
 *
 * Show_in_bottom_menu = 0 removes the page from the bottom navigation bar: the
 * page is opened by a link and then fills the screen (bottom bar hidden) with a
 * "返回上一页" button at the top. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_nav.h"
#include "ui_event.h"
#include "ui_widgets.h"
#include "device_model.h"
#include "ui_pages_common.h"
#include "ui_channel.h"
#include "ui_page_function.h"

#define FN_MAX_TILES 6
#define FN_TILE_PAD 12
#define FN_TILE_ICON 40

/* Tile width of the two column grids, derived from the page content width. */
static lv_coord_t tile_width(void)
{
    return pg_grid_cell_width(pg_content_width(), 2, PG_GRID_GAP);
}

typedef struct {
    lv_obj_t *state;
    lv_obj_t *sw;
    uint8_t device_id;
} fn_tile_t;

typedef struct {
    int page_index;
    ui_channel_t *channel;
    fn_tile_t tiles[FN_MAX_TILES];
    int tile_count;
} fn_ctx_t;

static fn_ctx_t s_ctx;

static int page_index_of(const ui_page_t *page)
{
    const char *id = (page != NULL && page->desc != NULL) ? page->desc->id : NULL;
    if (id == NULL || strncmp(id, "page", 4) != 0) {
        return -1;
    }
    int index = atoi(id + 4) - 1;
    if (index < 0 || index >= dm_ui_page_count()) {
        return -1;
    }
    return index;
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

static void back_cb(lv_event_t *e)
{
    (void)e;
    ui_nav_back();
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
    lv_obj_set_style_pad_all(tile, FN_TILE_PAD, 0);
    lv_obj_set_style_pad_row(tile, 0, 0);
    lv_obj_set_clickable(tile, true);
    lv_obj_add_event_cb(tile, tile_click_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)dev->id);

    lv_obj_t *row = pg_row_start(tile);
    if (row == NULL) {
        return;
    }
    pg_icon_box(row, pg_device_glyph(dev), pg_kind_color(dev->kind), FN_TILE_ICON);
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
    if (s_ctx.tile_count < FN_MAX_TILES) {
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
    lv_obj_set_style_pad_all(tile, FN_TILE_PAD, 0);
    lv_obj_set_style_pad_row(tile, 0, 0);
    lv_obj_set_clickable(tile, true);
    lv_obj_add_event_cb(tile, page_tile_click_cb, LV_EVENT_CLICKED, (void *)page_id);

    lv_obj_t *row = pg_row_start(tile);
    if (row == NULL) {
        return;
    }
    pg_icon_box(row, "页", th->color.primary, FN_TILE_ICON);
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

static void refresh_all(void)
{
    ui_channel_refresh(s_ctx.channel);
    pg_busy_set(true);
    for (int i = 0; i < s_ctx.tile_count; i++) {
        pg_device_refresh(s_ctx.tiles[i].device_id, s_ctx.tiles[i].state, s_ctx.tiles[i].sw);
    }
    pg_busy_set(false);
}

static void build_single(lv_obj_t *root, const dm_ui_page_t *page)
{
    const dm_device_t *dev = page->single_channel > 0 ? dm_device_find_channel(page->single_channel)
                                                      : NULL;
    if (dev != NULL) {
        lv_obj_t *card = pg_card(root);
        if (card != NULL) {
            s_ctx.channel = ui_channel_create(card, dev->id);
        }
        return;
    }
    char hint[320];
    if (page->single_channel <= 0) {
        snprintf(hint, sizeof(hint),
                 "XML 中该功能页为「单个功能」模式，但未选择功能通道（Page 模块 Function_4 = 0）。"
                 "请在 ETS 中为该页面选择功能，或修改 XML 参数后重新生成设备模型。");
    } else {
        snprintf(hint, sizeof(hint), "XML 中该功能页选择了通道 %u，但设备模型里没有对应的通道对象。",
                 (unsigned)page->single_channel);
    }
    pg_empty(root, "页", "功能页未配置功能", hint);
}

static void build_multi(lv_obj_t *root, const dm_ui_page_t *page)
{
    int slots = page->icon_slots > 6 ? 6 : page->icon_slots;
    int found = 0;
    for (int i = 0; i < slots && i < 6; i++) {
        if (page->icons[i] != 0) {
            found++;
        }
    }
    if (found == 0) {
        char hint[320];
        snprintf(hint, sizeof(hint),
                 "XML 中该功能页为「多个功能」模式（%u 个图标位），但 Icon_1..Icon_%u 均为 0。"
                 "请在 ETS 中为该功能页分配通道或关联页面。",
                 (unsigned)slots, (unsigned)slots);
        pg_empty(root, "页", "功能页未配置图标", hint);
        return;
    }
    lv_obj_t *grid = grid_create(root);
    if (grid == NULL) {
        return;
    }
    for (int i = 0; i < slots && i < 6; i++) {
        uint8_t value = page->icons[i];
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
            const dm_ui_page_t *linked = dm_ui_page(target);
            if (linked != NULL) {
                char page_id[8];
                snprintf(page_id, sizeof(page_id), "page%u", (unsigned)linked->number);
                page_tile_create(grid, linked, page_id);
            }
        }
    }
}

lv_obj_t *ui_page_function_create(ui_page_t *page, lv_obj_t *parent)
{
    memset(&s_ctx, 0, sizeof(s_ctx));
    s_ctx.page_index = -1;
    lv_obj_t *root = pg_root(parent);
    if (root == NULL) {
        return NULL;
    }
    int index = page_index_of(page);
    if (index < 0) {
        pg_empty(root, "页", "未知功能页", "该页面不在 KNX_Smart_Panel_720.xml 生成的功能页表中。");
        return root;
    }
    s_ctx.page_index = index;
    const dm_ui_page_t *ui_page = dm_ui_page(index);
    if (ui_page == NULL) {
        pg_empty(root, "页", "未知功能页", "该页面不在当前生效的功能页表中。");
        return root;
    }
    /* Pages that are not part of the bottom navigation bar are opened by a link
     * as a sub-page: they fill the screen (no bottom bar) and get their own
     * back button. */
    if (ui_page->show_in_menu == 0 && ui_nav_can_back()) {
        lv_obj_t *row = pg_row(root);
        if (row != NULL) {
            pg_pill(row, "返回上一页", false, back_cb, NULL);
        }
    }
    if (ui_page->display_mode == 0) {
        build_single(root, ui_page);
    } else {
        build_multi(root, ui_page);
    }
    refresh_all();
    return root;
}

void ui_page_function_destroy(ui_page_t *page)
{
    (void)page;
    ui_channel_destroy(s_ctx.channel);
    memset(&s_ctx, 0, sizeof(s_ctx));
    s_ctx.page_index = -1;
}

void ui_page_function_on_show(ui_page_t *page)
{
    (void)page;
    refresh_all();
}

void ui_page_function_on_event(ui_page_t *page, const ui_event_t *evt)
{
    (void)page;
    if (evt == NULL) {
        return;
    }
    if (evt->type == UI_EVENT_DEVICE_VALUE || evt->type == UI_EVENT_DEVICE_STATE) {
        refresh_all();
    }
}

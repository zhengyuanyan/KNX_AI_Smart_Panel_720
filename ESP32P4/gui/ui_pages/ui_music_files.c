/* SD card folder browser, see ui_music_files.h.
 *
 * Layout of the modal (built on lv_layer_top(), like the network dialogs):
 *
 *   +------------------------------------------------+
 *   | SD 卡文件                                       |
 *   | /sdcard/mp3                                     |
 *   | +--------------------------------------------+ |
 *   | | ..  上一级                                  | |
 *   | | [dir] 周杰伦                                | |
 *   | | [mp3] 夜的钢琴曲.mp3                        | |
 *   | +--------------------------------------------+ |
 *   |                       [关闭]                    |
 *   +------------------------------------------------+ */
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_pages_common.h"
#include "mp3_player.h"
#include "ui_music_files.h"

#define MF_MAX_ENTRIES 48
#define MF_ROW_HEIGHT  56

typedef struct {
    lv_obj_t *dlg;
    lv_obj_t *path;
    lv_obj_t *list;
    char dir[128];
} music_files_ctx_t;

static music_files_ctx_t s_ctx;
static mp3_entry_t *s_entries; /* PSRAM: MF_MAX_ENTRIES entries, allocated once */

static void rebuild(void);

static lv_obj_t *dialog_overlay(void)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *dlg = lv_obj_create(lv_layer_top());
    if (dlg == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(dlg);
    lv_obj_set_size(dlg, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(dlg, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(dlg, LV_OPA_50, 0);
    lv_obj_set_flex_flow(dlg, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(dlg, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(dlg, th->metrics.screen_pad, 0);
    lv_obj_set_scrollable(dlg, false);
    return dlg;
}

static lv_obj_t *dialog_card(lv_obj_t *dlg)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *card = lv_obj_create(dlg);
    if (card == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, LV_PCT(96), LV_PCT(92));
    lv_obj_set_style_bg_color(card, th->color.surface, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, th->metrics.card_radius, 0);
    lv_obj_set_style_pad_all(card, th->metrics.card_pad, 0);
    lv_obj_set_style_pad_row(card, 8, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scrollable(card, false);
    return card;
}

/* One selectable row: glyph + name (+ optional trailing text). */
static void list_row(const char *glyph, const char *name, const char *meta, lv_event_cb_t cb, void *user_data)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *btn = lv_button_create(s_ctx.list);
    if (btn == NULL) {
        return;
    }
    lv_obj_remove_style_all(btn);
    lv_obj_add_style(btn, &th->button_secondary, 0);
    lv_obj_add_style(btn, &th->button_secondary_pressed, LV_STATE_PRESSED);
    lv_obj_set_size(btn, LV_PCT(100), MF_ROW_HEIGHT);
    lv_obj_set_style_pad_hor(btn, 14, 0);
    lv_obj_set_style_pad_column(btn, 10, 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(btn, false);
    if (cb != NULL) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    }

    lv_obj_t *icon = lv_label_create(btn);
    if (icon != NULL) {
        lv_obj_set_style_text_font(icon, th->font.icon, 0);
        lv_obj_set_style_text_color(icon, th->color.primary, 0);
        lv_label_set_text(icon, glyph);
    }
    lv_obj_t *label = lv_label_create(btn);
    if (label != NULL) {
        lv_obj_set_style_text_color(label, th->color.text, 0);
        lv_obj_set_style_text_font(label, th->font.body, 0);
        lv_label_set_text(label, name);
        lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_flex_grow(label, 1);
    }
    if (meta != NULL) {
        lv_obj_t *meta_label = lv_label_create(btn);
        if (meta_label != NULL) {
            lv_obj_set_style_text_color(meta_label, th->color.text_muted, 0);
            lv_obj_set_style_text_font(meta_label, th->font.small, 0);
            lv_label_set_text(meta_label, meta);
        }
    }
}

static void enter_dir(const char *dir)
{
    snprintf(s_ctx.dir, sizeof(s_ctx.dir), "%s", dir);
    rebuild();
}

static void entry_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    if (index < 0) {
        /* ".." row: one level up. */
        char up[128];
        snprintf(up, sizeof(up), "%s", s_ctx.dir);
        char *slash = strrchr(up, '/');
        if (slash == NULL || slash == up) {
            enter_dir(MP3_ROOT_DIR);
        } else {
            *slash = '\0';
            if (strlen(up) < strlen(MP3_ROOT_DIR)) {
                enter_dir(MP3_ROOT_DIR);
            } else {
                enter_dir(up);
            }
        }
        return;
    }
    mp3_entry_t *entry = &s_entries[index];
    if (entry->is_dir) {
        enter_dir(entry->path);
        return;
    }
    mp3_player_play_path(entry->path);
    ui_music_files_close();
}

static void close_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        ui_music_files_close();
    }
}

static void rebuild(void)
{
    const ui_theme_t *th = ui_theme_get();
    if (s_ctx.list == NULL) {
        return;
    }
    lv_obj_clean(s_ctx.list);
    lv_label_set_text(s_ctx.path, s_ctx.dir);

    if (!mp3_player_sd_ready()) {
        lv_obj_t *hint = pg_label(s_ctx.list, &th->text, "未检测到 SD 卡");
        (void)hint;
        return;
    }
    if (s_entries == NULL) {
        s_entries = heap_caps_calloc(MF_MAX_ENTRIES, sizeof(mp3_entry_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_entries == NULL) {
            return;
        }
    }
    if (strcmp(s_ctx.dir, MP3_ROOT_DIR) != 0) {
        list_row(LV_SYMBOL_UP, "上一级", NULL, entry_cb, (void *)(intptr_t)-1);
    }
    int count = mp3_player_list_dir(s_ctx.dir, s_entries, MF_MAX_ENTRIES);
    for (int i = 0; i < count; i++) {
        mp3_entry_t *entry = &s_entries[i];
        list_row(entry->is_dir ? LV_SYMBOL_DIRECTORY : LV_SYMBOL_AUDIO, entry->name, entry->is_dir ? "文件夹" : "MP3",
                 entry_cb, (void *)(intptr_t)i);
    }
    if (count == 0) {
        lv_obj_t *hint = pg_label(s_ctx.list, &th->text_small, "此文件夹里没有 MP3");
        (void)hint;
    }
}

void ui_music_files_open(const char *dir)
{
    const ui_theme_t *th = ui_theme_get();
    if (s_ctx.dlg != NULL) {
        enter_dir(dir != NULL ? dir : MP3_ROOT_DIR);
        return;
    }
    lv_obj_t *dlg = dialog_overlay();
    if (dlg == NULL) {
        return;
    }
    lv_obj_t *card = dialog_card(dlg);
    if (card == NULL) {
        lv_obj_delete(dlg);
        return;
    }
    lv_obj_t *title = lv_label_create(card);
    if (title != NULL) {
        lv_obj_set_style_text_color(title, th->color.text, 0);
        lv_obj_set_style_text_font(title, th->font.title, 0);
        lv_label_set_text(title, "SD 卡文件");
    }
    s_ctx.path = lv_label_create(card);
    if (s_ctx.path != NULL) {
        lv_obj_set_width(s_ctx.path, LV_PCT(100));
        lv_label_set_long_mode(s_ctx.path, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_color(s_ctx.path, th->color.text_muted, 0);
        lv_obj_set_style_text_font(s_ctx.path, th->font.small, 0);
        lv_label_set_text(s_ctx.path, "");
    }

    s_ctx.list = lv_obj_create(card);
    if (s_ctx.list != NULL) {
        lv_obj_remove_style_all(s_ctx.list);
        lv_obj_set_width(s_ctx.list, LV_PCT(100));
        lv_obj_set_flex_grow(s_ctx.list, 1);
        lv_obj_set_flex_flow(s_ctx.list, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(s_ctx.list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(s_ctx.list, 8, 0);
        lv_obj_set_scrollable(s_ctx.list, true);
        lv_obj_set_scroll_dir(s_ctx.list, LV_DIR_VER);
    }

    lv_obj_t *footer = pg_row(card);
    if (footer != NULL) {
        lv_obj_set_height(footer, 52);
        pg_pill(footer, "关闭", false, close_cb, NULL);
    }

    s_ctx.dlg = dlg;
    snprintf(s_ctx.dir, sizeof(s_ctx.dir), "%s", dir != NULL ? dir : MP3_ROOT_DIR);
    rebuild();
}

void ui_music_files_close(void)
{
    if (s_ctx.dlg != NULL) {
        lv_obj_delete(s_ctx.dlg);
    }
    memset(&s_ctx, 0, sizeof(s_ctx));
}

bool ui_music_files_is_open(void)
{
    return s_ctx.dlg != NULL;
}

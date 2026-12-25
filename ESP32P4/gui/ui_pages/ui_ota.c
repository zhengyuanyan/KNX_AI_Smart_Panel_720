/* Firmware upgrade dialogs, see ui_ota.h. */
#include <dirent.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_pages_common.h"
#include "mp3_player.h"
#include "ota_service.h"
#include "ui_ota.h"

#define OTA_MAX_ENTRIES 48
#define OTA_ROW_HEIGHT  56
#define OTA_DIR_DEFAULT "/sdcard"
#define OTA_DIR_FIRMWARE "/sdcard/firmware"
#define OTA_POLL_MS     120

typedef struct {
    char name[128];
    bool is_dir;
} ota_entry_t;

typedef enum {
    OTA_STAGE_PICK = 0,
    OTA_STAGE_CONFIRM,
    OTA_STAGE_PROGRESS,
} ota_stage_t;

typedef struct {
    lv_obj_t *dlg;
    lv_obj_t *card;
    ota_stage_t stage;
    ota_target_t target;
    char dir[160];
    char file[256];
    char version[40];
    lv_timer_t *timer;
    lv_obj_t *bar;
    lv_obj_t *percent;
    lv_obj_t *message;
} ota_ctx_t;

static ota_ctx_t s_ctx;
static ota_entry_t *s_entries; /* PSRAM, allocated once */

static void build(void);

/* ---------------- helpers ---------------- */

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

static lv_obj_t *title_label(lv_obj_t *parent, const char *text)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *label = lv_label_create(parent);
    if (label != NULL) {
        lv_obj_set_style_text_color(label, th->color.text, 0);
        lv_obj_set_style_text_font(label, th->font.title, 0);
        lv_label_set_text(label, text);
    }
    return label;
}

static lv_obj_t *body_label(lv_obj_t *parent, const char *text)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *label = lv_label_create(parent);
    if (label != NULL) {
        lv_obj_set_style_text_color(label, th->color.text, 0);
        lv_obj_set_style_text_font(label, th->font.body, 0);
        lv_obj_set_width(label, LV_PCT(100));
        lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_WRAP);
        lv_label_set_text(label, text);
    }
    return label;
}

static const char *target_title(ota_target_t target)
{
    return target == OTA_TARGET_PICO ? "ESP32-PICO-D4（协处理器）" : "ESP32-P4（面板）";
}

static void close_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        ui_ota_close();
    }
}

/* ---------------- stage 1: file picker ---------------- */

static int dir_has_bin(const char *dir)
{
    DIR *d = opendir(dir);
    if (d == NULL) {
        return 0;
    }
    closedir(d);
    return 1;
}

static int list_dir(const char *dir, ota_entry_t *out, int max)
{
    DIR *d = opendir(dir);
    if (d == NULL) {
        return 0;
    }
    int n = 0;
    struct dirent *e;
    while (n < max && (e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        bool is_dir = e->d_type == DT_DIR;
        if (!is_dir) {
            const char *dot = strrchr(e->d_name, '.');
            if (dot == NULL || (strcasecmp(dot, ".bin") != 0)) {
                continue; /* firmware images only */
            }
        }
        snprintf(out[n].name, sizeof(out[n].name), "%.*s", (int)(sizeof(out[n].name) - 1), e->d_name);
        out[n].is_dir = is_dir;
        n++;
    }
    closedir(d);
    return n;
}

static void pick_enter(const char *dir);

static void row_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    if (index < 0) {
        /* ".." row */
        char up[160];
        snprintf(up, sizeof(up), "%s", s_ctx.dir);
        char *slash = strrchr(up, '/');
        if (slash == NULL || slash == up || strcmp(up, OTA_DIR_DEFAULT) == 0) {
            pick_enter(OTA_DIR_DEFAULT);
        } else {
            *slash = '\0';
            if (strlen(up) < strlen(OTA_DIR_DEFAULT)) {
                pick_enter(OTA_DIR_DEFAULT);
            } else {
                pick_enter(up);
            }
        }
        return;
    }
    if (s_entries == NULL || index >= OTA_MAX_ENTRIES) {
        return;
    }
    ota_entry_t *entry = &s_entries[index];
    if (entry->is_dir) {
        char next[256];
        if (strcmp(s_ctx.dir, "/") == 0) {
            snprintf(next, sizeof(next), "/%.200s", entry->name);
        } else {
            snprintf(next, sizeof(next), "%.150s/%.90s", s_ctx.dir, entry->name);
        }
        pick_enter(next);
        return;
    }
    snprintf(s_ctx.file, sizeof(s_ctx.file), "%.150s/%.90s", s_ctx.dir, entry->name);
    s_ctx.version[0] = '\0';
    esp_err_t err = ota_service_check_file(s_ctx.target, s_ctx.file, s_ctx.version, sizeof(s_ctx.version));
    if (err != ESP_OK) {
        /* Wrong chip / not an image: stay on the list and say why. */
        s_ctx.stage = OTA_STAGE_PICK;
        build();
        lv_obj_t *msg = s_ctx.message;
        if (msg != NULL) {
            const char *why = "不是有效的固件文件";
            if (err == ESP_ERR_INVALID_ARG) {
                why = s_ctx.target == OTA_TARGET_PICO ? "这个固件不是给 ESP32-PICO-D4 的" : "这个固件不是给 ESP32-P4 的";
            } else if (err == ESP_ERR_NOT_FOUND) {
                why = "无法打开文件";
            } else if (err == ESP_ERR_INVALID_SIZE) {
                why = "文件太小，不是固件";
            }
            lv_label_set_text(msg, why);
            lv_obj_set_style_text_color(msg, ui_theme_get()->color.danger, 0);
        }
        return;
    }
    s_ctx.stage = OTA_STAGE_CONFIRM;
    build();
}

static void list_row(lv_obj_t *parent, const char *glyph, const char *name, const char *meta, int index)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *btn = lv_button_create(parent);
    if (btn == NULL) {
        return;
    }
    lv_obj_remove_style_all(btn);
    lv_obj_add_style(btn, &th->button_secondary, 0);
    lv_obj_add_style(btn, &th->button_secondary_pressed, LV_STATE_PRESSED);
    lv_obj_set_size(btn, LV_PCT(100), OTA_ROW_HEIGHT);
    lv_obj_set_style_pad_hor(btn, 14, 0);
    lv_obj_set_style_pad_column(btn, 10, 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(btn, false);
    lv_obj_add_event_cb(btn, row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)index);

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

static void build_pick(void)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *card = s_ctx.card;
    title_label(card, "选择固件文件");

    lv_obj_t *path = lv_label_create(card);
    if (path != NULL) {
        lv_obj_set_style_text_color(path, th->color.text_muted, 0);
        lv_obj_set_style_text_font(path, th->font.small, 0);
        lv_label_set_text(path, s_ctx.dir);
    }

    lv_obj_t *list = lv_obj_create(card);
    if (list != NULL) {
        lv_obj_remove_style_all(list);
        lv_obj_set_width(list, LV_PCT(100));
        lv_obj_set_flex_grow(list, 1);
        lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(list, 8, 0);
        lv_obj_set_scrollable(list, true);
        lv_obj_set_scroll_dir(list, LV_DIR_VER);

        if (!mp3_player_sd_ready()) {
            lv_obj_t *hint = pg_label(list, &th->text, "未检测到 SD 卡");
            (void)hint;
        } else {
            if (s_entries == NULL) {
                s_entries = heap_caps_calloc(OTA_MAX_ENTRIES, sizeof(ota_entry_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            }
            if (strcmp(s_ctx.dir, OTA_DIR_DEFAULT) != 0) {
                list_row(list, LV_SYMBOL_UP, "上一级", NULL, -1);
            }
            int count = s_entries != NULL ? list_dir(s_ctx.dir, s_entries, OTA_MAX_ENTRIES) : 0;
            for (int i = 0; i < count; i++) {
                ota_entry_t *e = &s_entries[i];
                list_row(list, e->is_dir ? LV_SYMBOL_DIRECTORY : LV_SYMBOL_DOWNLOAD, e->name,
                         e->is_dir ? "文件夹" : "固件", i);
            }
            if (count == 0) {
                lv_obj_t *hint = pg_label(list, &th->text_small,
                                          "此文件夹里没有 .bin 固件\n把固件放到 SD 卡的 /firmware 或根目录");
                (void)hint;
            }
        }
    }

    s_ctx.message = lv_label_create(card);
    if (s_ctx.message != NULL) {
        lv_obj_set_style_text_font(s_ctx.message, th->font.small, 0);
        lv_obj_set_style_text_color(s_ctx.message, th->color.danger, 0);
        lv_label_set_text(s_ctx.message, "");
    }

    lv_obj_t *footer = pg_row(card);
    if (footer != NULL) {
        lv_obj_set_height(footer, 52);
        pg_pill(footer, "关闭", false, close_cb, NULL);
    }
}

/* ---------------- stage 2: confirm ---------------- */

static void start_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    if (ota_service_start(s_ctx.target, s_ctx.file) != ESP_OK) {
        return;
    }
    s_ctx.stage = OTA_STAGE_PROGRESS;
    build();
}

static void build_confirm(void)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *card = s_ctx.card;
    title_label(card, "确认升级");

    char buf[320];
    snprintf(buf, sizeof(buf), "目标：%s", target_title(s_ctx.target));
    body_label(card, buf);
    const char *name = strrchr(s_ctx.file, '/');
    snprintf(buf, sizeof(buf), "文件：%s", name != NULL ? name + 1 : s_ctx.file);
    body_label(card, buf);
    if (s_ctx.version[0] != '\0') {
        snprintf(buf, sizeof(buf), "文件版本：%s", s_ctx.version);
        body_label(card, buf);
    }

    lv_obj_t *spacer = lv_obj_create(card);
    if (spacer != NULL) {
        lv_obj_remove_style_all(spacer);
        lv_obj_set_width(spacer, LV_PCT(100));
        lv_obj_set_flex_grow(spacer, 1);
    }

    lv_obj_t *note = lv_label_create(card);
    if (note != NULL) {
        lv_obj_set_style_text_color(note, th->color.text_muted, 0);
        lv_obj_set_style_text_font(note, th->font.small, 0);
        lv_obj_set_width(note, LV_PCT(100));
        lv_label_set_long_mode(note, LV_LABEL_LONG_MODE_WRAP);
        lv_label_set_text(note,
                          s_ctx.target == OTA_TARGET_PICO
                              ? "新固件会写到协处理器的另一个系统分区，写完自动切换并重启；升级期间请勿断电。"
                              : "新固件会写到面板的另一个系统分区，写完自动重启；升级期间请勿断电。");
    }

    lv_obj_t *footer = pg_row(card);
    if (footer != NULL) {
        lv_obj_set_height(footer, 52);
        pg_pill(footer, "开始升级", true, start_cb, NULL);
        pg_pill(footer, "取消", false, close_cb, NULL);
    }
}

/* ---------------- stage 3: progress ---------------- */

static void progress_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    if (s_ctx.dlg == NULL) {
        return;
    }
    ota_state_t state = ota_service_state();
    int pct = ota_service_percent();
    if (s_ctx.bar != NULL) {
        if (pct < 0) {
            pct = 0;
        } else if (pct > 100) {
            pct = 100;
        }
        lv_bar_set_value(s_ctx.bar, pct, LV_ANIM_OFF);
    }
    if (s_ctx.percent != NULL) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d%%", pct);
        lv_label_set_text(s_ctx.percent, buf);
    }
    if (s_ctx.message != NULL) {
        lv_label_set_text(s_ctx.message, ota_service_message());
    }
    if (state == OTA_STATE_FAILED || state == OTA_STATE_DONE) {
        if (s_ctx.timer != NULL) {
            lv_timer_delete(s_ctx.timer);
            s_ctx.timer = NULL;
        }
    }
}

static void build_progress(void)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *card = s_ctx.card;
    title_label(card, s_ctx.target == OTA_TARGET_PICO ? "正在升级协处理器" : "正在升级面板");

    const char *name = strrchr(s_ctx.file, '/');
    body_label(card, name != NULL ? name + 1 : s_ctx.file);

    lv_obj_t *bar = lv_bar_create(card);
    if (bar != NULL) {
        lv_obj_set_width(bar, LV_PCT(100));
        lv_obj_set_height(bar, 16);
        lv_bar_set_range(bar, 0, 100);
        lv_bar_set_value(bar, 0, LV_ANIM_OFF);
        lv_obj_set_style_bg_color(bar, th->color.track, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_color(bar, th->color.primary, LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_INDICATOR);
    }
    s_ctx.bar = bar;

    s_ctx.percent = lv_label_create(card);
    if (s_ctx.percent != NULL) {
        lv_obj_set_style_text_font(s_ctx.percent, th->font.number, 0);
        lv_obj_set_style_text_color(s_ctx.percent, th->color.text, 0);
        lv_label_set_text(s_ctx.percent, "0%");
    }

    s_ctx.message = lv_label_create(card);
    if (s_ctx.message != NULL) {
        lv_obj_set_style_text_font(s_ctx.message, th->font.small, 0);
        lv_obj_set_style_text_color(s_ctx.message, th->color.text_muted, 0);
        lv_obj_set_width(s_ctx.message, LV_PCT(100));
        lv_label_set_long_mode(s_ctx.message, LV_LABEL_LONG_MODE_WRAP);
        lv_label_set_text(s_ctx.message, ota_service_message());
    }

    lv_obj_t *footer = pg_row(card);
    if (footer != NULL) {
        lv_obj_set_height(footer, 52);
        pg_pill(footer, "关闭", false, close_cb, NULL);
    }

    if (s_ctx.timer == NULL) {
        s_ctx.timer = lv_timer_create(progress_timer_cb, OTA_POLL_MS, NULL);
    }
}

/* ---------------- stage machine ---------------- */

static void build(void)
{
    if (s_ctx.card == NULL) {
        return;
    }
    lv_obj_clean(s_ctx.card);
    s_ctx.bar = NULL;
    s_ctx.percent = NULL;
    s_ctx.message = NULL;
    switch (s_ctx.stage) {
    case OTA_STAGE_PICK:
        build_pick();
        break;
    case OTA_STAGE_CONFIRM:
        build_confirm();
        break;
    case OTA_STAGE_PROGRESS:
    default:
        build_progress();
        break;
    }
    /* Repaint the whole dialog: the stages differ a lot in height, and the part
     * of the previous stage that the new one does not cover would otherwise
     * stay on the panel. */
    lv_obj_update_layout(s_ctx.card);
    lv_obj_invalidate(lv_layer_top());
}

static void pick_enter(const char *dir)
{
    snprintf(s_ctx.dir, sizeof(s_ctx.dir), "%.159s", dir != NULL ? dir : OTA_DIR_DEFAULT);
    s_ctx.stage = OTA_STAGE_PICK;
    build();
}

void ui_ota_open(ota_target_t target)
{
    if (s_ctx.dlg != NULL) {
        return;
    }
    memset(&s_ctx, 0, sizeof(s_ctx));
    s_ctx.target = target;

    lv_obj_t *dlg = dialog_overlay();
    if (dlg == NULL) {
        return;
    }
    lv_obj_t *card = dialog_card(dlg);
    if (card == NULL) {
        lv_obj_delete(dlg);
        return;
    }
    s_ctx.dlg = dlg;
    s_ctx.card = card;

    if (ota_service_busy()) {
        /* Already writing: only show the progress. */
        s_ctx.stage = OTA_STAGE_PROGRESS;
    } else {
        s_ctx.stage = OTA_STAGE_PICK;
        if (mp3_player_sd_ready() && dir_has_bin(OTA_DIR_FIRMWARE)) {
            snprintf(s_ctx.dir, sizeof(s_ctx.dir), "%s", OTA_DIR_FIRMWARE);
        } else {
            snprintf(s_ctx.dir, sizeof(s_ctx.dir), "%s", OTA_DIR_DEFAULT);
        }
    }
    build();
}

void ui_ota_close(void)
{
    if (s_ctx.timer != NULL) {
        lv_timer_delete(s_ctx.timer);
        s_ctx.timer = NULL;
    }
    if (s_ctx.dlg != NULL) {
        lv_obj_delete(s_ctx.dlg);
    }
    memset(&s_ctx, 0, sizeof(s_ctx));
}

bool ui_ota_is_open(void)
{
    return s_ctx.dlg != NULL;
}

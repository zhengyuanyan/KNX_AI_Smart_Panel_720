/* 屏保 (screensaver), see ui_screensaver.h.
 *
 * The overlay lives on the top layer (it covers the status bar, the navigation
 * bar and the settings sheet) and is only visible while the panel idles:
 *
 *   ui_core_saver() on  -> after ui_core_screen_timeout() without touch the
 *                          clock is shown instead of switching the backlight off
 *                          (亮屏 is forced while the screensaver is on, so the
 *                          no-touch timeout of ui_core never blanks the panel)
 *   touch               -> close the clock, close the settings sheet and go to
 *                          the home page
 *
 * Three clock themes (时钟主题 in the settings sheet): two analog dials drawn
 * with lines on a dark / white face and a big digital clock with a Chinese date
 * line. The theme is stored in NVS (panel/clk_thm) through a small task whose
 * stack stays in internal RAM: the LVGL task stack is in PSRAM and cannot touch
 * the flash. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "lvgl.h"
#include "ui_core.h"
#include "ui_nav.h"
#include "ui_theme.h"
#include "device_model.h"
#include "ui_clock_font.h"
#include "ui_settings_sheet.h"
#include "ui_screensaver.h"

static const char *TAG = "ui_screensaver";

#define SAVER_POLL_MS 200
#define SAVER_NVS_NS "panel"
#define SAVER_NVS_KEY "clk_thm"
#define SAVER_NVS_STACK 2560
/* Below 2023-11-14 the RTC was never set (no SNTP yet): KNX time/date or --:--. */
#define SAVER_TIME_VALID_SINCE 1700000000

#define SAVER_TICK_POOL 80
#define SAVER_NEEDLE_POOL 6

typedef struct {
    lv_obj_t *root;
    lv_timer_t *timer;
    bool active;
    lv_coord_t w;
    lv_coord_t h;

    /* analog clocks */
    lv_coord_t cx;
    lv_coord_t cy;
    lv_coord_t hour_len;
    lv_coord_t minute_len;
    lv_coord_t second_len;
    lv_obj_t *hour_hand;
    lv_obj_t *minute_hand;
    lv_obj_t *second_hand;
    lv_point_precise_t hour_pts[2];
    lv_point_precise_t minute_pts[2];
    lv_point_precise_t second_pts[2];
    lv_obj_t *ampm_box[2];
    lv_obj_t *ampm_label[2];
    int ampm_shown; /* -1 = not drawn yet */

    /* digital clock */
    lv_obj_t *time_label;
    lv_obj_t *second_label;
    lv_obj_t *date_label;
} saver_ui_t;

static saver_ui_t s_ui;
static TaskHandle_t s_nvs_task;
static ui_saver_clock_t s_clock;
static bool s_initialized;
/* Static points of the tick marks of one dial (only one dial exists at a time). */
static lv_point_precise_t s_tick_pts[SAVER_TICK_POOL][2];
static int s_tick_used;

static void update_widgets(void);

/* ---------------- clock theme (NVS) ---------------- */

static void nvs_save_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        nvs_handle_t handle;
        if (nvs_open(SAVER_NVS_NS, NVS_READWRITE, &handle) != ESP_OK) {
            continue;
        }
        nvs_set_u8(handle, SAVER_NVS_KEY, (uint8_t)s_clock);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

static void clock_load(void)
{
    nvs_handle_t handle;
    if (nvs_open(SAVER_NVS_NS, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    uint8_t value = 0;
    if (nvs_get_u8(handle, SAVER_NVS_KEY, &value) == ESP_OK && value < UI_SAVER_CLOCK_COUNT) {
        s_clock = (ui_saver_clock_t)value;
        ESP_LOGI(TAG, "clock theme from NVS: %s", ui_screensaver_clock_name(s_clock));
    }
    nvs_close(handle);
}

const char *ui_screensaver_clock_name(ui_saver_clock_t clock)
{
    switch (clock) {
    case UI_SAVER_CLOCK_WHITE:
        return "白色指针";
    case UI_SAVER_CLOCK_DIGITAL:
        return "数字时钟";
    case UI_SAVER_CLOCK_DARK:
    default:
        return "深色指针";
    }
}

ui_saver_clock_t ui_screensaver_clock(void)
{
    return s_clock;
}

void ui_screensaver_clock_set(ui_saver_clock_t clock)
{
    if (clock < 0 || clock >= UI_SAVER_CLOCK_COUNT || clock == s_clock) {
        return;
    }
    s_clock = clock;
    if (s_nvs_task != NULL) {
        xTaskNotifyGive(s_nvs_task);
    }
    ESP_LOGI(TAG, "clock theme: %s", ui_screensaver_clock_name(s_clock));
}

/* ---------------- drawing helpers ---------------- */

static lv_obj_t *disc(lv_obj_t *parent, lv_coord_t d, uint32_t bg, uint32_t border, lv_coord_t border_w)
{
    lv_obj_t *o = lv_obj_create(parent);
    if (o == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(o, d, d);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    if (border_w > 0) {
        lv_obj_set_style_border_color(o, lv_color_hex(border), 0);
        lv_obj_set_style_border_width(o, border_w, 0);
        lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    }
    return o;
}

/* Point at `deg` (0 = 12 o'clock, clockwise) and `r` pixels from (cx, cy). */
static void polar(lv_coord_t cx, lv_coord_t cy, double deg, double r, lv_coord_t *x, lv_coord_t *y)
{
    double rad = deg * 3.14159265358979 / 180.0;
    *x = cx + (lv_coord_t)lround(sin(rad) * r);
    *y = cy - (lv_coord_t)lround(cos(rad) * r);
}

static lv_obj_t *segment(lv_obj_t *parent, lv_point_precise_t *pts)
{
    lv_obj_t *line = lv_line_create(parent);
    if (line == NULL) {
        return NULL;
    }
    lv_obj_remove_flag(line, LV_OBJ_FLAG_CLICKABLE);
    lv_line_set_points(line, pts, 2);
    lv_obj_set_pos(line, 0, 0);
    lv_obj_set_size(line, s_ui.w, s_ui.h);
    lv_obj_set_style_line_rounded(line, true, 0);
    lv_obj_set_style_line_opa(line, LV_OPA_COVER, 0);
    return line;
}

/* A fixed tick mark of the dial. */
static void tick(lv_obj_t *parent, int deg, lv_coord_t r_in, lv_coord_t r_out, lv_coord_t width, uint32_t color)
{
    if (s_tick_used >= SAVER_TICK_POOL) {
        return;
    }
    lv_point_precise_t *pts = s_tick_pts[s_tick_used];
    lv_coord_t x1 = 0;
    lv_coord_t y1 = 0;
    lv_coord_t x2 = 0;
    lv_coord_t y2 = 0;
    polar(s_ui.cx, s_ui.cy, deg, r_in, &x1, &y1);
    polar(s_ui.cx, s_ui.cy, deg, r_out, &x2, &y2);
    pts[0].x = x1;
    pts[0].y = y1;
    pts[1].x = x2;
    pts[1].y = y2;
    lv_obj_t *line = segment(parent, pts);
    if (line == NULL) {
        return;
    }
    s_tick_used++;
    lv_obj_set_style_line_width(line, width, 0);
    lv_obj_set_style_line_color(line, lv_color_hex(color), 0);
}

/* Movable hand: a line from the dial centre outwards. */
static lv_obj_t *hand(lv_obj_t *parent, lv_coord_t len, lv_coord_t width, uint32_t color, lv_point_precise_t *pts)
{
    lv_coord_t x = 0;
    lv_coord_t y = 0;
    polar(s_ui.cx, s_ui.cy, 0, len, &x, &y);
    pts[0].x = s_ui.cx;
    pts[0].y = s_ui.cy;
    pts[1].x = x;
    pts[1].y = y;
    lv_obj_t *line = segment(parent, pts);
    if (line == NULL) {
        return NULL;
    }
    lv_obj_set_style_line_width(line, width, 0);
    lv_obj_set_style_line_color(line, lv_color_hex(color), 0);
    return line;
}

static void hand_move(lv_obj_t *line, lv_point_precise_t *pts, double deg, lv_coord_t len)
{
    if (line == NULL) {
        return;
    }
    lv_coord_t x = 0;
    lv_coord_t y = 0;
    polar(s_ui.cx, s_ui.cy, deg, len, &x, &y);
    pts[1].x = x;
    pts[1].y = y;
    lv_line_set_points(line, pts, 2);
}

/* Glow segment along the rim of the dark dial: stacked arcs, the widest one the
 * faintest, so the rim looks lit from inside. */
static void glow_arc(lv_obj_t *parent, lv_coord_t d, int from, int to, lv_coord_t width, lv_opa_t opa)
{
    lv_obj_t *arc = lv_arc_create(parent);
    if (arc == NULL) {
        return;
    }
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
    lv_obj_set_size(arc, d, d);
    lv_obj_center(arc);
    lv_obj_set_style_arc_opa(arc, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, width, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, lv_color_hex(0xff2f2f), LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(arc, opa, LV_PART_INDICATOR);
    lv_arc_set_angles(arc, from, to);
}

/* ---------------- analog dials ---------------- */

static void build_dark_dial(void)
{
    const lv_coord_t cx = s_ui.w / 2;
    const lv_coord_t cy = s_ui.h / 2;
    const lv_coord_t r = 300; /* rim radius */
    s_ui.cx = cx;
    s_ui.cy = cy;
    s_ui.hour_len = 150;
    s_ui.minute_len = 214;
    s_ui.second_len = 246;

    lv_obj_t *rim = disc(s_ui.root, 2 * r + 20, 0x141517, 0, 0);
    if (rim != NULL) {
        lv_obj_center(rim);
    }
    lv_obj_t *face = disc(s_ui.root, 2 * r, 0x24252a, 0, 0);
    if (face != NULL) {
        lv_obj_center(face);
    }
    lv_obj_t *ring = disc(s_ui.root, 2 * r - 14, 0x24252a, 0x2e3034, 2);
    if (ring != NULL) {
        lv_obj_center(ring);
    }
    for (int i = 0; i < 60; i++) {
        if (i % 5 == 0) {
            continue;
        }
        tick(s_ui.root, i * 6, r - 40, r - 26, 2, 0x6a4344);
    }
    for (int i = 0; i < 12; i++) {
        bool major = (i % 3) == 0;
        tick(s_ui.root, i * 30, r - 88, r - 28, major ? 14 : 9, major ? 0xb3b6ba : 0x85888c);
    }
    glow_arc(s_ui.root, 2 * r + 20, 20, 178, 30, LV_OPA_20);
    glow_arc(s_ui.root, 2 * r + 20, 20, 178, 16, LV_OPA_40);
    glow_arc(s_ui.root, 2 * r + 20, 20, 178, 5, LV_OPA_COVER);

    s_ui.hour_hand = hand(s_ui.root, s_ui.hour_len, 18, 0x8e9195, s_ui.hour_pts);
    s_ui.minute_hand = hand(s_ui.root, s_ui.minute_len, 13, 0x8e9195, s_ui.minute_pts);
    s_ui.second_hand = hand(s_ui.root, s_ui.second_len, 3, 0xff3b3b, s_ui.second_pts);
    lv_obj_t *hub = disc(s_ui.root, 44, 0x17181a, 0x4c4f53, 4);
    if (hub != NULL) {
        lv_obj_align(hub, LV_ALIGN_CENTER, 0, 0);
    }
}

static void ampm_apply(int pm)
{
    if (s_ui.ampm_shown == pm) {
        return;
    }
    s_ui.ampm_shown = pm;
    for (int i = 0; i < 2; i++) {
        bool active = (i == (pm ? 1 : 0));
        if (s_ui.ampm_box[i] != NULL) {
            lv_obj_set_style_bg_color(s_ui.ampm_box[i], lv_color_hex(active ? 0xf2f3f5 : 0x1b1c1f), 0);
            lv_obj_set_style_bg_opa(s_ui.ampm_box[i], active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        if (s_ui.ampm_label[i] != NULL) {
            lv_obj_set_style_text_color(s_ui.ampm_label[i], lv_color_hex(active ? 0x101114 : 0x7d8085), 0);
        }
    }
}

static void build_white_dial(void)
{
    const ui_theme_t *th = ui_theme_get();
    const lv_coord_t cx = s_ui.w / 2;
    const lv_coord_t cy = s_ui.h / 2 + 44; /* room for the 上午/下午 pill above */
    const lv_coord_t r = 258;
    s_ui.cx = cx;
    s_ui.cy = cy;
    s_ui.hour_len = 128;
    s_ui.minute_len = 184;
    s_ui.second_len = 202;
    s_ui.ampm_shown = -1;

    lv_obj_t *face = disc(s_ui.root, 2 * r, 0xffffff, 0, 0);
    if (face != NULL) {
        lv_obj_align(face, LV_ALIGN_CENTER, cx - s_ui.w / 2, cy - s_ui.h / 2);
    }
    for (int i = 0; i < 60; i++) {
        if (i % 5 == 0) {
            continue;
        }
        tick(s_ui.root, i * 6, r - 24, r - 2, 3, 0x101114);
    }
    for (int i = 0; i < 12; i++) {
        tick(s_ui.root, i * 30, r - 38, r - 2, 9, 0x101114);
    }
    /* numerals 1..12 */
    for (int h = 1; h <= 12; h++) {
        lv_obj_t *label = lv_label_create(s_ui.root);
        if (label == NULL) {
            break;
        }
        lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_text_font(label, th->font.number, 0);
        lv_obj_set_style_text_color(label, lv_color_hex(0x101114), 0);
        lv_label_set_text_fmt(label, "%d", h);
        lv_coord_t x = 0;
        lv_coord_t y = 0;
        polar(cx, cy, h * 30, r - 78, &x, &y);
        lv_obj_align(label, LV_ALIGN_CENTER, x - s_ui.w / 2, y - s_ui.h / 2);
    }

    s_ui.hour_hand = hand(s_ui.root, s_ui.hour_len, 18, 0x101114, s_ui.hour_pts);
    s_ui.minute_hand = hand(s_ui.root, s_ui.minute_len, 13, 0x101114, s_ui.minute_pts);
    s_ui.second_hand = hand(s_ui.root, s_ui.second_len, 4, 0xe0231b, s_ui.second_pts);
    lv_obj_t *hub = disc(s_ui.root, 26, 0xe0231b, 0, 0);
    if (hub != NULL) {
        lv_obj_align(hub, LV_ALIGN_CENTER, cx - s_ui.w / 2, cy - s_ui.h / 2);
    }
    lv_obj_t *pin = disc(s_ui.root, 10, 0x101114, 0, 0);
    if (pin != NULL) {
        lv_obj_align(pin, LV_ALIGN_CENTER, cx - s_ui.w / 2, cy - s_ui.h / 2);
    }

    /* 上午 / 下午 pill above the dial */
    const lv_coord_t pill_w = 232;
    const lv_coord_t pill_h = 64;
    lv_obj_t *pill = lv_obj_create(s_ui.root);
    if (pill != NULL) {
        lv_obj_remove_style_all(pill);
        lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(pill, pill_w, pill_h);
        lv_obj_set_style_radius(pill, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(pill, lv_color_hex(0x1b1c1f), 0);
        lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
        lv_obj_align(pill, LV_ALIGN_TOP_MID, 0, 44);
        for (int i = 0; i < 2; i++) {
            lv_obj_t *box = lv_obj_create(pill);
            if (box == NULL) {
                break;
            }
            lv_obj_remove_style_all(box);
            lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_set_size(box, pill_w / 2 - 8, pill_h - 12);
            lv_obj_set_style_radius(box, LV_RADIUS_CIRCLE, 0);
            lv_obj_align(box, i == 0 ? LV_ALIGN_LEFT_MID : LV_ALIGN_RIGHT_MID, i == 0 ? 8 : -8, 0);
            lv_obj_t *label = lv_label_create(box);
            if (label != NULL) {
                lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_set_style_text_font(label, th->font.small, 0);
                lv_label_set_text(label, i == 0 ? "上午" : "下午");
                lv_obj_center(label);
            }
            s_ui.ampm_box[i] = box;
            s_ui.ampm_label[i] = label;
        }
    }
}

/* ---------------- digital clock ---------------- */

static void build_digital(void)
{
    const ui_theme_t *th = ui_theme_get();
    s_ui.time_label = lv_label_create(s_ui.root);
    if (s_ui.time_label != NULL) {
        lv_obj_remove_flag(s_ui.time_label, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_text_font(s_ui.time_label, &ui_font_clock_digits, 0);
        lv_obj_set_style_text_color(s_ui.time_label, lv_color_hex(0xf5f6f7), 0);
        lv_label_set_text(s_ui.time_label, "--:--");
        lv_obj_align(s_ui.time_label, LV_ALIGN_TOP_MID, 0, 196);
    }
    s_ui.second_label = lv_label_create(s_ui.root);
    if (s_ui.second_label != NULL) {
        lv_obj_remove_flag(s_ui.second_label, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_text_font(s_ui.second_label, th->font.number, 0);
        lv_obj_set_style_text_color(s_ui.second_label, lv_color_hex(0x8f949a), 0);
        lv_label_set_text(s_ui.second_label, "");
        lv_obj_align(s_ui.second_label, LV_ALIGN_TOP_MID, 0, 392);
    }
    s_ui.date_label = lv_label_create(s_ui.root);
    if (s_ui.date_label != NULL) {
        lv_obj_remove_flag(s_ui.date_label, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_text_font(s_ui.date_label, th->font.title, 0);
        lv_obj_set_style_text_color(s_ui.date_label, lv_color_hex(0x9aa0a6), 0);
        lv_label_set_text(s_ui.date_label, "");
        lv_obj_align(s_ui.date_label, LV_ALIGN_TOP_MID, 0, 486);
    }
}

/* ---------------- time of day ---------------- */

typedef struct {
    bool valid;
    int hour;
    int minute;
    int second;
    bool has_second;
    bool has_date;
    int year;
    int month;
    int day;
    int wday; /* 0 = Sunday */
} saver_now_t;

/* 0 = Sunday (Sakamoto). */
static int weekday_of(int y, int m, int d)
{
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) {
        y -= 1;
    }
    int w = (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
    return w < 0 ? w + 7 : w;
}

/* Same sources as the status bar clock (see ui_pages.c update_clock()): the
 * system clock set by SNTP when it is valid, otherwise the KNX time / date
 * objects of the panel. The system clock wins here because it also has the
 * seconds and the full date the screensaver shows. */
static void saver_now(saver_now_t *out)
{
    memset(out, 0, sizeof(*out));
    time_t now = time(NULL);
    if (now >= SAVER_TIME_VALID_SINCE) {
        struct tm local;
        localtime_r(&now, &local);
        out->hour = local.tm_hour;
        out->minute = local.tm_min;
        out->second = local.tm_sec;
        out->has_second = true;
        out->year = local.tm_year + 1900;
        out->month = local.tm_mon + 1;
        out->day = local.tm_mday;
        out->wday = local.tm_wday;
        out->has_date = true;
        out->valid = true;
        return;
    }
    knx_value_t v;
    memset(&v, 0, sizeof(v));
    if (!dm_system_value(DM_SYS_TIME, &v) || v.type != KNX_VAL_TIME) {
        return;
    }
    out->hour = v.v.time.hour;
    out->minute = v.v.time.minute;
    out->second = 0;
    out->valid = true;
    memset(&v, 0, sizeof(v));
    if (dm_system_value(DM_SYS_DATE, &v) && v.type == KNX_VAL_DATE) {
        out->year = 2000 + v.v.date.year;
        out->month = v.v.date.month;
        out->day = v.v.date.day;
        if (out->month >= 1 && out->month <= 12 && out->day >= 1) {
            out->wday = weekday_of(out->year, out->month, out->day);
            out->has_date = true;
        }
    }
}

static void digital_update(const saver_now_t *now)
{
    if (s_ui.time_label != NULL) {
        char buf[8];
        snprintf(buf, sizeof(buf), "%02d:%02d", now->hour, now->minute);
        const char *cur = lv_label_get_text(s_ui.time_label);
        if (cur == NULL || strcmp(cur, buf) != 0) {
            lv_label_set_text(s_ui.time_label, buf);
        }
    }
    if (s_ui.second_label != NULL) {
        char buf[8] = "";
        if (now->has_second) {
            snprintf(buf, sizeof(buf), "%02d", now->second);
        }
        const char *cur = lv_label_get_text(s_ui.second_label);
        if (cur == NULL || strcmp(cur, buf) != 0) {
            lv_label_set_text(s_ui.second_label, buf);
        }
    }
    if (s_ui.date_label != NULL) {
        static const char *const k_wday[7] = {"星期日", "星期一", "星期二", "星期三",
                                              "星期四", "星期五", "星期六"};
        char buf[40] = "";
        if (now->has_date) {
            snprintf(buf, sizeof(buf), "%s, %d年%d月%d日", k_wday[now->wday % 7], now->year, now->month,
                     now->day);
        }
        const char *cur = lv_label_get_text(s_ui.date_label);
        if (cur == NULL || strcmp(cur, buf) != 0) {
            lv_label_set_text(s_ui.date_label, buf);
        }
    }
}

static void update_widgets(void)
{
    saver_now_t now;
    saver_now(&now);
    if (!now.valid) {
        return;
    }
    if (s_clock == UI_SAVER_CLOCK_DIGITAL) {
        digital_update(&now);
        return;
    }
    double hour_deg = ((now.hour % 12) + now.minute / 60.0) * 30.0;
    double minute_deg = (now.minute + now.second / 60.0) * 6.0;
    double second_deg = now.second * 6.0;
    hand_move(s_ui.hour_hand, s_ui.hour_pts, hour_deg, s_ui.hour_len);
    hand_move(s_ui.minute_hand, s_ui.minute_pts, minute_deg, s_ui.minute_len);
    hand_move(s_ui.second_hand, s_ui.second_pts, second_deg, s_ui.second_len);
    if (s_clock == UI_SAVER_CLOCK_WHITE) {
        ampm_apply(now.hour >= 12 ? 1 : 0);
    }
}

/* ---------------- show / hide ---------------- */

static void build_clock(void)
{
    s_tick_used = 0;
    switch (s_clock) {
    case UI_SAVER_CLOCK_WHITE:
        build_white_dial();
        break;
    case UI_SAVER_CLOCK_DIGITAL:
        build_digital();
        break;
    case UI_SAVER_CLOCK_DARK:
    default:
        build_dark_dial();
        break;
    }
}

static void saver_show(void);

static void saver_hide(void)
{
    if (s_ui.root == NULL || !s_ui.active) {
        return;
    }
    lv_obj_set_hidden(s_ui.root, true);
    lv_obj_clean(s_ui.root);
    s_ui.active = false;
    s_ui.hour_hand = NULL;
    s_ui.minute_hand = NULL;
    s_ui.second_hand = NULL;
    s_ui.ampm_box[0] = NULL;
    s_ui.ampm_box[1] = NULL;
    s_ui.ampm_label[0] = NULL;
    s_ui.ampm_label[1] = NULL;
    s_ui.time_label = NULL;
    s_ui.second_label = NULL;
    s_ui.date_label = NULL;
    ESP_LOGI(TAG, "screensaver hidden");
}

static void dismiss_async(void *user_data)
{
    (void)user_data;
    saver_hide();
    ui_settings_sheet_hide();
    ui_nav_goto("home", NULL);
}

static void overlay_press_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_PRESSED) {
        return;
    }
    ESP_LOGI(TAG, "screensaver touched -> home");
    /* The page switch rebuilds objects: do it outside the event callback. */
    lv_async_call(dismiss_async, NULL);
}

/* A visible child on the top layer other than the screensaver itself: a dialog
 * (firmware upgrade, Wi-Fi, task list, keyboard, ...) is open, so the clock
 * must not cover it. */
static bool modal_open(void)
{
    lv_obj_t *top = lv_layer_top();
    if (top == NULL) {
        return false;
    }
    uint32_t count = lv_obj_get_child_count(top);
    for (uint32_t i = 0; i < count; i++) {
        lv_obj_t *child = lv_obj_get_child(top, (int32_t)i);
        if (child != NULL && child != s_ui.root && lv_obj_is_visible(child)) {
            return true;
        }
    }
    return false;
}

static void saver_show(void)
{
    if (s_ui.root == NULL || s_ui.active) {
        return;
    }
    lv_obj_clean(s_ui.root);
    s_ui.hour_hand = NULL;
    s_ui.minute_hand = NULL;
    s_ui.second_hand = NULL;
    s_ui.ampm_box[0] = NULL;
    s_ui.ampm_box[1] = NULL;
    s_ui.ampm_label[0] = NULL;
    s_ui.ampm_label[1] = NULL;
    s_ui.time_label = NULL;
    s_ui.second_label = NULL;
    s_ui.date_label = NULL;
    s_ui.ampm_shown = -1;
    s_ui.w = ui_core_hor_res();
    s_ui.h = ui_core_ver_res();
    build_clock();
    s_ui.active = true;
    update_widgets();
    lv_obj_set_hidden(s_ui.root, false);
    lv_obj_move_foreground(s_ui.root);
    ESP_LOGI(TAG, "screensaver shown: %s", ui_screensaver_clock_name(s_clock));
}

static void saver_tick_cb(lv_timer_t *timer)
{
    (void)timer;
    lv_display_t *disp = lv_display_get_default();
    if (disp == NULL || s_ui.root == NULL) {
        return;
    }
    if (!ui_core_saver()) {
        if (s_ui.active) {
            saver_hide();
        }
        return;
    }
    if (!s_ui.active) {
        uint16_t timeout = ui_core_screen_timeout();
        if (timeout == 0 || modal_open()) {
            return;
        }
        if (lv_display_get_inactive_time(disp) >= (uint32_t)timeout * 1000U) {
            saver_show();
        }
        return;
    }
    update_widgets();
}

void ui_screensaver_init(void)
{
    if (s_initialized) {
        return;
    }
    clock_load();
    if (xTaskCreate(nvs_save_task, "saver_nvs", SAVER_NVS_STACK, NULL, 2, &s_nvs_task) != pdPASS) {
        s_nvs_task = NULL;
        ESP_LOGW(TAG, "NVS task not created, the clock theme is not persisted");
    }
    ui_core_lock();
    lv_obj_t *root = lv_obj_create(lv_layer_top());
    if (root != NULL) {
        lv_obj_remove_style_all(root);
        lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
        lv_obj_set_style_bg_color(root, lv_color_hex(0x0b0c0e), 0);
        lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
        lv_obj_set_scrollable(root, false);
        lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(root, overlay_press_cb, LV_EVENT_PRESSED, NULL);
        lv_obj_set_hidden(root, true);
        s_ui.root = root;
        s_ui.timer = lv_timer_create(saver_tick_cb, SAVER_POLL_MS, NULL);
    }
    ui_core_unlock();
    s_initialized = true;
    ESP_LOGI(TAG, "screensaver ready (clock theme %s, %u ms poll)", ui_screensaver_clock_name(s_clock),
             (unsigned)SAVER_POLL_MS);
}

bool ui_screensaver_active(void)
{
    return s_ui.active;
}

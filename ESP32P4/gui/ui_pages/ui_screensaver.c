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

#define SAVER_TICK_POOL 128

/* A hand of an analog dial is built from up to 4 parallel lines that rotate
 * together: shadow, body, highlight edge, red edge. Each part keeps its own
 * length and sideways offset (positive = towards the lower side of the screen,
 * where the red rim light of the dark dial sits). */
#define SAVER_HAND_PARTS 4

typedef struct {
    lv_obj_t *line;
    lv_point_precise_t pts[2];
    lv_coord_t len;
    double ofs;
} saver_hand_part_t;

typedef struct {
    saver_hand_part_t part[SAVER_HAND_PARTS];
} saver_hand_t;

typedef struct {
    lv_obj_t *root;
    lv_timer_t *timer;
    bool active;
    lv_coord_t w;
    lv_coord_t h;

    /* analog clocks */
    lv_coord_t cx;
    lv_coord_t cy;
    saver_hand_t hour_hand;
    saver_hand_t minute_hand;
    saver_hand_t second_hand;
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
    lv_obj_set_clickable(o, false);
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

static lv_obj_t *segment(lv_obj_t *parent, lv_point_precise_t *pts, bool rounded)
{
    lv_obj_t *line = lv_line_create(parent);
    if (line == NULL) {
        return NULL;
    }
    lv_obj_set_clickable(line, false);
    lv_line_set_points(line, pts, 2);
    lv_obj_set_pos(line, 0, 0);
    lv_obj_set_size(line, s_ui.w, s_ui.h);
    lv_obj_set_style_line_rounded(line, rounded, 0);
    lv_obj_set_style_line_opa(line, LV_OPA_COVER, 0);
    return line;
}

/* A fixed mark of the dial: from `r_in` to `r_out` at `deg` (0 = 12 o'clock,
 * clockwise), shifted sideways by `ofs` pixels (positive = clockwise) and drawn
 * with `opa`. */
static void mark(lv_obj_t *parent, double deg, lv_coord_t r_in, lv_coord_t r_out, lv_coord_t width,
                 uint32_t color, double ofs, lv_opa_t opa)
{
    if (s_tick_used >= SAVER_TICK_POOL) {
        return;
    }
    lv_point_precise_t *pts = s_tick_pts[s_tick_used];
    double rad = deg * 3.14159265358979 / 180.0;
    double ux = sin(rad);
    double uy = -cos(rad);
    double px = -uy; /* clockwise perpendicular */
    double py = ux;
    lv_coord_t x1 = 0;
    lv_coord_t y1 = 0;
    lv_coord_t x2 = 0;
    lv_coord_t y2 = 0;
    polar(s_ui.cx, s_ui.cy, deg, r_in, &x1, &y1);
    polar(s_ui.cx, s_ui.cy, deg, r_out, &x2, &y2);
    pts[0].x = x1 + px * ofs;
    pts[0].y = y1 + py * ofs;
    pts[1].x = x2 + px * ofs;
    pts[1].y = y2 + py * ofs;
    lv_obj_t *line = segment(parent, pts, false);
    if (line == NULL) {
        return;
    }
    s_tick_used++;
    lv_obj_set_style_line_width(line, width, 0);
    lv_obj_set_style_line_color(line, lv_color_hex(color), 0);
    lv_obj_set_style_line_opa(line, opa, 0);
}

/* Adds one part (parallel line) to a hand; hand_draw() points the whole hand. */
static void hand_part(lv_obj_t *parent, saver_hand_t *hand, int idx, lv_coord_t len, bool rounded,
                      lv_coord_t width, uint32_t color, lv_opa_t opa, double ofs)
{
    saver_hand_part_t *part = &hand->part[idx];
    part->len = len;
    part->ofs = ofs;
    part->pts[0].x = s_ui.cx;
    part->pts[0].y = s_ui.cy;
    part->pts[1].x = s_ui.cx;
    part->pts[1].y = s_ui.cy - len;
    part->line = segment(parent, part->pts, rounded);
    if (part->line == NULL) {
        return;
    }
    lv_obj_set_style_line_width(part->line, width, 0);
    lv_obj_set_style_line_color(part->line, lv_color_hex(color), 0);
    lv_obj_set_style_line_opa(part->line, opa, 0);
}

/* Points one hand at `deg`. The sideways offsets always go towards the lower
 * half of the screen (side = +1 for the clockwise side when it points down,
 * flipped otherwise), which is how the rim light of the dark dial lights the
 * hands in the mockup whatever the time is. */
static void hand_draw(saver_hand_t *hand, double deg)
{
    double rad = deg * 3.14159265358979 / 180.0;
    double ux = sin(rad);
    double uy = -cos(rad);
    double px = -uy; /* clockwise perpendicular */
    double py = ux;
    if (py < 0) {
        px = -px;
        py = -py;
    }
    for (int i = 0; i < SAVER_HAND_PARTS; i++) {
        saver_hand_part_t *part = &hand->part[i];
        if (part->line == NULL) {
            continue;
        }
        double ox = px * part->ofs;
        double oy = py * part->ofs;
        part->pts[0].x = s_ui.cx + ox;
        part->pts[0].y = s_ui.cy + oy;
        part->pts[1].x = s_ui.cx + ux * part->len + ox;
        part->pts[1].y = s_ui.cy + uy * part->len + oy;
        lv_line_set_points(part->line, part->pts, 2);
    }
}

/* Glow segment along the rim of the dark dial. `from`/`to` are clock angles
 * (0 = 12 o'clock, clockwise); LVGL arc angles are 0 = 3 o'clock. */
static void glow_arc(lv_obj_t *parent, lv_coord_t radius, int from, int to, lv_coord_t width, uint32_t color,
                     lv_opa_t opa, bool rounded)
{
    lv_obj_t *arc = lv_arc_create(parent);
    if (arc == NULL) {
        return;
    }
    lv_obj_set_clickable(arc, false);
    lv_obj_remove_style(arc, NULL, LV_PART_KNOB);
    lv_obj_set_size(arc, 2 * radius + width, 2 * radius + width);
    lv_obj_center(arc);
    lv_obj_set_style_arc_opa(arc, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, width, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, lv_color_hex(color), LV_PART_INDICATOR);
    lv_obj_set_style_arc_opa(arc, opa, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, rounded, LV_PART_INDICATOR);
    lv_arc_set_angles(arc, (from - 90 + 360) % 360, (to - 90 + 360) % 360);
}

/* ---------------- analog dials ---------------- */

/* The face gradient descriptor has to outlive the style that points at it. */
static lv_grad_dsc_t s_face_grad;

/* 深色指针: the "Red Watch" dial. A nearly black face lit from the top left, 12
 * grey batons with a highlight and a shadow edge, 36 thin ticks, and a red
 * neon arc along the rim (clock angle ~78..222 degrees, hot in the middle and
 * fading at both ends) whose light bleeds into the face and tints the ticks. */
static void build_dark_dial(void)
{
    const lv_coord_t cx = s_ui.w / 2;
    const lv_coord_t cy = s_ui.h / 2;
    const lv_coord_t r = 240; /* face radius */
    s_ui.cx = cx;
    s_ui.cy = cy;

    lv_obj_t *edge = disc(s_ui.root, 2 * r + 34, 0x111213, 0, 0);
    if (edge != NULL) {
        lv_obj_center(edge);
    }
    lv_obj_t *bevel = disc(s_ui.root, 2 * r + 26, 0x2b2c2f, 0x353639, 2);
    if (bevel != NULL) {
        lv_obj_center(bevel);
    }
    lv_obj_t *groove = disc(s_ui.root, 2 * r + 8, 0x17181a, 0, 0);
    if (groove != NULL) {
        lv_obj_center(groove);
    }
    lv_obj_t *face = disc(s_ui.root, 2 * r, 0x2b2b2b, 0, 0);
    if (face != NULL) {
        lv_obj_center(face);
        s_face_grad.dir = LV_GRAD_DIR_LINEAR;
        s_face_grad.stops_count = 2;
        s_face_grad.stops[0].color = lv_color_hex(0x2f2f2f);
        s_face_grad.stops[0].opa = LV_OPA_COVER;
        s_face_grad.stops[0].frac = 0;
        s_face_grad.stops[1].color = lv_color_hex(0x242527);
        s_face_grad.stops[1].opa = LV_OPA_COVER;
        s_face_grad.stops[1].frac = 255;
        s_face_grad.extend = LV_GRAD_EXTEND_PAD;
        s_face_grad.params.linear.start.x = 0;
        s_face_grad.params.linear.start.y = 0;
        s_face_grad.params.linear.end.x = 2 * r;
        s_face_grad.params.linear.end.y = 2 * r;
        lv_obj_set_style_bg_grad(face, &s_face_grad, 0);
    }

    /* neon arc: the red line with its tight bloom, plus a white-hot core in the
     * middle; three segments per layer fade the two ends out */
    static const struct {
        lv_coord_t width;
        uint32_t color;
        lv_opa_t opa;
        bool rounded;
    } k_neon[] = {
        {18, 0xff2a2a, LV_OPA_10, true},
        {12, 0xff2a2a, LV_OPA_20, true},
        {8, 0xff2c2c, LV_OPA_20, true},
        {5, 0xff3028, LV_OPA_40, true},
        {3, 0xff382f, LV_OPA_COVER, false},
    };
    static const struct {
        int from;
        int to;
        int scale; /* percent of the layer opacity */
    } k_neon_seg[] = {
        {74, 86, 15}, {86, 96, 50}, {96, 204, 100}, {204, 214, 50}, {214, 226, 15},
    };
    for (size_t s = 0; s < sizeof(k_neon_seg) / sizeof(k_neon_seg[0]); s++) {
        for (size_t i = 0; i < sizeof(k_neon) / sizeof(k_neon[0]); i++) {
            lv_opa_t opa = (lv_opa_t)((k_neon[i].opa * k_neon_seg[s].scale) / 100);
            glow_arc(s_ui.root, r + 2, k_neon_seg[s].from, k_neon_seg[s].to, k_neon[i].width,
                     k_neon[i].color, opa, k_neon[i].rounded);
        }
    }
    glow_arc(s_ui.root, r + 2, 97, 203, 2, 0xffd8d2, LV_OPA_COVER, false);

    /* 12 batons (highlight on the upper edge, shadow on the lower one), with 3
     * thin ticks between each pair */
    for (int i = 0; i < 12; i++) {
        double deg = i * 30;
        mark(s_ui.root, deg, r * 70 / 100, r * 97 / 100, 5, 0x08090a, 3.5, LV_OPA_40);
        mark(s_ui.root, deg, r * 70 / 100, r * 96 / 100, 7, 0x6a6a6a, 0, LV_OPA_COVER);
        mark(s_ui.root, deg, r * 70 / 100, r * 96 / 100, 2, 0x8a8a8c, -2.0, LV_OPA_COVER);
        mark(s_ui.root, deg, r * 85 / 100, r * 96 / 100, 7, 0x2a2a2a, 0, LV_OPA_40);
    }
    for (int i = 0; i < 12; i++) {
        for (int j = 1; j <= 3; j++) {
            double deg = i * 30 + j * 7.5;
            bool lit = deg >= 78 && deg <= 222;
            mark(s_ui.root, deg, r * 87 / 100, r * 96 / 100, 2, lit ? 0x9a3a37 : 0x4e4e4e, 0, LV_OPA_COVER);
        }
    }

    /* hands: soft shadow + grey body + light edge above + red edge below */
    hand_part(s_ui.root, &s_ui.hour_hand, 0, 103, false, 9, 0x050607, LV_OPA_50, 4.5);
    hand_part(s_ui.root, &s_ui.hour_hand, 1, 103, false, 7, 0x66676a, LV_OPA_COVER, 0.0);
    hand_part(s_ui.root, &s_ui.hour_hand, 2, 103, false, 2, 0x96969a, LV_OPA_COVER, -2.5);
    hand_part(s_ui.root, &s_ui.hour_hand, 3, 103, false, 2, 0xe52222, LV_OPA_COVER, 2.5);
    hand_part(s_ui.root, &s_ui.minute_hand, 0, 163, false, 8, 0x050607, LV_OPA_50, 4.0);
    hand_part(s_ui.root, &s_ui.minute_hand, 1, 163, false, 6, 0x66676a, LV_OPA_COVER, 0.0);
    hand_part(s_ui.root, &s_ui.minute_hand, 2, 163, false, 2, 0x96969a, LV_OPA_COVER, -2.0);
    hand_part(s_ui.root, &s_ui.minute_hand, 3, 163, false, 2, 0xe52222, LV_OPA_COVER, 2.0);
    hand_part(s_ui.root, &s_ui.second_hand, 0, 202, false, 4, 0x050607, LV_OPA_50, 2.5);
    hand_part(s_ui.root, &s_ui.second_hand, 1, 202, false, 3, 0xe52222, LV_OPA_COVER, 0.0);
    hand_part(s_ui.root, &s_ui.second_hand, 2, 202, false, 1, 0xffd9d9, LV_OPA_COVER, 0.0);
    lv_obj_t *hub = disc(s_ui.root, 36, 0x232323, 0x3f4043, 2);
    if (hub != NULL) {
        lv_obj_center(hub);
    }
    lv_obj_t *pin = disc(s_ui.root, 22, 0x171717, 0x3a3b3e, 1);
    if (pin != NULL) {
        lv_obj_center(pin);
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
    const lv_coord_t cy = s_ui.h / 2 + 40; /* room for the 上午/下午 pill above */
    const lv_coord_t r = 205;
    s_ui.cx = cx;
    s_ui.cy = cy;
    s_ui.ampm_shown = -1;

    lv_obj_t *face = disc(s_ui.root, 2 * r, 0xffffff, 0, 0);
    if (face != NULL) {
        lv_obj_align(face, LV_ALIGN_CENTER, cx - s_ui.w / 2, cy - s_ui.h / 2);
    }
    for (int i = 0; i < 60; i++) {
        if (i % 5 == 0) {
            continue;
        }
        mark(s_ui.root, i * 6, r - 19, r - 2, 2, 0x101114, 0, LV_OPA_COVER);
    }
    for (int i = 0; i < 12; i++) {
        mark(s_ui.root, i * 30, r - 30, r - 2, 7, 0x101114, 0, LV_OPA_COVER);
    }
    /* numerals 1..12 */
    for (int h = 1; h <= 12; h++) {
        lv_obj_t *label = lv_label_create(s_ui.root);
        if (label == NULL) {
            break;
        }
        lv_obj_set_clickable(label, false);
        lv_obj_set_style_text_font(label, th->font.number, 0);
        lv_obj_set_style_text_color(label, lv_color_hex(0x101114), 0);
        lv_label_set_text_fmt(label, "%d", h);
        lv_coord_t x = 0;
        lv_coord_t y = 0;
        polar(cx, cy, h * 30, r - 62, &x, &y);
        lv_obj_align(label, LV_ALIGN_CENTER, x - s_ui.w / 2, y - s_ui.h / 2);
    }

    hand_part(s_ui.root, &s_ui.hour_hand, 0, 102, true, 14, 0x101114, LV_OPA_COVER, 0.0);
    hand_part(s_ui.root, &s_ui.minute_hand, 0, 146, true, 10, 0x101114, LV_OPA_COVER, 0.0);
    hand_part(s_ui.root, &s_ui.second_hand, 0, 162, true, 3, 0xe0231b, LV_OPA_COVER, 0.0);
    lv_obj_t *hub = disc(s_ui.root, 20, 0xe0231b, 0, 0);
    if (hub != NULL) {
        lv_obj_align(hub, LV_ALIGN_CENTER, cx - s_ui.w / 2, cy - s_ui.h / 2);
    }
    lv_obj_t *pin = disc(s_ui.root, 8, 0x101114, 0, 0);
    if (pin != NULL) {
        lv_obj_align(pin, LV_ALIGN_CENTER, cx - s_ui.w / 2, cy - s_ui.h / 2);
    }

    /* 上午 / 下午 pill above the dial */
    const lv_coord_t pill_w = 196;
    const lv_coord_t pill_h = 56;
    lv_obj_t *pill = lv_obj_create(s_ui.root);
    if (pill != NULL) {
        lv_obj_remove_style_all(pill);
        lv_obj_set_clickable(pill, false);
        lv_obj_set_size(pill, pill_w, pill_h);
        lv_obj_set_style_radius(pill, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(pill, lv_color_hex(0x1b1c1f), 0);
        lv_obj_set_style_bg_opa(pill, LV_OPA_COVER, 0);
        lv_obj_align(pill, LV_ALIGN_TOP_MID, 0, 115);
        for (int i = 0; i < 2; i++) {
            lv_obj_t *box = lv_obj_create(pill);
            if (box == NULL) {
                break;
            }
            lv_obj_remove_style_all(box);
            lv_obj_set_clickable(box, false);
            lv_obj_set_size(box, pill_w / 2 - 7, pill_h - 10);
            lv_obj_set_style_radius(box, LV_RADIUS_CIRCLE, 0);
            lv_obj_align(box, i == 0 ? LV_ALIGN_LEFT_MID : LV_ALIGN_RIGHT_MID, i == 0 ? 7 : -7, 0);
            lv_obj_t *label = lv_label_create(box);
            if (label != NULL) {
                lv_obj_set_clickable(label, false);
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
        lv_obj_set_clickable(s_ui.time_label, false);
        lv_obj_set_style_text_font(s_ui.time_label, &ui_font_clock_digits, 0);
        lv_obj_set_style_text_color(s_ui.time_label, lv_color_hex(0xf5f6f7), 0);
        lv_label_set_text(s_ui.time_label, "--:--");
        lv_obj_align(s_ui.time_label, LV_ALIGN_TOP_MID, 0, 228);
    }
    s_ui.second_label = lv_label_create(s_ui.root);
    if (s_ui.second_label != NULL) {
        lv_obj_set_clickable(s_ui.second_label, false);
        lv_obj_set_style_text_font(s_ui.second_label, th->font.number, 0);
        lv_obj_set_style_text_color(s_ui.second_label, lv_color_hex(0x8f949a), 0);
        lv_label_set_text(s_ui.second_label, "");
        lv_obj_align(s_ui.second_label, LV_ALIGN_TOP_MID, 0, 358);
    }
    s_ui.date_label = lv_label_create(s_ui.root);
    if (s_ui.date_label != NULL) {
        lv_obj_set_clickable(s_ui.date_label, false);
        lv_obj_set_style_text_font(s_ui.date_label, th->font.title, 0);
        lv_obj_set_style_text_color(s_ui.date_label, lv_color_hex(0x9aa0a6), 0);
        lv_label_set_text(s_ui.date_label, "");
        lv_obj_align(s_ui.date_label, LV_ALIGN_TOP_MID, 0, 448);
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
    hand_draw(&s_ui.hour_hand, hour_deg);
    hand_draw(&s_ui.minute_hand, minute_deg);
    hand_draw(&s_ui.second_hand, second_deg);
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
    memset(&s_ui.hour_hand, 0, sizeof(s_ui.hour_hand));
    memset(&s_ui.minute_hand, 0, sizeof(s_ui.minute_hand));
    memset(&s_ui.second_hand, 0, sizeof(s_ui.second_hand));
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
    memset(&s_ui.hour_hand, 0, sizeof(s_ui.hour_hand));
    memset(&s_ui.minute_hand, 0, sizeof(s_ui.minute_hand));
    memset(&s_ui.second_hand, 0, sizeof(s_ui.second_hand));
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
        lv_obj_set_clickable(root, true);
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

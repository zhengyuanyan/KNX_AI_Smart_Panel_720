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
 * Three clock themes (时钟主题 in the settings sheet): a dark CHRONO dial painted
 * on two self drawing layers, a white analog dial built from lines and a big
 * digital clock with a Chinese date line. The theme is stored in NVS
 * (panel/clk_thm) through a small task whose stack stays in internal RAM: the
 * LVGL task stack is in PSRAM and cannot touch the flash. */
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
static void saver_now(saver_now_t *out);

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

/* ---------------- 深色指针: CHRONO dial ----------------
 * A flat black dial with 12 indices and thin minute ticks, the 12 / 3 / 6 / 9
 * numerals, the CHRONO / TIMEPIECE caption, and two sub-dial readouts (hours
 * on the left, minutes on the right) around the hands with the seconds below.
 * Two layers paint it: `face` holds everything that never changes, `hands`
 * (transparent, on top) the hands, the hub and the three readouts. Only the
 * hands layer is invalidated, and only when the second changes. All numbers
 * are the pixel measurements of the mockup for a 530 px dial. */

#define DARK_DIAL_SIZE 530
#define DARK_DIAL_BG 0x0d0d0d
#define DARK_RIM 0x2a2a2a
#define DARK_SUBDIAL_R 81
#define DARK_SUBDIAL_DX 102
#define DARK_SUBDIAL_DY 48

typedef struct {
    lv_obj_t *face;
    lv_obj_t *hands;
    lv_obj_t *hour_label;
    lv_obj_t *min_label;
    lv_obj_t *sec_label;
    int hh; /* values shown by the readouts, -1 = not set yet */
    int mm;
    int ss;
    int stamp; /* hh:mm:ss of the last hands repaint, -1 = not set yet */
} saver_dark_t;

static saver_dark_t s_dark;

static void dark_line(lv_layer_t *layer, lv_coord_t x1, lv_coord_t y1, lv_coord_t x2, lv_coord_t y2,
                      uint32_t color, lv_coord_t width, bool rounded)
{
    lv_draw_line_dsc_t dsc;
    lv_draw_line_dsc_init(&dsc);
    dsc.p1.x = x1;
    dsc.p1.y = y1;
    dsc.p2.x = x2;
    dsc.p2.y = y2;
    dsc.color = lv_color_hex(color);
    dsc.width = width;
    dsc.opa = LV_OPA_COVER;
    dsc.round_start = rounded;
    dsc.round_end = rounded;
    lv_draw_line(layer, &dsc);
}

/* Filled disc with an optional ring (the ring is drawn inside `radius`). */
static void dark_disc(lv_layer_t *layer, lv_coord_t cx, lv_coord_t cy, lv_coord_t radius, uint32_t bg,
                      uint32_t border, lv_coord_t border_w)
{
    lv_area_t area;
    lv_area_set(&area, cx - radius, cy - radius, cx + radius, cy + radius);
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.radius = LV_RADIUS_CIRCLE;
    dsc.bg_color = lv_color_hex(bg);
    dsc.bg_opa = LV_OPA_COVER;
    if (border_w > 0) {
        dsc.border_color = lv_color_hex(border);
        dsc.border_width = border_w;
        dsc.border_opa = LV_OPA_COVER;
    }
    lv_draw_rect(layer, &dsc, &area);
}

static void dark_ring(lv_layer_t *layer, lv_coord_t cx, lv_coord_t cy, lv_coord_t radius, uint32_t border,
                      lv_coord_t border_w)
{
    lv_area_t area;
    lv_area_set(&area, cx - radius, cy - radius, cx + radius, cy + radius);
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.radius = LV_RADIUS_CIRCLE;
    dsc.bg_opa = LV_OPA_TRANSP;
    dsc.border_color = lv_color_hex(border);
    dsc.border_width = border_w;
    dsc.border_opa = LV_OPA_COVER;
    lv_draw_rect(layer, &dsc, &area);
}

/* Centre and radius of a dial layer, in screen pixels. */
static void dark_center(lv_obj_t *obj, lv_coord_t *cx, lv_coord_t *cy, lv_coord_t *radius)
{
    lv_area_t coords;
    lv_obj_get_coords(obj, &coords);
    const lv_coord_t w = lv_area_get_width(&coords);
    const lv_coord_t h = lv_area_get_height(&coords);
    *cx = coords.x1 + w / 2;
    *cy = coords.y1 + h / 2;
    *radius = (w < h ? w : h) / 2;
}

/* One full size, self drawing layer of the dark dial. */
static lv_obj_t *dark_layer(lv_obj_t *parent, lv_event_cb_t draw_cb)
{
    lv_obj_t *o = lv_obj_create(parent);
    if (o == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(o);
    lv_obj_set_clickable(o, false);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_size(o, DARK_DIAL_SIZE, DARK_DIAL_SIZE);
    lv_obj_center(o);
    lv_obj_add_event_cb(o, draw_cb, LV_EVENT_DRAW_MAIN, NULL);
    return o;
}

/* Centred label of one of the dial layers: (dx, dy) is the offset from the
 * dial centre. Montserrat puts the cap height in the middle of the line box,
 * so centring the label centres the glyphs. */
static lv_obj_t *dark_label(lv_obj_t *parent, const char *text, const lv_font_t *font, uint32_t color,
                            lv_coord_t letter_space, lv_coord_t dx, lv_coord_t dy)
{
    lv_obj_t *l = lv_label_create(parent);
    if (l == NULL) {
        return NULL;
    }
    lv_obj_set_clickable(l, false);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_letter_space(l, letter_space, 0);
    lv_obj_align(l, LV_ALIGN_CENTER, dx, dy);
    return l;
}

static void dark_face_draw_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_DRAW_MAIN) {
        return;
    }
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_coord_t cx = 0;
    lv_coord_t cy = 0;
    lv_coord_t radius = 0;
    dark_center(lv_event_get_target(e), &cx, &cy, &radius);

    /* face with the thin rim, then the two discs of the readouts */
    dark_disc(layer, cx, cy, radius, DARK_DIAL_BG, DARK_RIM, 2);
    dark_disc(layer, cx - DARK_SUBDIAL_DX, cy + DARK_SUBDIAL_DY, DARK_SUBDIAL_R, 0x111111, DARK_RIM, 2);
    dark_disc(layer, cx + DARK_SUBDIAL_DX, cy + DARK_SUBDIAL_DY, DARK_SUBDIAL_R, 0x111111, DARK_RIM, 2);

    /* 12 indices (4 x 16 px) and the 48 thin minute ticks between them */
    for (int i = 0; i < 60; i++) {
        const double deg = i * 6.0;
        const bool hour_index = (i % 5) == 0;
        lv_coord_t x1 = 0;
        lv_coord_t y1 = 0;
        lv_coord_t x2 = 0;
        lv_coord_t y2 = 0;
        polar(cx, cy, deg, hour_index ? radius * 883 / 1000 : radius * 913 / 1000, &x1, &y1);
        polar(cx, cy, deg, radius * 943 / 1000, &x2, &y2);
        dark_line(layer, x1, y1, x2, y2, hour_index ? 0x8c8c8c : 0x3a3a3a, hour_index ? 4 : 2, false);
    }
}

static void dark_hands_draw_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_DRAW_MAIN) {
        return;
    }
    saver_now_t now;
    saver_now(&now);
    if (!now.valid) {
        return;
    }
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_coord_t cx = 0;
    lv_coord_t cy = 0;
    lv_coord_t radius = 0;
    dark_center(lv_event_get_target(e), &cx, &cy, &radius);

    const double seconds = now.second;
    const double minutes = now.minute + seconds / 60.0;
    const double hours = (now.hour % 12) + minutes / 60.0;
    lv_coord_t x = 0;
    lv_coord_t y = 0;

    /* plain light bars: the hour hand is the wider of the two */
    polar(cx, cy, hours * 30.0, radius * 487 / 1000, &x, &y);
    dark_line(layer, cx, cy, x, y, 0xe8e8e8, 7, false);
    polar(cx, cy, minutes * 6.0, radius * 664 / 1000, &x, &y);
    dark_line(layer, cx, cy, x, y, 0xd0d0d0, 4, false);

    /* second hand: a hairline to the rim with a short thick base at the hub */
    lv_coord_t b0x = 0;
    lv_coord_t b0y = 0;
    lv_coord_t b1x = 0;
    lv_coord_t b1y = 0;
    polar(cx, cy, seconds * 6.0, radius * 838 / 1000, &x, &y);
    dark_line(layer, cx, cy, x, y, 0xffffff, 1, false);
    polar(cx, cy, seconds * 6.0, radius * 38 / 1000, &b0x, &b0y);
    polar(cx, cy, seconds * 6.0, radius * 102 / 1000, &b1x, &b1y);
    dark_line(layer, b0x, b0y, b1x, b1y, 0xffffff, 4, true);

    /* hub: the dark hole over the hands, then its light ring */
    dark_disc(layer, cx, cy, radius * 19 / 1000, DARK_DIAL_BG, 0, 0);
    dark_ring(layer, cx, cy, radius * 34 / 1000, 0xcccccc, 4);
}

static void build_dark_dial(void)
{
    s_dark.face = dark_layer(s_ui.root, dark_face_draw_cb);
    if (s_dark.face != NULL) {
        static const struct {
            const char *text;
            lv_coord_t dx;
            lv_coord_t dy;
        } k_num[] = {
            {"12", 0, -213}, {"3", 213, 0}, {"6", 0, 213}, {"9", -213, 0},
        };
        for (size_t i = 0; i < sizeof(k_num) / sizeof(k_num[0]); i++) {
            dark_label(s_dark.face, k_num[i].text, &lv_font_montserrat_14, 0x555555, 0, k_num[i].dx,
                       k_num[i].dy);
        }
        dark_label(s_dark.face, "CHRONO", &lv_font_montserrat_18, 0xcccccc, 1, 0, -96);
        dark_label(s_dark.face, "TIMEPIECE", &lv_font_montserrat_12, 0x3a3a3a, 2, 0, -71);
        dark_label(s_dark.face, "HRS", &lv_font_montserrat_14, 0x666666, 0, -DARK_SUBDIAL_DX, 86);
        dark_label(s_dark.face, "MIN", &lv_font_montserrat_14, 0x666666, 0, DARK_SUBDIAL_DX, 86);
        dark_label(s_dark.face, "FIELD CERTIFIED", &lv_font_montserrat_12, 0x2e2e2e, 0, 0, 161);
    }

    s_dark.hands = dark_layer(s_ui.root, dark_hands_draw_cb);
    if (s_dark.hands != NULL) {
        s_dark.hour_label = dark_label(s_dark.hands, "--", &lv_font_montserrat_48, 0xffffff, 0,
                                       -DARK_SUBDIAL_DX, 38);
        s_dark.min_label = dark_label(s_dark.hands, "--", &lv_font_montserrat_48, 0xffffff, 0,
                                      DARK_SUBDIAL_DX, 38);
        s_dark.sec_label = dark_label(s_dark.hands, "--s", &lv_font_montserrat_14, 0x555555, 0, 0, 183);
    }
}

/* Hands layer state, cleared whenever the dial is built or torn down. */
static void dark_reset(void)
{
    s_dark.face = NULL;
    s_dark.hands = NULL;
    s_dark.hour_label = NULL;
    s_dark.min_label = NULL;
    s_dark.sec_label = NULL;
    s_dark.hh = -1;
    s_dark.mm = -1;
    s_dark.ss = -1;
    s_dark.stamp = -1;
}

/* Refreshes the three readouts and asks for a new hands frame, at most once
 * per second. The face is never invalidated: LVGL redraws it under the hands
 * layer by itself. */
static void dark_update(const saver_now_t *now)
{
    const int stamp = now->hour * 3600 + now->minute * 60 + now->second;
    if (stamp == s_dark.stamp) {
        return;
    }
    s_dark.stamp = stamp;
    char buf[8];
    if (s_dark.hour_label != NULL && s_dark.hh != now->hour) {
        s_dark.hh = now->hour;
        snprintf(buf, sizeof(buf), "%02d", now->hour);
        lv_label_set_text(s_dark.hour_label, buf);
    }
    if (s_dark.min_label != NULL && s_dark.mm != now->minute) {
        s_dark.mm = now->minute;
        snprintf(buf, sizeof(buf), "%02d", now->minute);
        lv_label_set_text(s_dark.min_label, buf);
    }
    if (s_dark.sec_label != NULL && s_dark.ss != now->second) {
        s_dark.ss = now->second;
        snprintf(buf, sizeof(buf), "%02ds", now->second);
        lv_label_set_text(s_dark.sec_label, buf);
    }
    if (s_dark.hands != NULL) {
        lv_obj_invalidate(s_dark.hands);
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
    if (s_clock == UI_SAVER_CLOCK_DARK) {
        dark_update(&now);
        return;
    }
    double hour_deg = ((now.hour % 12) + now.minute / 60.0) * 30.0;
    double minute_deg = (now.minute + now.second / 60.0) * 6.0;
    double second_deg = now.second * 6.0;
    hand_draw(&s_ui.hour_hand, hour_deg);
    hand_draw(&s_ui.minute_hand, minute_deg);
    hand_draw(&s_ui.second_hand, second_deg);
    ampm_apply(now.hour >= 12 ? 1 : 0);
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
    dark_reset();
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
    dark_reset();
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

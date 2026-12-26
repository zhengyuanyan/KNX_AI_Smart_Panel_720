#include <string.h>
#include "esp_log.h"
#include "lvgl.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "ui_theme.h"
#include "ui_core.h"
#include "font_manager.h"

static const char *TAG = "ui_theme";

#define UI_THEME_MAX_LISTENERS 4
#define FONT_PATH_SMALL "L:/fonts/ui_font_16.bin"
#define FONT_PATH_BODY  "L:/fonts/ui_font_20.bin"
#define FONT_PATH_TITLE "L:/fonts/ui_font_28.bin"

/* The theme switch (设置面板 → 外观) is kept across reboots. The save runs in
 * its own internal RAM task: ui_theme_set_mode() is called from the LVGL task,
 * whose stack is in PSRAM, and a flash write disables the cache - and with it
 * the whole PSRAM - so the LVGL task itself must never touch NVS. */
#define THEME_NVS_NS       "panel"
#define THEME_NVS_KEY      "theme"
#define THEME_NVS_STACK    2048 /* internal RAM */

static ui_theme_t s_theme;
static bool s_initialized;
static lv_font_t *s_font_small;
static lv_font_t *s_font_body;
static lv_font_t *s_font_title;
static ui_theme_change_cb_t s_listeners[UI_THEME_MAX_LISTENERS];
static void *s_listener_data[UI_THEME_MAX_LISTENERS];
static TaskHandle_t s_nvs_task;

const char *ui_theme_mode_name(ui_theme_mode_t mode)
{
    return (mode == UI_THEME_LIGHT) ? "light" : "dark";
}

static void palette_apply(ui_theme_mode_t mode, ui_palette_t *c)
{
    if (mode == UI_THEME_LIGHT) {
        /* Soft "paper" palette: the light theme stays readable in bright rooms
         * without the glare of a pure white screen (together with the reduced
         * light-theme backlight of ui_core.c). */
        c->bg = lv_color_hex(0xC3CAD5);
        c->surface = lv_color_hex(0xDCE1E9);
        c->surface_alt = lv_color_hex(0xD0D7E1);
        c->surface_pressed = lv_color_hex(0xBEC6D3);
        c->text = lv_color_hex(0x11151C);
        c->text_muted = lv_color_hex(0x4A5567);
        c->primary = lv_color_hex(0x2455C4);
        c->primary_dim = lv_color_hex(0xA8B8DA);
        c->success = lv_color_hex(0x0E7F46);
        c->warning = lv_color_hex(0xA86A00);
        c->danger = lv_color_hex(0xC23438);
        c->info = lv_color_hex(0x0B7B85);
        c->track = lv_color_hex(0xB6BFCE);
        c->outline = lv_color_hex(0xADB7C6);
        c->on_primary = lv_color_hex(0xFFFFFF);
        c->switch_off = lv_color_hex(0xCEDAE8);
        c->switch_on = lv_color_hex(0x00BE9A);
        c->shadow = lv_color_hex(0x2A3648);
    } else {
        c->bg = lv_color_hex(0x0E1116);
        c->surface = lv_color_hex(0x1B2028);
        c->surface_alt = lv_color_hex(0x252B36);
        c->surface_pressed = lv_color_hex(0x2E3644);
        c->text = lv_color_hex(0xF5F7FA);
        c->text_muted = lv_color_hex(0x8A94A6);
        c->primary = lv_color_hex(0x4F8EF7);
        c->primary_dim = lv_color_hex(0x263A5C);
        c->success = lv_color_hex(0x3DDC97);
        c->warning = lv_color_hex(0xFFB84D);
        c->danger = lv_color_hex(0xFF5D5D);
        c->info = lv_color_hex(0x4DD0E1);
        c->track = lv_color_hex(0x2A3240);
        c->outline = lv_color_hex(0x2E3644);
        c->on_primary = lv_color_hex(0xFFFFFF);
        c->switch_off = lv_color_hex(0x3A4454);
        c->switch_on = lv_color_hex(0x0FC79E);
        c->shadow = lv_color_hex(0x000000);
    }
}

static void metrics_load(ui_metrics_t *m)
{
    m->screen_pad = 16;
    m->gap = 12;
    m->card_radius = 28;
    m->card_pad = 18;
    m->button_radius = 18;
    m->small_radius = 12;
    m->touch_min = 56;
    m->status_bar_h = 56;
    m->nav_bar_h = 96;
}

static void styles_init(void)
{
    lv_style_init(&s_theme.screen);
    lv_style_init(&s_theme.card);
    lv_style_init(&s_theme.card_alt);
    lv_style_init(&s_theme.text);
    lv_style_init(&s_theme.text_small);
    lv_style_init(&s_theme.text_muted);
    lv_style_init(&s_theme.text_title);
    lv_style_init(&s_theme.text_number);
    lv_style_init(&s_theme.text_icon);
    lv_style_init(&s_theme.text_icon_small);
    lv_style_init(&s_theme.button);
    lv_style_init(&s_theme.button_pressed);
    lv_style_init(&s_theme.button_secondary);
    lv_style_init(&s_theme.button_secondary_pressed);
    lv_style_init(&s_theme.button_ghost);
    lv_style_init(&s_theme.button_danger);
    lv_style_init(&s_theme.button_disabled);
    lv_style_init(&s_theme.slider_track);
    lv_style_init(&s_theme.slider_indicator);
    lv_style_init(&s_theme.slider_knob);
    lv_style_init(&s_theme.arc_track);
    lv_style_init(&s_theme.arc_indicator);
    lv_style_init(&s_theme.chart);
    lv_style_init(&s_theme.chart_items);
    lv_style_init(&s_theme.nav_item);
    lv_style_init(&s_theme.nav_item_active);
    lv_style_init(&s_theme.badge);
    lv_style_init(&s_theme.badge_text);
    lv_style_init(&s_theme.status_bar);
    lv_style_init(&s_theme.nav_bar);
}

static void button_geometry(lv_style_t *s, const ui_metrics_t *m)
{
    lv_style_set_radius(s, m->button_radius);
    lv_style_set_border_width(s, 0);
    lv_style_set_shadow_width(s, 0);
    lv_style_set_min_height(s, m->touch_min);
    lv_style_set_pad_hor(s, 20);
    lv_style_set_pad_ver(s, 12);
    lv_style_set_pad_column(s, 8);
}

static void styles_apply(void)
{
    const ui_palette_t *c = &s_theme.color;
    const ui_metrics_t *m = &s_theme.metrics;
    const ui_fonts_t *f = &s_theme.font;
    bool dark = (s_theme.mode == UI_THEME_DARK);

    /* Screen / page root */
    lv_style_set_bg_color(&s_theme.screen, c->bg);
    lv_style_set_bg_opa(&s_theme.screen, LV_OPA_COVER);
    lv_style_set_text_color(&s_theme.screen, c->text);
    lv_style_set_text_font(&s_theme.screen, f->body);
    lv_style_set_pad_all(&s_theme.screen, m->screen_pad);
    lv_style_set_pad_row(&s_theme.screen, m->gap);
    lv_style_set_pad_column(&s_theme.screen, m->gap);

    /* Cards */
    lv_style_set_bg_color(&s_theme.card, c->surface);
    lv_style_set_bg_opa(&s_theme.card, LV_OPA_COVER);
    lv_style_set_radius(&s_theme.card, m->card_radius);
    lv_style_set_border_width(&s_theme.card, 0);
    lv_style_set_pad_all(&s_theme.card, m->card_pad);
    lv_style_set_pad_row(&s_theme.card, 10);
    lv_style_set_pad_column(&s_theme.card, 10);
    /* Soft shadow is expensive to rasterise on every scroll redraw, keep it small. */
    lv_style_set_shadow_width(&s_theme.card, 12);
    lv_style_set_shadow_color(&s_theme.card, c->shadow);
    lv_style_set_shadow_opa(&s_theme.card, dark ? LV_OPA_20 : LV_OPA_10);
    lv_style_set_shadow_offset_y(&s_theme.card, 4);

    lv_style_set_bg_color(&s_theme.card_alt, c->surface_alt);
    lv_style_set_bg_opa(&s_theme.card_alt, LV_OPA_COVER);
    lv_style_set_radius(&s_theme.card_alt, m->small_radius);
    lv_style_set_border_width(&s_theme.card_alt, 0);
    lv_style_set_pad_all(&s_theme.card_alt, 12);
    lv_style_set_pad_row(&s_theme.card_alt, 8);
    lv_style_set_pad_column(&s_theme.card_alt, 8);
    lv_style_set_shadow_width(&s_theme.card_alt, 0);

    /* Text styles */
    lv_style_set_text_color(&s_theme.text, c->text);
    lv_style_set_text_font(&s_theme.text, f->body);

    lv_style_set_text_color(&s_theme.text_small, c->text_muted);
    lv_style_set_text_font(&s_theme.text_small, f->small);

    lv_style_set_text_color(&s_theme.text_muted, c->text_muted);
    lv_style_set_text_font(&s_theme.text_muted, f->body);

    lv_style_set_text_color(&s_theme.text_title, c->text);
    lv_style_set_text_font(&s_theme.text_title, f->title);

    lv_style_set_text_color(&s_theme.text_number, c->text);
    lv_style_set_text_font(&s_theme.text_number, f->number);

    lv_style_set_text_color(&s_theme.text_icon, c->text);
    lv_style_set_text_font(&s_theme.text_icon, f->icon);

    lv_style_set_text_color(&s_theme.text_icon_small, c->text_muted);
    lv_style_set_text_font(&s_theme.text_icon_small, f->icon_small);

    /* Buttons */
    button_geometry(&s_theme.button, m);
    lv_style_set_bg_color(&s_theme.button, c->primary);
    lv_style_set_bg_opa(&s_theme.button, LV_OPA_COVER);
    lv_style_set_text_color(&s_theme.button, c->on_primary);
    lv_style_set_text_font(&s_theme.button, f->body);

    button_geometry(&s_theme.button_pressed, m);
    lv_style_set_bg_color(&s_theme.button_pressed, lv_color_darken(c->primary, 32));
    lv_style_set_bg_opa(&s_theme.button_pressed, LV_OPA_COVER);
    lv_style_set_text_color(&s_theme.button_pressed, c->on_primary);
    lv_style_set_text_font(&s_theme.button_pressed, f->body);

    button_geometry(&s_theme.button_secondary, m);
    lv_style_set_bg_color(&s_theme.button_secondary, c->surface_alt);
    lv_style_set_bg_opa(&s_theme.button_secondary, LV_OPA_COVER);
    lv_style_set_text_color(&s_theme.button_secondary, c->text);
    lv_style_set_text_font(&s_theme.button_secondary, f->body);

    button_geometry(&s_theme.button_secondary_pressed, m);
    lv_style_set_bg_color(&s_theme.button_secondary_pressed, c->surface_pressed);
    lv_style_set_bg_opa(&s_theme.button_secondary_pressed, LV_OPA_COVER);
    lv_style_set_text_color(&s_theme.button_secondary_pressed, c->text);
    lv_style_set_text_font(&s_theme.button_secondary_pressed, f->body);

    button_geometry(&s_theme.button_ghost, m);
    lv_style_set_bg_opa(&s_theme.button_ghost, LV_OPA_TRANSP);
    lv_style_set_text_color(&s_theme.button_ghost, c->primary);
    lv_style_set_text_font(&s_theme.button_ghost, f->body);

    button_geometry(&s_theme.button_danger, m);
    lv_style_set_bg_color(&s_theme.button_danger, c->danger);
    lv_style_set_bg_opa(&s_theme.button_danger, LV_OPA_COVER);
    lv_style_set_text_color(&s_theme.button_danger, c->on_primary);
    lv_style_set_text_font(&s_theme.button_danger, f->body);

    lv_style_set_opa(&s_theme.button_disabled, LV_OPA_40);

    /* Slider: thin rounded track, filled part in the primary colour and a
     * raised knob (geometry in ui_theme.h). */
    lv_style_set_bg_color(&s_theme.slider_track, c->track);
    lv_style_set_bg_opa(&s_theme.slider_track, LV_OPA_COVER);
    lv_style_set_radius(&s_theme.slider_track, LV_RADIUS_CIRCLE);
    lv_style_set_border_width(&s_theme.slider_track, 0);
    lv_style_set_shadow_width(&s_theme.slider_track, 0);
    /* Shrink the track (and the indicator area LVGL derives from it) by
     * UI_SLIDER_TRACK_PAD at both ends: the track background and the filled
     * part start / end at the same x, and the knob centre stops UI_SLIDER_KNOB_R
     * before the track end, so the knob stays a full circle at the minimum and
     * maximum value instead of being clipped to a half circle. */
    lv_style_set_transform_width(&s_theme.slider_track, -UI_SLIDER_TRACK_PAD);

    lv_style_set_bg_color(&s_theme.slider_indicator, c->primary);
    lv_style_set_bg_opa(&s_theme.slider_indicator, LV_OPA_COVER);
    lv_style_set_radius(&s_theme.slider_indicator, LV_RADIUS_CIRCLE);
    lv_style_set_border_width(&s_theme.slider_indicator, 0);
    lv_style_set_shadow_width(&s_theme.slider_indicator, 0);

    /* Knob: white disc, slightly shaded towards the bottom, a hairline edge and
     * a soft shadow below it so it looks like a raised button on the track. */
    lv_style_set_bg_color(&s_theme.slider_knob, lv_color_hex(0xFFFFFF));
    lv_style_set_bg_grad_color(&s_theme.slider_knob, lv_color_hex(0xE8ECF3));
    lv_style_set_bg_grad_dir(&s_theme.slider_knob, LV_GRAD_DIR_VER);
    lv_style_set_bg_opa(&s_theme.slider_knob, LV_OPA_COVER);
    lv_style_set_radius(&s_theme.slider_knob, LV_RADIUS_CIRCLE);
    lv_style_set_border_width(&s_theme.slider_knob, 1);
    lv_style_set_border_color(&s_theme.slider_knob, c->outline);
    lv_style_set_border_opa(&s_theme.slider_knob, dark ? LV_OPA_60 : LV_OPA_50);
    lv_style_set_pad_all(&s_theme.slider_knob, UI_SLIDER_KNOB_PAD);
    lv_style_set_shadow_width(&s_theme.slider_knob, UI_SLIDER_KNOB_SHADOW_W);
    lv_style_set_shadow_color(&s_theme.slider_knob, c->shadow);
    lv_style_set_shadow_opa(&s_theme.slider_knob, dark ? LV_OPA_60 : LV_OPA_40);
    lv_style_set_shadow_offset_x(&s_theme.slider_knob, 0);
    lv_style_set_shadow_offset_y(&s_theme.slider_knob, UI_SLIDER_KNOB_SHADOW_Y);

    /* Arc / gauge */
    lv_style_set_bg_opa(&s_theme.arc_track, LV_OPA_TRANSP);
    lv_style_set_border_width(&s_theme.arc_track, 0);
    lv_style_set_shadow_width(&s_theme.arc_track, 0);
    lv_style_set_pad_all(&s_theme.arc_track, 0);
    lv_style_set_arc_color(&s_theme.arc_track, c->track);
    lv_style_set_arc_width(&s_theme.arc_track, 16);
    lv_style_set_arc_rounded(&s_theme.arc_track, true);
    lv_style_set_arc_opa(&s_theme.arc_track, LV_OPA_COVER);

    lv_style_set_arc_color(&s_theme.arc_indicator, c->primary);
    lv_style_set_arc_width(&s_theme.arc_indicator, 16);
    lv_style_set_arc_rounded(&s_theme.arc_indicator, true);
    lv_style_set_arc_opa(&s_theme.arc_indicator, LV_OPA_COVER);

    /* Chart */
    lv_style_set_bg_opa(&s_theme.chart, LV_OPA_TRANSP);
    lv_style_set_border_width(&s_theme.chart, 0);
    lv_style_set_radius(&s_theme.chart, 0);
    lv_style_set_pad_all(&s_theme.chart, 0);
    lv_style_set_text_color(&s_theme.chart, c->text_muted);
    lv_style_set_text_font(&s_theme.chart, f->small);

    lv_style_set_line_width(&s_theme.chart_items, 3);
    lv_style_set_line_rounded(&s_theme.chart_items, true);
    lv_style_set_line_color(&s_theme.chart_items, c->primary);

    /* Bottom navigation items */
    lv_style_set_bg_opa(&s_theme.nav_item, LV_OPA_TRANSP);
    lv_style_set_radius(&s_theme.nav_item, 20);
    lv_style_set_border_width(&s_theme.nav_item, 0);
    lv_style_set_shadow_width(&s_theme.nav_item, 0);
    lv_style_set_pad_hor(&s_theme.nav_item, 10);
    lv_style_set_pad_ver(&s_theme.nav_item, 6);
    lv_style_set_text_color(&s_theme.nav_item, c->text_muted);
    lv_style_set_text_font(&s_theme.nav_item, f->small);

    lv_style_set_bg_color(&s_theme.nav_item_active, c->primary_dim);
    lv_style_set_bg_opa(&s_theme.nav_item_active, LV_OPA_COVER);
    lv_style_set_radius(&s_theme.nav_item_active, 20);
    lv_style_set_text_color(&s_theme.nav_item_active, c->primary);
    lv_style_set_text_font(&s_theme.nav_item_active, f->small);

    /* Badge */
    lv_style_set_bg_color(&s_theme.badge, c->primary);
    lv_style_set_bg_opa(&s_theme.badge, LV_OPA_COVER);
    lv_style_set_radius(&s_theme.badge, LV_RADIUS_CIRCLE);
    lv_style_set_pad_hor(&s_theme.badge, 10);
    lv_style_set_pad_ver(&s_theme.badge, 3);

    lv_style_set_text_color(&s_theme.badge_text, c->on_primary);
    lv_style_set_text_font(&s_theme.badge_text, f->small);

    /* Top status bar and bottom navigation bar */
    lv_style_set_bg_color(&s_theme.status_bar, c->surface);
    lv_style_set_bg_opa(&s_theme.status_bar, LV_OPA_COVER);
    lv_style_set_radius(&s_theme.status_bar, 24);
    lv_style_set_border_width(&s_theme.status_bar, 0);
    lv_style_set_pad_hor(&s_theme.status_bar, 18);
    lv_style_set_pad_ver(&s_theme.status_bar, 6);
    lv_style_set_shadow_width(&s_theme.status_bar, 12);
    lv_style_set_shadow_color(&s_theme.status_bar, c->shadow);
    lv_style_set_shadow_opa(&s_theme.status_bar, dark ? LV_OPA_20 : LV_OPA_10);
    lv_style_set_shadow_offset_y(&s_theme.status_bar, 4);

    lv_style_set_bg_color(&s_theme.nav_bar, c->surface);
    lv_style_set_bg_opa(&s_theme.nav_bar, LV_OPA_COVER);
    lv_style_set_radius(&s_theme.nav_bar, 30);
    lv_style_set_border_width(&s_theme.nav_bar, 0);
    lv_style_set_pad_all(&s_theme.nav_bar, 8);
    lv_style_set_shadow_width(&s_theme.nav_bar, 18);
    lv_style_set_shadow_color(&s_theme.nav_bar, c->shadow);
    lv_style_set_shadow_opa(&s_theme.nav_bar, dark ? LV_OPA_30 : LV_OPA_10);
    lv_style_set_shadow_offset_y(&s_theme.nav_bar, 6);
}

/* ---------------- NVS persistence of the theme ---------------- */

static void nvs_save_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        nvs_handle_t handle;
        if (nvs_open(THEME_NVS_NS, NVS_READWRITE, &handle) != ESP_OK) {
            continue;
        }
        nvs_set_u8(handle, THEME_NVS_KEY, (uint8_t)s_theme.mode);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

static void theme_save(void)
{
    if (s_nvs_task != NULL) {
        xTaskNotifyGive(s_nvs_task);
    }
}

static void theme_load(void)
{
    nvs_handle_t handle;
    if (nvs_open(THEME_NVS_NS, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    uint8_t value = 0;
    if (nvs_get_u8(handle, THEME_NVS_KEY, &value) == ESP_OK && value <= (uint8_t)UI_THEME_LIGHT) {
        s_theme.mode = (ui_theme_mode_t)value;
    }
    nvs_close(handle);
}

esp_err_t ui_theme_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }
    memset(&s_theme, 0, sizeof(s_theme));
    s_theme.mode = UI_THEME_DARK;
    theme_load();
    s_theme.name = ui_theme_mode_name(s_theme.mode);
    if (xTaskCreate(nvs_save_task, "theme_nvs", THEME_NVS_STACK, NULL, 2, &s_nvs_task) != pdPASS) {
        s_nvs_task = NULL;
        ESP_LOGW(TAG, "NVS task not created, the theme switch is not persisted");
    }

    s_font_body = font_manager_load(FONT_PATH_BODY);
    s_font_small = font_manager_load(FONT_PATH_SMALL);
    s_font_title = font_manager_load(FONT_PATH_TITLE);

    const lv_font_t *body = (s_font_body != NULL) ? s_font_body : lv_font_get_default();
    if (s_font_body != NULL) {
        /* CJK glyphs missing from the bin font fall back to the built-in font and,
         * if still missing, to the LVGL placeholder glyph (LV_USE_FONT_PLACEHOLDER). */
        s_font_body->fallback = (lv_font_t *)lv_font_get_default();
    }
    if (s_font_small != NULL) {
        s_font_small->fallback = (lv_font_t *)body;
        s_theme.font.small = s_font_small;
    } else {
        s_theme.font.small = body;
    }
    s_theme.font.body = body;
    if (s_font_title != NULL) {
        s_font_title->fallback = (lv_font_t *)body;
        s_theme.font.title = s_font_title;
    } else {
        s_theme.font.title = body;
    }

#if LV_FONT_MONTSERRAT_40
    s_theme.font.number = &lv_font_montserrat_40;
#else
    s_theme.font.number = s_theme.font.title;
#endif
#if LV_FONT_MONTSERRAT_24
    s_theme.font.icon = &lv_font_montserrat_24;
#else
    s_theme.font.icon = &lv_font_montserrat_14;
#endif
    s_theme.font.icon_small = &lv_font_montserrat_14;

    metrics_load(&s_theme.metrics);
    palette_apply(s_theme.mode, &s_theme.color);
    styles_init();
    styles_apply();
    s_initialized = true;

    ESP_LOGI(TAG, "theme ready (%s): body=%s small=%s title=%s",
             s_theme.name,
             s_font_body != NULL ? "bin20" : "fallback",
             s_font_small != NULL ? "bin16" : "fallback",
             s_font_title != NULL ? "bin28" : "fallback");
    return ESP_OK;
}

const ui_theme_t *ui_theme_get(void)
{
    return &s_theme;
}

/* ---------------- switch drawing ---------------- */

/* The knob is 6 px larger than the track height, so it bulges 3 px over the
 * track edge on both sides like in the mockup. */
#define SW_KNOB_D 42
#define SW_RING_D 12
#define SW_RING_W 3
#define SW_BAR_W 3
#define SW_BAR_H 11
#define SW_KNOB_SHADOW 5
#define SW_KNOB_HI lv_color_hex(0xF4F8FD)
#define SW_KNOB_LOW lv_color_hex(0xD8DFEC)
#define SW_KNOB_RIM lv_color_hex(0xB6C1D2)
/* The "off" ring is faint, the "on" bar almost white (as in the mockup). */
#define SW_RING_OPA 150
#define SW_BAR_OPA 235

/* The switch is painted here instead of through the LVGL styles: a pill track
 * with a bulging, shaded knob on the end of the active side and a ring (off)
 * or bar (on) symbol centred in the free part of the track. Everything stays
 * inside the object bounds, so parent rows can clip safely. */
static void switch_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_current_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    const ui_theme_t *th = ui_theme_get();
    bool on = lv_obj_has_state(obj, LV_STATE_CHECKED);

    lv_area_t box;
    lv_obj_get_coords(obj, &box);
    lv_area_t track = box;
    lv_area_increase(&track, -UI_SWITCH_PAD, -UI_SWITCH_PAD);
    int32_t track_h = lv_area_get_height(&track);
    int32_t radius = track_h / 2;
    int32_t cy = track.y1 + track_h / 2;

    /* Track, with a slightly darker lower edge for depth. */
    lv_color_t track_color = on ? th->color.switch_on : th->color.switch_off;
    if (lv_obj_has_state(obj, LV_STATE_PRESSED)) {
        track_color = lv_color_darken(track_color, 16);
    }
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.base.layer = layer;
    dsc.radius = LV_RADIUS_CIRCLE;
    dsc.bg_color = track_color;
    dsc.bg_opa = LV_OPA_COVER;
    lv_draw_rect(layer, &dsc, &track);

    /* Knob: concentric with the rounded end of the track. */
    int32_t cx = on ? (track.x2 - radius) : (track.x1 + radius);
    lv_area_t knob;
    knob.x1 = cx - SW_KNOB_D / 2;
    knob.x2 = knob.x1 + SW_KNOB_D - 1;
    knob.y1 = cy - SW_KNOB_D / 2;
    knob.y2 = knob.y1 + SW_KNOB_D - 1;

    lv_draw_rect_dsc_init(&dsc);
    dsc.base.layer = layer;
    dsc.radius = LV_RADIUS_CIRCLE;
    dsc.bg_color = SW_KNOB_HI;
    dsc.bg_opa = LV_OPA_COVER;
    dsc.bg_grad.dir = LV_GRAD_DIR_VER;
    dsc.bg_grad.stops_count = 2;
    dsc.bg_grad.stops[0].color = SW_KNOB_HI;
    dsc.bg_grad.stops[0].opa = LV_OPA_COVER;
    dsc.bg_grad.stops[0].frac = 0;
    dsc.bg_grad.stops[1].color = SW_KNOB_LOW;
    dsc.bg_grad.stops[1].opa = LV_OPA_COVER;
    dsc.bg_grad.stops[1].frac = 255;
    dsc.border_width = 1;
    dsc.border_color = SW_KNOB_RIM;
    dsc.border_opa = LV_OPA_50;
    dsc.shadow_width = SW_KNOB_SHADOW;
    dsc.shadow_offset_x = -1;
    dsc.shadow_offset_y = 2;
    dsc.shadow_color = th->color.shadow;
    dsc.shadow_opa = LV_OPA_50;
    lv_draw_rect(layer, &dsc, &knob);

    /* Symbol, centred in the part of the track the knob does not cover. */
    int32_t free_left = on ? track.x1 : knob.x2 + 1;
    int32_t free_right = on ? knob.x1 - 1 : track.x2;
    int32_t sx = (free_left + free_right) / 2;

    lv_area_t sym;
    lv_draw_rect_dsc_init(&dsc);
    dsc.base.layer = layer;
    if (on) {
        sym.x1 = sx - SW_BAR_W / 2;
        sym.x2 = sym.x1 + SW_BAR_W - 1;
        sym.y1 = cy - SW_BAR_H / 2;
        sym.y2 = sym.y1 + SW_BAR_H - 1;
        dsc.radius = SW_BAR_W / 2;
        dsc.bg_color = lv_color_hex(0xFFFFFF);
        dsc.bg_opa = SW_BAR_OPA;
    } else {
        sym.x1 = sx - SW_RING_D / 2;
        sym.x2 = sym.x1 + SW_RING_D - 1;
        sym.y1 = cy - SW_RING_D / 2;
        sym.y2 = sym.y1 + SW_RING_D - 1;
        dsc.radius = LV_RADIUS_CIRCLE;
        dsc.bg_opa = LV_OPA_TRANSP;
        dsc.border_width = SW_RING_W;
        dsc.border_color = lv_color_hex(0xFFFFFF);
        dsc.border_opa = SW_RING_OPA;
    }
    lv_draw_rect(layer, &dsc, &sym);
}

void ui_theme_style_switch(lv_obj_t *sw)
{
    if (sw == NULL) {
        return;
    }
    /* Drop the theme styles: the whole switch look comes from switch_draw_cb(). */
    lv_obj_remove_style_all(sw);
    lv_obj_set_size(sw, UI_SWITCH_WIDTH, UI_SWITCH_HEIGHT);
    lv_obj_remove_event_cb(sw, switch_draw_cb);
    lv_obj_add_event_cb(sw, switch_draw_cb, LV_EVENT_DRAW_MAIN, NULL);
}

ui_theme_mode_t ui_theme_mode(void)
{
    return s_theme.mode;
}

void ui_theme_set_mode(ui_theme_mode_t mode)
{
    if (!s_initialized || mode == s_theme.mode) {
        return;
    }
    s_theme.mode = mode;
    s_theme.name = ui_theme_mode_name(mode);
    palette_apply(mode, &s_theme.color);
    styles_apply();
    /* Refresh every object that uses the shared theme styles. */
    lv_obj_report_style_change(NULL);
    /* The light theme runs the panel at a lower backlight share. */
    ui_core_backlight_refresh();
    ESP_LOGI(TAG, "theme switched to %s (backlight %u%%)", s_theme.name,
             (unsigned)ui_core_backlight_percent());
    theme_save();
    for (int i = 0; i < UI_THEME_MAX_LISTENERS; i++) {
        if (s_listeners[i] != NULL) {
            s_listeners[i](mode, s_listener_data[i]);
        }
    }
}

void ui_theme_toggle_mode(void)
{
    ui_theme_set_mode(s_theme.mode == UI_THEME_DARK ? UI_THEME_LIGHT : UI_THEME_DARK);
}

esp_err_t ui_theme_register_listener(ui_theme_change_cb_t cb, void *user_data)
{
    if (cb == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = 0; i < UI_THEME_MAX_LISTENERS; i++) {
        if (s_listeners[i] == NULL) {
            s_listeners[i] = cb;
            s_listener_data[i] = user_data;
            return ESP_OK;
        }
        if (s_listeners[i] == cb && s_listener_data[i] == user_data) {
            return ESP_OK;
        }
    }
    return ESP_ERR_NO_MEM;
}

void ui_theme_unregister_listener(ui_theme_change_cb_t cb, void *user_data)
{
    for (int i = 0; i < UI_THEME_MAX_LISTENERS; i++) {
        if (s_listeners[i] == cb && s_listener_data[i] == user_data) {
            s_listeners[i] = NULL;
            s_listener_data[i] = NULL;
        }
    }
}

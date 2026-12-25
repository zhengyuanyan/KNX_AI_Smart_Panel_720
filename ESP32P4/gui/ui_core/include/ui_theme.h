#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UI_THEME_DARK = 0,
    UI_THEME_LIGHT,
} ui_theme_mode_t;

typedef struct {
    lv_color_t bg;
    lv_color_t surface;
    lv_color_t surface_alt;
    lv_color_t surface_pressed;
    lv_color_t text;
    lv_color_t text_muted;
    lv_color_t primary;
    lv_color_t primary_dim;
    lv_color_t success;
    lv_color_t warning;
    lv_color_t danger;
    lv_color_t info;
    lv_color_t track;
    lv_color_t outline;
    lv_color_t on_primary;
    lv_color_t switch_off;
    lv_color_t switch_on;
    lv_color_t shadow;
} ui_palette_t;

typedef struct {
    int16_t screen_pad;
    int16_t gap;
    int16_t card_radius;
    int16_t card_pad;
    int16_t button_radius;
    int16_t small_radius;
    int16_t touch_min;
    int16_t status_bar_h;
    int16_t nav_bar_h;
} ui_metrics_t;

typedef struct {
    const lv_font_t *small;      /* 16 px CJK, falls back to body */
    const lv_font_t *body;       /* 20 px CJK */
    const lv_font_t *title;      /* 28 px CJK subset, falls back to body */
    const lv_font_t *number;     /* 40 px digits/latin + LV_SYMBOL glyphs */
    const lv_font_t *icon;       /* 24 px LV_SYMBOL glyphs */
    const lv_font_t *icon_small; /* 14 px LV_SYMBOL glyphs */
} ui_fonts_t;

/* Theme object with palette, metrics, fonts and shared LVGL styles.
 * The styles are updated in place on theme change and reported through
 * lv_obj_report_style_change() so widgets restyle without being rebuilt. */
typedef struct {
    ui_theme_mode_t mode;
    const char *name;
    ui_palette_t color;
    ui_metrics_t metrics;
    ui_fonts_t font;

    lv_style_t screen;
    lv_style_t card;
    lv_style_t card_alt;
    lv_style_t text;
    lv_style_t text_small;
    lv_style_t text_muted;
    lv_style_t text_title;
    lv_style_t text_number;
    lv_style_t text_icon;
    lv_style_t text_icon_small;
    lv_style_t button;
    lv_style_t button_pressed;
    lv_style_t button_secondary;
    lv_style_t button_secondary_pressed;
    lv_style_t button_ghost;
    lv_style_t button_danger;
    lv_style_t button_disabled;
    lv_style_t slider_track;
    lv_style_t slider_indicator;
    lv_style_t slider_knob;
    lv_style_t arc_track;
    lv_style_t arc_indicator;
    lv_style_t chart;
    lv_style_t chart_items;
    lv_style_t nav_item;
    lv_style_t nav_item_active;
    lv_style_t badge;
    lv_style_t badge_text;
    lv_style_t status_bar;
    lv_style_t nav_bar;
} ui_theme_t;

/* Switch look (painted by ui_theme.c): a pill shaped track with a round knob
 * that is larger than the track (it bulges over the track edge) on the
 * matching end and an "off" ring / "on" bar symbol in the free part of the
 * track. The object is the track plus UI_SWITCH_PAD on every side so the knob
 * and its shadow stay inside the object and are never clipped. */
#define UI_SWITCH_TRACK_W 84
#define UI_SWITCH_TRACK_H 36
#define UI_SWITCH_PAD 10
#define UI_SWITCH_WIDTH (UI_SWITCH_TRACK_W + 2 * UI_SWITCH_PAD)
#define UI_SWITCH_HEIGHT (UI_SWITCH_TRACK_H + 2 * UI_SWITCH_PAD)

/* Slider look (styles in ui_theme.c, layout in ui_slider.c): a thin rounded
 * track, the filled part in the primary colour, and a raised knob (white disc
 * with a soft drop shadow) several times thicker than the track.
 * The track is shrunk by UI_SLIDER_TRACK_PAD at both ends (transform_width of
 * the track style), so the knob centre travels between the track ends and the
 * knob stays a full circle at the minimum and maximum value instead of being
 * clipped to a half circle at the widget border. The widget keeps
 * UI_SLIDER_KNOB_PAD + UI_SLIDER_KNOB_SHADOW free above and below the track so
 * the knob and its shadow stay inside the card. */
#define UI_SLIDER_TRACK_H 10
#define UI_SLIDER_KNOB_PAD 15                            /* knob = track + 2 * pad */
#define UI_SLIDER_KNOB_D (UI_SLIDER_TRACK_H + 2 * UI_SLIDER_KNOB_PAD)
#define UI_SLIDER_KNOB_R (UI_SLIDER_KNOB_D / 2)
#define UI_SLIDER_KNOB_SHADOW_W 16
#define UI_SLIDER_KNOB_SHADOW_Y 4
/* Room the drop shadow needs around the knob (the blur adds half its width). */
#define UI_SLIDER_KNOB_SHADOW (UI_SLIDER_KNOB_SHADOW_W / 2 + 1 + UI_SLIDER_KNOB_SHADOW_Y)
/* Free space at both ends of the track: the knob edge stops 1 px inside the
 * track end, the shadow stays inside the slider (and so inside the card). */
#define UI_SLIDER_TRACK_PAD (UI_SLIDER_KNOB_R + UI_SLIDER_KNOB_SHADOW + 1)

typedef void (*ui_theme_change_cb_t)(ui_theme_mode_t mode, void *user_data);

esp_err_t ui_theme_init(void);
const ui_theme_t *ui_theme_get(void);
ui_theme_mode_t ui_theme_mode(void);
const char *ui_theme_mode_name(ui_theme_mode_t mode);

/* Must be called from the UI thread (LVGL locked). The chosen mode is kept in
 * NVS (namespace "panel", key "theme") and loaded again by ui_theme_init(),
 * so the panel comes back in the theme it was left in. */
void ui_theme_set_mode(ui_theme_mode_t mode);
void ui_theme_toggle_mode(void);

esp_err_t ui_theme_register_listener(ui_theme_change_cb_t cb, void *user_data);
void ui_theme_unregister_listener(ui_theme_change_cb_t cb, void *user_data);

/* Turns an lv_switch into the themed pill switch (own drawing, see
 * ui_theme.c). The object keeps the LV_STATE_CHECKED semantics. Must be
 * called from the UI thread. */
void ui_theme_style_switch(lv_obj_t *sw);

#ifdef __cplusplus
}
#endif

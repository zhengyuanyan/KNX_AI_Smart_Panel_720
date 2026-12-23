/* Weather card of the home page, see ui_weather_card.h.
 *
 * Layout (the card fills the page width, the tiles follow the card width):
 *
 *   +--------------------------------------------------------------+
 *   |  pin  <location>                                [ Lottie ]   |
 *   |  14.7°                                         [  120x120 ]  |
 *   |  今天天气多云                                                |
 *   |  比昨天高 1.8°                                                |
 *   |  +-------------------------+  +-------------------------+    |
 *   |  | 紫外线                  |  | 微尘                    |    |
 *   |  | 中等                    |  | 良                      |    |
 *   |  +-------------------------+  +-------------------------+    |
 *   |  +-------------+  +-------------+  +-------------+           |
 *   |  | 体感        |  | 湿度        |  | 南风        |           |
 *   |  | 14.7°       |  | 62%         |  | 2.9m/s      |           |
 *   |  +-------------+  +-------------+  +-------------+           |
 *   +--------------------------------------------------------------+
 *
 * The weather symbol is the Lottie animation of the current Open-Meteo WMO
 * weather code, read from the W25Q128 (/weather/weather_<kind>.json) and
 * played at a fixed frame rate (ui_lottie) so the animation never steals the
 * CPU time the touch scrolling of the page needs. */
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_lottie.h"
#include "device_model.h"
#include "font_storage.h"
#include "weather_service.h"
#include "ui_pages_common.h"
#include "ui_weather_card.h"

static const char *TAG = "ui_weather";

#define WC_GAP          12  /* gap between the card rows and tiles */
#define WC_ANIM_SIZE    120 /* Lottie canvas, square */
#define WC_LOTTIE_FPS   12  /* frames per second of the animation */
#define WC_TILE_RADIUS  16
#define WC_TILE_PAD     12
#define WC_JSON_MAX     32768 /* the largest weather_*.json is about 9.5 KB */

typedef struct {
    lv_obj_t *card;
    lv_coord_t width; /* card width in px, 0 = follow the page width */
    lv_obj_t *anim_box;
    ui_lottie_t *lottie;
    weather_kind_t kind;
    uint8_t *json; /* JSON of the animation currently loaded (PSRAM) */

    lv_obj_t *location;
    lv_obj_t *temp;
    lv_obj_t *summary;
    lv_obj_t *delta;

    lv_obj_t *uv_tile;
    lv_obj_t *uv_value;
    lv_obj_t *pm_tile;
    lv_obj_t *pm_value;

    lv_obj_t *feels_value;
    lv_obj_t *humidity_value;
    lv_obj_t *wind_label;
    lv_obj_t *wind_value;
} weather_card_t;

static weather_card_t s_card;
static bool s_created;

static lv_color_t level_color(weather_level_t level)
{
    const ui_theme_t *th = ui_theme_get();
    switch (level) {
    case WEATHER_LEVEL_GOOD:
        return th->color.success;
    case WEATHER_LEVEL_MODERATE:
        return th->color.primary;
    case WEATHER_LEVEL_POOR:
        return th->color.warning;
    case WEATHER_LEVEL_BAD:
    default:
        return th->color.danger;
    }
}

/* ---------------- building blocks ---------------- */

static lv_obj_t *tile_create(lv_obj_t *parent, lv_coord_t width, lv_obj_t **label_out, lv_obj_t **value_out)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *tile = lv_obj_create(parent);
    if (tile == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(tile);
    lv_obj_set_size(tile, width, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(tile, th->color.surface_alt, 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(tile, WC_TILE_RADIUS, 0);
    lv_obj_set_style_pad_all(tile, WC_TILE_PAD, 0);
    lv_obj_set_style_pad_row(tile, 2, 0);
    lv_obj_set_flex_flow(tile, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(tile, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scrollable(tile, false);
    lv_obj_set_clickable(tile, false);
    if (label_out != NULL) {
        lv_obj_t *label = pg_label(tile, &th->text_small, "");
        *label_out = label;
    }
    if (value_out != NULL) {
        *value_out = pg_label(tile, &th->text, "--");
    }
    return tile;
}

static lv_obj_t *tile_row(lv_obj_t *parent)
{
    lv_obj_t *row = pg_flat(parent);
    if (row == NULL) {
        return NULL;
    }
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_column(row, WC_GAP, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    return row;
}

static lv_coord_t tile_width(int cols)
{
    lv_coord_t inner = s_card.width > 0 ? pg_card_content_width(s_card.width) : pg_card_inner_width();
    return pg_grid_cell_width(inner, cols, WC_GAP);
}

/* ---------------- animation ---------------- */

static void free_lottie_json(weather_card_t *c)
{
    if (c->json != NULL) {
        heap_caps_free(c->json);
        c->json = NULL;
    }
}

/* Loads /weather/weather_<kind>.json from the W25Q128 and starts playing it. */
static bool load_animation(weather_card_t *c, weather_kind_t kind)
{
    if (c->anim_box == NULL) {
        return false;
    }
    char path[48];
    snprintf(path, sizeof(path), "/weather/weather_%s.json", weather_kind_name(kind));
    font_storage_file_t *file = font_storage_open(path);
    if (file == NULL) {
        ESP_LOGW(TAG, "%s not found on the W25Q128", path);
        return false;
    }
    size_t size = font_storage_size(file);
    uint8_t *json = NULL;
    size_t len = 0;
    if (size > 0 && size <= WC_JSON_MAX) {
        json = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (json != NULL) {
            len = font_storage_read(file, json, size);
        }
    }
    font_storage_close(file);
    if (json == NULL || len != size) {
        ESP_LOGW(TAG, "cannot read %s (%u of %u bytes)", path, (unsigned)len, (unsigned)size);
        if (json != NULL) {
            heap_caps_free(json);
        }
        return false;
    }

    if (c->lottie == NULL) {
        c->lottie = ui_lottie_create(c->anim_box, WC_ANIM_SIZE, WC_LOTTIE_FPS);
        if (c->lottie == NULL) {
            heap_caps_free(json);
            return false;
        }
        lv_obj_center(ui_lottie_obj(c->lottie));
    }
    bool ok = ui_lottie_load_json(c->lottie, json, len);
    if (!ok) {
        heap_caps_free(json);
        ESP_LOGW(TAG, "%s is not a valid Lottie animation", path);
        return false;
    }
    free_lottie_json(c);
    c->json = json;
    c->kind = kind;
    return true;
}

/* ---------------- refresh ---------------- */

static void show_placeholder(const char *location)
{
    weather_card_t *c = &s_card;
    lv_label_set_text(c->location, (location != NULL && location[0] != '\0') ? location : "当前位置");
    lv_label_set_text(c->temp, "--°");
    lv_label_set_text(c->summary, "暂无天气数据");
    lv_label_set_text(c->delta, "等待 Wi-Fi 联网后自动更新");
    lv_label_set_text(c->uv_value, "—");
    lv_label_set_text(c->pm_value, "—");
    lv_label_set_text(c->feels_value, "--°");
    lv_label_set_text(c->humidity_value, "--%");
    lv_label_set_text(c->wind_label, "风向");
    lv_label_set_text(c->wind_value, "--");
}

void ui_weather_card_refresh(void)
{
    if (!s_created) {
        return;
    }
    weather_card_t *c = &s_card;
    const ui_theme_t *th = ui_theme_get();
    weather_data_t w;
    if (!weather_service_get(&w)) {
        dm_ui_location_t loc;
        dm_ui_location(&loc);
        show_placeholder(loc.name);
        return;
    }

    char buf[48];
    lv_label_set_text(c->location, (w.location[0] != '\0') ? w.location : "当前位置");
    snprintf(buf, sizeof(buf), "%.1f°", (double)w.temp_c);
    lv_label_set_text(c->temp, buf);
    lv_label_set_text(c->summary, w.summary);

    float delta = w.today_max_c - w.yesterday_max_c;
    if (delta >= 0.0f) {
        snprintf(buf, sizeof(buf), "比昨天高 %.1f° ↑", (double)delta);
    } else {
        snprintf(buf, sizeof(buf), "比昨天低 %.1f° ↓", (double)(-delta));
    }
    lv_label_set_text(c->delta, buf);

    /* UV index and PM2.5: coloured level text on a tinted tile. */
    weather_level_t uv = weather_uv_level(w.uv_max);
    lv_color_t uv_c = level_color(uv);
    lv_label_set_text(c->uv_value, weather_uv_level_text(uv));
    lv_obj_set_style_text_color(c->uv_value, uv_c, 0);
    lv_obj_set_style_bg_color(c->uv_tile, uv_c, 0);
    lv_obj_set_style_bg_opa(c->uv_tile, LV_OPA_20, 0);

    if (w.pm25_valid) {
        weather_level_t pm = weather_pm_level(w.pm25);
        lv_color_t pm_c = level_color(pm);
        lv_label_set_text(c->pm_value, weather_pm_level_text(pm));
        lv_obj_set_style_text_color(c->pm_value, pm_c, 0);
        lv_obj_set_style_bg_color(c->pm_tile, pm_c, 0);
        lv_obj_set_style_bg_opa(c->pm_tile, LV_OPA_20, 0);
    } else {
        lv_label_set_text(c->pm_value, "—");
        lv_obj_set_style_text_color(c->pm_value, th->color.text_muted, 0);
        lv_obj_set_style_bg_color(c->pm_tile, th->color.surface_alt, 0);
        lv_obj_set_style_bg_opa(c->pm_tile, LV_OPA_COVER, 0);
    }

    snprintf(buf, sizeof(buf), "%.1f°", (double)w.feels_c);
    lv_label_set_text(c->feels_value, buf);
    snprintf(buf, sizeof(buf), "%.0f%%", (double)w.humidity_pct);
    lv_label_set_text(c->humidity_value, buf);
    lv_label_set_text(c->wind_label, weather_wind_dir_text(w.wind_deg));
    snprintf(buf, sizeof(buf), "%.1fm/s", (double)w.wind_ms);
    lv_label_set_text(c->wind_value, buf);

    if (c->kind != w.kind || c->lottie == NULL) {
        load_animation(c, w.kind);
    }
}

/* ---------------- create / destroy ---------------- */

lv_obj_t *ui_weather_card_create(lv_obj_t *parent, lv_coord_t width)
{
    if (parent == NULL) {
        return NULL;
    }
    memset(&s_card, 0, sizeof(s_card));
    s_card.kind = WEATHER_KIND_COUNT;
    s_card.width = width;
    const ui_theme_t *th = ui_theme_get();
    weather_card_t *c = &s_card;

    lv_obj_t *card = pg_card(parent);
    if (card == NULL) {
        return NULL;
    }
    c->card = card;
    if (width > 0) {
        lv_obj_set_width(card, width);
    }
    lv_obj_set_style_pad_row(card, WC_GAP, 0);

    /* Head: location, temperature, description on the left, animation right. */
    lv_obj_t *top = pg_flat(card);
    if (top != NULL) {
        lv_obj_set_size(top, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_column(top, 8, 0);
        lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(top, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

        lv_obj_t *left = pg_column(top);
        if (left != NULL) {
            pg_column_fill(left);
            lv_obj_set_style_pad_row(left, 2, 0);

            lv_obj_t *loc_row = pg_row_start(left);
            if (loc_row != NULL) {
                lv_obj_set_style_pad_column(loc_row, 6, 0);
                pg_label(loc_row, &th->text_icon_small, LV_SYMBOL_GPS);
                c->location = pg_label(loc_row, &th->text_small, "当前位置");
                pg_label_fill(c->location);
            }
            c->temp = pg_label(left, &th->text_number, "--°");
            c->summary = pg_label(left, &th->text, "");
            pg_label_col_fill(c->summary);
            c->delta = pg_label(left, &th->text_small, "");
            pg_label_col_fill(c->delta);
        }

        c->anim_box = pg_flat(top);
        if (c->anim_box != NULL) {
            lv_obj_set_size(c->anim_box, WC_ANIM_SIZE, WC_ANIM_SIZE);
        }
    }

    /* UV index / PM2.5. */
    lv_obj_t *row1 = tile_row(card);
    if (row1 != NULL) {
        lv_coord_t w = tile_width(2);
        lv_obj_t *label = NULL;
        c->uv_tile = tile_create(row1, w, &label, &c->uv_value);
        if (label != NULL) {
            lv_label_set_text(label, "紫外线");
        }
        label = NULL;
        c->pm_tile = tile_create(row1, w, &label, &c->pm_value);
        if (label != NULL) {
            lv_label_set_text(label, "微尘");
        }
    }

    /* Feels-like temperature / humidity / wind. */
    lv_obj_t *row2 = tile_row(card);
    if (row2 != NULL) {
        lv_coord_t w = tile_width(3);
        lv_obj_t *label = NULL;
        tile_create(row2, w, &label, &c->feels_value);
        if (label != NULL) {
            lv_label_set_text(label, "体感");
        }
        label = NULL;
        tile_create(row2, w, &label, &c->humidity_value);
        if (label != NULL) {
            lv_label_set_text(label, "湿度");
        }
        tile_create(row2, w, &c->wind_label, &c->wind_value);
    }

    s_created = true;
    show_placeholder(NULL);
    ui_weather_card_refresh();
    return card;
}

void ui_weather_card_destroy(void)
{
    s_created = false;
    free_lottie_json(&s_card);
    if (s_card.lottie != NULL) {
        ui_lottie_delete(s_card.lottie);
        s_card.lottie = NULL;
    }
    memset(&s_card, 0, sizeof(s_card));
}

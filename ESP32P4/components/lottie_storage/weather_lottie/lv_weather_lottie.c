/**
 * @file lv_weather_lottie.c
 * @brief LVGL 9.6 天气卡片实现（8 种天气，96x96 矢量画布，30fps / 2s 无缝循环）
 */
#include "lv_weather_lottie.h"

#if LV_USE_LOTTIE

#ifndef LV_WEATHER_USE_FILE
    #define LV_WEATHER_USE_FILE 0
#endif

#if !LV_WEATHER_USE_FILE
    #include "weather_lottie_assets.h"
#endif

#define WEATHER_ANIM_MS 2000U   /* op=60, fr=30 => 2 秒一个循环 */

typedef struct {
    const char * path;
    const char * name_cn;
    const char * name_en;
#if !LV_WEATHER_USE_FILE
    const uint8_t * data;
    size_t data_size;
#endif
} weather_info_t;

#if !LV_WEATHER_USE_FILE
    #define IF_EMBEDDED(sym, sz) , sym, sz
#else
    #define IF_EMBEDDED(sym, sz)
#endif

#define WEATHER_ENTRY(fname, cn, en, sym)                                   \
    { "weather_lottie/" fname ".json", cn, en IF_EMBEDDED(sym, sizeof(sym)) }

static const weather_info_t weather_table[LV_WEATHER_COUNT] = {
    WEATHER_ENTRY("weather_sunny",         "晴",     "Sunny",        weather_sunny_lottie),
    WEATHER_ENTRY("weather_partly_cloudy", "多云",   "Partly cloudy",weather_partly_cloudy_lottie),
    WEATHER_ENTRY("weather_cloudy",        "阴",     "Cloudy",       weather_cloudy_lottie),
    WEATHER_ENTRY("weather_rainy",         "雨",     "Rainy",        weather_rainy_lottie),
    WEATHER_ENTRY("weather_snowy",         "雪",     "Snowy",        weather_snowy_lottie),
    WEATHER_ENTRY("weather_thunderstorm",  "雷阵雨", "Thunderstorm", weather_thunderstorm_lottie),
    WEATHER_ENTRY("weather_foggy",         "雾",     "Foggy",        weather_foggy_lottie),
    WEATHER_ENTRY("weather_windy",         "大风",   "Windy",        weather_windy_lottie),
};

#undef WEATHER_ENTRY
#undef IF_EMBEDDED

const char * lv_weather_name(lv_weather_t w)
{
    return (w < LV_WEATHER_COUNT) ? weather_table[w].name_cn : "";
}

const char * lv_weather_json_path(lv_weather_t w)
{
    return (w < LV_WEATHER_COUNT) ? weather_table[w].path : "";
}

static void set_weather_source(lv_weather_card_t * c, lv_weather_t w)
{
    if(w >= LV_WEATHER_COUNT) return;
    c->weather = w;
#if LV_WEATHER_USE_FILE
    lv_lottie_set_src_file(c->lottie, weather_table[w].path);
#else
    lv_lottie_set_src_data(c->lottie, weather_table[w].data, weather_table[w].data_size);
#endif
    if(c->label) {
        /* 默认字体不含中文字形，卡片内显示英文名；如需中文请替换为中文字体 */
        lv_label_set_text(c->label, weather_table[w].name_en);
    }
}

lv_weather_card_t * lv_weather_card_create(lv_obj_t * parent, lv_weather_t w, uint16_t size)
{
    if(w >= LV_WEATHER_COUNT || size == 0) return NULL;

    lv_weather_card_t * c = lv_malloc_zeroed(sizeof(lv_weather_card_t));
    if(!c) return NULL;

    /* 卡片容器：白色圆角 + 柔和阴影 */
    c->card = lv_obj_create(parent);
    lv_obj_remove_style_all(c->card);
    lv_obj_set_size(c->card, size + 24, size + 52);
    lv_obj_set_style_radius(c->card, 18, 0);
    lv_obj_set_style_bg_color(c->card, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(c->card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(c->card, 0, 0);
    lv_obj_set_style_pad_all(c->card, 0, 0);
    lv_obj_set_style_shadow_color(c->card, lv_color_hex(0x9FB6D0), 0);
    lv_obj_set_style_shadow_width(c->card, 16, 0);
    lv_obj_set_style_shadow_opa(c->card, LV_OPA_25, 0);
    lv_obj_set_style_shadow_ofs_y(c->card, 4, 0);

    /* Lottie 控件：需提供 ARGB8888_PREMULTIPLIED 帧缓冲 */
    c->size = size;
    c->lottie = lv_lottie_create(c->card);
    c->draw_buf = lv_draw_buf_create(size, size, LV_COLOR_FORMAT_ARGB8888_PREMULTIPLIED, 0);
    if(!c->draw_buf) {
        lv_obj_delete(c->card);
        lv_free(c);
        return NULL;
    }
    lv_lottie_set_draw_buf(c->lottie, c->draw_buf);

    /* 天气名称（英文，避免中文字体依赖） */
    c->label = lv_label_create(c->card);
    lv_obj_set_style_text_color(c->label, lv_color_hex(0x33445C), 0);
    lv_obj_set_style_text_font(c->label, LV_FONT_DEFAULT, 0);
    lv_obj_align(c->label, LV_ALIGN_BOTTOM_MID, 0, -10);

    set_weather_source(c, w);
    lv_obj_align(c->lottie, LV_ALIGN_TOP_MID, 0, 10);
    return c;
}

void lv_weather_card_set_weather(lv_weather_card_t * c, lv_weather_t w)
{
    if(c) set_weather_source(c, w);
}

void lv_weather_card_set_speed(lv_weather_card_t * c, uint16_t speed_pct)
{
    if(!c || speed_pct == 0) return;
    lv_anim_t * a = lv_lottie_get_anim(c->lottie);
    if(a) {
        lv_anim_set_duration(a, WEATHER_ANIM_MS * 100U / speed_pct);
        lv_anim_start(a);
    }
}

void lv_weather_card_pause(lv_weather_card_t * c, bool pause)
{
    if(!c) return;
    lv_anim_t * a = lv_lottie_get_anim(c->lottie);
    if(a) {
        if(pause) lv_anim_pause(a);
        else      lv_anim_resume(a);
    }
}

void lv_weather_card_delete(lv_weather_card_t * c)
{
    if(!c) return;
    if(c->card) lv_obj_delete(c->card);   /* 会连带删除 lottie 与 label */
    if(c->draw_buf) lv_draw_buf_destroy(c->draw_buf);
    lv_free(c);
}

/* ============================ 使用示例 ============================
void weather_card_demo(void)
{
    lv_obj_t * cont = lv_obj_create(lv_screen_active());
    lv_obj_set_size(cont, 240, 160);
    lv_obj_center(cont);
    lv_obj_set_layout(cont, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(cont, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(cont, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_gap(cont, 8, 0);

    lv_weather_card_t * c1 = lv_weather_card_create(cont, LV_WEATHER_PARTLY_CLOUDY, 64);
    lv_weather_card_t * c2 = lv_weather_card_create(cont, LV_WEATHER_RAINY, 64);

    lv_weather_card_set_speed(c1, 150);              // 1.5 倍速
    lv_weather_card_set_weather(c2, LV_WEATHER_SNOWY); // 动态切换天气
}
==================================================================== */

#endif /* LV_USE_LOTTIE */

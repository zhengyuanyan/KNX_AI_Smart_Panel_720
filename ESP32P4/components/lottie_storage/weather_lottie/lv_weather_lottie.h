/**
 * @file lv_weather_lottie.h
 * @brief 基于 LVGL 9.6 lv_lottie (ThorVG) 的天气卡片组件
 *
 * 依赖 lv_conf.h 中开启：
 *   #define LV_USE_LOTTIE             1
 *   #define LV_USE_VECTOR_GRAPHIC     1
 *   #define LV_USE_THORVG_INTERNAL    1   // 或 LV_USE_THORVG_EXTERNAL 1
 *
 * 默认使用 weather_lottie_assets.h 中内嵌的 C 数组（适合无文件系统 MCU）；
 * 若要从文件系统加载，编译时定义 LV_WEATHER_USE_FILE=1，并把 JSON 放到
 * 工作目录下 weather_lottie/ 文件夹中。
 */
#ifndef LV_WEATHER_LOTTIE_H
#define LV_WEATHER_LOTTIE_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LV_WEATHER_SUNNY = 0,
    LV_WEATHER_PARTLY_CLOUDY,
    LV_WEATHER_CLOUDY,
    LV_WEATHER_RAINY,
    LV_WEATHER_SNOWY,
    LV_WEATHER_THUNDERSTORM,
    LV_WEATHER_FOGGY,
    LV_WEATHER_WINDY,
    LV_WEATHER_COUNT
} lv_weather_t;

typedef struct {
    lv_obj_t * card;         /* 卡片容器 */
    lv_obj_t * lottie;       /* lv_lottie 控件 */
    lv_obj_t * label;        /* 天气文字标签（可选） */
    lv_draw_buf_t * draw_buf;/* ARGB8888_PREMULTIPLIED 帧缓冲（size*size*4 字节） */
    uint16_t size;           /* 动画边长，单位 px */
    lv_weather_t weather;
} lv_weather_card_t;

/** 创建带天气动画的卡片；size 建议 64 或 96（96x96x4=36KB 缓冲） */
lv_weather_card_t * lv_weather_card_create(lv_obj_t * parent, lv_weather_t w, uint16_t size);

/** 切换天气动画 */
void lv_weather_card_set_weather(lv_weather_card_t * c, lv_weather_t w);

/** 设置播放速度百分比，100 为原速（2 秒/循环），200 为 2 倍速 */
void lv_weather_card_set_speed(lv_weather_card_t * c, uint16_t speed_pct);

/** 暂停 / 继续播放 */
void lv_weather_card_pause(lv_weather_card_t * c, bool pause);

/** 删除卡片并释放帧缓冲 */
void lv_weather_card_delete(lv_weather_card_t * c);

/** 天气中文名称 */
const char * lv_weather_name(lv_weather_t w);

/** 天气 JSON 文件路径（LV_WEATHER_USE_FILE=1 时有效） */
const char * lv_weather_json_path(lv_weather_t w);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LV_WEATHER_LOTTIE_H */

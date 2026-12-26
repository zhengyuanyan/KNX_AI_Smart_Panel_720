#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 240 px digits "0-9" and ":" for the 数字时钟 screensaver theme (only those 11
 * glyphs, compressed 4 bpp, compiled into the application; see
 * ui_clock_font.c for how it was generated). */
extern const lv_font_t ui_font_clock_digits;

#ifdef __cplusplus
}
#endif

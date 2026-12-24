#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Simplified-Chinese pinyin dictionary for lv_ime_pinyin_set_dict() (see
 * ui_ime_pinyin_dict.c). 396 syllables from the 3,755 GB2312 level-1
 * characters, frequent characters first; the table is static data, the caller
 * only reads it. */
lv_pinyin_dict_t *ui_ime_pinyin_dict(void);

#ifdef __cplusplus
}
#endif

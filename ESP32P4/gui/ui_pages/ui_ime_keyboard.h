#pragma once

#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* On-screen keyboard of the settings dialogs (Sogou style): 26-key Chinese
 * Pinyin with the LVGL 9.6 IME (lv_ime_pinyin, candidate strip above the
 * keys), English QWERTY (⇧ for upper case), a number pad and a symbol page,
 * switched with the 中/英, 123 and 符 keys of the bottom row.
 *
 * Creates the keyboard plate (KB_HEIGHT, full width) as the last child of
 * `parent`, a column container of the dialog card, and attaches it to `ta`.
 * The returned object is the lv_keyboard: it sends LV_EVENT_READY for the 确定
 * key, add the dialog's callback there. `chinese` selects the initial
 * language (true = 中文拼音, false = English QWERTY).
 *
 * Only one keyboard exists at a time; its state is reset when the returned
 * object or its parent is deleted. */
lv_obj_t *ui_ime_keyboard_create(lv_obj_t *parent, lv_obj_t *ta, bool chinese);

#ifdef __cplusplus
}
#endif

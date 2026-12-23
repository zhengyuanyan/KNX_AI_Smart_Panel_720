#pragma once

/* Lottie animation widget.
 *
 * Plays a Lottie JSON animation with the ThorVG engine bundled with LVGL and
 * renders it into an ARGB8888 canvas of `size` x `size` pixels.
 *
 * lv_lottie re-renders on every LVGL animation timer tick, i.e. up to 125
 * times per second with the panel refresh period. The frames here are produced
 * by a timer of its own (`fps`), so a 2 s animation animated at 12 fps costs
 * roughly a tenth of that CPU time and never competes with touch scrolling.
 * Rendering stops while the widget is not visible. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_lottie ui_lottie_t;

/* Creates the animation canvas (transparent background) inside `parent`. */
ui_lottie_t *ui_lottie_create(lv_obj_t *parent, int32_t size, uint8_t fps);

/* Loads a Lottie JSON document (the data is copied, so the caller may free the
 * buffer right away). Returns false when the animation could not be parsed. */
bool ui_lottie_load_json(ui_lottie_t *lottie, const void *json, size_t len);

void ui_lottie_set_playing(ui_lottie_t *lottie, bool playing);

/* Deletes the canvas and releases the animation, the frame buffer and the
 * ThorVG scene. */
void ui_lottie_delete(ui_lottie_t *lottie);

lv_obj_t *ui_lottie_obj(ui_lottie_t *lottie);

#ifdef __cplusplus
}
#endif

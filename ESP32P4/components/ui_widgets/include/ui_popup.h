#pragma once

#include <stdint.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_popup ui_popup_t;

/* Centered modal overlay (dimmed backdrop + card) for short notifications. */
ui_popup_t *ui_popup_create(const char *title, const char *message);
void ui_popup_set_title(ui_popup_t *popup, const char *title);
void ui_popup_set_message(ui_popup_t *popup, const char *message);
void ui_popup_set_timeout(ui_popup_t *popup, uint32_t timeout_ms);
void ui_popup_close(ui_popup_t *popup);
void ui_popup_destroy(ui_popup_t *popup);

#ifdef __cplusplus
}
#endif

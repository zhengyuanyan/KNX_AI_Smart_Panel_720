#pragma once

#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_device_card ui_device_card_t;
typedef void (*ui_device_card_toggle_cb_t)(ui_device_card_t *card, bool on, void *user_data);
typedef void (*ui_device_card_click_cb_t)(ui_device_card_t *card, void *user_data);

/* List/grid card for one KNX device: icon box + name + state text, with either
 * a quick on/off switch or a chevron that opens the device detail page. */
ui_device_card_t *ui_device_card_create(lv_obj_t *parent, const char *icon, const char *name,
                                        const char *state_text, bool on, bool with_switch);
lv_obj_t *ui_device_card_obj(ui_device_card_t *card);
void ui_device_card_set_name(ui_device_card_t *card, const char *name);
void ui_device_card_set_state(ui_device_card_t *card, const char *state_text);
void ui_device_card_set_icon(ui_device_card_t *card, const char *symbol);
void ui_device_card_set_on(ui_device_card_t *card, bool on);
bool ui_device_card_get_on(const ui_device_card_t *card);
void ui_device_card_set_toggle_cb(ui_device_card_t *card, ui_device_card_toggle_cb_t cb, void *user_data);
void ui_device_card_set_click_cb(ui_device_card_t *card, ui_device_card_click_cb_t cb, void *user_data);
void ui_device_card_destroy(ui_device_card_t *card);

#ifdef __cplusplus
}
#endif

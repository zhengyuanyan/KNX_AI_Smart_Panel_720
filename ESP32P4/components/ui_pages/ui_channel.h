#pragma once

/* Control card for one device / KNX channel of the XML driven device model.
 * The controls are created from the fields the XML evaluated for the channel
 * function (power, lock, dimming level, colour, set point, mode, fan, curtain
 * position, scenes, sensor values), so a single builder covers every function
 * of KNX_Smart_Panel_720.xml. */

#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_channel ui_channel_t;

/* Builds the header (glyph + name + state + power switch) and one control per
 * field of `device_id` inside `card` (a pg_card() container). */
ui_channel_t *ui_channel_create(lv_obj_t *card, uint8_t device_id);
/* Re-reads the model values into the controls of the card. */
void ui_channel_refresh(ui_channel_t *channel);
void ui_channel_destroy(ui_channel_t *channel);

#ifdef __cplusplus
}
#endif

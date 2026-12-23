#pragma once

/* Music player card of the home page (next to the weather card).
 *
 * Shows the current MP3 file of the SD card: title, artist, the playback
 * position on a slider with the elapsed / total time below it, previous /
 * play-pause / next buttons, a volume slider and the output (panel speaker or
 * Bluetooth A2DP speaker, tap to switch). The card only drives the mp3_player
 * and audio_manager components; the position is polled with an LVGL timer and
 * state / track changes arrive as UI_EVENT_MUSIC. */

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Builds the card inside `parent` with a total width of `width` pixels. */
lv_obj_t *ui_music_card_create(lv_obj_t *parent, lv_coord_t width);

/* Re-reads the player state (track, play state, output, volume). */
void ui_music_card_refresh(void);
void ui_music_card_destroy(void);

#ifdef __cplusplus
}
#endif

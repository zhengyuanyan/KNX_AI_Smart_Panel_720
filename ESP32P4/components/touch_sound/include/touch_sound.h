/*
 * Touch sound (触控声音): a short click from the panel speaker on every touch.
 *
 * The amplifier enable is not keyed per click: it follows the 静音 switch of
 * the settings sheet (see audio_manager_set_muted()).
 *
 * The volume is set in the settings sheet (触控感知 card, 触控音量 slider, 0 =
 * no click) and kept in NVS (namespace "panel", key "touch_vol"). Playback and
 * the NVS writes run in small tasks, so the LVGL task (PSRAM stack) only pokes
 * them and never touches the flash. */
#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t touch_sound_init(void);

/* Plays the click unless the volume is 0, a music stream owns the DAC or
 * another click is still sounding. Never blocks. */
void touch_sound_play(void);

/* Volume 0..100 (0 = no click), the 触控音量 slider of the settings sheet. */
void touch_sound_set_volume(uint8_t percent);
uint8_t touch_sound_volume(void);

#ifdef __cplusplus
}
#endif

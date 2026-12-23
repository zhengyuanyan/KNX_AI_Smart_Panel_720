/*
 * Touch sound (触控声音): a short click from the panel speaker on every touch.
 *
 * The amplifier of the panel (TC8002D) is only keyed on while a sound plays:
 *   touch down -> PA on (SHUTDOWN low) -> 35 ms click -> PA off (high)
 * so the amplifier stays shut down while the panel is idle and while the music
 * goes to a Bluetooth speaker instead of the local one.
 *
 * The switch and the volume are set in the settings sheet and kept in NVS
 * (namespace "panel", keys "touch_snd" / "touch_vol"). Playback and the NVS
 * writes run in a small internal-RAM task, so the LVGL task (PSRAM stack) only
 * pokes it and never touches the flash. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t touch_sound_init(void);

/* Plays the click unless it is switched off, the volume is 0, a music stream
 * owns the DAC or another click is still sounding. Never blocks. */
void touch_sound_play(void);

void touch_sound_set_enabled(bool on);
bool touch_sound_enabled(void);
void touch_sound_set_volume(uint8_t percent);
uint8_t touch_sound_volume(void);

#ifdef __cplusplus
}
#endif

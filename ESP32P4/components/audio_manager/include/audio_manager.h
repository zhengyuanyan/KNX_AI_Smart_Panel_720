/*
 * Audio Manager: one PCM sink for the panel's players (currently the MP3
 * player of the home page music card) with two outputs:
 *
 *   AUDIO_OUTPUT_LOCAL - ES8389 codec + TC8002D amplifier (board_es8389)
 *   AUDIO_OUTPUT_BT    - a Bluetooth A2DP speaker (bt_audio)
 *
 * The sink accepts PCM in the stream format given to audio_manager_open()
 * (16-bit, 1 or 2 channels, any sample rate the decoder delivers) and does the
 * conversion each output needs:
 *   - local: mono -> stereo, same sample rate,  blocking I2S write (paces the
 *     decoder); volume is the codec register volume.
 *   - Bluetooth: resampled to 44.1 kHz and converted to the channel count of
 *     the negotiated A2DP stream, pushed into a PSRAM ring buffer from which
 *     the A2DP data callback pulls (see bt_audio_set_pcm_source()); volume is
 *     a software gain applied on the way out.
 *
 * All buffers (conversion buffer, ring buffer) live in PSRAM. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AUDIO_OUTPUT_LOCAL = 0, /* panel speaker (ES8389 + TC8002D) */
    AUDIO_OUTPUT_BT,        /* Bluetooth A2DP speaker */
} audio_output_t;

/* Brings up the local codec (if present) and allocates the PSRAM buffers. */
esp_err_t audio_manager_init(void);

/* Selects where the audio goes. Switching to Bluetooth needs a connected A2DP
 * speaker (audio_manager_bt_available()); the change takes effect for the
 * stream that is playing right away. */
esp_err_t audio_manager_set_output(audio_output_t output);
audio_output_t audio_manager_output(void);
bool audio_manager_bt_available(void);
const char *audio_manager_output_name(audio_output_t output);

/* Volume 0..100 (local: codec volume, Bluetooth: software gain). Kept in NVS
 * (panel/music_vol) and restored by audio_manager_init(), so the music card
 * slider comes back at the level it was left at. */
void audio_manager_set_volume(uint8_t percent);
uint8_t audio_manager_volume(void);

/* 静音 switch of the settings page: enables / disables the TC8002D amplifier
 * (SHUTDOWN pin) as a whole, independent of touch or playback activity. Kept in
 * NVS (panel/amp_mute). Playback keeps running while muted - only the local
 * speaker is silent. The NVS write is deferred to an internal RAM task, so this
 * is safe to call from the LVGL task (whose stack lives in PSRAM). */
void audio_manager_set_muted(bool muted);
bool audio_manager_muted(void);

/* Stream control: `channels` is 1 (mono) or 2 (stereo). */
esp_err_t audio_manager_open(uint32_t sample_rate, uint8_t channels);
esp_err_t audio_manager_write(const void *pcm, size_t len);
void audio_manager_close(void);
bool audio_manager_is_open(void);

/* Drops the audio buffered for the Bluetooth output (seek / pause). */
void audio_manager_flush(void);

#ifdef __cplusplus
}
#endif

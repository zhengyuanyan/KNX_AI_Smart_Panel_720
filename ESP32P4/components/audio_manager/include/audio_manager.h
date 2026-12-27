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

/* ---------------- Phase 4 voice (ESP-SR capture + reply playback) ----------------
 * audio_manager stays the single owner of the audio peripherals (PDF section
 * 12): voice_capability calls these instead of touching the codec. The ES8389
 * shares one I2S clock between ADC and DAC, so the whole voice session runs at
 * `sample_rate` (16 kHz for ESP-SR) and the music stream is refused while a
 * voice session is open. */
esp_err_t audio_manager_voice_open(uint32_t sample_rate);
void audio_manager_voice_close(void);
bool audio_manager_voice_active(void);
/* The voice assistant registers here so music / a touch click can take the codec
 * over: the callback is called before the codec is handed to the music stream
 * (audio_manager_open / audio_manager_set_output) or to a touch click
 * (audio_manager_touch_open), and the voice side reopens its own session as soon
 * as audio_manager_codec_busy() turns false again. */
typedef void (*audio_manager_codec_yield_cb_t)(void *user_data);
void audio_manager_set_codec_yield_cb(audio_manager_codec_yield_cb_t cb, void *user_data);
/* true while something else (the music stream, or a touch click that is still
 * playing out) owns or is about to own the codec: the voice listener must wait
 * until this is false before it reopens its 16 kHz session. */
bool audio_manager_codec_busy(void);
/* Touch sound session (the click): takes the codec over from the voice listener
 * exactly like the music stream does. */
esp_err_t audio_manager_touch_open(uint32_t sample_rate, uint8_t volume_percent);
esp_err_t audio_manager_touch_write(const void *pcm, size_t len);
/* Interleaved 16-bit stereo capture frames (L = mic 1, R = mic 2). */
esp_err_t audio_manager_capture_read(void *pcm, size_t len, size_t *out_len);
/* Reply (TTS) playback at the voice sample rate: opens the DAC, writes the
 * PCM (1 or 2 channels) and closes the DAC again. */
esp_err_t audio_manager_voice_play_open(uint32_t sample_rate);
esp_err_t audio_manager_voice_play_write(const void *pcm, size_t len, uint8_t channels);
void audio_manager_voice_play_close(void);

#ifdef __cplusplus
}
#endif

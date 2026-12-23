/*
 * Notification tone for the Bluetooth A2DP source.
 *
 * The tone is a WAV file kept on the external W25Q128 flash (LittleFS volume,
 * path "/audio/tone.wav"), next to the UI fonts:
 *
 *   * on first use the file bundled in the internal resource image
 *     ("/littlefs/audio/tone.wav") is copied to the W25Q128 when it is missing
 *     or differs from the stored copy;
 *   * the WAV is loaded into PSRAM once (44.1 kHz, 16-bit PCM, mono or
 *     stereo) and replayed once per A2DP connection, followed by silence.
 *
 * When no tone file exists the caller falls back to the built-in melody.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Path of the tone on the W25Q128 volume (LittleFS) and in the internal
 * resource image that seeds it. */
#define TONE_W25Q128_PATH "/audio/tone.wav"
#define TONE_SOURCE_PATH "/littlefs/audio/tone.wav"

/* Loads the tone file (and provisions it on the W25Q128 if needed). Safe to
 * call again; does nothing once the tone is loaded. */
esp_err_t tone_init(void);

/* True when a playable tone is loaded. */
bool tone_ready(void);

/* Restart the tone from its first sample (called when the A2DP stream starts). */
void tone_restart(void);

/* Fill `frames` PCM frames of 16-bit samples at 44.1 kHz: the tone once it has
 * been restarted, silence before and after it. `channels` is 1 or 2. */
void tone_fill(int16_t *dst, size_t frames, uint8_t channels);

#ifdef __cplusplus
}
#endif

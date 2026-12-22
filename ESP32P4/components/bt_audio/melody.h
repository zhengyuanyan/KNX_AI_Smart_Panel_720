/*
 * Built-in test tune for the Bluetooth A2DP source: a small looping melody
 * generated sample by sample, so the panel can demonstrate audio playback
 * without any audio file on flash.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Restart the tune from its first note. */
void melody_reset(void);

/* Fill `frames` PCM frames of signed 16-bit samples at 44.1 kHz into `dst`.
 * `channels` is 1 (mono) or 2 (interleaved stereo); the same sample is written
 * to every channel. */
void melody_fill(int16_t *dst, size_t frames, uint8_t channels);

#ifdef __cplusplus
}
#endif

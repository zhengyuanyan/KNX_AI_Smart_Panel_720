/*
 * ES8389 audio codec + TC8002D speaker amplifier of the ESP32-P4 panel.
 *
 * Wiring (Kconfig, components/board_es8389/Kconfig.projbuild):
 *   I2C:  SDA = GPIO19, SCL = GPIO18       (codec control, address 0x20)
 *   I2S:  MCLK = GPIO17, SCLK = GPIO16, DSDIN (DAC data) = GPIO15,
 *         LRCK = GPIO14, ASDOUT (ADC data) = GPIO13
 *   PA:   TC8002D SHUTDOWN = GPIO20 (amplifier enable, driven by the codec
 *         driver together with the DAC)
 *
 * The ESP32-P4 is the I2S master (BCLK/LRCK/MCLK are outputs); the codec is
 * driven through esp_codec_dev (espressif/esp_codec_dev, es8389_codec_new):
 *   board_es8389_init()  -> I2C bus, I2S TX channel, codec device
 *   board_es8389_open()  -> codec + PA on, 16 bit stereo at `sample_rate`
 *   board_es8389_write() -> PCM frames to the speaker (blocking)
 *   board_es8389_close() -> PA + codec off
 *
 * The ES8389 runs from its internal clock (derived from SCLK): the driver
 * configures its dividers for 8, 16, 44.1, 48 and 96 kHz sample rates.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Brings up I2C, the I2S TX channel and the codec driver. Idempotent. */
esp_err_t board_es8389_init(void);
bool board_es8389_is_ready(void);

/* Opens the DAC path (and switches the TC8002D amplifier on) for 16-bit stereo
 * PCM at `sample_rate` Hz. Re-opening with another rate is allowed. */
esp_err_t board_es8389_open(uint32_t sample_rate);
esp_err_t board_es8389_close(void);

/* Blocking write of interleaved 16-bit stereo PCM frames. */
esp_err_t board_es8389_write(const void *pcm, size_t len);

/* Output volume 0..100 (codec register volume, kept across close/open). */
esp_err_t board_es8389_set_volume(uint8_t percent);
uint8_t board_es8389_volume(void);

esp_err_t board_es8389_set_mute(bool mute);

#ifdef __cplusplus
}
#endif

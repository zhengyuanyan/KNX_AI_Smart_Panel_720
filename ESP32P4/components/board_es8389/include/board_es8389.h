/*
 * ES8389 audio codec + TC8002D speaker amplifier of the ESP32-P4 panel.
 *
 * Wiring (Kconfig, components/board_es8389/Kconfig.projbuild):
 *   I2C:  SDA = GPIO19, SCL = GPIO18       (codec control, address 0x20)
 *   I2S:  MCLK = GPIO17, SCLK = GPIO16, DSDIN (DAC data) = GPIO15,
 *         LRCK = GPIO14, ASDOUT (ADC data) = GPIO13
 *   PA:   TC8002D SHUTDOWN = GPIO20, active low: low = amplifier on,
 *         high = amplifier shut down
 *
 * The ESP32-P4 is the I2S master (BCLK/LRCK/MCLK are outputs); the codec is
 * driven through esp_codec_dev (espressif/esp_codec_dev, es8389_codec_new):
 *   board_es8389_init()  -> I2C bus, I2S TX channel, codec device, PA off
 *   board_es8389_open()  -> codec + PA on, 16 bit stereo at `sample_rate`
 *   board_es8389_write() -> PCM frames to the speaker (blocking)
 *   board_es8389_close() -> codec + PA off (amplifier shut down again)
 *
 * The DAC has two owners that never run at the same time: the music stream
 * (board_es8389_open/close, used by audio_manager) and the touch sound session
 * (board_es8389_touch_open/write/close). The session keeps the codec configured
 * and the amplifier on over the short sounds of a touch: reconfiguring the
 * codec over I2C and keying the TC8002D for every single click is what made the
 * panel pop. The stream preempts the session, and each owner has its own volume.
 *
 * The amplifier is switched on only while the panel plays sound itself: the
 * Bluetooth A2DP output never opens the codec, so the PA stays off there.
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
bool board_es8389_is_open(void);

/* Blocking write of interleaved 16-bit stereo PCM frames. */
esp_err_t board_es8389_write(const void *pcm, size_t len);

/* Amplifier (TC8002D /SHUTDOWN) on/off. The DAC open/close calls do this too;
 * this is for callers that only want to key the amplifier. */
void board_es8389_pa_set(bool on);
bool board_es8389_pa_is_on(void);

/* Music / stream volume 0..100 (codec register volume, kept across close/open).
 * It never changes the touch sound volume. */
esp_err_t board_es8389_set_volume(uint8_t percent);
uint8_t board_es8389_volume(void);

esp_err_t board_es8389_set_mute(bool mute);

/* Amplifier enable, the 静音 switch of the settings page. While enabled the
 * TC8002D is simply left on (SHUTDOWN low) and the codec is kept running at
 * silence between sounds, so the amplifier is not keyed per touch or per track
 * any more; while disabled the SHUTDOWN pin stays high (hardware mute) and the
 * idle session is closed. The music stream keeps playing while muted. */
void board_es8389_set_amp_enabled(bool enabled);
bool board_es8389_amp_enabled(void);

/* Idle / touch sound session. The first call configures the codec at
 * `sample_rate` with `volume_percent`; the following ones only update that
 * volume, so a run of touches does not reconfigure the codec over I2C every
 * time. Returns ESP_ERR_INVALID_STATE while the music stream owns the DAC.
 * board_es8389_touch_close() releases the DAC (codec + amplifier off). */
esp_err_t board_es8389_touch_open(uint32_t sample_rate, uint8_t volume_percent);
esp_err_t board_es8389_touch_write(const void *pcm, size_t len);
void board_es8389_touch_close(void);
bool board_es8389_touch_is_open(void);

#ifdef __cplusplus
}
#endif

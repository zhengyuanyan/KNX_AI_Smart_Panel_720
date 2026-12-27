/* Voice capability (ESP-Claw plan, PDF sections 9 and 14 Phase 4).
 *
 * Bridges the dual-microphone audio path to the ESP-Claw agent:
 *
 *   ES8389 ADC -> I2S RX -> audio_manager -> ESP-SR AFE (NS/VAD/WakeNet)
 *     -> local fixed commands (MultiNet, no cloud)
 *     -> online ASR -> voice_capability_submit_text() -> claw_adapter -> Agent
 *     -> KNX capability / LLM reply -> online TTS -> audio_manager -> ES8389
 *
 * The audio peripherals stay owned by audio_manager (PDF section 12): this
 * component only calls audio_manager_voice_*() / audio_manager_capture_read().
 *
 * Voice settings (wake word on/off, ASR/TTS endpoint, model, voice, API key)
 * come from the ETS parameters "Voice_*" of the General page (see
 * KNX_Smart_Panel_720.xml) or from the serial console (/voice ...), persisted
 * in NVS namespace "claw_voice". The API key is never logged unmasked. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "claw_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* --- PDF section 9 interface --- */

/* Builds the AFE/WakeNet/MultiNet pipeline (no audio task is started yet). */
esp_err_t voice_capability_init(void);
/* Takes the codec at 16 kHz, starts the capture/AFE task and the wake word. */
esp_err_t voice_capability_start(void);
/* Sends one text turn to the Agent (also used by the AEC/ASR test path). */
esp_err_t voice_capability_submit_text(const char *text);
/* Speaks `text`: online TTS (OpenAI-compatible /audio/speech) played through
 * audio_manager at 16 kHz. Returns ESP_ERR_NOT_FOUND when no TTS endpoint is
 * configured (the reply is then only shown in the log/console). */
esp_err_t voice_capability_speak(const char *text);
esp_err_t voice_capability_stop(void);

/* --- project extras (console / diagnostics) --- */

bool voice_capability_running(void);
bool voice_capability_enabled(void);
/* Master switch (ETS "Voice_assistant_enable" or console /voice on|off). */
void voice_capability_set_enabled(bool enabled);
/* Human readable one-liner of the voice state + settings (API key masked). */
esp_err_t voice_capability_status(char *buf, size_t size);
/* Console helpers: read a wav-less raw capture (RMS level) and run the ASR
 * client on the last recorded utterance; both only report diagnostics. */
esp_err_t voice_capability_test_capture(uint32_t ms, int32_t *rms_out);
esp_err_t voice_capability_test_asr(char *text_out, size_t text_len);
/* Console helper: one complete voice turn for `text` (submit to the Agent and
 * speak the reply), i.e. the same path a recognized utterance takes. */
esp_err_t voice_capability_test_turn(const char *text);
/* Speaks a reply for the given agent text only when the voice assistant is on
 * (hooked into the adapter event callback by app_main). */
void voice_capability_on_agent_event(const claw_event_t *event);
/* The ESP-Claw adapter the voice turns are submitted to (called by app_main
 * after claw_adapter_create()). */
void voice_capability_set_adapter(claw_adapter_t *adapter);
/* Runs a phrase through the offline fixed-command path (the same handler the
 * MultiNet result uses); console test hook for "/voice cmd ...". */
void voice_capability_local_command(const char *text);

/* Settings setters used by the console (field names: enable, asr_url,
 * asr_model, tts_url, tts_model, tts_voice, key). Empty value clears. */
esp_err_t voice_capability_set_setting(const char *field, const char *value);
esp_err_t voice_capability_save_settings(void);

#ifdef __cplusplus
}
#endif

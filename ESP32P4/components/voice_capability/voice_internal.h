/* Internals of voice_capability (settings, AFE task, HTTP clients). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "voice_capability.h"

/* Sample rate of the whole voice path (ESP-SR AFE input). */
#define VOICE_SAMPLE_RATE 16000

#define VOICE_URL_MAX   160
#define VOICE_MODEL_MAX 64
#define VOICE_VOICE_MAX 32
#define VOICE_KEY_MAX   192
#define VOICE_TEXT_MAX  256

typedef struct {
    bool enabled; /* ETS Voice_assistant_enable / console on|off */
    char asr_url[VOICE_URL_MAX];
    char asr_model[VOICE_MODEL_MAX];
    char tts_url[VOICE_URL_MAX];
    char tts_model[VOICE_MODEL_MAX];
    char tts_voice[VOICE_VOICE_MAX];
    char api_key[VOICE_KEY_MAX];
} voice_settings_t;

/* voice_settings.c */
extern voice_settings_t s_settings;
esp_err_t voice_settings_load(void);        /* NVS + ETS parameters */
esp_err_t voice_settings_save(void);        /* NVS */
esp_err_t voice_settings_apply_ets(void);   /* ETS parameters -> s_settings */
esp_err_t voice_settings_summary(char *buf, size_t size);
esp_err_t voice_cfg_get_field(const char *field, char *buf, size_t size);
esp_err_t voice_cfg_set_field(const char *field, const char *value);
/* Effective endpoint of a request: the voice field, else the LLM endpoint
 * ("/audio/transcriptions" / "/audio/speech" appended) and the LLM key. */
esp_err_t voice_settings_asr_endpoint(char *url, size_t url_len, char *model, size_t model_len, char *key,
                                      size_t key_len);
esp_err_t voice_settings_tts_endpoint(char *url, size_t url_len, char *model, size_t model_len, char *voice,
                                      size_t voice_len, char *key, size_t key_len);

/* voice_net.c: online ASR / TTS (OpenAI compatible REST API) */
esp_err_t voice_asr_transcribe(const int16_t *pcm, size_t samples, char *text_out, size_t text_len);
esp_err_t voice_tts_synthesize(const char *text, int16_t **pcm_out, size_t *samples_out, uint32_t *rate_out);

/* voice_afe.c: ESP-SR pipeline + capture task (started by voice_capability_start) */
esp_err_t voice_afe_start(void);
esp_err_t voice_afe_stop(void);
bool voice_afe_running(void);
/* Diagnostics / console hooks of the AFE layer. */
esp_err_t voice_afe_capture_level(uint32_t ms, int32_t *rms_out);
/* One-liner of the microphone level: current, decaying peak, noise floor and
 * the wake word gate threshold (all dBFS). */
void voice_afe_level_summary(char *buf, size_t size);
esp_err_t voice_afe_record_utterance(uint32_t ms, int16_t **pcm_out, size_t *samples_out);
/* Pauses the wake word / utterance capture (ASR, agent turn, TTS playback). */
void voice_afe_set_paused(bool paused);
bool voice_afe_paused(void);
bool voice_afe_awake(void);
/* Codec hand-over to the music player (audio_manager_codec_yield_cb_t). */
void voice_afe_codec_yield(void);
bool voice_afe_codec_released(void);

/* voice_capability.c: utterance handling shared with voice_afe.c */
void voice_on_wake_word(void);
void voice_on_utterance(const int16_t *pcm, size_t samples);
void voice_on_local_command(const char *text);
esp_err_t voice_handle_text(const char *text, bool from_voice);

/* Voice settings: NVS (namespace "claw_voice") + the ETS parameters of the
 * General page ("Voice setting" / 语音设置, addresses of knxprod.h).
 *
 * ETS parameters (KNX_Smart_Panel_720.xml):
 *   Voice_assistant_enable  13736  1 byte   0 关闭 / 1 开机启用语音助手
 *   Voice_api_key           13744  128 B    ASR/TTS 的 API Key（空 = 用 AI 大模型的 Key）
 *   Voice_asr_url           13872  128 B    ASR 接口地址（空 = 用 AI 大模型地址 + /audio/transcriptions）
 *   Voice_asr_model         14000  64 B     语音识别模型
 *   Voice_tts_url           14064  128 B    TTS 接口地址（空 = 用 AI 大模型地址 + /audio/speech）
 *   Voice_tts_model         14192  64 B     语音合成模型
 *   Voice_tts_voice         14256  32 B     发音人 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"

#include "knx_app.h"
#include "voice_internal.h"

static const char *TAG = "voice_cfg";

#define VOICE_NVS_NS "claw_voice"

voice_settings_t s_settings;

/* --- field table: name <-> struct member ---------------------------------- */

typedef struct {
    const char *name;
    size_t offset;
    size_t size;
} voice_field_t;

static const voice_field_t s_fields[] = {
    { "asr_url", offsetof(voice_settings_t, asr_url), sizeof(s_settings.asr_url) },
    { "asr_model", offsetof(voice_settings_t, asr_model), sizeof(s_settings.asr_model) },
    { "tts_url", offsetof(voice_settings_t, tts_url), sizeof(s_settings.tts_url) },
    { "tts_model", offsetof(voice_settings_t, tts_model), sizeof(s_settings.tts_model) },
    { "tts_voice", offsetof(voice_settings_t, tts_voice), sizeof(s_settings.tts_voice) },
    { "key", offsetof(voice_settings_t, api_key), sizeof(s_settings.api_key) },
};

static const voice_field_t *find_field(const char *name)
{
    for (size_t i = 0; i < sizeof(s_fields) / sizeof(s_fields[0]); i++) {
        if (strcmp(s_fields[i].name, name) == 0) {
            return &s_fields[i];
        }
    }
    return NULL;
}

esp_err_t voice_cfg_get_field(const char *field, char *buf, size_t size)
{
    if (field == NULL || buf == NULL || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strcmp(field, "enable") == 0) {
        snprintf(buf, size, "%s", s_settings.enabled ? "1" : "0");
        return ESP_OK;
    }
    const voice_field_t *f = find_field(field);
    if (f == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    snprintf(buf, size, "%s", (const char *)&s_settings + f->offset);
    return ESP_OK;
}

esp_err_t voice_cfg_set_field(const char *field, const char *value)
{
    if (field == NULL || value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strcmp(field, "enable") == 0) {
        s_settings.enabled = (value[0] == '1' || strcmp(value, "on") == 0 || strcmp(value, "true") == 0);
        return ESP_OK;
    }
    const voice_field_t *f = find_field(field);
    if (f == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    if (strlen(value) >= f->size) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy((char *)&s_settings + f->offset, value, strlen(value) + 1);
    return ESP_OK;
}

esp_err_t voice_settings_save(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(VOICE_NVS_NS, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    uint8_t enabled = s_settings.enabled ? 1 : 0;
    nvs_set_u8(handle, "enable", enabled);
    for (size_t i = 0; i < sizeof(s_fields) / sizeof(s_fields[0]); i++) {
        nvs_set_str(handle, s_fields[i].name, (const char *)&s_settings + s_fields[i].offset);
    }
    err = nvs_commit(handle);
    nvs_close(handle);
    if (err == ESP_OK) {
        char summary[192];
        voice_settings_summary(summary, sizeof(summary));
        ESP_LOGI(TAG, "voice settings saved (%s)", summary);
    }
    return err;
}

/* --- ETS parameters -------------------------------------------------------- */

static void read_ets_text(uint16_t addr, size_t field_len, char *out, size_t out_size)
{
    size_t limit = field_len;
    if (limit + 1 > out_size) {
        limit = out_size - 1;
    }
    const char *src = knx.paramString(addr, (uint32_t)field_len);
    size_t n = 0;
    if (src != NULL) {
        while (n < limit) {
            unsigned char c = (unsigned char)src[n];
            if (c < 0x20 || c > 0x7E) {
                break;
            }
            out[n] = (char)c;
            n++;
        }
    }
    while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '\t')) {
        n--;
    }
    out[n] = '\0';
}

esp_err_t voice_settings_apply_ets(void)
{
    if (!knx_app_param_is_ets()) {
        return ESP_ERR_INVALID_STATE; /* no ETS download: NVS settings only */
    }
    bool changed = false;
    bool enabled = knx.paramByte(Voice_assistant_enable) != 0;
    if (enabled != s_settings.enabled) {
        s_settings.enabled = enabled;
        changed = true;
    }
    static const struct {
        const char *name;
        uint16_t addr;
        uint16_t field_len;
        size_t max;
    } fields[] = {
        { "key", Voice_api_key, Voice_api_keyLength, sizeof(s_settings.api_key) },
        { "asr_url", Voice_asr_url, Voice_asr_urlLength, sizeof(s_settings.asr_url) },
        { "asr_model", Voice_asr_model, Voice_asr_modelLength, sizeof(s_settings.asr_model) },
        { "tts_url", Voice_tts_url, Voice_tts_urlLength, sizeof(s_settings.tts_url) },
        { "tts_model", Voice_tts_model, Voice_tts_modelLength, sizeof(s_settings.tts_model) },
        { "tts_voice", Voice_tts_voice, Voice_tts_voiceLength, sizeof(s_settings.tts_voice) },
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        char value[VOICE_KEY_MAX];
        read_ets_text(fields[i].addr, fields[i].field_len, value, sizeof(value));
        if (value[0] == '\0') {
            continue; /* ETS left it empty: keep what the device already has */
        }
        const voice_field_t *f = find_field(fields[i].name);
        if (f == NULL || strlen(value) >= f->size) {
            continue;
        }
        char *dst = (char *)&s_settings + f->offset;
        if (strcmp(dst, value) != 0) {
            memcpy(dst, value, strlen(value) + 1);
            changed = true;
        }
    }
    char summary[192];
    voice_settings_summary(summary, sizeof(summary));
    if (changed) {
        ESP_LOGI(TAG, "voice settings from ETS parameters: %s", summary);
    } else {
        ESP_LOGI(TAG, "voice settings already match the ETS parameters (%s)", summary);
    }
    return ESP_OK;
}

esp_err_t voice_settings_load(void)
{
    memset(&s_settings, 0, sizeof(s_settings));
    /* The wake word is ON by default (the panel is a voice assistant out of the
     * box): only an explicit "/voice off" (NVS enable = 0) or ETS
     * Voice_assistant_enable = 0 turns it off. */
    s_settings.enabled = true;
    nvs_handle_t handle;
    if (nvs_open(VOICE_NVS_NS, NVS_READONLY, &handle) == ESP_OK) {
        uint8_t enabled = 1;
        if (nvs_get_u8(handle, "enable", &enabled) == ESP_OK) {
            s_settings.enabled = enabled != 0;
        }
        for (size_t i = 0; i < sizeof(s_fields) / sizeof(s_fields[0]); i++) {
            size_t len = s_fields[i].size;
            nvs_get_str(handle, s_fields[i].name, (char *)&s_settings + s_fields[i].offset, &len);
        }
        nvs_close(handle);
    }
    voice_settings_apply_ets();
    char summary[192];
    voice_settings_summary(summary, sizeof(summary));
    ESP_LOGI(TAG, "voice settings loaded (%s): %s", s_settings.enabled ? "enabled" : "disabled", summary);
    return ESP_OK;
}

/* --- masked summary / endpoints ------------------------------------------- */

esp_err_t voice_settings_summary(char *buf, size_t size)
{
    if (buf == NULL || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    char key[24];
    size_t len = strlen(s_settings.api_key);
    if (len == 0) {
        snprintf(key, sizeof(key), "(unset)");
    } else if (len <= 8) {
        snprintf(key, sizeof(key), "****");
    } else {
        snprintf(key, sizeof(key), "%.3s***%s", s_settings.api_key, s_settings.api_key + len - 4);
    }
    snprintf(buf, size, "enabled=%d key=%s asr=%s/%s tts=%s/%s voice=%s", s_settings.enabled ? 1 : 0, key,
             s_settings.asr_url[0] != '\0' ? s_settings.asr_url : "(llm)", s_settings.asr_model[0] != '\0'
                                                                           ? s_settings.asr_model
                                                                           : "(default)",
             s_settings.tts_url[0] != '\0' ? s_settings.tts_url : "(llm)",
             s_settings.tts_model[0] != '\0' ? s_settings.tts_model : "(default)",
             s_settings.tts_voice[0] != '\0' ? s_settings.tts_voice : "(default)");
    return ESP_OK;
}

/* Fills `url/model/key` for ASR: the voice fields when set, else the LLM
 * endpoint of the ESP-Claw LLM configuration (same key, path appended). */
esp_err_t voice_settings_asr_endpoint(char *url, size_t url_len, char *model, size_t model_len, char *key,
                                      size_t key_len)
{
    if (url == NULL || model == NULL || key == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *host = s_settings.asr_url;
    char derived[512];
    if (host[0] == '\0') {
        char llm_url[320];
        if (claw_adapter_llm_field("llm_base_url", llm_url, sizeof(llm_url)) != ESP_OK || llm_url[0] == '\0') {
            return ESP_ERR_NOT_FOUND;
        }
        snprintf(derived, sizeof(derived), "%s/audio/transcriptions", llm_url);
        host = derived;
    }
    snprintf(url, url_len, "%s", host);
    snprintf(model, model_len, "%s", s_settings.asr_model[0] != '\0' ? s_settings.asr_model : "whisper-1");
    if (s_settings.api_key[0] != '\0') {
        snprintf(key, key_len, "%s", s_settings.api_key);
    } else if (claw_adapter_llm_field("llm_api_key", key, key_len) != ESP_OK) {
        key[0] = '\0';
    }
    return ESP_OK;
}

esp_err_t voice_settings_tts_endpoint(char *url, size_t url_len, char *model, size_t model_len, char *voice,
                                      size_t voice_len, char *key, size_t key_len)
{
    if (url == NULL || model == NULL || voice == NULL || key == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *host = s_settings.tts_url;
    char derived[512];
    if (host[0] == '\0') {
        char llm_url[320];
        if (claw_adapter_llm_field("llm_base_url", llm_url, sizeof(llm_url)) != ESP_OK || llm_url[0] == '\0') {
            return ESP_ERR_NOT_FOUND;
        }
        snprintf(derived, sizeof(derived), "%s/audio/speech", llm_url);
        host = derived;
    }
    snprintf(url, url_len, "%s", host);
    snprintf(model, model_len, "%s", s_settings.tts_model[0] != '\0' ? s_settings.tts_model : "tts-1");
    snprintf(voice, voice_len, "%s", s_settings.tts_voice[0] != '\0' ? s_settings.tts_voice : "alloy");
    if (s_settings.api_key[0] != '\0') {
        snprintf(key, key_len, "%s", s_settings.api_key);
    } else if (claw_adapter_llm_field("llm_api_key", key, key_len) != ESP_OK) {
        key[0] = '\0';
    }
    return ESP_OK;
}

/* Console helper: set one setting and persist it (called from /voice). */
esp_err_t voice_capability_set_setting(const char *field, const char *value)
{
    esp_err_t err = voice_cfg_set_field(field, value);
    if (err == ESP_OK) {
        err = voice_settings_save();
    }
    return err;
}

esp_err_t voice_capability_save_settings(void)
{
    return voice_settings_save();
}

void voice_capability_set_enabled(bool enabled)
{
    s_settings.enabled = enabled;
    ESP_LOGI(TAG, "voice assistant %s", enabled ? "enabled" : "disabled");
}

bool voice_capability_enabled(void)
{
    return s_settings.enabled;
}

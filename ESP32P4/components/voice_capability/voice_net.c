/* Online ASR / TTS clients (PDF section 11: HTTP, timeout, error handling).
 *
 * Both are plain OpenAI-compatible REST calls, so any provider that speaks that
 * dialect works (SiliconFlow SenseVoice / CosyVoice, OpenAI whisper / tts-1, a
 * compatible gateway ...). The endpoint, model, voice and API key come from the
 * voice settings (ETS "Voice_*" parameters or the /voice console), falling back
 * to the ESP-Claw LLM endpoint when they are left empty.
 *
 *   ASR  POST <url>  multipart/form-data: file=<wav 16 kHz mono pcm16>, model=...
 *        -> 200 {"text": "..."}
 *   TTS  POST <url>  application/json: {"model":..,"input":..,"voice":..,
 *                     "response_format":"pcm"}
 *        -> 200 audio/L16 PCM16 mono 24 kHz (OpenAI "pcm" format) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"

#include "voice_internal.h"

static const char *TAG = "voice_net";

#define VOICE_HTTP_TIMEOUT_MS 30000
#define VOICE_HTTP_BUF        1024
/* TTS reply: at most ~30 s of 24 kHz mono PCM16 */
#define VOICE_TTS_MAX_BYTES   (30 * 24000 * 2)
#define VOICE_ASR_TEXT_MAX    VOICE_TEXT_MAX

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool overflow;
} http_sink_t;

static esp_err_t http_event_cb(esp_http_client_event_t *evt)
{
    http_sink_t *sink = (http_sink_t *)evt->user_data;
    if (evt->event_id == HTTP_EVENT_ON_DATA && sink != NULL && evt->data != NULL && evt->data_len > 0) {
        size_t len = (size_t)evt->data_len;
        if (sink->len + len <= sink->cap) {
            memcpy(sink->buf + sink->len, evt->data, len);
            sink->len += len;
        } else {
            sink->overflow = true;
        }
    }
    return ESP_OK;
}

/* JSON string with the escapes JSON needs; returns the length. */
static size_t json_escape(char *out, size_t cap, const char *in)
{
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p != '\0' && n + 7 < cap; p++) {
        switch (*p) {
        case '"':
            out[n++] = '\\';
            out[n++] = '"';
            break;
        case '\\':
            out[n++] = '\\';
            out[n++] = '\\';
            break;
        case '\n':
            out[n++] = '\\';
            out[n++] = 'n';
            break;
        case '\r':
            out[n++] = '\\';
            out[n++] = 'r';
            break;
        case '\t':
            out[n++] = '\\';
            out[n++] = 't';
            break;
        default:
            if (*p < 0x20) {
                n += (size_t)snprintf(out + n, cap - n, "\\u%04x", *p);
            } else {
                out[n++] = (char)*p;
            }
            break;
        }
    }
    out[n] = '\0';
    return n;
}

/* Extracts the "text" member of a {"text":"..."} JSON reply. */
static bool json_get_text(const char *json, char *out, size_t cap)
{
    const char *key = strstr(json, "\"text\"");
    if (key == NULL) {
        return false;
    }
    const char *p = strchr(key + 6, '"');
    if (p == NULL) {
        return false;
    }
    p++;
    size_t n = 0;
    while (*p != '\0' && *p != '"' && n + 1 < cap) {
        if (*p == '\\' && p[1] != '\0') {
            p++;
            switch (*p) {
            case 'n':
            case 'r':
            case 't':
                out[n++] = ' ';
                break;
            case 'u': {
                /* \uXXXX: keep ASCII/Chinese escapes out of scope - skip 4 hex digits */
                for (int i = 0; i < 4 && p[1] != '\0'; i++) {
                    p++;
                }
                break;
            }
            default:
                out[n++] = *p;
                break;
            }
        } else {
            out[n++] = *p;
        }
        p++;
    }
    out[n] = '\0';
    return n > 0;
}

/* Writes a RIFF/WAVE header for 16 kHz mono 16-bit PCM. */
static size_t wav_header(uint8_t *buf, size_t pcm_bytes)
{
    memcpy(buf, "RIFF", 4);
    uint32_t riff = (uint32_t)(36 + pcm_bytes);
    uint32_t fmt_size = 16;
    uint32_t rate = VOICE_SAMPLE_RATE;
    uint32_t byte_rate = VOICE_SAMPLE_RATE * 2;
    uint16_t fmt = 1, ch = 1, align = 2, bits = 16;
    uint32_t data = (uint32_t)pcm_bytes;
    memcpy(buf + 4, &riff, 4);
    memcpy(buf + 8, "WAVEfmt ", 8);
    memcpy(buf + 16, &fmt_size, 4);
    memcpy(buf + 20, &fmt, 2);
    memcpy(buf + 22, &ch, 2);
    memcpy(buf + 24, &rate, 4);
    memcpy(buf + 28, &byte_rate, 4);
    memcpy(buf + 32, &align, 2);
    memcpy(buf + 34, &bits, 2);
    memcpy(buf + 36, "data", 4);
    memcpy(buf + 40, &data, 4);
    return 44;
}

esp_err_t voice_asr_transcribe(const int16_t *pcm, size_t samples, char *text_out, size_t text_len)
{
    if (pcm == NULL || samples == 0 || text_out == NULL || text_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    text_out[0] = '\0';

    char url[VOICE_URL_MAX];
    char model[VOICE_MODEL_MAX];
    char key[VOICE_KEY_MAX];
    if (voice_settings_asr_endpoint(url, sizeof(url), model, sizeof(model), key, sizeof(key)) != ESP_OK) {
        ESP_LOGW(TAG, "ASR endpoint not configured (Voice_asr_url / llm_base_url empty)");
        return ESP_ERR_NOT_FOUND;
    }

    size_t pcm_bytes = samples * sizeof(int16_t);
    size_t total = 44 + pcm_bytes + 512;
    uint8_t *body = heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (body == NULL) {
        return ESP_ERR_NO_MEM;
    }
    size_t pos = 0;
    pos += (size_t)snprintf((char *)body + pos, total - pos,
                            "--v0boundary\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\n%s\r\n"
                            "--v0boundary\r\nContent-Disposition: form-data; name=\"file\"; "
                            "filename=\"speech.wav\"\r\nContent-Type: audio/wav\r\n\r\n",
                            model);
    pos += wav_header(body + pos, pcm_bytes);
    memcpy(body + pos, pcm, pcm_bytes);
    pos += pcm_bytes;
    pos += (size_t)snprintf((char *)body + pos, total - pos, "\r\n--v0boundary--\r\n");

    char *reply = heap_caps_malloc(VOICE_ASR_TEXT_MAX * 4, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (reply == NULL) {
        heap_caps_free(body);
        return ESP_ERR_NO_MEM;
    }
    http_sink_t sink = { .buf = reply, .len = 0, .cap = VOICE_ASR_TEXT_MAX * 4 - 1, .overflow = false };

    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = VOICE_HTTP_TIMEOUT_MS,
        .event_handler = http_event_cb,
        .user_data = &sink,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = VOICE_HTTP_BUF,
        .buffer_size_tx = 2048,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_err_t err = ESP_FAIL;
    if (client != NULL) {
        esp_http_client_set_header(client, "Content-Type", "multipart/form-data; boundary=v0boundary");
        if (key[0] != '\0') {
            char auth[VOICE_KEY_MAX + 16];
            snprintf(auth, sizeof(auth), "Bearer %s", key);
            esp_http_client_set_header(client, "Authorization", auth);
        }
        esp_http_client_set_post_field(client, (const char *)body, (int)pos);
        esp_err_t perr = esp_http_client_perform(client);
        int status = (perr == ESP_OK) ? esp_http_client_get_status_code(client) : 0;
        if (perr != ESP_OK) {
            ESP_LOGW(TAG, "ASR request failed: %s", esp_err_to_name(perr));
        } else if (status != 200) {
            reply[sink.len] = '\0';
            ESP_LOGW(TAG, "ASR endpoint %s answered HTTP %d: %.160s", url, status, reply);
            err = (status == 404) ? ESP_ERR_NOT_SUPPORTED : ESP_FAIL;
        } else if (sink.overflow) {
            ESP_LOGW(TAG, "ASR reply too long");
        } else {
            reply[sink.len] = '\0';
            if (json_get_text(reply, text_out, text_len)) {
                err = ESP_OK;
            } else {
                ESP_LOGW(TAG, "ASR reply without text: %.160s", reply);
            }
        }
        esp_http_client_cleanup(client);
    }
    heap_caps_free(reply);
    heap_caps_free(body);
    return err;
}

esp_err_t voice_tts_synthesize(const char *text, int16_t **pcm_out, size_t *samples_out, uint32_t *rate_out)
{
    if (text == NULL || text[0] == '\0' || pcm_out == NULL || samples_out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *pcm_out = NULL;
    *samples_out = 0;

    char url[VOICE_URL_MAX];
    char model[VOICE_MODEL_MAX];
    char voice[VOICE_VOICE_MAX];
    char key[VOICE_KEY_MAX];
    if (voice_settings_tts_endpoint(url, sizeof(url), model, sizeof(model), voice, sizeof(voice), key,
                                    sizeof(key)) != ESP_OK) {
        ESP_LOGW(TAG, "TTS endpoint not configured (Voice_tts_url / llm_base_url empty)");
        return ESP_ERR_NOT_FOUND;
    }

    char escaped[VOICE_TEXT_MAX * 2];
    json_escape(escaped, sizeof(escaped), text);
    char body[VOICE_TEXT_MAX * 2 + 256];
    snprintf(body, sizeof(body),
             "{\"model\":\"%s\",\"input\":\"%s\",\"voice\":\"%s\",\"response_format\":\"pcm\"}", model, escaped,
             voice);

    uint8_t *buf = heap_caps_malloc(VOICE_TTS_MAX_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        return ESP_ERR_NO_MEM;
    }
    http_sink_t sink = { .buf = (char *)buf, .len = 0, .cap = VOICE_TTS_MAX_BYTES, .overflow = false };
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = VOICE_HTTP_TIMEOUT_MS,
        .event_handler = http_event_cb,
        .user_data = &sink,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = VOICE_HTTP_BUF,
        .buffer_size_tx = 1024,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    esp_err_t err = ESP_FAIL;
    if (client != NULL) {
        esp_http_client_set_header(client, "Content-Type", "application/json");
        if (key[0] != '\0') {
            char auth[VOICE_KEY_MAX + 16];
            snprintf(auth, sizeof(auth), "Bearer %s", key);
            esp_http_client_set_header(client, "Authorization", auth);
        }
        esp_http_client_set_post_field(client, body, (int)strlen(body));
        esp_err_t perr = esp_http_client_perform(client);
        int status = (perr == ESP_OK) ? esp_http_client_get_status_code(client) : 0;
        if (perr != ESP_OK) {
            ESP_LOGW(TAG, "TTS request failed: %s", esp_err_to_name(perr));
        } else if (status != 200) {
            if (sink.len >= sink.cap) {
                sink.len = sink.cap - 1;
            }
            buf[sink.len] = '\0';
            ESP_LOGW(TAG, "TTS endpoint %s answered HTTP %d: %.160s", url, status, (const char *)buf);
            err = (status == 404) ? ESP_ERR_NOT_SUPPORTED : ESP_FAIL;
        } else if (sink.len < 320) {
            ESP_LOGW(TAG, "TTS reply too short (%u bytes)", (unsigned)sink.len);
        } else {
            /* OpenAI "pcm" is 24 kHz mono 16-bit little endian. */
            if (rate_out != NULL) {
                *rate_out = 24000;
            }
            *pcm_out = (int16_t *)buf;
            *samples_out = sink.len / sizeof(int16_t);
            err = ESP_OK;
        }
        esp_http_client_cleanup(client);
    }
    if (err != ESP_OK) {
        heap_caps_free(buf);
    }
    return err;
}

/* Voice capability: lifecycle + the voice turn (PDF section 9).
 *
 *   wake word (local)  ->  "小智小智"
 *   local command      ->  MultiNet phrase -> KNX tool (no network at all)
 *   free utterance     ->  online ASR -> Agent (claw_adapter_submit)
 *                      ->  Agent reply text -> online TTS -> audio_manager (16 kHz)
 *
 * Everything that touches the network or the agent runs in the "voice" worker
 * task: the AFE task only hands the captured utterance over (voice_on_utterance)
 * and is paused while the turn is in progress, so the microphone never hears the
 * panel's own reply. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "cJSON.h"

#include "audio_manager.h"
#include "claw_adapter.h"
#include "device_registry.h"
#include "knx_capability.h"
#include "voice_internal.h"

static claw_adapter_t *s_adapter;

static const char *TAG = "voice";

#define VOICE_WORKER_STACK 10240 /* PSRAM: HTTP (TLS) + TTS resampling */
#define VOICE_WORKER_PRIO  3
#define VOICE_QUEUE_LEN    4
#define VOICE_REPLY_MAX    512
#define VOICE_SPEAK_MAX    (VOICE_REPLY_MAX * 2)

typedef enum {
    VOICE_JOB_UTTERANCE = 0, /* captured PCM -> ASR -> agent */
    VOICE_JOB_SPEAK,         /* speak the text (agent reply or /voice say) */
} voice_job_type_t;

typedef struct {
    voice_job_type_t type;
    int16_t *pcm; /* VOICE_JOB_UTTERANCE (PSRAM, freed by the worker) */
    size_t samples;
    char text[VOICE_SPEAK_MAX];
} voice_job_t;

static QueueHandle_t s_queue;
static TaskHandle_t s_worker;
static volatile bool s_wait_reply; /* a voice turn was submitted to the agent */
static volatile bool s_starting;   /* the AFE startup task is running */

/* ---------------- TTS playback ---------------- */

/* Linear resampler from the TTS reply rate (24 kHz) to the 16 kHz voice path. */
static int16_t *resample_to_16k(const int16_t *in, size_t in_samples, uint32_t rate, size_t *out_samples)
{
    if (rate == VOICE_SAMPLE_RATE) {
        int16_t *copy = heap_caps_malloc(in_samples * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (copy != NULL) {
            memcpy(copy, in, in_samples * sizeof(int16_t));
            *out_samples = in_samples;
        }
        return copy;
    }
    size_t n = (size_t)((double)in_samples * VOICE_SAMPLE_RATE / (double)rate);
    if (n == 0) {
        return NULL;
    }
    int16_t *out = heap_caps_malloc(n * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (out == NULL) {
        return NULL;
    }
    double step = (double)rate / (double)VOICE_SAMPLE_RATE;
    for (size_t i = 0; i < n; i++) {
        double pos = (double)i * step;
        size_t idx = (size_t)pos;
        double frac = pos - (double)idx;
        int16_t a = in[idx < in_samples ? idx : in_samples - 1];
        int16_t b = in[(idx + 1) < in_samples ? idx + 1 : in_samples - 1];
        out[i] = (int16_t)((double)a * (1.0 - frac) + (double)b * frac);
    }
    *out_samples = n;
    return out;
}

/* Synthesizes `text` online and plays it through audio_manager (16 kHz). */
static esp_err_t speak_now(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (voice_afe_codec_released() || audio_manager_codec_busy()) {
        ESP_LOGW(TAG, "music / touch sound owns the codec: the reply is not spoken");
        return ESP_ERR_INVALID_STATE;
    }
    int16_t *pcm = NULL;
    size_t samples = 0;
    uint32_t rate = 0;
    /* The TTS request buffer of voice_net.c holds VOICE_TEXT_MAX characters. */
    char clipped[VOICE_TEXT_MAX];
    snprintf(clipped, sizeof(clipped), "%s", text);
    esp_err_t err = voice_tts_synthesize(clipped, &pcm, &samples, &rate);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "TTS unavailable (%s): the reply is shown in the log/console only", esp_err_to_name(err));
        return err;
    }
    size_t pcm16_samples = 0;
    int16_t *pcm16 = resample_to_16k(pcm, samples, rate != 0 ? rate : 24000, &pcm16_samples);
    heap_caps_free(pcm);
    if (pcm16 == NULL) {
        return ESP_ERR_NO_MEM;
    }

    bool opened_here = false;
    if (!audio_manager_voice_active()) {
        if (audio_manager_voice_open(VOICE_SAMPLE_RATE) != ESP_OK) {
            heap_caps_free(pcm16);
            return ESP_FAIL;
        }
        opened_here = true;
    }
    err = audio_manager_voice_play_open(VOICE_SAMPLE_RATE);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "speaking %d sample(s) (%.1f s) at %d Hz", (int)pcm16_samples,
                 (double)pcm16_samples / VOICE_SAMPLE_RATE, VOICE_SAMPLE_RATE);
        err = audio_manager_voice_play_write(pcm16, pcm16_samples * sizeof(int16_t), 1);
        audio_manager_voice_play_close();
    } else {
        ESP_LOGW(TAG, "voice playback open failed: %s", esp_err_to_name(err));
    }
    heap_caps_free(pcm16);
    if (opened_here) {
        audio_manager_voice_close();
    }
    return err;
}

/* ---------------- local fixed commands ---------------- */

static const dr_device_t *first_of_kind(uint32_t kind_mask)
{
    for (int i = 0; i < device_registry_device_count(); i++) {
        const dr_device_t *dev = device_registry_device_get(i);
        if (dev != NULL && (kind_mask & (1u << (unsigned)dev->kind)) != 0 && dev->writable_mask != 0) {
            return dev;
        }
    }
    return NULL;
}

/* Maps a local (MultiNet) phrase to a KNX tool call: this part needs no
 * network and no cloud (PDF 9: local wake word + fixed commands offline).
 * A phrase naming a device ("打开客厅灯") is resolved against the registry,
 * otherwise the first device of the keyword (灯 / 窗帘 / 空调 / 地暖) is used. */
void voice_on_local_command(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return;
    }
    ESP_LOGI(TAG, "local command: %s", text);

    bool is_close = strstr(text, "关") != NULL;

    const dr_device_t *named = NULL;
    int matches = 0;
    const dr_device_t *target = NULL;
    if (device_registry_resolve(text, &named, &matches) == DR_MATCH_OK && named != NULL) {
        target = named;
    } else if (strstr(text, "窗帘") != NULL) {
        target = first_of_kind(1u << DM_KIND_CURTAIN);
    } else if (strstr(text, "空调") != NULL || strstr(text, "地暖") != NULL) {
        target = first_of_kind((1u << DM_KIND_AIR_CONDITIONER) | (1u << DM_KIND_FLOOR_HEATING));
    } else if (strstr(text, "灯") != NULL) {
        target = first_of_kind((1u << DM_KIND_LIGHT) | (1u << DM_KIND_DIMMER) | (1u << DM_KIND_SOCKET));
    }
    if (target == NULL) {
        ESP_LOGW(TAG, "local command \"%s\" has no matching device in the registry", text);
        return;
    }

    const char *tool;
    char args[160];
    switch (target->kind) {
    case DM_KIND_CURTAIN:
        tool = is_close ? "knx.curtain.close" : "knx.curtain.open";
        snprintf(args, sizeof(args), "{\"device\":\"%s\"}", target->name);
        break;
    case DM_KIND_AIR_CONDITIONER:
    case DM_KIND_FLOOR_HEATING: {
        /* HVAC has no power object in the tool set: on = auto, off = "off"
         * (DPT 20.105) or "protection" (DPT 20.102). */
        const knx_device_info_t *info = device_registry_field_find(target->device_id, DM_FIELD_MODE);
        const dm_field_t *field = NULL;
        int field_id = dm_field_find(target->device_id, DM_FIELD_MODE);
        if (field_id >= 0) {
            field = dm_field_get((uint16_t)field_id);
        }
        bool hvac_control = field != NULL && field->dpt.main == 20 && field->dpt.sub == 105;
        if (info == NULL && field == NULL) {
            ESP_LOGW(TAG, "device \"%s\" has no HVAC mode object: local command skipped", target->name);
            return;
        }
        const char *mode = is_close ? (hvac_control ? "off" : "protection") : "auto";
        tool = "knx.climate.set_mode";
        snprintf(args, sizeof(args), "{\"device\":\"%s\",\"mode\":\"%s\"}", target->name, mode);
        break;
    }
    default:
        tool = is_close ? "knx.light.off" : "knx.light.on";
        snprintf(args, sizeof(args), "{\"device\":\"%s\"}", target->name);
        break;
    }

    cJSON *result = knx_capability_call(tool, args);
    if (result != NULL) {
        char *printed = cJSON_PrintUnformatted(result);
        ESP_LOGI(TAG, "local command executed: %s %s -> %.160s", tool, args, printed != NULL ? printed : "{}");
        if (printed != NULL) {
            cJSON_free(printed);
        }
        cJSON_Delete(result);
    }
}

/* ---------------- worker ---------------- */

static void worker_utterance(voice_job_t *job)
{
    char text[VOICE_TEXT_MAX];
    esp_err_t err = voice_asr_transcribe(job->pcm, job->samples, text, sizeof(text));
    heap_caps_free(job->pcm);
    job->pcm = NULL;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ASR failed: %s (utterance %.1f s dropped)", esp_err_to_name(err),
                 (double)job->samples / VOICE_SAMPLE_RATE);
        voice_afe_set_paused(false);
        return;
    }
    ESP_LOGI(TAG, "ASR: %s", text);
    voice_handle_text(text, true);
}

static void voice_worker(void *arg)
{
    (void)arg;
    voice_job_t *job = heap_caps_malloc(sizeof(voice_job_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (job == NULL) {
        s_worker = NULL;
        vTaskDelete(NULL);
        return;
    }
    for (;;) {
        if (xQueueReceive(s_queue, job, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        switch (job->type) {
        case VOICE_JOB_UTTERANCE:
            worker_utterance(job);
            break;
        case VOICE_JOB_SPEAK:
            speak_now(job->text);
            voice_afe_set_paused(false);
            break;
        default:
            break;
        }
    }
}

static esp_err_t post_job(const voice_job_t *job)
{
    if (s_queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xQueueSend(s_queue, job, pdMS_TO_TICKS(100)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

void voice_on_wake_word(void)
{
    ESP_LOGI(TAG, "wake word: listening (say the command or the request)");
}

void voice_on_utterance(const int16_t *pcm, size_t samples)
{
    if (pcm == NULL || samples == 0) {
        return;
    }
    voice_job_t job;
    memset(&job, 0, sizeof(job));
    job.type = VOICE_JOB_UTTERANCE;
    job.pcm = heap_caps_malloc(samples * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (job.pcm == NULL) {
        ESP_LOGW(TAG, "no PSRAM for the utterance");
        return;
    }
    memcpy(job.pcm, pcm, samples * sizeof(int16_t));
    job.samples = samples;
    voice_afe_set_paused(true);
    if (post_job(&job) != ESP_OK) {
        heap_caps_free(job.pcm);
        voice_afe_set_paused(false);
        ESP_LOGW(TAG, "voice worker busy: utterance dropped");
    }
}

/* Sends a text turn to the Agent. `from_voice` marks turns that came from the
 * microphone, so only those replies are spoken. */
esp_err_t voice_handle_text(const char *text, bool from_voice)
{
    if (s_adapter == NULL) {
        ESP_LOGW(TAG, "claw adapter not available");
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = claw_adapter_submit(s_adapter, text);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "submit failed: %s", esp_err_to_name(err));
        if (from_voice) {
            voice_afe_set_paused(false);
        }
        return err;
    }
    if (from_voice) {
        s_wait_reply = true;
    }
    ESP_LOGI(TAG, "submitted to the agent (%s): %s", from_voice ? "voice" : "text", text);
    return ESP_OK;
}

/* ---------------- PDF section 9 interface ---------------- */

static void voice_codec_yield_cb(void *user_data)
{
    (void)user_data;
    voice_afe_codec_yield();
}

esp_err_t voice_capability_init(void)
{
    voice_settings_load();
    /* Music and the wake word listener share the ES8389 codec: the player asks
     * the voice side to yield before it opens the codec. */
    audio_manager_set_codec_yield_cb(voice_codec_yield_cb, NULL);
    if (s_queue == NULL) {
        s_queue = xQueueCreateWithCaps(VOICE_QUEUE_LEN, sizeof(voice_job_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_queue == NULL) {
            ESP_LOGE(TAG, "out of PSRAM for the voice queue");
            return ESP_ERR_NO_MEM;
        }
    }
    if (s_worker == NULL) {
        if (xTaskCreateWithCaps(voice_worker, "voice", VOICE_WORKER_STACK, NULL, VOICE_WORKER_PRIO, &s_worker,
                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            s_worker = NULL;
            ESP_LOGE(TAG, "voice worker task not created");
            return ESP_ERR_NO_MEM;
        }
    }
    ESP_LOGI(TAG, "voice capability ready (enabled=%d)", s_settings.enabled ? 1 : 0);
    return ESP_OK;
}

/* Building the AFE + MultiNet pipeline takes a while (model load from flash),
 * so it runs in its own task and does not block the caller (console, boot). */
static void voice_start_task(void *arg)
{
    (void)arg;
    esp_err_t err = voice_afe_start();
    s_starting = false;
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "voice assistant started: say the wake word, or use the local commands offline");
    } else {
        ESP_LOGE(TAG, "voice assistant not started: %s", esp_err_to_name(err));
    }
    vTaskDelete(NULL);
}

esp_err_t voice_capability_start(void)
{
    if (!s_settings.enabled) {
        ESP_LOGI(TAG, "voice assistant disabled (ETS Voice_assistant_enable=0, /voice on to enable)");
        return ESP_ERR_INVALID_STATE;
    }
    if (voice_afe_running() || s_starting) {
        return ESP_OK;
    }
    s_starting = true;
    if (xTaskCreateWithCaps(voice_start_task, "voice_start", 6144, NULL, 3, NULL,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_starting = false;
        ESP_LOGE(TAG, "voice start task not created");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t voice_capability_stop(void)
{
    return voice_afe_stop();
}

esp_err_t voice_capability_submit_text(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGI(TAG, "voice text turn: %s", text);
    return voice_handle_text(text, false);
}

esp_err_t voice_capability_speak(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    bool was_paused = voice_afe_paused();
    voice_afe_set_paused(true);
    esp_err_t err = speak_now(text);
    if (!was_paused) {
        voice_afe_set_paused(false);
    }
    return err;
}

bool voice_capability_running(void)
{
    return voice_afe_running();
}

void voice_capability_on_agent_event(const claw_event_t *event)
{
    if (event == NULL) {
        return;
    }
    switch (event->type) {
    case CLAW_EVENT_TEXT:
        if (s_wait_reply && event->text != NULL && event->text[0] != '\0') {
            s_wait_reply = false;
            voice_job_t job;
            memset(&job, 0, sizeof(job));
            job.type = VOICE_JOB_SPEAK;
            snprintf(job.text, sizeof(job.text), "%s", event->text);
            ESP_LOGI(TAG, "agent reply for the voice turn (%u chars) -> TTS", (unsigned)strlen(job.text));
            if (post_job(&job) != ESP_OK) {
                voice_afe_set_paused(false);
            }
        }
        break;
    case CLAW_EVENT_TURN_END:
        if (s_wait_reply) {
            /* the turn ended without a text (error / interrupt) */
            s_wait_reply = false;
            voice_afe_set_paused(false);
        }
        break;
    case CLAW_EVENT_ERROR:
        if (s_wait_reply) {
            s_wait_reply = false;
            ESP_LOGW(TAG, "agent error in the voice turn: %s", event->text != NULL ? event->text : "?");
            voice_afe_set_paused(false);
        }
        break;
    default:
        break;
    }
}

/* Sets the claw adapter the voice turns are submitted to (claw_adapter_create
 * happens after voice_capability_init in app_main). */
void voice_capability_set_adapter(claw_adapter_t *adapter)
{
    s_adapter = adapter;
}

esp_err_t voice_capability_status(char *buf, size_t size)
{
    if (buf == NULL || size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    char summary[192];
    char level[96] = "";
    voice_settings_summary(summary, sizeof(summary));
    if (voice_afe_running()) {
        voice_afe_level_summary(level, sizeof(level));
    }
    snprintf(buf, size, "voice %s, afe %s%s, %s; %s", voice_afe_running() ? "running" : "stopped",
             voice_afe_awake() ? "awake" : "wake-word", voice_afe_paused() ? " (paused)" : "", summary, level);
    return ESP_OK;
}

/* Console test hooks ------------------------------------------------------- */

esp_err_t voice_capability_test_capture(uint32_t ms, int32_t *rms_out)
{
    if (!voice_afe_running()) {
        return ESP_ERR_INVALID_STATE;
    }
    return voice_afe_capture_level(ms, rms_out);
}

void voice_capability_local_command(const char *text)
{
    voice_on_local_command(text);
}

esp_err_t voice_capability_test_turn(const char *text)
{
    if (text == NULL || text[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGI(TAG, "voice turn test: %s", text);
    return voice_handle_text(text, true);
}

esp_err_t voice_capability_test_asr(char *text_out, size_t text_len)
{
    if (text_out == NULL || text_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    text_out[0] = '\0';
    int16_t *pcm = NULL;
    size_t samples = 0;
    esp_err_t err = voice_afe_record_utterance(3000, &pcm, &samples);
    if (err != ESP_OK) {
        return err;
    }
    err = voice_asr_transcribe(pcm, samples, text_out, text_len);
    heap_caps_free(pcm);
    return err;
}

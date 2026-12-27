/* ESP-SR pipeline of the voice capability (PDF section 9):
 *
 *   ES8389 ADC (dual mic) -> audio_manager_capture_read()
 *     -> AFE (NS + VAD + WakeNet10 "你好小智")   [afeed / afetch on one task]
 *     -> MultiNet7 Chinese fixed commands (offline, no cloud)
 *     -> utterance buffer -> voice_on_utterance() (online ASR, see voice_net.c)
 *
 * The wake word and the local commands work without any network: they are all
 * inside ESP-SR and the KNX tools. Only the free-form utterance needs the cloud
 * ASR. The audio peripherals stay with audio_manager; this file only reads the
 * 16 kHz stereo capture frames. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"

#include "audio_manager.h"
#include "device_registry.h"
#include "model_path.h"
#include "esp_afe_config.h"
#include "esp_afe_sr_iface.h"
#include "esp_afe_sr_models.h"
#include "esp_mn_iface.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "esp_wn_iface.h"

#include "voice_internal.h"

static const char *TAG = "voice_afe";

#define VOICE_TASK_STACK      10240 /* PSRAM stack: AFE + MultiNet run here */
/* Below the Agent, LVGL, ESP-Hosted (21/22) and the audio feeder: the AFE task
 * runs all day, so it must never keep the idle task from feeding the watchdog
 * (the Agent turn plus a higher-priority AFE task starved IDLE1 and tripped the
 * task watchdog during the Phase 4 test). */
#define VOICE_TASK_PRIO       2
#define VOICE_UTT_MAX_S       (12 * VOICE_SAMPLE_RATE) /* 12 s utterance */
#define VOICE_VAD_SILENCE_MS  800 /* silence that ends an utterance */
#define VOICE_AWAKE_MAX_MS    9000 /* give up when nothing is said */
#define VOICE_MIN_UTT_MS      300 /* shorter noise blips are dropped */
/* Wake word energy gate. WakeNet also fires on the noise floor (the log has
 * detections at -69 dBFS = pure room noise), so a detection is only accepted
 * when the microphone peak of the last ~0.5 s is clearly above the noise floor.
 * The first version used an absolute -45 dBFS threshold on the AFE
 * data_volume: that rejected real "你好小智" utterances too (measured -58.9 dBFS
 * at 12 dB PGA gain - the ES8389 ADC is just quiet), so the gate is relative to
 * the tracked noise floor now. */
#define VOICE_WAKE_SNR_FACTOR 4.0f /* peak must exceed the noise floor by 6 dB */
#define VOICE_WAKE_MIN_MS     120.0f /* absolute floor: rms 11 counts (-63 dBFS) */

/* Local fixed commands: recognised by MultiNet without any network (PDF 9:
 * "本地唤醒和固定命令不依赖云端"). A command is mapped to a KNX tool call on
 * the first device of the matching kind of the device registry.
 *
 * MultiNet6/7 Chinese takes the command as PINYIN (see the esp-sr "命令词"
 * documentation: "打开空调" must be given as "da kai kong tiao"), so `pinyin`
 * goes to esp_mn_commands_add() and `text` is what the handler matches on. */
typedef struct {
    int id;
    const char *pinyin; /* recognition unit of the Chinese MultiNet model */
    const char *text;   /* the same phrase in Chinese, passed to the handler */
} local_cmd_t;

static const local_cmd_t s_local_cmds[] = {
    { 1, "da kai deng", "打开灯" },
    { 2, "guan bi deng", "关闭灯" },
    { 3, "kai deng", "开灯" },
    { 4, "guan deng", "关灯" },
    { 5, "ba deng da kai", "把灯打开" },
    { 6, "ba deng guan diao", "把灯关掉" },
    { 7, "da kai chuang lian", "打开窗帘" },
    { 8, "guan bi chuang lian", "关闭窗帘" },
    { 9, "da kai kong tiao", "打开空调" },
    { 10, "guan bi kong tiao", "关闭空调" },
    { 11, "da kai di nuan", "打开地暖" },
    { 12, "guan bi di nuan", "关闭地暖" },
};

static srmodel_list_t *s_models;
/* The packed model image copied out of the "model" partition. The partition
 * sits above 16 MB (the 24-bit flash mmap window), so esp_srmodel_init() cannot
 * mmap it; the image is read into PSRAM once and srmodel_load() parses it in
 * place (the same layout as esp-sr's own "models from a RAM buffer" path). */
static void *s_models_image;
static const esp_afe_sr_iface_t *s_afe_handle;
static esp_afe_sr_data_t *s_afe;
static int s_feed_chunk;  /* samples per channel */
static int s_fetch_chunk; /* samples of the fetch frame */

static const esp_mn_iface_t *s_mn;
static model_iface_data_t *s_mn_model;
static int s_mn_chunk;
static int16_t *s_mn_buf;
static int s_mn_fill;

static TaskHandle_t s_task;
static volatile bool s_run;
static volatile bool s_paused;
static volatile bool s_codec_released; /* music owns the codec right now */
static volatile bool s_in_read;        /* the task is inside a capture read */
static volatile bool s_awake; /* woken: capture the utterance / local command */
static volatile int32_t s_mic_rms; /* rms of the left mic of the last chunk (counts) */
/* Microphone level tracking for the wake word gate: mean square of the left
 * mic of the last chunk (counts^2), a decaying peak and a slowly rising noise
 * floor. Updated once per feed chunk (64 ms). */
static volatile float s_mic_ms;
static float s_mic_peak_ms;
static float s_noise_ms;

/* Utterance captured between the wake word and the VAD silence. */
static int16_t *s_utt;
static size_t s_utt_len;
static uint32_t s_awake_ms;
static uint32_t s_silence_ms;
static bool s_vad_speech;

/* Input chunk buffer (stereo: L/R microphones) and the interleaved feed buffer. */
static int16_t *s_mic_buf;
static int16_t *s_feed_buf;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

/* Mean square of 16-bit samples -> dBFS (0 dBFS = full scale 32768). */
static double ms_to_dbfs(double ms)
{
    if (ms <= 0.0) {
        return -120.0;
    }
    return 10.0 * log10(ms / (32768.0 * 32768.0));
}

/* Feeds one capture chunk (64 ms) into the level tracker:
 *  - peak: follows a loud chunk at once, decays 1/8 per chunk (~0.9 s to -20 dB)
 *  - noise floor: follows a quieter chunk quickly, rises ~1.5 %/s otherwise,
 *    so a short utterance does not raise the reference it is compared with. */
static void mic_level_track(int32_t ms)
{
    float v = (float)ms;
    s_mic_ms = v;
    if (v > s_mic_peak_ms) {
        s_mic_peak_ms = v;
    } else {
        s_mic_peak_ms -= s_mic_peak_ms / 8.0f;
    }
    if (s_noise_ms <= 0.0f || v < s_noise_ms) {
        s_noise_ms = s_noise_ms <= 0.0f ? v : (s_noise_ms * 0.7f + v * 0.3f);
    } else {
        s_noise_ms += (v - s_noise_ms) * 0.0002f;
    }
}

/* The gate of the wake word: the recent peak must stand VOICE_WAKE_SNR_FACTOR
 * above the room noise floor (and above an absolute minimum). */
static bool wake_level_ok(double *peak_dbfs, double *noise_dbfs)
{
    double peak = s_mic_peak_ms > 0.0f ? (double)s_mic_peak_ms : 1.0;
    double noise = s_noise_ms > 0.0f ? (double)s_noise_ms : 1.0;
    if (peak_dbfs != NULL) {
        *peak_dbfs = ms_to_dbfs(peak);
    }
    if (noise_dbfs != NULL) {
        *noise_dbfs = ms_to_dbfs(noise);
    }
    if (peak < (double)VOICE_WAKE_MIN_MS) {
        return false;
    }
    return peak >= noise * (double)VOICE_WAKE_SNR_FACTOR;
}

/* The internal SRAM is the scarce resource of the panel (ESP-Hosted, LVGL and
 * the KNX stack live there), so every step of the voice start reports what is
 * left - the voice path must not starve the Wi-Fi/BT link of the co-processor. */
static void voice_heap_log(const char *stage)
{
    ESP_LOGI(TAG, "%s: internal %u B free (largest %u B), PSRAM %u B free", stage,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}

static void voice_task(void *arg);

static void mn_register_commands(void)
{
    if (s_mn == NULL || s_mn_model == NULL) {
        return;
    }
    esp_mn_commands_clear();
    int registered = 0;
    for (size_t i = 0; i < sizeof(s_local_cmds) / sizeof(s_local_cmds[0]); i++) {
        esp_err_t err = esp_mn_commands_add(s_local_cmds[i].id, s_local_cmds[i].pinyin);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "local command \"%s\" (%s) rejected by MultiNet (%s)", s_local_cmds[i].pinyin,
                     s_local_cmds[i].text, esp_err_to_name(err));
        } else {
            registered++;
        }
    }
    esp_mn_error_t *errors = esp_mn_commands_update();
    if (errors != NULL && errors->num > 0) {
        ESP_LOGW(TAG, "MultiNet rejected %d command phrase(s)", (int)errors->num);
    }
    ESP_LOGI(TAG, "local commands registered: %d of %d (offline, no cloud)", registered,
             (int)(sizeof(s_local_cmds) / sizeof(s_local_cmds[0])));
}

/* Maps the MultiNet result to one of the local commands: the command id is the
 * id used in mn_register_commands(), so the pinyin recognized string is only
 * logged (and used as a fallback when the id is unknown). */
static void handle_mn_result(void)
{
    esp_mn_results_t *res = s_mn->get_results(s_mn_model);
    if (res == NULL) {
        return;
    }
    int id = res->num > 0 ? res->command_id[0] : 0;
    ESP_LOGI(TAG, "MultiNet: \"%s\" (id %d, prob %.2f)", res->string, id, res->num > 0 ? res->prob[0] : 0.0f);
    for (size_t i = 0; i < sizeof(s_local_cmds) / sizeof(s_local_cmds[0]); i++) {
        if (s_local_cmds[i].id == id) {
            voice_on_local_command(s_local_cmds[i].text);
            return;
        }
    }
    ESP_LOGW(TAG, "MultiNet command id %d is not in the local command table", id);
}

/* Loads the ESP-SR model image from the "model" data partition into PSRAM and
 * parses it with srmodel_load() (see the comment at s_models_image: the
 * partition is above the 24-bit flash mmap window, esp_srmodel_init() fails on
 * it with "Address ... is out of range for 24bit flash mapping"). */
static srmodel_list_t *voice_models_load(void)
{
    const esp_partition_t *part =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "model");
    if (part == NULL || part->size == 0) {
        ESP_LOGE(TAG, "no \"model\" data partition in the partition table");
        return NULL;
    }
    if (s_models_image == NULL) {
        s_models_image = heap_caps_malloc(part->size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_models_image == NULL) {
            ESP_LOGE(TAG, "out of PSRAM for the %u KB model image", (unsigned)(part->size / 1024));
            return NULL;
        }
    }
    int64_t t0 = esp_timer_get_time();
    esp_err_t err = esp_partition_read(part, 0, s_models_image, part->size);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "reading the \"model\" partition failed: %s", esp_err_to_name(err));
        return NULL;
    }
    srmodel_list_t *models = srmodel_load(s_models_image);
    if (models == NULL || models->num <= 0) {
        ESP_LOGE(TAG, "the \"model\" partition holds no ESP-SR model");
        return NULL;
    }
    ESP_LOGI(TAG, "srmodels: %d model(s) read from the \"model\" partition into PSRAM in %d ms", models->num,
             (int)((esp_timer_get_time() - t0) / 1000));
    for (int i = 0; i < models->num; i++) {
        ESP_LOGI(TAG, "  model[%d] = %s", i, models->model_name[i] != NULL ? models->model_name[i] : "?");
    }
    return models;
}

esp_err_t voice_afe_start(void)
{
    if (s_run) {
        return ESP_OK;
    }
    if (s_models == NULL) {
        s_models = voice_models_load();
        if (s_models == NULL) {
            ESP_LOGE(TAG, "no ESP-SR model found in the \"model\" partition (flash the srmodels image)");
            return ESP_ERR_NOT_FOUND;
        }
    }
    voice_heap_log("models loaded");
    if (s_afe == NULL) {
        afe_config_t *cfg = afe_config_init("MM", s_models, AFE_TYPE_FD, AFE_MODE_LOW_COST);
        if (cfg == NULL) {
            ESP_LOGE(TAG, "afe_config_init failed (no WakeNet model in the model partition?)");
            return ESP_ERR_NOT_FOUND;
        }
        cfg->aec_init = false; /* no playback reference channel in the "MM" layout */
        cfg->ns_init = true;
        cfg->vad_init = true;
        cfg->wakenet_init = true;
        cfg->afe_mode = AFE_MODE_LOW_COST;
        cfg->afe_type = AFE_TYPE_FD;
        cfg->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
        /* DET_MODE_95 is WakeNet's "aggressive" operating point: it rejects far
         * more of the noise that otherwise triggers the wake word every few
         * seconds on a panel that sits in a living room all day. */
        cfg->wakenet_mode = DET_MODE_95;
        cfg = afe_config_check(cfg);
        s_afe_handle = esp_afe_handle_from_config(cfg);
        if (s_afe_handle == NULL) {
            ESP_LOGE(TAG, "no AFE pipeline for this config");
            afe_config_free(cfg);
            return ESP_FAIL;
        }
        s_afe = s_afe_handle->create_from_config(cfg);
        if (s_afe == NULL) {
            ESP_LOGE(TAG, "AFE create failed");
            afe_config_free(cfg);
            return ESP_FAIL;
        }
        s_feed_chunk = s_afe_handle->get_feed_chunksize(s_afe);
        s_fetch_chunk = s_afe_handle->get_fetch_chunksize(s_afe);
        ESP_LOGI(TAG, "AFE ready: %d Hz, feed %d samples/ch, fetch %d samples", s_afe_handle->get_samp_rate(s_afe),
                 s_feed_chunk, s_fetch_chunk);
        s_afe_handle->print_pipeline(s_afe);
        afe_config_free(cfg);
        voice_heap_log("AFE created");
    }
    if (s_mn == NULL) {
        char *mn_name = esp_srmodel_filter(s_models, ESP_MN_PREFIX, ESP_MN_CHINESE);
        if (mn_name != NULL) {
            s_mn = esp_mn_handle_from_name(mn_name);
            if (s_mn != NULL) {
                /* 3 s detection window: the local commands are short and the
                 * shorter window keeps the MultiNet buffers small. */
                s_mn_model = s_mn->create(mn_name, 3000);
            }
        }
        if (s_mn == NULL || s_mn_model == NULL) {
            ESP_LOGW(TAG, "no Chinese MultiNet model in the model partition: local commands disabled");
        } else {
            s_mn_chunk = s_mn->get_samp_chunksize(s_mn_model);
            s_mn_buf = heap_caps_calloc(1, (size_t)s_mn_chunk * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            s_mn_fill = 0;
            ESP_LOGI(TAG, "MultiNet ready: %s, %d samples per detect", mn_name, s_mn_chunk);
            voice_heap_log("MultiNet created");
            (void)esp_mn_commands_alloc(s_mn, s_mn_model);
            mn_register_commands();
        }
    }

    if (s_mic_buf == NULL) {
        /* 2 channels (L/R mics) per feed chunk */
        s_mic_buf = heap_caps_calloc(1, (size_t)s_feed_chunk * 2 * sizeof(int16_t),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_feed_buf = heap_caps_calloc(1, (size_t)s_feed_chunk * 2 * sizeof(int16_t),
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_utt == NULL) {
        s_utt = heap_caps_calloc(1, VOICE_UTT_MAX_S * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_mic_buf == NULL || s_feed_buf == NULL || s_utt == NULL) {
        ESP_LOGE(TAG, "out of PSRAM for the voice buffers");
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = audio_manager_voice_open(VOICE_SAMPLE_RATE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "audio_manager_voice_open failed: %s", esp_err_to_name(err));
        return err;
    }

    s_run = true;
    s_paused = false;
    s_codec_released = false;
    s_awake = false;
    s_mic_peak_ms = 0.0f; /* the noise floor is re-learned on the first chunk */
    s_noise_ms = 0.0f;
    if (xTaskCreateWithCaps(voice_task, "voice_afe", VOICE_TASK_STACK, NULL, VOICE_TASK_PRIO, &s_task,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_task = NULL;
        s_run = false;
        audio_manager_voice_close();
        ESP_LOGE(TAG, "voice task not created");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "voice capture started at %d Hz (wake word + local commands)", VOICE_SAMPLE_RATE);
    voice_heap_log("voice running");
    return ESP_OK;
}

static void voice_handle_fetch(afe_fetch_result_t *res, int64_t *last_ms)
{
    int64_t now = now_ms();
    int frame_ms = (int)((res->data != NULL && res->data_size > 0) ? (res->data_size / 2) * 1000 / VOICE_SAMPLE_RATE : 0);
    if (frame_ms <= 0) {
        frame_ms = 16;
    }

    if (res->wakeup_state == WAKENET_DETECTED) {
        /* Energy gate: WakeNet also fires on the room noise floor. Accept the
         * detection only when the microphone peak of the last ~0.5 s stands
         * clearly above the tracked noise floor (see VOICE_WAKE_SNR_FACTOR). */
        double peak_dbfs = 0.0, noise_dbfs = 0.0;
        bool level_ok = wake_level_ok(&peak_dbfs, &noise_dbfs);
        if (!level_ok) {
            ESP_LOGI(TAG, "wake word ignored: no speech (mic peak %.1f dBFS, noise %.1f dBFS, afe %.1f dBFS)",
                     peak_dbfs, noise_dbfs, (double)res->data_volume);
            *last_ms = now;
            return;
        }
        ESP_LOGI(TAG, "wake word detected (mic peak %.1f dBFS, noise %.1f dBFS, afe %.1f dBFS, state %d)",
                 peak_dbfs, noise_dbfs, (double)res->data_volume, (int)res->wakeup_state);
        voice_on_wake_word();
        s_awake = true;
        s_utt_len = 0;
        s_vad_speech = false;
        s_silence_ms = 0;
        s_awake_ms = 0;
        if (s_mn != NULL && s_mn_model != NULL) {
            s_mn->clean(s_mn_model);
            s_mn_fill = 0;
        }
        *last_ms = now;
        return;
    }

    if (!s_awake) {
        *last_ms = now;
        return;
    }

    s_awake_ms += (uint32_t)frame_ms;
    if (res->data != NULL && res->data_size > 0) {
        size_t samples = (size_t)res->data_size / sizeof(int16_t);
        if (s_utt_len + samples <= VOICE_UTT_MAX_S) {
            memcpy(s_utt + s_utt_len, res->data, samples * sizeof(int16_t));
            s_utt_len += samples;
        }
    }

    /* Local fixed commands: feed the enhanced audio to MultiNet7. */
    if (s_mn != NULL && s_mn_model != NULL && s_mn_buf != NULL && res->data != NULL && res->data_size > 0) {
        size_t samples = (size_t)res->data_size / sizeof(int16_t);
        size_t off = 0;
        while (off < samples) {
            size_t take = (size_t)(s_mn_chunk - s_mn_fill);
            if (take > samples - off) {
                take = samples - off;
            }
            memcpy(s_mn_buf + s_mn_fill, res->data + off, take * sizeof(int16_t));
            s_mn_fill += (int)take;
            off += take;
            if (s_mn_fill >= s_mn_chunk) {
                s_mn_fill = 0;
                esp_mn_state_t state = s_mn->detect(s_mn_model, s_mn_buf);
                if (state == ESP_MN_STATE_DETECTED) {
                    handle_mn_result();
                    s_awake = false; /* the local command consumed the turn */
                    *last_ms = now;
                    return;
                }
            }
        }
    }

    /* VAD: an utterance ends after VOICE_VAD_SILENCE_MS of silence. */
    if (res->vad_state == VAD_SPEECH) {
        s_vad_speech = true;
        s_silence_ms = 0;
    } else if (s_vad_speech) {
        s_silence_ms += (uint32_t)frame_ms;
    }

    bool silent_end = s_vad_speech && s_silence_ms >= VOICE_VAD_SILENCE_MS;
    bool timeout_end = s_awake_ms >= VOICE_AWAKE_MAX_MS;
    if (silent_end || timeout_end) {
        s_awake = false;
        size_t min_samples = (size_t)(VOICE_MIN_UTT_MS * VOICE_SAMPLE_RATE / 1000);
        if (s_vad_speech && s_utt_len > min_samples) {
            ESP_LOGI(TAG, "utterance captured: %.1f s (%s)", (double)s_utt_len / VOICE_SAMPLE_RATE,
                     silent_end ? "silence" : "timeout");
            voice_on_utterance(s_utt, s_utt_len);
        } else if (timeout_end) {
            ESP_LOGI(TAG, "woke up but nothing was said, back to the wake word");
        }
    }
    *last_ms = now;
}

static void voice_task(void *arg)
{
    (void)arg;
    int64_t last_ms = now_ms();
    /* One feed frame produces feed_chunk / fetch_chunk output frames: fetching
     * exactly that many keeps the AFE ringbuffer balanced and avoids the
     * "Ringbuffer of AFE is empty" warning of an empty poll. */
    int fetch_per_feed = (s_fetch_chunk > 0) ? (s_feed_chunk / s_fetch_chunk) : 1;
    if (fetch_per_feed < 1) {
        fetch_per_feed = 1;
    }
    while (s_run) {
        if (s_codec_released) {
            /* Music or a touch click took the codec over (the ES8389 has one
             * clock for ADC and DAC): reopen the voice session as soon as the
             * codec is free again. audio_manager_codec_busy() also covers the
             * moment between "the player decided to open" and "the player is
             * open" - without it the reopen stole the codec from the player. */
            if (audio_manager_codec_busy()) {
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            if (audio_manager_voice_open(VOICE_SAMPLE_RATE) == ESP_OK) {
                s_codec_released = false;
                if (s_afe_handle != NULL && s_afe != NULL) {
                    s_afe_handle->reset_buffer(s_afe);
                }
                s_awake = false;
                s_utt_len = 0;
                ESP_LOGI(TAG, "voice assistant back on the codec (wake word active)");
            }
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        if (s_paused) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        size_t want = (size_t)s_feed_chunk * 2 * sizeof(int16_t); /* 2 ch * 16 bit */
        size_t got = 0;
        s_in_read = true;
        esp_err_t err = audio_manager_capture_read(s_mic_buf, want, &got);
        s_in_read = false;
        if (err != ESP_OK || got == 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        /* Level of the left microphone of this chunk: mean square feeds the wake
         * word gate, rms is what /voice rec reports. */
        int16_t *mic = s_mic_buf;
        size_t frames = got / (2 * sizeof(int16_t));
        int64_t sum = 0;
        for (size_t i = 0; i < frames; i++) {
            int32_t s = mic[i * 2];
            sum += (int64_t)s * s;
        }
        int32_t ms = frames > 0 ? (int32_t)(sum / (int64_t)frames) : 0;
        s_mic_rms = (int32_t)sqrt((double)ms);
        mic_level_track(ms);

        /* The AFE feed takes the interleaved microphone channels (MM). */
        memcpy(s_feed_buf, s_mic_buf, frames * 2 * sizeof(int16_t));
        s_afe_handle->feed(s_afe, s_feed_buf);

        for (int i = 0; i < fetch_per_feed; i++) {
            afe_fetch_result_t *res = s_afe_handle->fetch_with_delay(s_afe, pdMS_TO_TICKS(300));
            if (res == NULL) {
                break;
            }
            voice_handle_fetch(res, &last_ms);
        }
        /* Let the idle task (and with it the watchdog and the UI) breathe even
         * when the network or the Agent keeps the other tasks busy. */
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    s_task = NULL;
    vTaskDelete(NULL);
}

esp_err_t voice_afe_stop(void)
{
    if (!s_run) {
        return ESP_OK;
    }
    s_run = false;
    for (int i = 0; i < 100 && s_task != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (!s_codec_released) {
        audio_manager_voice_close();
    }
    s_codec_released = false;
    s_awake = false;
    s_paused = false;
    ESP_LOGI(TAG, "voice capture stopped");
    return ESP_OK;
}

bool voice_afe_running(void)
{
    return s_run;
}

/* Hands the codec over to the music player: stops reading the I2S and closes
 * the 16 kHz voice session. The capture task reopens it by itself once the
 * player has released the codec (see the s_codec_released branch). */
void voice_afe_codec_yield(void)
{
    if (!s_run || s_codec_released) {
        return;
    }
    s_codec_released = true;
    for (int i = 0; i < 30 && s_in_read; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    audio_manager_voice_close();
    s_awake = false;
    s_utt_len = 0;
    ESP_LOGI(TAG, "codec handed over to the music player");
}

bool voice_afe_codec_released(void)
{
    return s_codec_released;
}

void voice_afe_set_paused(bool paused)
{
    if (paused == s_paused) {
        return;
    }
    s_paused = paused;
    if (!paused && s_afe_handle != NULL && s_afe != NULL) {
        s_afe_handle->reset_buffer(s_afe);
        s_awake = false;
        s_utt_len = 0;
    }
}

bool voice_afe_paused(void)
{
    return s_paused;
}

bool voice_afe_awake(void)
{
    return s_awake;
}

/* ---------------- diagnostics / console hooks ---------------- */

/* Current microphone level (dBFS): last chunk, the decaying peak the wake word
 * gate compares, and the tracked room noise floor. Shown by "/voice". */
void voice_afe_level_summary(char *buf, size_t size)
{
    if (buf == NULL || size == 0) {
        return;
    }
    snprintf(buf, size, "mic %.1f dBFS (peak %.1f, noise %.1f, gate %.1f)", ms_to_dbfs((double)s_mic_ms),
             ms_to_dbfs((double)s_mic_peak_ms), ms_to_dbfs((double)s_noise_ms),
             ms_to_dbfs((double)s_noise_ms * (double)VOICE_WAKE_SNR_FACTOR));
}

esp_err_t voice_afe_capture_level(uint32_t ms, int32_t *rms_out)
{
    if (rms_out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_run) {
        return ESP_ERR_INVALID_STATE;
    }
    if (ms < 20) {
        ms = 20;
    }
    /* Let the capture task measure a few chunks. */
    int64_t worst = 0;
    int64_t end = now_ms() + (int64_t)ms;
    while (now_ms() < end) {
        int32_t rms = s_mic_rms;
        if (rms > worst) {
            worst = rms;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    *rms_out = (int32_t)worst;
    return ESP_OK;
}

/* Records `ms` of raw microphone audio as 16 kHz mono PCM (both microphones
 * averaged). Used by the console to check the capture path / feed the ASR test
 * without speaking. The caller frees *pcm_out with heap_caps_free(). */
esp_err_t voice_afe_record_utterance(uint32_t ms, int16_t **pcm_out, size_t *samples_out)
{
    if (pcm_out == NULL || samples_out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *pcm_out = NULL;
    *samples_out = 0;
    if (!audio_manager_voice_active()) {
        return ESP_ERR_INVALID_STATE;
    }
    bool was_paused = s_paused;
    voice_afe_set_paused(true);
    vTaskDelay(pdMS_TO_TICKS(40)); /* let the AFE task stop reading the I2S */

    size_t frames_total = (size_t)ms * VOICE_SAMPLE_RATE / 1000;
    int16_t *out = heap_caps_malloc(frames_total * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int16_t *chunk = heap_caps_malloc(2048, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (out == NULL || chunk == NULL) {
        heap_caps_free(out);
        heap_caps_free(chunk);
        if (!was_paused) {
            voice_afe_set_paused(false);
        }
        return ESP_ERR_NO_MEM;
    }
    size_t done = 0;
    int64_t deadline = now_ms() + (int64_t)ms + 1000;
    while (done < frames_total && now_ms() < deadline) {
        size_t got = 0;
        if (audio_manager_capture_read(chunk, 2048, &got) != ESP_OK || got == 0) {
            break;
        }
        size_t frames = got / (2 * sizeof(int16_t));
        for (size_t i = 0; i < frames && done < frames_total; i++) {
            out[done++] = (int16_t)(((int32_t)chunk[i * 2] + (int32_t)chunk[i * 2 + 1]) / 2);
        }
    }
    heap_caps_free(chunk);
    if (!was_paused) {
        voice_afe_set_paused(false);
    }
    if (done == 0) {
        heap_caps_free(out);
        return ESP_FAIL;
    }
    *pcm_out = out;
    *samples_out = done;
    return ESP_OK;
}

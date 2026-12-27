#include <math.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "board_es8389.h"
#include "bt_audio.h"
#include "audio_manager.h"

static const char *TAG = "audio_manager";

/* Stored panel settings: the 静音 switch (the amplifier enable) and the music
 * volume, both kept across reboots like the other panel settings. */
#define AM_NVS_NS     "panel"
#define AM_NVS_MUTED  "amp_mute"
#define AM_NVS_VOLUME "music_vol"
/* Saving to flash disables the cache (PSRAM included), so the write runs in its
 * own tiny internal RAM task: the LVGL task (whose stack is in PSRAM) calls
 * audio_manager_set_muted() / audio_manager_set_volume() from the settings and
 * music card callbacks and must not touch the flash itself. */
#define AM_NVS_STACK  2048
#define AM_NVS_PRIO   3
#define AM_NOTIFY_SAVE BIT0
#define AM_SAVE_DELAY_MS 400 /* coalesce a slider drag into one write */

#define AM_BT_RATE         BT_AUDIO_STREAM_RATE /* the A2DP source runs at 44.1 kHz */
#define AM_BT_RING_BYTES   (64 * 1024)          /* ~370 ms of 44.1 kHz stereo */
#define AM_BT_RING_TRIGGER 512

/* The panel speaker is fed through that same PSRAM ring and a feeder task: the
 * MP3 pipeline only fills the ring and never waits for the codec, so a late SD
 * card read or a busy CPU cannot starve the I2S DMA (6 x 240 frames = 33 ms,
 * which the decoder used to feed directly). The feeder runs in PSRAM stack: it
 * only talks to I2S, no flash operation. */
#define AM_FEED_CHUNK     2048 /* 512 stereo frames, 11.6 ms at 44.1 kHz */
#define AM_FEED_PRIO      6    /* above the decoder task (5) */
#define AM_FEED_STACK     3072

/* Conversion buffers: an MP3 frame holds at most 1152 frames and upsampling
 * 8 kHz to 44.1 kHz expands that 5.5x, so 8192 stereo frames are plenty. */
#define AM_CONV_FRAMES 8192
#define AM_CH_MAX      2
/* A touch click stays on the codec this long after it was written, so the last
 * samples drain out of the I2S DMA before the voice listener reopens at 16 kHz. */
#define AM_TOUCH_TAIL_US 120000

/* Linear interpolation resampler (streaming, state kept between blocks). */
typedef struct {
    uint32_t in_rate;
    uint32_t out_rate;
    double step;             /* in_rate / out_rate */
    uint8_t ch;              /* channel count of the resampled stream */
    double pos;              /* next output position, 0 = first input frame */
    int16_t prev[AM_CH_MAX]; /* last input frame of the previous block */
} am_resampler_t;

static bool s_inited;
static bool s_open;
static uint32_t s_rate;
static uint8_t s_channels;
static audio_output_t s_output = AUDIO_OUTPUT_LOCAL;
static uint8_t s_volume = 70;
static bool s_muted;
static TaskHandle_t s_nvs_task; /* internal RAM stack */
static StreamBufferHandle_t s_ring;
static SemaphoreHandle_t s_lock;
static volatile bool s_abort_write;
static int16_t *s_conv; /* PSRAM: channel conversion output */
static int16_t *s_res;  /* PSRAM: resampler output */
static am_resampler_t s_resamp;
static bool s_local_active; /* codec opened for the current stream */
static bool s_voice_active; /* Phase 4 voice session holds the codec (16 kHz) */
static uint32_t s_voice_rate; /* sample rate of the open voice session */
static audio_manager_codec_yield_cb_t s_voice_yield_cb;
static void *s_voice_yield_user;
/* Someone else (the music stream or a touch click) owns / is taking the codec.
 * Set BEFORE the voice assistant is asked to yield, so the voice task cannot
 * grab the codec back in the window before the stream is open - that race made
 * the first MP3 play fail with "audio output open failed". */
static volatile bool s_codec_taken;
static volatile int64_t s_codec_free_at_us; /* click drain deadline, 0 = none */
static TaskHandle_t s_feed_task;
static int16_t *s_feed_buf;     /* PSRAM: the feeder's I2S chunk */
static volatile bool s_feed_on; /* feeder may write to the codec */

static void lock(void)
{
    if (s_lock != NULL) {
        xSemaphoreTakeRecursive(s_lock, portMAX_DELAY);
    }
}

static void unlock(void)
{
    if (s_lock != NULL) {
        xSemaphoreGiveRecursive(s_lock);
    }
}

/* ---------------- conversion helpers ---------------- */

/* Copies / converts `frames` frames of `in_ch` channels to `out_ch` channels. */
static void convert_channels(const int16_t *in, size_t frames, uint8_t in_ch, int16_t *out, uint8_t out_ch)
{
    if (in_ch == out_ch) {
        memcpy(out, in, frames * out_ch * sizeof(int16_t));
        return;
    }
    if (out_ch == 2) { /* mono -> stereo */
        for (size_t i = 0; i < frames; i++) {
            out[i * 2] = in[i];
            out[i * 2 + 1] = in[i];
        }
    } else { /* stereo -> mono */
        for (size_t i = 0; i < frames; i++) {
            out[i] = (int16_t)(((int32_t)in[i * 2] + (int32_t)in[i * 2 + 1]) / 2);
        }
    }
}

static void resampler_reset(uint32_t in_rate, uint32_t out_rate, uint8_t ch)
{
    memset(&s_resamp, 0, sizeof(s_resamp));
    s_resamp.in_rate = in_rate;
    s_resamp.out_rate = out_rate;
    s_resamp.step = (double)in_rate / (double)out_rate;
    s_resamp.ch = ch;
    s_resamp.pos = 0.0;
}

/* Resamples `frames` input frames of `ch` channels into `out` (capacity
 * `out_cap` frames); returns the number of output frames written. */
static size_t resample_block(const int16_t *in, size_t frames, int16_t *out, size_t out_cap)
{
    am_resampler_t *r = &s_resamp;
    if (frames == 0) {
        return 0;
    }
    size_t produced = 0;
    double q = r->pos;
    while (produced < out_cap && q + 1.0 <= (double)frames) {
        int i = (int)floor(q);
        double f = q - (double)i;
        const int16_t *a = (i < 0) ? r->prev : &in[(size_t)i * r->ch];
        const int16_t *b = &in[(size_t)(i + 1) * r->ch];
        for (uint8_t c = 0; c < r->ch; c++) {
            double v = (double)a[c] * (1.0 - f) + (double)b[c] * f;
            out[produced * r->ch + c] = (int16_t)lrint(v);
        }
        produced++;
        q += r->step;
    }
    memcpy(r->prev, &in[(frames - 1) * r->ch], (size_t)r->ch * sizeof(int16_t));
    r->pos = q - (double)frames;
    return produced;
}

/* ---------------- Bluetooth output ---------------- */

/* Pulled by the A2DP data callback (Bluetooth task): hands out the buffered
 * 44.1 kHz PCM with the software volume applied. Whatever cannot be delivered
 * stays empty, the caller pads it with silence. */
static int32_t bt_pcm_pull(uint8_t *buf, int32_t len)
{
    if (s_ring == NULL || s_output != AUDIO_OUTPUT_BT) {
        return 0;
    }
    size_t got = xStreamBufferReceive(s_ring, buf, (size_t)len, 0);
    if (got == 0) {
        return 0;
    }
    uint32_t vol = s_volume;
    if (vol == 0) {
        memset(buf, 0, got);
        return (int32_t)got;
    }
    if (vol < 100) {
        /* Same perceptual curve as the codec volume (board_es8389): linear in
         * dB over 30 dB, so the slider feels linear on both outputs. */
        float gain = board_es8389_volume_gain((uint8_t)vol);
        int16_t *samples = (int16_t *)buf;
        size_t count = got / sizeof(int16_t);
        for (size_t i = 0; i < count; i++) {
            samples[i] = (int16_t)lrintf((float)samples[i] * gain);
        }
    }
    return (int32_t)got;
}

/* ---------------- local (panel speaker) output ---------------- */

/* Hands `bytes` to the ring, blocking while it is full (the ring sets the pace
 * for the decoder). Returns false when the stream was aborted or the output
 * changed under us. */
static bool ring_push(audio_output_t out, const uint8_t *data, size_t bytes)
{
    size_t sent = 0;
    while (sent < bytes) {
        if (s_abort_write || s_output != out) {
            return false;
        }
        sent += xStreamBufferSend(s_ring, data + sent, bytes - sent, pdMS_TO_TICKS(20));
    }
    return true;
}

/* Drains the ring into the codec. The I2S write blocks once the DMA is full, so
 * this task paces itself; everything the decoder writes in the meantime stays
 * buffered in the ring. The receive is non-blocking and the lock is held across
 * it, so the xStreamBufferReset() in open/close/flush never races a blocked
 * receiver; a 1 ms poll after a chunk is far below the 11.6 ms one chunk holds. */
static void feed_task(void *arg)
{
    (void)arg;
    for (;;) {
        size_t got = 0;
        if (s_feed_on) {
            lock();
            if (s_feed_on && s_output == AUDIO_OUTPUT_LOCAL && s_local_active) {
                got = xStreamBufferReceive(s_ring, s_feed_buf, AM_FEED_CHUNK, 0);
                if (got > 0) {
                    board_es8389_write(s_feed_buf, got);
                }
            }
            unlock();
        }
        vTaskDelay(pdMS_TO_TICKS(got > 0 ? 1 : 8));
    }
}

/* ---------------- public API ---------------- */

static void load_settings(void)
{
    nvs_handle_t handle;
    if (nvs_open(AM_NVS_NS, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    uint8_t v = 0;
    if (nvs_get_u8(handle, AM_NVS_MUTED, &v) == ESP_OK) {
        s_muted = v != 0;
    }
    if (nvs_get_u8(handle, AM_NVS_VOLUME, &v) == ESP_OK && v <= 100) {
        s_volume = v;
    }
    nvs_close(handle);
}

/* Persists both settings; runs in its own internal RAM task (see AM_NVS_STACK). */
static void nvs_task(void *arg)
{
    (void)arg;
    for (;;) {
        xTaskNotifyWait(0, AM_NOTIFY_SAVE, NULL, portMAX_DELAY);
        vTaskDelay(pdMS_TO_TICKS(AM_SAVE_DELAY_MS));
        xTaskNotifyWait(0, AM_NOTIFY_SAVE, NULL, 0); /* changes during the delay */
        nvs_handle_t handle;
        if (nvs_open(AM_NVS_NS, NVS_READWRITE, &handle) != ESP_OK) {
            continue;
        }
        nvs_set_u8(handle, AM_NVS_MUTED, s_muted ? 1 : 0);
        nvs_set_u8(handle, AM_NVS_VOLUME, s_volume);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

static void save_async(void)
{
    if (s_nvs_task != NULL) {
        xTaskNotify(s_nvs_task, AM_NOTIFY_SAVE, eSetBits);
    }
}

esp_err_t audio_manager_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateRecursiveMutex();
    s_conv = heap_caps_malloc(AM_CONV_FRAMES * AM_CH_MAX * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_res = heap_caps_malloc(AM_CONV_FRAMES * AM_CH_MAX * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_ring = xStreamBufferCreateWithCaps(AM_BT_RING_BYTES, AM_BT_RING_TRIGGER, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_feed_buf = heap_caps_malloc(AM_FEED_CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_lock == NULL || s_conv == NULL || s_res == NULL || s_ring == NULL || s_feed_buf == NULL) {
        ESP_LOGE(TAG, "out of memory (lock=%p conv=%p res=%p ring=%p feed=%p)", s_lock, s_conv, s_res, s_ring,
                 s_feed_buf);
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreateWithCaps(feed_task, "audio_feed", AM_FEED_STACK, NULL, AM_FEED_PRIO, &s_feed_task,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_feed_task = NULL;
        ESP_LOGE(TAG, "feeder task not created: the panel speaker cannot be driven");
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = board_es8389_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "local codec not available: %s", esp_err_to_name(err));
    }
    load_settings();
    board_es8389_set_volume(s_volume);
    board_es8389_set_amp_enabled(!s_muted);
    if (xTaskCreate(nvs_task, "audio_nvs", AM_NVS_STACK, NULL, AM_NVS_PRIO, &s_nvs_task) != pdPASS) {
        s_nvs_task = NULL;
        ESP_LOGW(TAG, "NVS task not created: the mute switch and volume will not persist");
    }
    s_inited = true;
    ESP_LOGI(TAG, "ready: local %s, PSRAM buffers (convert 2 x %u KB, BT ring %u KB), volume %u%%, %s",
             err == ESP_OK ? "ES8389" : "unavailable", (unsigned)(AM_CONV_FRAMES * AM_CH_MAX * 2 / 1024),
             (unsigned)(AM_BT_RING_BYTES / 1024), (unsigned)s_volume, s_muted ? "muted (TC8002D off)" : "amplifier on");
    return ESP_OK;
}

void audio_manager_set_muted(bool muted)
{
    if (s_muted == muted) {
        return;
    }
    s_muted = muted;
    board_es8389_set_amp_enabled(!muted);
    ESP_LOGI(TAG, "静音 %s: TC8002D %s", muted ? "on" : "off", muted ? "disabled" : "enabled");
    save_async();
}

bool audio_manager_muted(void)
{
    return s_muted;
}

bool audio_manager_bt_available(void)
{
    return bt_audio_connected() || bt_audio_streaming();
}

const char *audio_manager_output_name(audio_output_t output)
{
    return (output == AUDIO_OUTPUT_BT) ? "蓝牙音箱" : "本机扬声器";
}

audio_output_t audio_manager_output(void)
{
    return s_output;
}

/* Hands the local codec to a non-voice user (the music stream or a touch click).
 * The reservation is taken BEFORE the voice assistant is asked to yield: the
 * voice task polls every 100 ms for a free codec, and without the reservation it
 * could reopen its 16 kHz session between the yield and board_es8389_open() of
 * this very caller (the first MP3 play then failed with "audio output open
 * failed"). */
static bool codec_take_over(const char *who)
{
    s_codec_taken = true;
    s_codec_free_at_us = 0;
    if (s_voice_active && s_voice_yield_cb != NULL) {
        ESP_LOGI(TAG, "%s takes the codec over from the voice assistant", who);
        s_voice_yield_cb(s_voice_yield_user);
    }
    if (s_voice_active) {
        ESP_LOGW(TAG, "%s refused: the voice assistant still holds the codec", who);
        s_codec_taken = false;
        return false;
    }
    return true;
}

/* The non-voice user is done with the codec: the voice listener may come back. */
static void codec_give_back(void)
{
    s_codec_taken = false;
    s_codec_free_at_us = 0;
}

esp_err_t audio_manager_set_output(audio_output_t output)
{
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    if (output == AUDIO_OUTPUT_BT && !audio_manager_bt_available()) {
        return ESP_ERR_INVALID_STATE;
    }
    lock();
    if (s_output == output) {
        unlock();
        return ESP_OK;
    }
    ESP_LOGI(TAG, "output -> %s", audio_manager_output_name(output));
    /* Stop the path that was active. */
    if (s_output == AUDIO_OUTPUT_BT) {
        s_abort_write = true;
        bt_audio_set_pcm_source(NULL);
        xStreamBufferReset(s_ring);
    } else {
        s_feed_on = false;
        if (s_local_active) {
            board_es8389_close();
            s_local_active = false;
        }
        xStreamBufferReset(s_ring);
    }
    s_output = output;
    /* Start the new path for the stream that is open, if any. */
    if (s_open) {
        if (s_output == AUDIO_OUTPUT_LOCAL) {
            xStreamBufferReset(s_ring);
            /* Switching to the panel speaker needs the codec back from the
             * voice listener (ES8389 has one clock for ADC and DAC). */
            unlock();
            bool took = codec_take_over("music");
            lock();
            if (took && board_es8389_open(s_rate) == ESP_OK) {
                s_local_active = true;
                s_feed_on = true;
            } else {
                codec_give_back();
                s_local_active = false;
                s_feed_on = false;
            }
        } else {
            xStreamBufferReset(s_ring);
            resampler_reset(s_rate, AM_BT_RATE, bt_audio_stream_channels());
            bt_audio_set_pcm_source(bt_pcm_pull);
            codec_give_back(); /* the panel codec is free again */
        }
        s_abort_write = false;
    }
    unlock();
    return ESP_OK;
}

void audio_manager_set_volume(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    if (s_volume == percent) {
        return;
    }
    s_volume = percent;
    board_es8389_set_volume(percent);
    save_async();
}

uint8_t audio_manager_volume(void)
{
    return s_volume;
}

esp_err_t audio_manager_open(uint32_t sample_rate, uint8_t channels)
{
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    if (sample_rate == 0 || (channels != 1 && channels != 2)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_output == AUDIO_OUTPUT_BT && !audio_manager_bt_available()) {
        ESP_LOGW(TAG, "Bluetooth speaker gone, falling back to the panel speaker");
        s_output = AUDIO_OUTPUT_LOCAL;
    }
    if (s_output == AUDIO_OUTPUT_LOCAL && !codec_take_over("music")) {
        return ESP_ERR_INVALID_STATE;
    }
    lock();
    if (s_open) {
        audio_manager_close();
    }
    s_rate = sample_rate;
    s_channels = channels;
    s_abort_write = false;
    if (s_output == AUDIO_OUTPUT_LOCAL) {
        xStreamBufferReset(s_ring);
        esp_err_t err = board_es8389_open(sample_rate);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "codec open failed: %s", esp_err_to_name(err));
            s_codec_taken = false;
            unlock();
            return err;
        }
        s_local_active = true;
        s_feed_on = true;
    } else {
        xStreamBufferReset(s_ring);
        resampler_reset(sample_rate, AM_BT_RATE, bt_audio_stream_channels());
        bt_audio_set_pcm_source(bt_pcm_pull);
        s_local_active = false;
        s_feed_on = false;
    }
    s_open = true;
    unlock();
    ESP_LOGI(TAG, "stream open: %u Hz, %u ch -> %s", (unsigned)sample_rate, (unsigned)channels,
             audio_manager_output_name(s_output));
    return ESP_OK;
}

void audio_manager_close(void)
{
    if (!s_open) {
        return;
    }
    lock();
    s_abort_write = true;
    if (s_output == AUDIO_OUTPUT_BT) {
        bt_audio_set_pcm_source(NULL);
        xStreamBufferReset(s_ring);
    } else {
        s_feed_on = false;
        if (s_local_active) {
            board_es8389_close();
            s_local_active = false;
        }
        xStreamBufferReset(s_ring);
    }
    s_open = false;
    /* The codec is free again: the voice listener reopens its session. */
    codec_give_back();
    unlock();
}

bool audio_manager_is_open(void)
{
    return s_open;
}

void audio_manager_flush(void)
{
    if (!s_open) {
        return;
    }
    if (s_output == AUDIO_OUTPUT_BT) {
        s_abort_write = true;
        xStreamBufferReset(s_ring);
    } else {
        /* Drop what is buffered (seek) but keep the codec and the feeder. */
        lock();
        xStreamBufferReset(s_ring);
        unlock();
    }
}

esp_err_t audio_manager_write(const void *pcm, size_t len)
{
    if (!s_open || pcm == NULL || len == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    const int16_t *in = (const int16_t *)pcm;
    size_t frames = len / sizeof(int16_t) / s_channels;
    if (frames == 0) {
        return ESP_OK;
    }

    if (s_output == AUDIO_OUTPUT_LOCAL) {
        if (!s_local_active) {
            return ESP_ERR_INVALID_STATE;
        }
        /* The ES8389 plays 16-bit stereo at the stream's sample rate. */
        int16_t *out = (int16_t *)in;
        if (s_channels == 1) {
            if (frames > AM_CONV_FRAMES) {
                frames = AM_CONV_FRAMES;
            }
            convert_channels(in, frames, 1, s_conv, 2);
            out = s_conv;
        }
        return ring_push(AUDIO_OUTPUT_LOCAL, (const uint8_t *)out, frames * 2 * sizeof(int16_t))
                   ? ESP_OK
                   : ESP_ERR_INVALID_STATE;
    }

    /* Bluetooth: 44.1 kHz at the channel count of the negotiated A2DP stream. */
    uint8_t bt_ch = bt_audio_stream_channels();
    if (bt_ch != 1 && bt_ch != 2) {
        bt_ch = 2;
    }
    if (frames > AM_CONV_FRAMES) {
        frames = AM_CONV_FRAMES;
    }
    const int16_t *conv_in = in;
    if (s_channels != bt_ch) {
        convert_channels(in, frames, s_channels, s_conv, bt_ch);
        conv_in = s_conv;
    }
    int16_t *out = (int16_t *)conv_in;
    size_t out_frames = frames;
    if (s_rate != AM_BT_RATE) {
        if (s_resamp.ch != bt_ch || s_resamp.in_rate != s_rate) {
            resampler_reset(s_rate, AM_BT_RATE, bt_ch);
        }
        out_frames = resample_block(conv_in, frames, s_res, AM_CONV_FRAMES);
        out = s_res;
    }
    size_t bytes = out_frames * bt_ch * sizeof(int16_t);
    return ring_push(AUDIO_OUTPUT_BT, (const uint8_t *)out, bytes) ? ESP_OK : ESP_ERR_INVALID_STATE;
}

/* ---------------- Phase 4 voice ---------------- */

esp_err_t audio_manager_voice_open(uint32_t sample_rate)
{
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    if (sample_rate == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    /* The music stream or a touch click owns the codec right now: do not take it
     * back (the voice task retries until audio_manager_codec_busy() is false). */
    if (s_codec_taken || (s_open && s_output == AUDIO_OUTPUT_LOCAL)) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_open) {
        audio_manager_close();
    }
    lock();
    s_feed_on = false; /* the voice path talks to the codec itself (blocking) */
    s_local_active = false;
    esp_err_t err = board_es8389_voice_open(sample_rate);
    if (err == ESP_OK) {
        s_voice_active = true;
        s_voice_rate = sample_rate;
    }
    unlock();
    return err;
}

void audio_manager_voice_close(void)
{
    if (!s_voice_active) {
        return;
    }
    lock();
    s_voice_active = false;
    board_es8389_voice_close();
    unlock();
}

bool audio_manager_voice_active(void)
{
    return s_voice_active;
}

void audio_manager_set_codec_yield_cb(audio_manager_codec_yield_cb_t cb, void *user_data)
{
    s_voice_yield_cb = cb;
    s_voice_yield_user = user_data;
}

bool audio_manager_codec_busy(void)
{
    if (s_open && s_output == AUDIO_OUTPUT_LOCAL) {
        return true; /* the music stream holds the codec */
    }
    if (!s_codec_taken) {
        return false;
    }
    /* A finished touch click keeps the codec for a moment so its last samples
     * can drain out of the I2S DMA before the voice listener reopens at 16 kHz. */
    int64_t until = s_codec_free_at_us;
    if (until != 0 && esp_timer_get_time() >= until) {
        s_codec_taken = false;
        s_codec_free_at_us = 0;
        return false;
    }
    return true;
}

esp_err_t audio_manager_touch_open(uint32_t sample_rate, uint8_t volume_percent)
{
    if (!s_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    if (sample_rate == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_open && s_output == AUDIO_OUTPUT_LOCAL) {
        return ESP_ERR_INVALID_STATE; /* the music stream owns the codec */
    }
    if (!codec_take_over("touch sound")) {
        return ESP_ERR_INVALID_STATE;
    }
    lock();
    esp_err_t err = board_es8389_touch_open(sample_rate, volume_percent);
    unlock();
    if (err != ESP_OK) {
        codec_give_back();
    }
    return err;
}

esp_err_t audio_manager_touch_write(const void *pcm, size_t len)
{
    if (pcm == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    esp_err_t err = board_es8389_touch_write(pcm, len);
    unlock();
    if (err == ESP_OK) {
        /* The click is in the I2S DMA now: give it AM_TOUCH_TAIL_US to play out
         * before the voice listener takes the codec back. */
        s_codec_free_at_us = esp_timer_get_time() + AM_TOUCH_TAIL_US;
    } else {
        codec_give_back();
    }
    return err;
}

esp_err_t audio_manager_capture_read(void *pcm, size_t len, size_t *out_len)
{
    if (!s_voice_active) {
        return ESP_ERR_INVALID_STATE;
    }
    return board_es8389_voice_read(pcm, len, out_len);
}

esp_err_t audio_manager_voice_play_open(uint32_t sample_rate)
{
    if (!s_voice_active) {
        return ESP_ERR_INVALID_STATE;
    }
    lock();
    esp_err_t err = board_es8389_play_open(sample_rate);
    unlock();
    return err;
}

esp_err_t audio_manager_voice_play_write(const void *pcm, size_t len, uint8_t channels)
{
    if (!s_voice_active || pcm == NULL || len == 0 || (channels != 1 && channels != 2)) {
        return ESP_ERR_INVALID_ARG;
    }
    const int16_t *in = (const int16_t *)pcm;
    size_t frames = len / sizeof(int16_t) / channels;
    esp_err_t err = ESP_OK;
    while (frames > 0) {
        size_t chunk = (frames > AM_CONV_FRAMES) ? AM_CONV_FRAMES : frames;
        const void *out = in;
        size_t out_bytes;
        if (channels == 1) {
            convert_channels(in, chunk, 1, s_conv, 2);
            out = s_conv;
            out_bytes = chunk * 2 * sizeof(int16_t);
        } else {
            out_bytes = chunk * 2 * sizeof(int16_t);
        }
        err = board_es8389_write(out, out_bytes);
        if (err != ESP_OK) {
            break;
        }
        in += chunk * channels;
        frames -= chunk;
    }
    return err;
}

void audio_manager_voice_play_close(void)
{
    if (!s_voice_active) {
        return;
    }
    lock();
    board_es8389_voice_close(); /* DAC off, amplifier off */
    if (s_voice_rate != 0) {
        (void)board_es8389_voice_open(s_voice_rate); /* back to listening */
    }
    unlock();
}

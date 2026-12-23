#include <math.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs.h"
#include "board_es8389.h"
#include "font_storage.h"
#include "touch_sound.h"

static const char *TAG = "touch_sound";

#define NVS_NS        "panel"
#define NVS_KEY_ON    "touch_snd"
#define NVS_KEY_VOL   "touch_vol"
/* The click is played from a PSRAM stacked task (it never touches the flash);
 * the NVS write needs an internal RAM stack (the flash cache - and with it
 * PSRAM - is disabled while NVS writes), so it has its own tiny task. */
#define SOUND_STACK   (4 * 1024) /* PSRAM */
#define NVS_STACK     2560       /* internal RAM */
#define TASK_PRIO     4
#define MIN_GAP_MS    80 /* ignore retriggers while a click is still sounding */
/* The codec and the TC8002D amplifier stay on this long after the last click:
 * keying the amplifier for every single click is what made the panel pop. The
 * amplifier is off again as soon as the finger rests. */
#define IDLE_CLOSE_MS 500

#define NOTIFY_PLAY   BIT0
#define NOTIFY_SAVE   BIT1
#define NOTIFY_IDLE   BIT2

/* Touch sound file: bundled in the internal resource image ("/littlefs/...")
 * and kept on the W25Q128 volume at "/audio/touch_click.wav", like the
 * Bluetooth tone (see components/bt_audio/tone.c). */
#define CLICK_SOURCE_PATH   "/littlefs/audio/touch_click.wav"
#define CLICK_W25Q128_PATH  "/audio/touch_click.wav"
#define CLICK_PCM_MAX       (256 * 1024) /* the file is 17 KB */
#define CLICK_RATE          44100

typedef struct {
    int16_t *pcm; /* interleaved 16-bit stereo samples (PSRAM) */
    size_t bytes;
    uint32_t rate;
} click_sample_t;

static TaskHandle_t s_task;     /* sound task (PSRAM stack) */
static TaskHandle_t s_nvs_task; /* NVS writer (internal RAM stack) */
static volatile bool s_enabled = true;
static volatile uint8_t s_volume = 60;
static volatile TickType_t s_last_play;
static bool s_inited;
static click_sample_t s_sample;

/* ---------------- file access ---------------- */

static uint8_t *psram_alloc(size_t len)
{
    uint8_t *p = heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = malloc(len);
    }
    return p;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint8_t *load_internal(size_t *len_out)
{
    FILE *f = fopen(CLICK_SOURCE_PATH, "rb");
    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long size = ftell(f);
    if (size <= 0 || size > CLICK_PCM_MAX) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    uint8_t *buf = psram_alloc((size_t)size);
    if (buf != NULL && fread(buf, 1, (size_t)size, f) != (size_t)size) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    if (buf != NULL) {
        *len_out = (size_t)size;
    }
    return buf;
}

static uint8_t *load_w25q128(size_t *len_out)
{
    if (!font_storage_is_ready()) {
        return NULL;
    }
    font_storage_file_t *f = font_storage_open(CLICK_W25Q128_PATH);
    if (f == NULL) {
        return NULL;
    }
    size_t size = font_storage_size(f);
    if (size == 0 || size > CLICK_PCM_MAX) {
        font_storage_close(f);
        return NULL;
    }
    uint8_t *buf = psram_alloc(size);
    size_t done = 0;
    while (buf != NULL && done < size) {
        size_t n = font_storage_read(f, buf + done, size - done);
        if (n == 0) {
            break;
        }
        done += n;
    }
    font_storage_close(f);
    if (buf == NULL || done != size) {
        free(buf);
        return NULL;
    }
    *len_out = size;
    return buf;
}

/* Keeps the W25Q128 copy in sync with the bundled file (same idea as the
 * Bluetooth tone): a missing or different-sized file is (re)written. */
static void provision_to_w25q128(const uint8_t *data, size_t len)
{
    if (!font_storage_is_ready() || data == NULL || len == 0) {
        return;
    }
    font_storage_file_t *f = font_storage_open(CLICK_W25Q128_PATH);
    if (f != NULL) {
        size_t size = font_storage_size(f);
        font_storage_close(f);
        if (size == len) {
            return; /* same size: assume current */
        }
    }
    esp_err_t err = font_storage_write_file(CLICK_W25Q128_PATH, data, len);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "touch sound written to the W25Q128: %s (%u bytes)", CLICK_W25Q128_PATH, (unsigned)len);
    } else {
        ESP_LOGW(TAG, "cannot write %s to the W25Q128: %s", CLICK_W25Q128_PATH, esp_err_to_name(err));
    }
}

/* ---------------- WAV parsing ---------------- */

/* Turns the WAV bytes into interleaved stereo 16-bit PCM at CLICK_RATE.
 * Accepts PCM 16-bit mono (duplicated) or stereo at 44.1 kHz. */
static bool parse_wav(const uint8_t *buf, size_t len, click_sample_t *out)
{
    out->pcm = NULL;
    out->bytes = 0;
    out->rate = CLICK_RATE;
    if (len < 44 || memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) {
        ESP_LOGW(TAG, "touch sound is not a RIFF/WAVE file");
        return false;
    }
    bool have_fmt = false;
    uint16_t ch = 0;
    uint32_t rate = 0;
    uint16_t bits = 0;
    uint16_t fmt = 0;
    size_t pos = 12;
    while (pos + 8 <= len) {
        const uint8_t *id = buf + pos;
        uint32_t size = le32(buf + pos + 4);
        size_t body = pos + 8;
        if (memcmp(id, "fmt ", 4) == 0 && body + 16 <= len) {
            fmt = le16(buf + body);
            ch = le16(buf + body + 2);
            rate = le32(buf + body + 4);
            bits = le16(buf + body + 14);
            have_fmt = true;
        } else if (memcmp(id, "data", 4) == 0) {
            if (!have_fmt || fmt != 1 || bits != 16 || (ch != 1 && ch != 2) || rate != CLICK_RATE) {
                ESP_LOGW(TAG, "unsupported touch WAV (fmt %u, %u ch, %u Hz, %u bit): need PCM 16-bit %u Hz",
                         (unsigned)fmt, (unsigned)ch, (unsigned)rate, (unsigned)bits, (unsigned)CLICK_RATE);
                return false;
            }
            if (body + size > len) {
                size = (uint32_t)(len - body);
            }
            size_t frames = (size_t)size / (size_t)(ch * 2);
            if (frames == 0) {
                return false;
            }
            int16_t *pcm = (int16_t *)psram_alloc(frames * 2 * sizeof(int16_t));
            if (pcm == NULL) {
                return false;
            }
            const int16_t *src = (const int16_t *)(buf + body);
            if (ch == 2) {
                memcpy(pcm, src, frames * 2 * sizeof(int16_t));
            } else {
                for (size_t i = 0; i < frames; i++) {
                    pcm[i * 2] = src[i];
                    pcm[i * 2 + 1] = src[i];
                }
            }
            out->pcm = pcm;
            out->bytes = frames * 2 * sizeof(int16_t);
            out->rate = rate;
            return true;
        }
        if (size == 0xFFFFFFFFu) {
            break;
        }
        pos = body + size + (size & 1u);
    }
    ESP_LOGW(TAG, "no data chunk in %s", CLICK_W25Q128_PATH);
    return false;
}

/* Fallback when neither the W25Q128 nor the resource image has the WAV: a short
 * 2.2 kHz sine with an exponential decay (a soft "tick"). */
#define CLICK_SYNTH_MS   35
#define CLICK_SYNTH_HZ   2200.0f
#define CLICK_SYNTH_DECAY 0.0025f

static void synth_click(void)
{
    size_t frames = (size_t)(CLICK_RATE / 1000) * CLICK_SYNTH_MS;
    int16_t *pcm = (int16_t *)psram_alloc(frames * 2 * sizeof(int16_t));
    if (pcm == NULL) {
        return;
    }
    float env = 1.0f;
    for (size_t i = 0; i < frames; i++) {
        float v = sinf(2.0f * (float)M_PI * CLICK_SYNTH_HZ * (float)i / (float)CLICK_RATE) * env;
        int16_t s = (int16_t)(v * 26000.0f);
        pcm[i * 2] = s;
        pcm[i * 2 + 1] = s;
        env *= (1.0f - CLICK_SYNTH_DECAY);
    }
    s_sample.pcm = pcm;
    s_sample.bytes = frames * 2 * sizeof(int16_t);
    s_sample.rate = CLICK_RATE;
}

static void load_sample(void)
{
    size_t len = 0;
    uint8_t *raw = load_w25q128(&len);
    if (raw == NULL) {
        raw = load_internal(&len);
        if (raw != NULL) {
            provision_to_w25q128(raw, len);
        }
    }
    if (raw == NULL) {
        ESP_LOGW(TAG, "no touch sound file (%s / %s): using the built-in click", CLICK_W25Q128_PATH,
                 CLICK_SOURCE_PATH);
        synth_click();
        return;
    }
    bool ok = parse_wav(raw, len, &s_sample);
    free(raw);
    if (ok) {
        ESP_LOGI(TAG, "touch sound: %s, %u ms, %u frames", CLICK_W25Q128_PATH,
                 (unsigned)(s_sample.bytes / 4 * 1000 / CLICK_RATE), (unsigned)(s_sample.bytes / 4));
    } else {
        synth_click();
    }
}

/* ---------------- tasks ---------------- */

/* Sound task (PSRAM stack): plays the click PCM for each touch. The amplifier
 * is switched off again when no click arrived for IDLE_CLOSE_MS (the codec stays
 * configured, so the next touch only has to wake the amplifier). */
static void sound_task(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t flags = 0;
        BaseType_t got = xTaskNotifyWait(0, NOTIFY_PLAY | NOTIFY_IDLE, &flags, pdMS_TO_TICKS(IDLE_CLOSE_MS));
        if (flags & NOTIFY_PLAY) {
            if (s_sample.pcm != NULL && s_enabled && s_volume > 0 &&
                board_es8389_touch_open(s_sample.rate, s_volume) == ESP_OK) {
                board_es8389_touch_write(s_sample.pcm, s_sample.bytes);
            }
            continue;
        }
        if (got == pdFALSE) {
            board_es8389_touch_idle(); /* amplifier off, codec stays ready */
        }
        if (flags & NOTIFY_IDLE) {
            board_es8389_touch_close(); /* sound switched off: DAC off as well */
        }
    }
}

/* NVS writer (internal RAM stack): saving to flash disables the cache, so this
 * tiny task does it while the sound task and the LVGL task stay in PSRAM. */
static void nvs_task(void *arg)
{
    (void)arg;
    for (;;) {
        xTaskNotifyWait(0, NOTIFY_SAVE, NULL, portMAX_DELAY);
        nvs_handle_t handle;
        if (nvs_open(NVS_NS, NVS_READWRITE, &handle) != ESP_OK) {
            continue;
        }
        nvs_set_u8(handle, NVS_KEY_ON, s_enabled ? 1 : 0);
        nvs_set_u8(handle, NVS_KEY_VOL, s_volume);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

static void load_settings(void)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NS, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    uint8_t on = 0;
    uint8_t vol = 0;
    if (nvs_get_u8(handle, NVS_KEY_ON, &on) == ESP_OK) {
        s_enabled = on != 0;
    }
    if (nvs_get_u8(handle, NVS_KEY_VOL, &vol) == ESP_OK && vol <= 100) {
        s_volume = vol;
    }
    nvs_close(handle);
}

static void save_async(void)
{
    if (s_nvs_task != NULL) {
        xTaskNotify(s_nvs_task, NOTIFY_SAVE, eSetBits);
    }
}

esp_err_t touch_sound_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    load_settings();
    load_sample();
    if (xTaskCreateWithCaps(sound_task, "touch_snd", SOUND_STACK, NULL, TASK_PRIO, &s_task,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "sound task creation failed: touch sound off");
        s_task = NULL;
        s_enabled = false;
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(nvs_task, "touch_nvs", NVS_STACK, NULL, TASK_PRIO - 1, &s_nvs_task) != pdPASS) {
        ESP_LOGW(TAG, "NVS task creation failed: the touch sound settings will not persist");
        s_nvs_task = NULL;
    }
    s_inited = true;
    ESP_LOGI(TAG, "ready: %s, volume %u%% (sound task stack in PSRAM, TC8002D on while touching)",
             s_enabled ? "on" : "off", (unsigned)s_volume);
    return ESP_OK;
}

void touch_sound_play(void)
{
    if (!s_inited || !s_enabled || s_volume == 0) {
        return;
    }
    TickType_t now = xTaskGetTickCount();
    if (s_last_play != 0 && (now - s_last_play) < pdMS_TO_TICKS(MIN_GAP_MS)) {
        return;
    }
    s_last_play = now;
    xTaskNotify(s_task, NOTIFY_PLAY, eSetBits);
}

void touch_sound_set_enabled(bool on)
{
    if (s_enabled == on) {
        return;
    }
    s_enabled = on;
    if (!on && s_task != NULL) {
        xTaskNotify(s_task, NOTIFY_IDLE, eSetBits); /* amplifier off right away */
    }
    save_async();
}

bool touch_sound_enabled(void)
{
    return s_enabled;
}

void touch_sound_set_volume(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    if (s_volume == percent) {
        return;
    }
    s_volume = percent;
    save_async();
}

uint8_t touch_sound_volume(void)
{
    return s_volume;
}

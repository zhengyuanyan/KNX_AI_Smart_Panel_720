#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "font_storage.h"
#include "tone.h"

#define TAG "tone"

#define TONE_SAMPLE_RATE 44100u
#define TONE_WAV_HEADER_MIN 44

static uint8_t *s_raw;   /* file image in PSRAM */
static size_t s_raw_len;
static int16_t *s_pcm;   /* mono 16-bit 44.1 kHz samples inside s_raw */
static size_t s_frames;
static size_t s_pos;
static bool s_playing;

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

/* Reads the internal resource copy of the tone (POSIX, LittleFS at /littlefs). */
static uint8_t *load_internal(size_t *len_out)
{
    FILE *f = fopen(TONE_SOURCE_PATH, "rb");
    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long size = ftell(f);
    if (size <= 0 || size > 4 * 1024 * 1024) {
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

/* Reads a file from the W25Q128 LittleFS volume. */
static uint8_t *load_w25q128(size_t *len_out)
{
    if (!font_storage_is_ready()) {
        return NULL;
    }
    font_storage_file_t *f = font_storage_open(TONE_W25Q128_PATH);
    if (f == NULL) {
        return NULL;
    }
    size_t size = font_storage_size(f);
    if (size == 0 || size > 4 * 1024 * 1024) {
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
    if (buf == NULL) {
        return NULL;
    }
    if (done != size) {
        free(buf);
        return NULL;
    }
    *len_out = size;
    return buf;
}

/* Makes sure the W25Q128 holds the same tone as the internal resource image:
 * missing, shorter/longer or different content is (re)written. */
static void provision_to_w25q128(const uint8_t *data, size_t len)
{
    if (!font_storage_is_ready() || data == NULL || len == 0) {
        return;
    }
    font_storage_file_t *f = font_storage_open(TONE_W25Q128_PATH);
    if (f != NULL) {
        size_t size = font_storage_size(f);
        bool same = (size == len);
        if (same) {
            uint32_t crc = 0xFFFFFFFFu;
            uint8_t chunk[512];
            size_t done = 0;
            while (done < len) {
                size_t want = sizeof(chunk);
                if (want > len - done) {
                    want = len - done;
                }
                size_t n = font_storage_read(f, chunk, want);
                if (n == 0) {
                    same = false;
                    break;
                }
                crc = esp_rom_crc32_le(crc, chunk, (uint32_t)n);
                done += n;
            }
            if (same) {
                uint32_t src_crc = esp_rom_crc32_le(0xFFFFFFFFu, data, (uint32_t)len) ^ 0xFFFFFFFFu;
                same = (crc ^ 0xFFFFFFFFu) == src_crc;
            }
        }
        font_storage_close(f);
        if (same) {
            return;
        }
    }
    esp_err_t err = font_storage_write_file(TONE_W25Q128_PATH, data, len);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "tone provisioned on the W25Q128: %s (%u bytes)", TONE_W25Q128_PATH, (unsigned)len);
    } else {
        ESP_LOGW(TAG, "could not write %s to the W25Q128: %s", TONE_W25Q128_PATH, esp_err_to_name(err));
    }
}

/* ---------------- WAV parsing ---------------- */

/* Locates the PCM samples and their format. Accepts a RIFF/WAVE file with a
 * 16-bit PCM stream; a file without a WAV header is taken as raw 16-bit mono
 * PCM at 44.1 kHz. */
static bool parse_pcm(uint8_t *buf, size_t len, size_t *off, size_t *bytes, uint16_t *channels, uint32_t *rate)
{
    *off = 0;
    *bytes = len & ~(size_t)1;
    *channels = 1;
    *rate = TONE_SAMPLE_RATE;

    if (len < TONE_WAV_HEADER_MIN || memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) {
        return *bytes > 0; /* raw PCM */
    }
    uint16_t fmt_tag = 0;
    uint16_t ch = 0;
    uint32_t sr = 0;
    uint16_t bits = 0;
    bool have_fmt = false;
    size_t pos = 12;
    while (pos + 8 <= len) {
        const uint8_t *id = buf + pos;
        uint32_t size = le32(buf + pos + 4);
        size_t body = pos + 8;
        if (memcmp(id, "fmt ", 4) == 0 && body + 16 <= len) {
            fmt_tag = le16(buf + body);
            ch = le16(buf + body + 2);
            sr = le32(buf + body + 4);
            bits = le16(buf + body + 14);
            have_fmt = true;
        } else if (memcmp(id, "data", 4) == 0) {
            if (!have_fmt || fmt_tag != 1 || bits != 16 || (ch != 1 && ch != 2) || sr != TONE_SAMPLE_RATE) {
                ESP_LOGW(TAG, "unsupported WAV (tag %u, %u ch, %u Hz, %u bit): need PCM 16-bit 44.1 kHz",
                         (unsigned)fmt_tag, (unsigned)ch, (unsigned)sr, (unsigned)bits);
                return false;
            }
            if (body + size > len) {
                size = (uint32_t)(len - body);
            }
            *off = body;
            *bytes = (size_t)size & ~(size_t)1;
            *channels = ch;
            *rate = sr;
            return *bytes > 0;
        }
        if (size == 0xFFFFFFFFu) {
            break;
        }
        pos = body + size + (size & 1u); /* chunks are word aligned */
    }
    ESP_LOGW(TAG, "no data chunk in %s", TONE_W25Q128_PATH);
    return false;
}

/* ---------------- public API ---------------- */

esp_err_t tone_init(void)
{
    if (s_raw != NULL) {
        return ESP_OK;
    }

    size_t len = 0;
    uint8_t *data = load_internal(&len);
    if (data != NULL) {
        provision_to_w25q128(data, len);
    } else {
        /* No copy in the resource image: use whatever is on the W25Q128. */
        data = load_w25q128(&len);
    }
    if (data == NULL) {
        ESP_LOGW(TAG, "no tone file found (%s or %s), the built-in melody is used instead", TONE_W25Q128_PATH,
                 TONE_SOURCE_PATH);
        return ESP_ERR_NOT_FOUND;
    }

    size_t off = 0;
    size_t bytes = 0;
    uint16_t channels = 1;
    uint32_t rate = 0;
    if (!parse_pcm(data, len, &off, &bytes, &channels, &rate)) {
        free(data);
        return ESP_ERR_INVALID_STATE;
    }

    s_raw = data;
    s_raw_len = len;
    s_pcm = (int16_t *)(void *)(data + off);
    s_frames = bytes / 2u / channels;
    if (channels == 2) {
        /* Keep the left channel: the stream is sent as mono. */
        for (size_t i = 0; i < s_frames; i++) {
            s_pcm[i] = s_pcm[i * 2u];
        }
    }
    s_pos = 0;
    s_playing = false;
    ESP_LOGI(TAG, "tone loaded: %u bytes, %u frames (%.2f s) at %u Hz, %u ch -> mono", (unsigned)len,
             (unsigned)s_frames, (double)s_frames / (double)TONE_SAMPLE_RATE, (unsigned)rate, (unsigned)channels);
    return ESP_OK;
}

bool tone_ready(void)
{
    return s_pcm != NULL && s_frames > 0;
}

void tone_restart(void)
{
    s_pos = 0;
    s_playing = tone_ready();
}

void tone_fill(int16_t *dst, size_t frames, uint8_t channels)
{
    if (dst == NULL || frames == 0) {
        return;
    }
    if (channels == 0) {
        channels = 1;
    }
    for (size_t f = 0; f < frames; f++) {
        int16_t value = 0;
        if (s_playing) {
            if (s_pos < s_frames) {
                value = s_pcm[s_pos++];
            } else {
                s_playing = false; /* the tone plays once, then silence */
            }
        }
        for (uint8_t c = 0; c < channels; c++) {
            dst[f * channels + c] = value;
        }
    }
}

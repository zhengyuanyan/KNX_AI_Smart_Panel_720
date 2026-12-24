#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_audio_simple_dec.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_audio_dec_default.h"
#include "audio_manager.h"
#include "sd_card.h"
#include "ui_event.h"
#include "mp3_player.h"

static const char *TAG = "mp3_player";

#define MP3_TASK_STACK   (12 * 1024) /* PSRAM */
/* Below the LVGL task (priority 5): the decoder shares the CPU with the UI and
 * must not make page switches or scrolling stutter. */
#define MP3_TASK_PRIO    4
#define MP3_IN_CHUNK     (4 * 1024)  /* compressed input buffer, PSRAM */
#define MP3_PCM_BYTES    (8 * 1024)  /* decoded PCM buffer, PSRAM */
#define MP3_ID3_MAX      (2048)      /* ID3v2 bytes inspected for title/artist */

typedef enum {
    CMD_NONE = 0,
    CMD_TOGGLE,
    CMD_PLAY,
    CMD_PAUSE,
    CMD_STOP,
    CMD_NEXT,
    CMD_PREV,
    CMD_SEEK,
    CMD_RESCAN,
    CMD_EJECT,
    CMD_OPEN_DIR,
    CMD_PLAY_PATH,
    CMD_FORMAT,
} mp3_cmd_t;

/* Queue item: the command plus an optional path (folder / file). */
typedef struct {
    mp3_cmd_t cmd;
    char path[128];
} mp3_msg_t;

static TaskHandle_t s_task;
static QueueHandle_t s_queue;
static mp3_track_info_t *s_tracks; /* PSRAM: MP3_MAX_TRACKS entries */
static int s_count;
static int s_index = -1;
static volatile mp3_player_state_t s_state = MP3_STATE_STOPPED;
static volatile uint32_t s_position_ms;
static volatile uint32_t s_duration_s;
static volatile uint32_t s_seek_target_s;
static volatile bool s_sd_ready;
static uint8_t s_volume = 70;
static char s_dir[128] = MP3_ROOT_DIR; /* folder the playlist was scanned from */
static bool s_eject_blocked;           /* card ejected: wait for a re-insert */
static volatile mp3_format_state_t s_format_state = MP3_FORMAT_IDLE;

/* Player task private state */
static FILE *s_fp;
static esp_audio_simple_dec_handle_t s_dec;
static uint8_t *s_in_buf;
static uint8_t *s_pcm_buf;
static uint32_t s_pcm_cap;
static uint32_t s_rate;
static uint8_t s_channels;
static uint64_t s_samples_out;
static bool s_track_finished;
static uint32_t s_file_size;
static uint32_t s_audio_offset;
static int64_t s_last_sd_check_ms;

static int32_t now_ms(void)
{
    return (int32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static void post_event(int32_t track_changed)
{
    ui_event_t evt = {0};
    evt.type = UI_EVENT_MUSIC;
    evt.value = (int32_t)s_state;
    evt.aux = track_changed;
    evt.id = (uint32_t)(s_index < 0 ? 0 : s_index);
    ui_event_post(&evt);
}

/* ---------------- ID3 / MP3 header helpers ---------------- */

static size_t utf8_put(char *out, size_t pos, size_t cap, uint32_t cp)
{
    if (cp < 0x80) {
        if (pos + 1 < cap) {
            out[pos++] = (char)cp;
        }
    } else if (cp < 0x800) {
        if (pos + 2 < cap) {
            out[pos++] = (char)(0xC0 | (cp >> 6));
            out[pos++] = (char)(0x80 | (cp & 0x3F));
        }
    } else {
        if (pos + 3 < cap) {
            out[pos++] = (char)(0xE0 | (cp >> 12));
            out[pos++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            out[pos++] = (char)(0x80 | (cp & 0x3F));
        }
    }
    return pos;
}

/* Converts an ID3 text frame payload (encoding byte + data) to UTF-8. */
static void id3_text_to_utf8(const uint8_t *data, size_t len, char *out, size_t cap)
{
    out[0] = '\0';
    if (len < 1 || cap < 2) {
        return;
    }
    uint8_t enc = data[0];
    const uint8_t *p = data + 1;
    size_t n = len - 1;
    size_t pos = 0;
    if (enc == 0 || enc == 3) {
        for (size_t i = 0; i < n && p[i] != 0; i++) {
            if (enc == 0 && p[i] >= 0x80) {
                pos = utf8_put(out, pos, cap, p[i]);
            } else if (pos + 1 < cap) {
                out[pos++] = (char)p[i];
            }
        }
    } else { /* UTF-16 with BOM (1) or big endian (2) */
        bool little = (enc == 1);
        size_t i = 0;
        if (enc == 1 && n >= 2) {
            if (p[0] == 0xFF && p[1] == 0xFE) {
                little = true;
                i = 2;
            } else if (p[0] == 0xFE && p[1] == 0xFF) {
                little = false;
                i = 2;
            }
        }
        while (i + 1 < n && pos + 4 < cap) {
            uint32_t u = little ? (uint32_t)(p[i] | (p[i + 1] << 8)) : (uint32_t)((p[i] << 8) | p[i + 1]);
            i += 2;
            if (u == 0) {
                break;
            }
            if (u >= 0xD800 && u <= 0xDBFF && i + 1 < n) { /* surrogate pair */
                uint32_t lo = little ? (uint32_t)(p[i] | (p[i + 1] << 8)) : (uint32_t)((p[i] << 8) | p[i + 1]);
                i += 2;
                u = 0x10000 + ((u - 0xD800) << 10) + (lo - 0xDC00);
                if (pos + 4 < cap) {
                    out[pos++] = (char)(0xF0 | (u >> 18));
                    out[pos++] = (char)(0x80 | ((u >> 12) & 0x3F));
                    out[pos++] = (char)(0x80 | ((u >> 6) & 0x3F));
                    out[pos++] = (char)(0x80 | (u & 0x3F));
                }
                continue;
            }
            pos = utf8_put(out, pos, cap, u);
        }
    }
    out[pos < cap ? pos : cap - 1] = '\0';
}

static uint32_t syncsafe(const uint8_t *p)
{
    return ((uint32_t)(p[0] & 0x7F) << 21) | ((uint32_t)(p[1] & 0x7F) << 14) | ((uint32_t)(p[2] & 0x7F) << 7) |
           (uint32_t)(p[3] & 0x7F);
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* Reads the ID3v2 tag: audio offset, title and artist. Returns the offset of
 * the first audio byte. */
static uint32_t id3_read(FILE *fp, mp3_track_info_t *info)
{
    uint8_t *buf = heap_caps_malloc(MP3_ID3_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        return 0;
    }
    uint32_t audio_offset = 0;
    if (fread(buf, 1, 10, fp) == 10 && memcmp(buf, "ID3", 3) == 0) {
        uint8_t major = buf[3];
        uint8_t flags = buf[5];
        uint32_t tag_size = syncsafe(buf + 6);
        audio_offset = 10 + tag_size + ((flags & 0x10) ? 10 : 0); /* footer */
        size_t want = tag_size < MP3_ID3_MAX - 10 ? tag_size : MP3_ID3_MAX - 10;
        size_t got = fread(buf + 10, 1, want, fp);
        size_t pos = 10;
        if ((flags & 0x40) && got > 14) { /* extended header */
            pos += (major >= 4) ? syncsafe(buf + 10) : (size_t)be32(buf + 10) + 4;
        }
        while (pos + 6 <= 10 + got) {
            char id[5] = {0};
            size_t hdr = (major >= 3) ? 10 : 6;
            uint32_t size;
            if (major >= 3) {
                memcpy(id, buf + pos, 4);
                size = (major >= 4) ? syncsafe(buf + pos + 4) : be32(buf + pos + 4);
            } else {
                memcpy(id, buf + pos, 3);
                size = ((uint32_t)buf[pos + 3] << 16) | ((uint32_t)buf[pos + 4] << 8) | buf[pos + 5];
            }
            if (size == 0 || id[0] == '\0' || pos + hdr + size > 10 + got) {
                break;
            }
            const uint8_t *payload = buf + pos + hdr;
            if (strcmp(id, "TIT2") == 0 || strcmp(id, "TT2") == 0) {
                id3_text_to_utf8(payload, size, info->title, sizeof(info->title));
            } else if (strcmp(id, "TPE1") == 0 || strcmp(id, "TP1") == 0) {
                id3_text_to_utf8(payload, size, info->artist, sizeof(info->artist));
            }
            pos += hdr + size;
        }
    }
    /* ID3v1 fallback (last 128 bytes). */
    if (info->title[0] == '\0' || info->artist[0] == '\0') {
        struct stat st;
        if (fstat(fileno(fp), &st) == 0 && st.st_size > 128) {
            uint8_t *v1 = heap_caps_malloc(128, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (v1 != NULL) {
                if (fseek(fp, -128, SEEK_END) == 0 && fread(v1, 1, 128, fp) == 128 &&
                    memcmp(v1, "TAG", 3) == 0) {
                    uint8_t text[32];
                    if (info->title[0] == '\0') {
                        text[0] = 0;
                        memcpy(text + 1, v1 + 3, 30);
                        text[31] = 0;
                        id3_text_to_utf8(text, 31, info->title, sizeof(info->title));
                    }
                    if (info->artist[0] == '\0') {
                        text[0] = 0;
                        memcpy(text + 1, v1 + 33, 30);
                        text[31] = 0;
                        id3_text_to_utf8(text, 31, info->artist, sizeof(info->artist));
                    }
                }
                heap_caps_free(v1);
            }
        }
    }
    heap_caps_free(buf);
    return audio_offset;
}

/* Parses the first MPEG audio frame header at/after `from`; returns bitrate in
 * bits/s (0 when not found) and optionally the sample rate. */
static uint32_t mp3_first_bitrate(FILE *fp, uint32_t from, uint32_t audio_end, uint32_t *out_rate)
{
    static const uint16_t br_v1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    static const uint16_t br_v2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
    static const uint32_t sr_v1[4] = {44100, 48000, 32000, 0};
    static const uint32_t sr_v2[4] = {22050, 24000, 16000, 0};
    static const uint32_t sr_v25[4] = {11025, 12000, 8000, 0};

    uint8_t window[1024];
    if (fseek(fp, (long)from, SEEK_SET) != 0) {
        return 0;
    }
    for (int round = 0; round < 64; round++) {
        size_t got = fread(window, 1, sizeof(window), fp);
        if (got < 4) {
            break;
        }
        for (size_t i = 0; i + 3 < got; i++) {
            if (window[i] != 0xFF || (window[i + 1] & 0xE0) != 0xE0) {
                continue;
            }
            uint8_t ver = (window[i + 1] >> 3) & 0x03; /* 0 = 2.5, 2 = 2, 3 = 1 */
            uint8_t layer = (window[i + 1] >> 1) & 0x03;
            uint8_t br_idx = (window[i + 2] >> 4) & 0x0F;
            uint8_t sr_idx = (window[i + 2] >> 2) & 0x03;
            if (ver == 1 || layer != 1 || br_idx == 0 || br_idx == 15 || sr_idx == 3) {
                continue; /* only Layer III supported by the decoder */
            }
            uint32_t bitrate = (ver == 3) ? (uint32_t)br_v1[br_idx] * 1000u : (uint32_t)br_v2[br_idx] * 1000u;
            uint32_t rate = (ver == 3) ? sr_v1[sr_idx] : (ver == 2 ? sr_v2[sr_idx] : sr_v25[sr_idx]);
            if (bitrate == 0 || rate == 0) {
                continue;
            }
            if (out_rate != NULL) {
                *out_rate = rate;
            }
            (void)audio_end;
            return bitrate;
        }
        if (fseek(fp, -3, SEEK_CUR) != 0) {
            break;
        }
    }
    return 0;
}

/* Fills in title/artist/duration of one file. */
static void track_probe(const char *path, mp3_track_info_t *info)
{
    memset(info, 0, sizeof(*info));
    strlcpy(info->path, path, sizeof(info->path));
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return;
    }
    struct stat st;
    uint32_t size = (fstat(fileno(fp), &st) == 0) ? (uint32_t)st.st_size : 0;
    uint32_t offset = id3_read(fp, info);
    uint32_t rate = 0;
    uint32_t bitrate = mp3_first_bitrate(fp, offset, size, &rate);
    if (bitrate > 0 && size > offset) {
        info->duration_s = (uint32_t)(((uint64_t)(size - offset) * 8u) / bitrate);
    }
    fclose(fp);
    if (info->title[0] == '\0') {
        const char *base = strrchr(path, '/');
        strlcpy(info->title, base != NULL ? base + 1 : path, sizeof(info->title));
        char *dot = strrchr(info->title, '.');
        if (dot != NULL) {
            *dot = '\0';
        }
    }
    ESP_LOGI(TAG, "track: %s | %s | %u s", info->title, info->artist[0] ? info->artist : "-",
             (unsigned)info->duration_s);
}

/* ---------------- SD card scanning ---------------- */

/* `dir` + "/" + `name` into `out`; false when it does not fit. */
static bool join_path(char *out, size_t cap, const char *dir, const char *name)
{
    size_t dlen = strnlen(dir, cap);
    size_t nlen = strnlen(name, cap);
    if (dlen + 1 + nlen >= cap) {
        return false;
    }
    memcpy(out, dir, dlen);
    out[dlen] = '/';
    memcpy(out + dlen + 1, name, nlen);
    out[dlen + 1 + nlen] = '\0';
    return true;
}

static void scan_dir(const char *dir, int *count)
{
    DIR *d = opendir(dir);
    if (d == NULL) {
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && *count < MP3_MAX_TRACKS) {
        size_t len = strlen(ent->d_name);
        if (len < 4) {
            continue;
        }
        const char *ext = ent->d_name + len - 4;
        if (strcasecmp(ext, ".mp3") != 0) {
            continue;
        }
        char path[128];
        if (!join_path(path, sizeof(path), dir, ent->d_name)) {
            continue;
        }
        bool dup = false;
        for (int i = 0; i < *count; i++) {
            if (strcmp(s_tracks[i].path, path) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        track_probe(path, &s_tracks[*count]);
        (*count)++;
    }
    closedir(d);
}

/* Default playlist folder: /sdcard/mp3 when the card has one, else the root. */
static void close_stream(void);

static void choose_default_dir(void)
{
    DIR *d = opendir(SD_CARD_MOUNT_POINT "/mp3");
    if (d != NULL) {
        closedir(d);
        strlcpy(s_dir, SD_CARD_MOUNT_POINT "/mp3", sizeof(s_dir));
    } else {
        strlcpy(s_dir, MP3_ROOT_DIR, sizeof(s_dir));
    }
}

static void scan_card(void)
{
    s_count = 0;
    if (!s_sd_ready) {
        return;
    }
    if (s_dir[0] == '\0') {
        choose_default_dir();
    }
    scan_dir(s_dir, &s_count);
    if (s_index >= s_count) {
        s_index = s_count > 0 ? 0 : -1;
    }
    ESP_LOGI(TAG, "%d MP3 file(s) in %s", s_count, s_dir);
}

/* Stops playback, unmounts the card and switches its power rail off. */
static void eject_card(void)
{
    close_stream();
    s_state = MP3_STATE_STOPPED;
    s_position_ms = 0;
    s_duration_s = 0;
    s_index = -1;
    s_count = 0;
    s_eject_blocked = true;
    if (sd_card_is_mounted()) {
        sd_card_unmount(); /* also cuts the card's power */
    }
    s_sd_ready = false;
    ESP_LOGI(TAG, "SD card ejected (power off)");
    post_event(1);
}

/* Erases the card and writes a fresh FAT32 filesystem on it (player task only:
 * it blocks for tens of seconds while the FAT is written). */
static void format_card(void)
{
    close_stream();
    s_state = MP3_STATE_STOPPED;
    s_position_ms = 0;
    s_duration_s = 0;
    s_index = -1;
    s_count = 0;
    s_sd_ready = false;
    s_eject_blocked = false;
    s_format_state = MP3_FORMAT_BUSY;
    post_event(1);

    esp_err_t err = sd_card_format();
    s_dir[0] = '\0';
    if (err == ESP_OK) {
        s_sd_ready = true;
        scan_card();
        s_format_state = MP3_FORMAT_DONE;
        ESP_LOGI(TAG, "SD card formatted: %u MB free, %d MP3 file(s)", (unsigned)sd_card_free_mb(), s_count);
    } else {
        s_format_state = MP3_FORMAT_FAILED;
        ESP_LOGE(TAG, "SD card format failed: %s", esp_err_to_name(err));
    }
    post_event(1);
}

static void sd_check(void)
{
    int32_t now = now_ms();
    if (now - s_last_sd_check_ms < 1000) {
        return;
    }
    s_last_sd_check_ms = now;
    bool present = sd_card_is_present();
    if (!present) {
        /* No card: a pending eject is forgotten, so the next insertion mounts
         * the card again (and powers it). */
        s_eject_blocked = false;
        if (sd_card_is_mounted() || s_sd_ready) {
            close_stream();
            s_state = MP3_STATE_STOPPED;
            sd_card_unmount();
            s_sd_ready = false;
            s_count = 0;
            s_index = -1;
            s_position_ms = 0;
            s_duration_s = 0;
            ESP_LOGW(TAG, "SD card removed");
            post_event(1);
        }
    } else if (!s_sd_ready && !sd_card_is_mounted() && !s_eject_blocked) {
        if (sd_card_mount() == ESP_OK) {
            s_sd_ready = true;
            ESP_LOGI(TAG, "SD card mounted (%u MB, %u MB free)", (unsigned)sd_card_size_mb(),
                     (unsigned)sd_card_free_mb());
            s_dir[0] = '\0';
            scan_card();
            post_event(1);
        }
    }
}

/* ---------------- playback ---------------- */

static void close_stream(void)
{
    if (s_fp != NULL) {
        fclose(s_fp);
        s_fp = NULL;
    }
    if (s_dec != NULL) {
        esp_audio_simple_dec_close(s_dec);
        s_dec = NULL;
    }
    audio_manager_close();
}

static bool open_track(int index)
{
    close_stream();
    if (index < 0 || index >= s_count) {
        s_state = MP3_STATE_STOPPED;
        return false;
    }
    s_index = index;
    s_fp = fopen(s_tracks[index].path, "rb");
    if (s_fp == NULL) {
        ESP_LOGE(TAG, "cannot open %s", s_tracks[index].path);
        s_state = MP3_STATE_STOPPED;
        return false;
    }
    esp_audio_simple_dec_cfg_t cfg = {
        .dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3,
        .dec_cfg = NULL,
        .cfg_size = 0,
        .use_frame_dec = false,
    };
    if (esp_audio_simple_dec_open(&cfg, &s_dec) != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "MP3 decoder open failed");
        close_stream();
        s_state = MP3_STATE_STOPPED;
        return false;
    }
    struct stat st;
    s_file_size = (fstat(fileno(s_fp), &st) == 0) ? (uint32_t)st.st_size : 0;
    s_audio_offset = 0;
    if (s_file_size > 10) {
        uint8_t head[10];
        if (fread(head, 1, 10, s_fp) == 10 && memcmp(head, "ID3", 3) == 0) {
            s_audio_offset = 10 + syncsafe(head + 6);
            if (s_audio_offset > s_file_size) {
                s_audio_offset = 0;
            }
        } else {
            s_audio_offset = 0;
        }
    }
    fseek(s_fp, (long)s_audio_offset, SEEK_SET);
    s_samples_out = 0;
    s_rate = 0;
    s_channels = 0;
    s_track_finished = false;
    s_position_ms = 0;
    s_duration_s = s_tracks[index].duration_s;
    ESP_LOGI(TAG, "play: %s", s_tracks[index].title);
    return true;
}

/* Decodes and plays a chunk. Returns false when the track ended. */
static bool decode_chunk(void)
{
    size_t got = fread(s_in_buf, 1, MP3_IN_CHUNK, s_fp);
    bool eos = (got == 0);
    esp_audio_simple_dec_raw_t raw = {
        .buffer = s_in_buf,
        .len = (uint32_t)got,
        .eos = eos,
        .consumed = 0,
        .frame_recover = ESP_AUDIO_SIMPLE_DEC_RECOVERY_NONE,
    };
    /* `consumed` is what the decoder took from THIS call: the input has to be
     * advanced by it after every call (same loop as the esp_audio_codec test
     * app). Without that the same first frame stays in front of the decoder
     * and the loop never ends - the player task was stuck in here, which is
     * also why the pause command was never handled. */
    while (raw.len > 0) {
        esp_audio_simple_dec_out_t out = {
            .buffer = s_pcm_buf,
            .len = s_pcm_cap,
            .needed_size = 0,
            .decoded_size = 0,
        };
        esp_audio_err_t err = esp_audio_simple_dec_process(s_dec, &raw, &out);
        if (err == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH && out.needed_size > s_pcm_cap) {
            uint32_t cap = out.needed_size + 1024;
            uint8_t *nb = heap_caps_realloc(s_pcm_buf, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (nb == NULL) {
                ESP_LOGE(TAG, "PCM buffer grow to %u failed", (unsigned)cap);
                return false;
            }
            s_pcm_buf = nb;
            s_pcm_cap = cap;
            continue;
        }
        if (err != ESP_AUDIO_ERR_OK) {
            ESP_LOGW(TAG, "decode error %d", (int)err);
            return false;
        }
        if (out.decoded_size > 0) {
            if (s_channels == 0) {
                esp_audio_simple_dec_info_t info = {0};
                if (esp_audio_simple_dec_get_info(s_dec, &info) == ESP_AUDIO_ERR_OK) {
                    s_rate = info.sample_rate;
                    s_channels = info.channel;
                }
                if (s_rate == 0 || (s_channels != 1 && s_channels != 2)) {
                    s_rate = 44100;
                    s_channels = 2;
                }
                if (audio_manager_open(s_rate, s_channels) != ESP_OK) {
                    ESP_LOGE(TAG, "audio output open failed (%u Hz %u ch)", (unsigned)s_rate,
                             (unsigned)s_channels);
                    return false;
                }
                ESP_LOGI(TAG, "%s: %u Hz, %u ch", s_tracks[s_index].title, (unsigned)s_rate,
                         (unsigned)s_channels);
            }
            s_samples_out += out.decoded_size / ((uint32_t)s_channels * 2);
            s_position_ms = (uint32_t)(s_samples_out * 1000u / s_rate);
            audio_manager_write(s_pcm_buf, out.decoded_size);
        }
        if (raw.consumed == 0) {
            break; /* parser needs more input */
        }
        raw.len -= raw.consumed;
        raw.buffer += raw.consumed;
        raw.consumed = 0;
    }
    if (eos) {
        s_track_finished = true;
        return false;
    }
    return true;
}

static void start_track(int index, bool autoplay)
{
    if (!open_track(index)) {
        post_event(1);
        return;
    }
    s_state = autoplay ? MP3_STATE_PLAYING : MP3_STATE_PAUSED;
    post_event(1);
}

static void next_track(bool autoplay)
{
    if (s_count == 0) {
        return;
    }
    start_track((s_index + 1 + s_count) % s_count, autoplay);
}

static void prev_track(void)
{
    if (s_count == 0) {
        return;
    }
    if (s_index < 0) {
        start_track(0, true);
        return;
    }
    start_track((s_index - 1 + s_count) % s_count, true);
}

static void apply_seek(void)
{
    if (s_fp == NULL || s_duration_s == 0) {
        return;
    }
    uint32_t target = s_seek_target_s;
    s_seek_target_s = UINT32_MAX;
    if (target >= s_duration_s) {
        target = s_duration_s > 1 ? s_duration_s - 1 : 0;
    }
    uint32_t audio_bytes = (s_file_size > s_audio_offset) ? s_file_size - s_audio_offset : 0;
    uint32_t offset = s_audio_offset + (uint32_t)(((uint64_t)audio_bytes * target) / s_duration_s);
    if (fseek(s_fp, (long)offset, SEEK_SET) != 0) {
        return;
    }
    esp_audio_simple_dec_reset(s_dec);
    audio_manager_flush();
    s_samples_out = (uint64_t)target * (s_rate ? s_rate : 44100);
    s_position_ms = target * 1000u;
    s_track_finished = false;
    ESP_LOGI(TAG, "seek -> %u s (offset %u)", (unsigned)target, (unsigned)offset);
}

/* Makes the MP3 files of `dir` the playlist; when `file_to_play` is one of them
 * playback starts there, otherwise at the first file. */
static void open_dir(const char *dir, const char *file_to_play)
{
    if (!s_sd_ready) {
        post_event(1);
        return;
    }
    close_stream();
    strlcpy(s_dir, dir, sizeof(s_dir));
    s_count = 0;
    s_index = -1;
    scan_dir(s_dir, &s_count);
    if (s_count == 0) {
        s_state = MP3_STATE_STOPPED;
        s_position_ms = 0;
        s_duration_s = 0;
        ESP_LOGW(TAG, "no MP3 files in %s", s_dir);
        post_event(1);
        return;
    }
    int start = 0;
    if (file_to_play != NULL) {
        for (int i = 0; i < s_count; i++) {
            if (strcmp(s_tracks[i].path, file_to_play) == 0) {
                start = i;
                break;
            }
        }
    }
    start_track(start, true);
}

static void handle_cmd(const mp3_msg_t *msg)
{
    switch (msg->cmd) {
    case CMD_TOGGLE:
        if (s_state == MP3_STATE_PLAYING) {
            s_state = MP3_STATE_PAUSED;
            audio_manager_flush();
            post_event(0);
        } else if (s_state == MP3_STATE_PAUSED) {
            s_state = MP3_STATE_PLAYING;
            post_event(0);
        } else if (s_count > 0) {
            start_track(s_index < 0 ? 0 : s_index, true);
        }
        break;
    case CMD_PLAY:
        if (s_state == MP3_STATE_PAUSED) {
            s_state = MP3_STATE_PLAYING;
            post_event(0);
        } else if (s_state == MP3_STATE_STOPPED && s_count > 0) {
            start_track(s_index < 0 ? 0 : s_index, true);
        }
        break;
    case CMD_PAUSE:
        if (s_state == MP3_STATE_PLAYING) {
            s_state = MP3_STATE_PAUSED;
            audio_manager_flush();
            post_event(0);
        }
        break;
    case CMD_STOP:
        close_stream();
        s_state = MP3_STATE_STOPPED;
        s_position_ms = 0;
        post_event(0);
        break;
    case CMD_NEXT:
        next_track(true);
        break;
    case CMD_PREV:
        prev_track();
        break;
    case CMD_SEEK:
        apply_seek();
        break;
    case CMD_RESCAN:
        /* Explicit request (also from the 文件夹 button): forget a pending eject
         * so the card is powered and mounted again. */
        s_eject_blocked = false;
        s_last_sd_check_ms = 0;
        sd_card_retry_reset();
        scan_card();
        post_event(1);
        break;
    case CMD_EJECT:
        eject_card();
        break;
    case CMD_FORMAT:
        format_card();
        break;
    case CMD_OPEN_DIR:
        open_dir(msg->path[0] != '\0' ? msg->path : MP3_ROOT_DIR, NULL);
        break;
    case CMD_PLAY_PATH: {
        char dir[128];
        strlcpy(dir, msg->path, sizeof(dir));
        char *slash = strrchr(dir, '/');
        if (slash != NULL && slash != dir) {
            *slash = '\0';
        } else {
            strlcpy(dir, MP3_ROOT_DIR, sizeof(dir));
        }
        open_dir(dir, msg->path);
        break;
    }
    default:
        break;
    }
}

static void player_task(void *arg)
{
    while (1) {
        mp3_msg_t msg;
        if (xQueueReceive(s_queue, &msg, 0) == pdTRUE) {
            handle_cmd(&msg);
            continue;
        }
        sd_check();
        if (s_state != MP3_STATE_PLAYING || s_fp == NULL) {
            if (xQueueReceive(s_queue, &msg, pdMS_TO_TICKS(100)) == pdTRUE) {
                handle_cmd(&msg);
            }
            continue;
        }
        if (!decode_chunk()) {
            if (s_track_finished && s_count > 1) {
                next_track(true); /* continue with the next file */
            } else if (s_track_finished) {
                close_stream();
                s_state = MP3_STATE_STOPPED;
                s_position_ms = 0;
                post_event(0);
            } else {
                /* decode failure: skip to the next file */
                if (s_count > 1) {
                    next_track(true);
                } else {
                    close_stream();
                    s_state = MP3_STATE_STOPPED;
                    post_event(0);
                }
            }
        }
        /* The A2DP speaker may appear/disappear while playing. */
        if (audio_manager_output() == AUDIO_OUTPUT_BT && !audio_manager_bt_available()) {
            ESP_LOGW(TAG, "Bluetooth speaker lost, switching to the panel speaker");
            audio_manager_set_output(AUDIO_OUTPUT_LOCAL);
        }
    }
}

/* ---------------- public API ---------------- */

esp_err_t mp3_player_start(void)
{
    if (s_task != NULL) {
        return ESP_OK;
    }
    s_tracks = heap_caps_calloc(MP3_MAX_TRACKS, sizeof(mp3_track_info_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_in_buf = heap_caps_malloc(MP3_IN_CHUNK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_pcm_cap = MP3_PCM_BYTES;
    s_pcm_buf = heap_caps_malloc(s_pcm_cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_queue = xQueueCreate(8, sizeof(mp3_msg_t));
    if (s_tracks == NULL || s_in_buf == NULL || s_pcm_buf == NULL || s_queue == NULL) {
        ESP_LOGE(TAG, "out of PSRAM");
        return ESP_ERR_NO_MEM;
    }
    s_seek_target_s = UINT32_MAX;
    /* The MP3 decoder itself lives in the esp_audio_dec layer: without this the
     * simple decoder finds "Decoder MP3 not registered" when it opens a file.
     * (esp_audio_simple_dec_register_default() only adds the WAV/M4A/TS/OGG
     * parsers of the simple decoder, none of which are enabled here.) */
    esp_audio_err_t aerr = esp_audio_dec_register_default();
    if (aerr != ESP_AUDIO_ERR_OK) {
        ESP_LOGW(TAG, "MP3 decoder registration returned %d", (int)aerr);
    }
    aerr = esp_audio_simple_dec_register_default();
    if (aerr != ESP_AUDIO_ERR_OK) {
        ESP_LOGW(TAG, "simple decoder registration returned %d", (int)aerr);
    }
    if (sd_card_init() != ESP_OK) {
        ESP_LOGW(TAG, "SD card init failed: no local MP3 playback");
    }
    if (xTaskCreateWithCaps(player_task, "mp3_player", MP3_TASK_STACK, NULL, MP3_TASK_PRIO, &s_task,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "player task creation failed");
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "MP3 player ready (buffers + stack in PSRAM, %d KB stack)", MP3_TASK_STACK / 1024);
    return ESP_OK;
}

static void send_cmd(mp3_cmd_t cmd, const char *path)
{
    if (s_queue == NULL) {
        return;
    }
    mp3_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.cmd = cmd;
    if (path != NULL) {
        strlcpy(msg.path, path, sizeof(msg.path));
    }
    xQueueSend(s_queue, &msg, 0);
}

void mp3_player_refresh(void)
{
    send_cmd(CMD_RESCAN, NULL);
}

void mp3_player_eject(void)
{
    send_cmd(CMD_EJECT, NULL);
}

void mp3_player_open_dir(const char *dir)
{
    send_cmd(CMD_OPEN_DIR, dir != NULL ? dir : MP3_ROOT_DIR);
}

void mp3_player_play_path(const char *path)
{
    if (path != NULL) {
        send_cmd(CMD_PLAY_PATH, path);
    }
}

const char *mp3_player_current_dir(void)
{
    return s_dir;
}

/* Lists folders and *.mp3 files of `dir`: folders first, both sorted by name. */
int mp3_player_list_dir(const char *dir, mp3_entry_t *out, int max)
{
    if (dir == NULL || out == NULL || max <= 0) {
        return 0;
    }
    DIR *d = opendir(dir);
    if (d == NULL) {
        return 0;
    }
    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && count < max) {
        if (ent->d_name[0] == '.') {
            continue; /* ".", ".." and hidden entries */
        }
        char path[128];
        if (!join_path(path, sizeof(path), dir, ent->d_name)) {
            continue;
        }
        struct stat st;
        if (stat(path, &st) != 0) {
            continue;
        }
        bool is_dir = S_ISDIR(st.st_mode);
        if (!is_dir) {
            size_t len = strlen(ent->d_name);
            if (len < 4 || strcasecmp(ent->d_name + len - 4, ".mp3") != 0) {
                continue;
            }
        }
        mp3_entry_t *e = &out[count++];
        memset(e, 0, sizeof(*e));
        strlcpy(e->name, ent->d_name, sizeof(e->name));
        strlcpy(e->path, path, sizeof(e->path));
        e->is_dir = is_dir;
    }
    closedir(d);

    /* Folders first, then case-insensitive by name (insertion sort, the
     * listing stays small). */
    for (int i = 1; i < count; i++) {
        mp3_entry_t key = out[i];
        int j = i - 1;
        while (j >= 0 && ((out[j].is_dir != key.is_dir) ? key.is_dir
                                                      : (strcasecmp(out[j].name, key.name) > 0))) {
            out[j + 1] = out[j];
            j--;
        }
        out[j + 1] = key;
    }
    return count;
}

void mp3_player_toggle(void)
{
    send_cmd(CMD_TOGGLE, NULL);
}

void mp3_player_play(void)
{
    send_cmd(CMD_PLAY, NULL);
}

void mp3_player_pause(void)
{
    send_cmd(CMD_PAUSE, NULL);
}

void mp3_player_stop(void)
{
    send_cmd(CMD_STOP, NULL);
}

void mp3_player_next(void)
{
    send_cmd(CMD_NEXT, NULL);
}

void mp3_player_prev(void)
{
    send_cmd(CMD_PREV, NULL);
}

void mp3_player_seek(uint32_t position_s)
{
    s_seek_target_s = position_s;
    send_cmd(CMD_SEEK, NULL);
}

void mp3_player_set_volume(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    s_volume = percent;
    audio_manager_set_volume(percent);
}

uint8_t mp3_player_volume(void)
{
    return s_volume;
}

void mp3_player_get_track(mp3_track_info_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    int idx = s_index;
    if (idx >= 0 && idx < s_count && s_tracks != NULL) {
        *out = s_tracks[idx];
    }
}

uint32_t mp3_player_position_s(void)
{
    uint32_t dur = s_duration_s;
    uint32_t pos = s_position_ms / 1000u;
    if (dur > 0 && pos > dur) {
        pos = dur;
    }
    return pos;
}

uint32_t mp3_player_duration_s(void)
{
    return s_duration_s;
}

mp3_player_state_t mp3_player_state(void)
{
    return s_state;
}

int mp3_player_track_count(void)
{
    return s_count;
}

int mp3_player_track_index(void)
{
    return s_index;
}

bool mp3_player_sd_ready(void)
{
    return s_sd_ready;
}

bool mp3_player_sd_present(void)
{
    return sd_card_is_present();
}

bool mp3_player_sd_ejected(void)
{
    return s_eject_blocked;
}

void mp3_player_format(void)
{
    send_cmd(CMD_FORMAT, NULL);
}

mp3_format_state_t mp3_player_format_state(void)
{
    return s_format_state;
}

void mp3_player_format_clear(void)
{
    if (s_format_state == MP3_FORMAT_DONE || s_format_state == MP3_FORMAT_FAILED) {
        s_format_state = MP3_FORMAT_IDLE;
    }
}

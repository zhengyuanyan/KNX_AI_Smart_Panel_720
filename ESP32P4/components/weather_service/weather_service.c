/* Open-Meteo weather client of the home page card.
 *
 * Two HTTPS requests are made per update:
 *   1. api.open-meteo.com/v1/forecast  - current conditions, today's and
 *      yesterday's daily minimum / maximum temperature and today's maximum UV
 *      index (past_days=1 gives yesterday in the same daily array),
 *   2. air-quality-api.open-meteo.com/v1/air-quality - PM2.5 of the same
 *      position (optional: the card still works when this request fails).
 *
 * Only the handful of JSON numbers needed are picked out of the responses by
 * the small scanner below; the documents are flat objects of numbers, arrays of
 * numbers and strings, so a full JSON parser would be a lot of flash for
 * nothing. */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_netif_sntp.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "wifi_hosted.h"
#include "device_model.h"
#include "ui_event.h"
#include "weather_service.h"

static const char *TAG = "weather";

#define WEATHER_TASK_STACK      8192
#define WEATHER_TASK_PRIO       3
#define WEATHER_UPDATE_MS       (15 * 60 * 1000) /* refresh interval */
#define WEATHER_RETRY_MS        (60 * 1000)      /* retry after a failure */
#define WEATHER_WIFI_POLL_MS    2000
#define WEATHER_TIME_SYNC_WAIT_MS 20000
#define WEATHER_HTTP_TIMEOUT_MS 15000
#define WEATHER_BUF_SIZE        4096
/* Seconds since 2023-11-14: any time below means the clock was never set. */
#define WEATHER_TIME_VALID      1700000000

static weather_data_t s_data;
static SemaphoreHandle_t s_lock;
static SemaphoreHandle_t s_wake;
static TaskHandle_t s_task;
static char *s_http_buf;
static bool s_sntp_started;

/* ---------------- JSON helpers ---------------- */

static const char *skip_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) {
        p++;
    }
    return p;
}

/* Position just after the ':' of `"key":` inside [start, end). */
static const char *find_value(const char *start, const char *end, const char *key)
{
    size_t klen = strlen(key);
    const char *p = start;
    while (p < end) {
        const char *q = memchr(p, '"', (size_t)(end - p));
        if (q == NULL || (size_t)(end - q) < klen + 3) {
            return NULL;
        }
        if (memcmp(q + 1, key, klen) == 0 && q[klen + 1] == '"') {
            const char *r = skip_ws(q + klen + 2, end);
            if (r < end && *r == ':') {
                return r + 1;
            }
        }
        p = q + 1;
    }
    return NULL;
}

/* Inner range of the object that follows `"key":{ ... }`. */
static bool json_object(const char *json, const char *key, const char **start, const char **end)
{
    const char *json_end = json + strlen(json);
    const char *v = find_value(json, json_end, key);
    if (v == NULL) {
        return false;
    }
    v = skip_ws(v, json_end);
    if (v >= json_end || *v != '{') {
        return false;
    }
    int depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (const char *p = v; p < json_end; p++) {
        char c = *p;
        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
        } else if (c == '{') {
            depth++;
        } else if (c == '}') {
            depth--;
            if (depth == 0) {
                *start = v + 1;
                *end = p;
                return true;
            }
        }
    }
    return false;
}

static bool json_number(const char *start, const char *end, const char *key, double *out)
{
    const char *v = find_value(start, end, key);
    if (v == NULL) {
        return false;
    }
    v = skip_ws(v, end);
    char *value_end = NULL;
    double value = strtod(v, &value_end);
    if (value_end == v) {
        return false;
    }
    *out = value;
    return true;
}

/* Reads the first `max` numbers of the array that follows `"key":[ ... ]`. */
static int json_number_array(const char *start, const char *end, const char *key, double *out, int max)
{
    const char *v = find_value(start, end, key);
    if (v == NULL) {
        return 0;
    }
    v = skip_ws(v, end);
    if (v >= end || *v != '[') {
        return 0;
    }
    v++;
    int count = 0;
    while (v < end && count < max) {
        v = skip_ws(v, end);
        if (v >= end || *v == ']') {
            break;
        }
        if (*v == ',') {
            v++;
            continue;
        }
        char *value_end = NULL;
        double value = strtod(v, &value_end);
        if (value_end == v) {
            break;
        }
        out[count++] = value;
        v = value_end;
    }
    return count;
}

/* Extracts the string value of a flat JSON key ("city": "北京市"). Only the
 * escapes a place name can contain are handled. */
static bool json_string(const char *json, const char *key, char *out, size_t len)
{
    const char *end = json + strlen(json);
    const char *v = find_value(json, end, key);
    if (v == NULL) {
        return false;
    }
    v = skip_ws(v, end);
    if (v >= end || *v != '"') {
        return false;
    }
    v++;
    size_t pos = 0;
    while (v < end && *v != '"' && pos + 1 < len) {
        if (*v == '\\' && v + 1 < end) {
            char esc = v[1];
            if (esc == 'u') {
                v += 6; /* \uXXXX: the zh responses send raw UTF-8 already */
                continue;
            }
            v++;
            if (esc == 'n' || esc == 'r' || esc == 't') {
                continue;
            }
        }
        if (v < end) {
            out[pos++] = *v++;
        }
    }
    out[pos] = '\0';
    return pos > 0;
}

/* ---------------- HTTP ---------------- */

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
        if (sink->len + len < sink->cap) {
            memcpy(sink->buf + sink->len, evt->data, len);
            sink->len += len;
        } else {
            sink->overflow = true;
        }
    }
    return ESP_OK;
}

/* GET `url` into `out`; returns the body length or -1 on any failure. */
static int http_get(const char *url, char *out, size_t cap)
{
    http_sink_t sink = {.buf = out, .len = 0, .cap = cap, .overflow = false};
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = WEATHER_HTTP_TIMEOUT_MS,
        .event_handler = http_event_cb,
        .user_data = &sink,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 1024,
        .buffer_size_tx = 512,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        ESP_LOGW(TAG, "cannot create the HTTP client");
        return -1;
    }
    esp_err_t err = esp_http_client_perform(client);
    int status = (err == ESP_OK) ? esp_http_client_get_status_code(client) : 0;
    esp_http_client_cleanup(client);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "request failed: %s", esp_err_to_name(err));
        return -1;
    }
    if (status != 200) {
        ESP_LOGW(TAG, "server answered HTTP %d", status);
        return -1;
    }
    if (sink.overflow) {
        ESP_LOGW(TAG, "response longer than %u bytes", (unsigned)cap);
        return -1;
    }
    out[sink.len] = '\0';
    return (int)sink.len;
}

/* ---------------- WMO code mapping ---------------- */

static weather_kind_t kind_from_wmo(int code, float wind_ms)
{
    weather_kind_t kind;
    switch (code) {
    case 0:
        kind = WEATHER_KIND_SUNNY;
        break;
    case 1:
    case 2:
        kind = WEATHER_KIND_PARTLY_CLOUDY;
        break;
    case 3:
        kind = WEATHER_KIND_CLOUDY;
        break;
    case 45:
    case 48:
        return WEATHER_KIND_FOGGY;
    case 51:
    case 53:
    case 55:
    case 56:
    case 57:
    case 61:
    case 63:
    case 65:
    case 66:
    case 67:
    case 80:
    case 81:
    case 82:
        return WEATHER_KIND_RAINY;
    case 71:
    case 73:
    case 75:
    case 77:
    case 85:
    case 86:
        return WEATHER_KIND_SNOWY;
    case 95:
    case 96:
    case 99:
        return WEATHER_KIND_THUNDERSTORM;
    default:
        kind = WEATHER_KIND_CLOUDY;
        break;
    }
    /* No WMO code for a gale: the wind animation takes over on a clear day
     * once the wind reaches a fresh breeze (10.8 m/s). */
    if (wind_ms >= 10.8f) {
        return WEATHER_KIND_WINDY;
    }
    return kind;
}

static void summary_from_wmo(int code, bool is_day, char *buf, size_t len)
{
    const char *text;
    switch (code) {
    case 0:
        text = is_day ? "今天天气晴朗" : "今天夜间晴朗";
        break;
    case 1:
        text = "今天天气晴间多云";
        break;
    case 2:
        text = "今天天气多云";
        break;
    case 3:
        text = "今天天气阴";
        break;
    case 45:
    case 48:
        text = "今天有雾";
        break;
    case 51:
    case 53:
    case 55:
    case 56:
    case 57:
        text = "今天有毛毛雨";
        break;
    case 61:
    case 63:
    case 65:
        text = "今天有雨";
        break;
    case 66:
    case 67:
        text = "今天有冻雨";
        break;
    case 71:
    case 73:
    case 75:
    case 77:
        text = "今天有雪";
        break;
    case 80:
    case 81:
    case 82:
        text = "今天有阵雨";
        break;
    case 85:
    case 86:
        text = "今天有阵雪";
        break;
    case 95:
    case 96:
    case 99:
        text = "今天有雷阵雨";
        break;
    default:
        text = "今天天气多云";
        break;
    }
    snprintf(buf, len, "%s", text);
}

/* ---------------- update ---------------- */

static bool parse_forecast(const char *json, weather_data_t *out)
{
    const char *cur_s = NULL;
    const char *cur_e = NULL;
    if (!json_object(json, "current", &cur_s, &cur_e)) {
        ESP_LOGW(TAG, "forecast response has no current block");
        return false;
    }
    double temp = 0, feels = 0, humidity = 0, wind = 0, wind_dir = 0, code = 0, is_day = 1;
    if (!json_number(cur_s, cur_e, "temperature_2m", &temp) ||
        !json_number(cur_s, cur_e, "weather_code", &code)) {
        ESP_LOGW(TAG, "forecast response misses temperature / weather code");
        return false;
    }
    json_number(cur_s, cur_e, "apparent_temperature", &feels);
    json_number(cur_s, cur_e, "relative_humidity_2m", &humidity);
    json_number(cur_s, cur_e, "wind_speed_10m", &wind);
    json_number(cur_s, cur_e, "wind_direction_10m", &wind_dir);
    json_number(cur_s, cur_e, "is_day", &is_day);

    out->temp_c = (float)temp;
    out->feels_c = (float)feels;
    out->humidity_pct = (float)humidity;
    out->wind_ms = (float)wind;
    out->wind_deg = (float)wind_dir;
    out->wmo_code = (int)code;
    out->is_day = is_day >= 0.5;
    out->kind = kind_from_wmo(out->wmo_code, out->wind_ms);
    summary_from_wmo(out->wmo_code, out->is_day, out->summary, sizeof(out->summary));

    out->today_max_c = out->temp_c;
    out->today_min_c = out->temp_c;
    out->yesterday_max_c = out->temp_c;
    out->uv_max = 0.0f;

    const char *day_s = NULL;
    const char *day_e = NULL;
    if (json_object(json, "daily", &day_s, &day_e)) {
        /* past_days=1 & forecast_days=1: index 0 = yesterday, index 1 = today. */
        double values[2] = {0};
        if (json_number_array(day_s, day_e, "temperature_2m_max", values, 2) == 2) {
            out->yesterday_max_c = (float)values[0];
            out->today_max_c = (float)values[1];
        }
        if (json_number_array(day_s, day_e, "temperature_2m_min", values, 2) == 2) {
            out->today_min_c = (float)values[1];
        }
        if (json_number_array(day_s, day_e, "uv_index_max", values, 2) >= 1) {
            out->uv_max = (float)values[1];
        }
    }
    return true;
}

static bool fetch_air_quality(float lat, float lon, float *pm25)
{
    char url[224];
    snprintf(url, sizeof(url),
             "https://air-quality-api.open-meteo.com/v1/air-quality?latitude=%.4f&longitude=%.4f"
             "&current=pm2_5&timezone=auto",
             (double)lat, (double)lon);
    if (http_get(url, s_http_buf, WEATHER_BUF_SIZE) < 0) {
        return false;
    }
    const char *cur_s = NULL;
    const char *cur_e = NULL;
    double value = 0;
    if (!json_object(s_http_buf, "current", &cur_s, &cur_e) || !json_number(cur_s, cur_e, "pm2_5", &value)) {
        return false;
    }
    *pm25 = (float)value;
    return true;
}

/* Chinese place name of a position (reverse geocoding, cached per position):
 * "北京市西城区" style text for the card header. The ETS location text is used
 * when it already is Chinese, so the request is only made for ASCII names. */
static bool location_is_chinese(const char *text)
{
    for (const char *p = text; *p != '\0'; p++) {
        if ((unsigned char)*p >= 0x80) {
            return true;
        }
    }
    return false;
}

static char s_zh_location[48];
static float s_zh_lat;
static float s_zh_lon;
static bool s_zh_valid;

static bool reverse_geocode_zh(float lat, float lon, char *out, size_t len)
{
    if (s_zh_valid && fabsf(s_zh_lat - lat) < 0.01f && fabsf(s_zh_lon - lon) < 0.01f) {
        snprintf(out, len, "%s", s_zh_location);
        return s_zh_location[0] != '\0';
    }
    char url[192];
    snprintf(url, sizeof(url),
             "https://api.bigdatacloud.net/data/reverse-geocode-client?latitude=%.4f&longitude=%.4f"
             "&localityLanguage=zh",
             (double)lat, (double)lon);
    if (http_get(url, s_http_buf, WEATHER_BUF_SIZE) < 0) {
        return false;
    }
    char city[24] = {0};
    char locality[24] = {0};
    char subdivision[24] = {0};
    json_string(s_http_buf, "city", city, sizeof(city));
    json_string(s_http_buf, "locality", locality, sizeof(locality));
    json_string(s_http_buf, "principalSubdivision", subdivision, sizeof(subdivision));

    char text[48];
    if (city[0] != '\0' && locality[0] != '\0' && strcmp(city, locality) != 0) {
        snprintf(text, sizeof(text), "%s%s", city, locality);
    } else if (city[0] != '\0') {
        snprintf(text, sizeof(text), "%s", city);
    } else if (subdivision[0] != '\0') {
        snprintf(text, sizeof(text), "%s", subdivision);
    } else {
        text[0] = '\0';
    }
    if (text[0] == '\0') {
        return false;
    }
    snprintf(s_zh_location, sizeof(s_zh_location), "%s", text);
    s_zh_lat = lat;
    s_zh_lon = lon;
    s_zh_valid = true;
    snprintf(out, len, "%s", text);
    ESP_LOGI(TAG, "position name: %s", text);
    return true;
}

static bool update_once(void)
{
    dm_ui_location_t loc;
    dm_ui_location(&loc);
    float lat = loc.latitude;
    float lon = loc.longitude;
    if (lat < -90.0f || lat > 90.0f || lon < -180.0f || lon > 180.0f) {
        lat = 39.9333f;
        lon = 116.3333f;
    }

    char url[352];
    snprintf(url, sizeof(url),
             "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
             "&current=temperature_2m,relative_humidity_2m,apparent_temperature,is_day,weather_code,"
             "wind_speed_10m,wind_direction_10m"
             "&daily=temperature_2m_max,temperature_2m_min,uv_index_max&past_days=1&forecast_days=1"
             "&timezone=auto&wind_speed_unit=ms",
             (double)lat, (double)lon);
    if (http_get(url, s_http_buf, WEATHER_BUF_SIZE) < 0) {
        return false;
    }

    weather_data_t fresh;
    memset(&fresh, 0, sizeof(fresh));
    if (!parse_forecast(s_http_buf, &fresh)) {
        return false;
    }
    fresh.location[0] = '\0';
    if (location_is_chinese(loc.name)) {
        snprintf(fresh.location, sizeof(fresh.location), "%s", loc.name);
    } else {
        char zh[sizeof(fresh.location)];
        if (reverse_geocode_zh(lat, lon, zh, sizeof(zh))) {
            snprintf(fresh.location, sizeof(fresh.location), "%s", zh);
        } else {
            snprintf(fresh.location, sizeof(fresh.location), "%s", loc.name);
        }
    }
    if (fresh.location[0] == '\0') {
        snprintf(fresh.location, sizeof(fresh.location), "%.2f, %.2f", (double)lat, (double)lon);
    }
    fresh.valid = true;
    fresh.online = true;
    fresh.pm25_valid = fetch_air_quality(lat, lon, &fresh.pm25);
    fresh.updated_ms = esp_timer_get_time() / 1000;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_data = fresh;
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "weather updated for %s (%.3f, %.3f): %.1f C, feels %.1f C, %u %%, wind %.1f m/s from %.0f deg, "
                  "code %d, %s, today %.1f..%.1f C (yesterday max %.1f C), UV %.1f, PM2.5 %.1f (%s)",
             fresh.location, (double)lat, (double)lon, (double)fresh.temp_c, (double)fresh.feels_c,
             (unsigned)fresh.humidity_pct, (double)fresh.wind_ms, (double)fresh.wind_deg, fresh.wmo_code,
             fresh.summary, (double)fresh.today_min_c, (double)fresh.today_max_c, (double)fresh.yesterday_max_c,
             (double)fresh.uv_max, (double)fresh.pm25, fresh.pm25_valid ? "ok" : "unavailable");
    return true;
}

static void post_event(void)
{
    ui_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = UI_EVENT_WEATHER;
    evt.value = s_data.online ? 1 : 0;
    evt.aux = (int32_t)s_data.kind;
    ui_event_post(&evt);
}

/* SNTP gives the clock the certificate check of the HTTPS request needs. */
static bool time_sync(void)
{
    if (!s_sntp_started) {
        esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
        if (esp_netif_sntp_init(&cfg) != ESP_OK) {
            ESP_LOGW(TAG, "cannot start SNTP");
            return false;
        }
        s_sntp_started = true;
    }
    int64_t start = esp_timer_get_time() / 1000;
    while (time(NULL) < WEATHER_TIME_VALID) {
        if (esp_timer_get_time() / 1000 - start > WEATHER_TIME_SYNC_WAIT_MS) {
            ESP_LOGW(TAG, "clock not synchronised yet, the TLS certificate check may fail");
            return false;
        }
        if (!wifi_hosted_is_connected()) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    return true;
}

static void weather_task(void *arg)
{
    (void)arg;
    bool synced = false;
    for (;;) {
        if (!wifi_hosted_is_connected()) {
            synced = false;
            xSemaphoreTake(s_wake, pdMS_TO_TICKS(WEATHER_WIFI_POLL_MS));
            continue;
        }
        if (!synced) {
            synced = time_sync();
        }
        bool ok = update_once();
        if (!ok) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_data.online = false;
            xSemaphoreGive(s_lock);
        }
        post_event();
        /* Wait for the next refresh; a wake-up while the panel is here asks
         * for an immediate update (see weather_service_refresh()). */
        if (xSemaphoreTake(s_wake, pdMS_TO_TICKS(ok ? WEATHER_UPDATE_MS : WEATHER_RETRY_MS)) == pdTRUE) {
            /* Drain a wake-up that arrived while the last update was running. */
            vTaskDelay(pdMS_TO_TICKS(50));
            while (xSemaphoreTake(s_wake, 0) == pdTRUE) {
            }
        }
    }
}

/* ---------------- public API ---------------- */

esp_err_t weather_service_start(void)
{
    if (s_task != NULL) {
        return ESP_OK;
    }
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
    }
    if (s_wake == NULL) {
        s_wake = xSemaphoreCreateBinary();
    }
    if (s_http_buf == NULL) {
        s_http_buf = heap_caps_malloc(WEATHER_BUF_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_lock == NULL || s_wake == NULL || s_http_buf == NULL) {
        ESP_LOGE(TAG, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    snprintf(s_data.location, sizeof(s_data.location), "%s", "当前位置");
    if (xTaskCreateWithCaps(weather_task, "weather", WEATHER_TASK_STACK, NULL, WEATHER_TASK_PRIO, &s_task,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGW(TAG, "cannot create the task in PSRAM, using internal RAM");
        if (xTaskCreate(weather_task, "weather", WEATHER_TASK_STACK, NULL, WEATHER_TASK_PRIO, &s_task) != pdPASS) {
            ESP_LOGE(TAG, "cannot create the weather task");
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

bool weather_service_get(weather_data_t *out)
{
    if (out == NULL || s_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_data;
    bool valid = s_data.valid;
    xSemaphoreGive(s_lock);
    return valid;
}

void weather_service_refresh(void)
{
    if (s_wake != NULL) {
        xSemaphoreGive(s_wake);
    }
}

const char *weather_kind_name(weather_kind_t kind)
{
    static const char *const names[WEATHER_KIND_COUNT] = {
        "sunny", "partly_cloudy", "cloudy", "rainy", "snowy", "thunderstorm", "foggy", "windy",
    };
    return (kind < WEATHER_KIND_COUNT) ? names[kind] : names[WEATHER_KIND_CLOUDY];
}

const char *weather_kind_text(weather_kind_t kind)
{
    static const char *const texts[WEATHER_KIND_COUNT] = {
        "晴", "多云", "阴", "雨", "雪", "雷阵雨", "雾", "大风",
    };
    return (kind < WEATHER_KIND_COUNT) ? texts[kind] : texts[WEATHER_KIND_CLOUDY];
}

weather_level_t weather_uv_level(float uv_max)
{
    if (uv_max < 3.0f) {
        return WEATHER_LEVEL_GOOD;
    }
    if (uv_max < 6.0f) {
        return WEATHER_LEVEL_MODERATE;
    }
    if (uv_max < 8.0f) {
        return WEATHER_LEVEL_POOR;
    }
    return WEATHER_LEVEL_BAD;
}

weather_level_t weather_pm_level(float pm25)
{
    if (pm25 <= 35.0f) {
        return WEATHER_LEVEL_GOOD;
    }
    if (pm25 <= 75.0f) {
        return WEATHER_LEVEL_MODERATE;
    }
    if (pm25 <= 150.0f) {
        return WEATHER_LEVEL_POOR;
    }
    return WEATHER_LEVEL_BAD;
}

const char *weather_uv_level_text(weather_level_t level)
{
    static const char *const texts[4] = {"弱", "中等", "强", "很强"};
    return texts[(level <= WEATHER_LEVEL_BAD) ? (int)level : 0];
}

const char *weather_pm_level_text(weather_level_t level)
{
    static const char *const texts[4] = {"优", "良", "轻度", "重度"};
    return texts[(level <= WEATHER_LEVEL_BAD) ? (int)level : 0];
}

const char *weather_wind_dir_text(float deg)
{
    static const char *const dirs[8] = {"北风", "东北风", "东风", "东南风", "南风", "西南风", "西风", "西北风"};
    float d = deg;
    while (d < 0.0f) {
        d += 360.0f;
    }
    while (d >= 360.0f) {
        d -= 360.0f;
    }
    int index = (int)((d + 22.5f) / 45.0f) % 8;
    return dirs[index];
}

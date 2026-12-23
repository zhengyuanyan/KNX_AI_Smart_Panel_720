#pragma once

/* Weather data of the home page card.
 *
 * The service reads the panel position from the ETS parameters ("地点经纬度设置":
 * latitude / longitude in degrees and minutes, hemisphere, and the 18 character
 * location text) and asks Open-Meteo for the current conditions and the daily
 * values (https://open-meteo.com, no API key needed) as soon as Wi-Fi is
 * connected. The results are cached here and announced with UI_EVENT_WEATHER;
 * the card renders them and picks the matching Lottie animation
 * (weather_sunny/partly_cloudy/cloudy/rainy/snowy/thunderstorm/foggy/windy.json
 * on the W25Q128).
 *
 * The HTTPS request runs in its own task (never on the UI task) and needs a
 * correct clock for the certificate check, so SNTP is started once the station
 * is connected. */

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The eight weather animations stored on the W25Q128. */
typedef enum {
    WEATHER_KIND_SUNNY = 0,
    WEATHER_KIND_PARTLY_CLOUDY,
    WEATHER_KIND_CLOUDY,
    WEATHER_KIND_RAINY,
    WEATHER_KIND_SNOWY,
    WEATHER_KIND_THUNDERSTORM,
    WEATHER_KIND_FOGGY,
    WEATHER_KIND_WINDY,
    WEATHER_KIND_COUNT
} weather_kind_t;

/* Air quality / UV index classes, mapped to theme colours by the UI. */
typedef enum {
    WEATHER_LEVEL_GOOD = 0,
    WEATHER_LEVEL_MODERATE,
    WEATHER_LEVEL_POOR,
    WEATHER_LEVEL_BAD,
} weather_level_t;

typedef struct {
    bool valid;              /* at least one successful update (data may be old) */
    bool online;             /* the last update succeeded */
    weather_kind_t kind;     /* animation of the current condition */
    bool is_day;
    float temp_c;            /* current temperature */
    float feels_c;           /* apparent temperature */
    float humidity_pct;      /* relative humidity */
    float wind_ms;           /* wind speed, m/s */
    float wind_deg;          /* wind direction, degrees (0 = north) */
    int wmo_code;            /* WMO weather code of the current condition */
    float uv_max;            /* today's maximum UV index */
    float pm25;              /* PM2.5 in ug/m3 */
    bool pm25_valid;
    float today_max_c;
    float today_min_c;
    float yesterday_max_c;
    char summary[40];        /* e.g. "今天天气多云" */
    char location[48];       /* location text of the ETS parameters (Chinese) */
    int64_t updated_ms;      /* esp_timer time of the last successful update */
} weather_data_t;

/* Starts the background update task (idempotent). */
esp_err_t weather_service_start(void);

/* Copies the cached weather data; returns false while no update has succeeded. */
bool weather_service_get(weather_data_t *out);

/* Asks the task for an immediate update (called when the home page is shown). */
void weather_service_refresh(void);

/* "sunny" ... "windy": the name used in the animation file name. */
const char *weather_kind_name(weather_kind_t kind);
/* Chinese description of the animation ("晴", "多云", ...). */
const char *weather_kind_text(weather_kind_t kind);

weather_level_t weather_uv_level(float uv_max);
weather_level_t weather_pm_level(float pm25);
/* "弱" / "中等" / "强" / "很强" and "优" / "良" / "轻度" / "重度". */
const char *weather_uv_level_text(weather_level_t level);
const char *weather_pm_level_text(weather_level_t level);
/* "北风" / "东北风" / ... for a wind direction in degrees. */
const char *weather_wind_dir_text(float deg);

#ifdef __cplusplus
}
#endif

#pragma once

/* Weather card of the home page.
 *
 * Shows the position (ETS "地点经纬度设置"), the current temperature, the weather
 * of the day and the difference to yesterday next to the animated weather
 * symbol (Lottie JSON from the W25Q128, see components/weather_service), plus
 * tiles for UV index, PM2.5, feels-like temperature, humidity and wind.
 * The values come from weather_service; ui_weather_card_refresh() re-reads
 * them and is called for UI_EVENT_WEATHER and when the home page is shown. */

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Builds the card inside `parent` with a total width of `width` pixels (0 =
 * fill the page width) and fills in the cached weather data. */
lv_obj_t *ui_weather_card_create(lv_obj_t *parent, lv_coord_t width);

/* Re-reads the weather data (and switches the animation when it changed). */
void ui_weather_card_refresh(void);

/* Releases the animation, its frame buffer and the JSON buffer. */
void ui_weather_card_destroy(void);

#ifdef __cplusplus
}
#endif

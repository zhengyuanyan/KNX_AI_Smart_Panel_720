#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_EVENT_TEXT_MAX        48
#define UI_EVENT_QUEUE_LENGTH    16
#define UI_EVENT_MAX_SUBSCRIBERS 32

typedef enum {
    UI_EVENT_NONE = 0,
    UI_EVENT_THEME_CHANGED,
    UI_EVENT_PAGE_CHANGED,
    UI_EVENT_KNX_STATUS,
    UI_EVENT_WIFI_STATUS,   /* value: bit0 = Wi-Fi on, bit1 = connected */
    UI_EVENT_TIME_CHANGED,
    UI_EVENT_DEVICE_STATE,
    UI_EVENT_DEVICE_VALUE,
    UI_EVENT_SYSTEM_VALUE, /* panel object (dm_system_t) changed, id = dm_system_t */
    UI_EVENT_SCENE_ACTIVATED,
    UI_EVENT_AUDIO_STATE,
    UI_EVENT_MUSIC,          /* value: mp3_player_state_t, aux: 1 = track changed */
    UI_EVENT_WIFI_SCAN_DONE, /* value = number of access points found */
    UI_EVENT_BT_STATUS,      /* value: bit0 = BT on, bit1 = connected, bit2 = streaming */
    UI_EVENT_WEATHER,        /* value: 1 = last Open-Meteo update succeeded, aux = weather_kind_t */
    UI_EVENT_CUSTOM = 0x100,
} ui_event_type_t;

/* Small, fixed-size event payload so events can be queued across tasks safely.
 * `id` identifies the source object (device id, page id, etc.), `value`/`aux`
 * carry numeric state and `text` optional short text. */
typedef struct {
    ui_event_type_t type;
    uint32_t id;
    int32_t value;
    int32_t aux;
    char text[UI_EVENT_TEXT_MAX];
} ui_event_t;

typedef void (*ui_event_handler_t)(const ui_event_t *evt, void *user_data);

esp_err_t ui_event_init(void);
esp_err_t ui_event_subscribe(ui_event_type_t type, ui_event_handler_t handler, void *user_data);
esp_err_t ui_event_unsubscribe(ui_event_type_t type, ui_event_handler_t handler, void *user_data);

/* Thread-safe: enqueue an event for delivery on the UI task. When the queue is
 * full the event is dropped and counted in ui_event_dropped_count(). */
esp_err_t ui_event_post(const ui_event_t *evt);

/* Runs on the UI task (inside the LVGL lock). Delivers queued events to all
 * matching subscribers. */
void ui_event_dispatch(void);
uint32_t ui_event_dropped_count(void);

#ifdef __cplusplus
}
#endif

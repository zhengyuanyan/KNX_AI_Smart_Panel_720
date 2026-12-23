#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "knx_service.h"
#include "knx_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Device model: rooms -> devices -> fields. Every field is bound to a KNX
 * group object (KO number assigned in ETS) through knx_service. Field changes
 * are reported to the UI layer via ui_event (UI_EVENT_DEVICE_VALUE /
 * UI_EVENT_DEVICE_STATE).
 *
 * The model content is generated from the ETS application definition
 * KNX_Smart_Panel_720.xml by tools/gen_device_model.py (see
 * device_model_xml.c / device_model_xml.h). Device model tables are loaded by
 * device_model_load_xml(). Panel level objects of the application (date, time,
 * screen, proximity, ...) are exposed through the dm_system_*() API. */

#define DM_ROOM_MAX    16
#define DM_DEVICE_MAX  48
#define DM_FIELD_MAX   160
#define DM_SYSTEM_MAX  16

typedef enum {
    DM_KIND_LIGHT = 0,        /* on/off light */
    DM_KIND_DIMMER,           /* dimmable light with level feedback */
    DM_KIND_AIR_CONDITIONER,
    DM_KIND_CURTAIN,          /* blind / shutter / curtain */
    DM_KIND_SCENE_PANEL,      /* scene control */
    DM_KIND_SENSOR,           /* multi sensor (temperature, air quality) */
    DM_KIND_FLOOR_HEATING,    /* underfloor heating thermostat */
    DM_KIND_SOCKET,           /* switched socket */
    DM_KIND_MAX
} dm_device_kind_t;

typedef enum {
    DM_FIELD_POWER = 0,       /* bool: on/off */
    DM_FIELD_LEVEL,           /* u8: brightness/dimming level 0..100 % */
    DM_FIELD_POSITION,        /* u8: curtain position 0..100 % */
    DM_FIELD_TARGET_TEMP,     /* float: setpoint temperature (DPT 9.001) */
    DM_FIELD_CURRENT_TEMP,    /* float: measured temperature (DPT 9.001) */
    DM_FIELD_MODE,            /* u8: HVAC mode (DPT 20.102) */
    DM_FIELD_FAN,             /* u8: fan speed 0..100 % */
    DM_FIELD_HUMIDITY,        /* float: relative humidity % */
    DM_FIELD_PM25,            /* u16: PM2.5 ug/m3 */
    DM_FIELD_CO2,             /* u16: CO2 ppm */
    DM_FIELD_SCENE,           /* scene number (+ learn flag) */
    DM_FIELD_COLOR,           /* rgbw colour */
    DM_FIELD_ACTIVE,          /* bool: generic active state (scene running, motion...) */
    DM_FIELD_LOCK,            /* bool: local operation of the channel is locked */
    DM_FIELD_COUNT
} dm_field_type_t;

/* Panel level objects of the ETS application (not user devices). */
typedef enum {
    DM_SYS_IN_OPERATION = 0,      /* DPT 1.001  "in operation" heartbeat */
    DM_SYS_DATE,                  /* DPT 11.001 date */
    DM_SYS_TIME,                  /* DPT 10.001 time */
    DM_SYS_SCREEN_BRIGHTNESS,     /* DPT 5.001  screen brightness (bus command) */
    DM_SYS_SCREEN_LOCK,           /* DPT 1.003  screen locked */
    DM_SYS_SCREEN_ON,             /* DPT 1.001  screen on/off */
    DM_SYS_NIGHT_MODE,            /* DPT 1.024  night mode */
    DM_SYS_SUMMER_TIME,           /* DPT 1.003  summer time status */
    DM_SYS_PROXIMITY_ENABLE,      /* DPT 1.003  disable/enable proximity function */
    DM_SYS_PROXIMITY_INPUT,       /* DPT 1.001  proximity input */
    DM_SYS_PROXIMITY_OUTPUT,      /* DPT 1.001  proximity output */
    DM_SYS_MAIN_SCENE,            /* DPT 17.001 main scene trigger */
    DM_SYS_COUNT
} dm_system_t;

typedef struct {
    dm_system_t id;
    const char *name;
    uint16_t ko;
    knx_dpt_t dpt;
    knx_value_t value;
    bool valid;
} dm_system_field_t;

typedef struct {
    uint8_t id;
    char name[24];
} dm_room_t;

typedef struct {
    uint8_t id;
    uint8_t room_id;
    dm_device_kind_t kind;
    uint8_t channel;          /* KNX channel number from the XML (0 = none) */
    uint8_t function;         /* KNX channel function (F_Function), 0 = none */
    char name[24];
    char icon[16];            /* icon name from the XML (light, sensor, ...) */
    char glyph[8];            /* display glyph taken from the XML icon name */
    uint32_t field_mask;      /* bit n set when the device has a field of type n */
} dm_device_t;

typedef struct {
    uint8_t id;
    uint8_t device_id;
    dm_field_type_t type;
    char name[32];
    uint16_t ko;              /* KNX group object number (1..KNX_KO_MAX-1) */
    uint16_t ko_fb;           /* optional status/feedback group object number, 0 = none */
    bool bound;
    knx_dpt_t dpt;
    knx_value_t value;
    bool valid;
    uint32_t last_update_ms;
    uint32_t rx_count;
} dm_field_t;

/* Lifecycle */
esp_err_t device_model_init(void);

/* Construction */
int dm_room_add(const char *name);
int dm_device_add(uint8_t room_id, dm_device_kind_t kind, const char *name, const char *icon);
/* Attaches the XML function details (display glyph, KNX channel number and
 * function) to a device created with dm_device_add(). */
void dm_device_configure(uint8_t device_id, const char *glyph, uint8_t channel, uint8_t function);
/* Registers the field and binds it to KNX group object `ko`; returns field id (>=0) or -1. */
int dm_field_add(uint8_t device_id, dm_field_type_t type, const char *name, uint16_t ko,
                 const char *dpt_text);
/* Same as dm_field_add() plus an optional status/feedback group object `ko_fb`
 * (0 = none). The command object is written, both objects update the field. */
int dm_field_add_ex(uint8_t device_id, dm_field_type_t type, const char *name, uint16_t ko,
                    uint16_t ko_fb, const char *dpt_text);

/* Lookup / iteration */
int dm_room_count(void);
const dm_room_t *dm_room_get(int index);
int dm_device_count(void);
const dm_device_t *dm_device_get(int index);
const dm_device_t *dm_device_find(uint8_t device_id);
/* Device bound to a KNX channel number (1..80) of the XML, NULL when none. */
const dm_device_t *dm_device_find_channel(uint8_t channel);
int dm_field_count(void);
const dm_field_t *dm_field_get(uint8_t field_id);
int dm_field_find(uint8_t device_id, dm_field_type_t type);

/* Control (writes go to the bus when the device is ETS configured and update
 * the local value immediately) */
esp_err_t dm_field_write(uint8_t field_id, const knx_value_t *value);
esp_err_t dm_field_request_read(uint8_t field_id);

esp_err_t dm_set_power(uint8_t device_id, bool on);
esp_err_t dm_set_level(uint8_t device_id, uint8_t level);
esp_err_t dm_set_position(uint8_t device_id, uint8_t position);
esp_err_t dm_set_target_temp(uint8_t device_id, float celsius);
esp_err_t dm_set_mode(uint8_t device_id, uint8_t mode);
esp_err_t dm_set_fan(uint8_t device_id, uint8_t percent);
esp_err_t dm_activate_scene(uint8_t device_id, uint8_t scene_number);
esp_err_t dm_set_color(uint8_t device_id, uint8_t r, uint8_t g, uint8_t b, uint8_t w);

/* State access (returns false when the field has never been updated) */
bool dm_field_get_value(uint8_t field_id, knx_value_t *out);
bool dm_get_bool(uint8_t device_id, dm_field_type_t type, bool *out);
bool dm_get_int(uint8_t device_id, dm_field_type_t type, int32_t *out);
bool dm_get_float(uint8_t device_id, dm_field_type_t type, float *out);
bool dm_field_is_valid(uint8_t field_id);

/* Panel level objects (date, time, screen, proximity, ...) generated from the
 * ETS application definition. They are bound like fields but are not part of
 * the room/device model. */
int dm_system_count(void);
const dm_system_field_t *dm_system_get(int index);
const dm_system_field_t *dm_system_get_by_id(dm_system_t id);
bool dm_system_value(dm_system_t id, knx_value_t *out);
esp_err_t dm_system_write(dm_system_t id, const knx_value_t *value);
esp_err_t dm_system_request_read(dm_system_t id);

/* Loads the device model generated from KNX_Smart_Panel_720.xml. When the
 * device has been programmed by ETS (knx_service_configured()), the KNX
 * channels and the UI structure are read from the ETS parameter memory using
 * the addresses of KNX_Smart_Panel_720.h; otherwise the XML defaults are used. */
esp_err_t device_model_load_xml(void);

/* ---------------- effective UI structure ----------------
 * Home page items, function pages and navigation functions of the panel. The
 * values come from the ETS parameter memory when the device is programmed and
 * from the XML defaults generated out of KNX_Smart_Panel_720.xml otherwise.
 * DM_UI_NAV_COUNT is the number of Associated_function_1..4 entries. */
#define DM_UI_NAV_COUNT 4

typedef struct {
    uint8_t kind;        /* HP_IconDisplay value: 1 内部温度, 2 内部湿度, ... */
    uint8_t device_id;   /* runtime device id carrying the value, 0xFF = none */
    uint8_t field_type;  /* dm_field_type_t of the value, 0xFF = none */
    char name[24];
    char unit[8];
} dm_ui_home_item_t;

typedef struct {
    uint8_t number;         /* function page number (1..15) */
    uint8_t display_mode;   /* 0 = single function, 1 = multiple functions */
    uint8_t show_in_menu;   /* Show_in_bottom_menu: 1 = entry in the bottom navigation
                             * bar, 0 = opened as a sub-page (back button, no bar) */
    uint8_t single_channel; /* Function_4, used when display_mode == 0 */
    uint8_t icon_slots;     /* Number_of_function_icons (max 6) */
    uint8_t icons[6];       /* 0 = none, 1..80 channel, 81..95 linked page */
    char name[24];
} dm_ui_page_t;

/* Re-reads the UI structure from the ETS parameters / XML defaults. Called by
 * device_model_load_xml(); exposed for tests. */
void dm_ui_refresh(void);
/* True when the ETS parameter memory is the source (device programmed by ETS). */
bool dm_ui_uses_ets(void);
int dm_ui_home_item_count(void);
const dm_ui_home_item_t *dm_ui_home_item(int index);
int dm_ui_page_count(void);
const dm_ui_page_t *dm_ui_page(int index);
/* Associated_function_1..4: 0 = none, 1..80 channel, 81..95 linked page. */
uint8_t dm_ui_nav_function(int index);

/* Panel position, read from the ETS "地点经纬度设置" parameters (latitude and
 * longitude in degrees and minutes plus the hemisphere bits) together with the
 * location text. The home weather card asks Open-Meteo for this position. The
 * XML defaults are 39°56' N 116°20' E, "Beijing, China" (also used while the
 * device has not been programmed by ETS). */
typedef struct {
    float latitude;   /* degrees, south is negative */
    float longitude;  /* degrees, west is negative */
    char name[24];    /* location text of the parameter, may be empty */
} dm_ui_location_t;

void dm_ui_location(dm_ui_location_t *out);

/* Time zone of the panel, read from the ETS parameter "Time difference from
 * Universal Time (UTC+)" (G_UTC enum, XML default 27 = UTC+8): minutes east of
 * UTC, e.g. 480 for UTC+8 and -210 for UTC-3:30. The status bar clock uses it
 * for the local time of the NTP sync. */
int16_t dm_ui_timezone_minutes(void);

/* Exercises the model locally (write -> read back) and reports KNX state. */
bool device_model_selftest(void);

#ifdef __cplusplus
}
#endif

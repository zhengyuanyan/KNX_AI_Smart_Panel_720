/* Effective UI structure of the panel (home page items, function pages and
 * navigation functions), read straight from the ETS parameters with the macros
 * of the application header (knxprod.h, generated from KNX_Smart_Panel_720.h):
 *
 *   Home page items : Display_function / Display_function_2 (HP_IconDisplay),
 *                     description texts and Temperature_display_units
 *   Navigation      : Associated_function_1..4
 *   Location        : Latitude / Longitude (hemisphere bits), degrees and
 *                     minutes of both and the location text (weather card)
 *   Function pages  : Number_of_pages_Max_15 and, per page, the Page module
 *                     instance at DM_XML_PAGE_PARAM_BASE + 48 * (n - 1)
 *
 * The parameter bytes come from the ETS parameter memory once the device has
 * been programmed, otherwise from the XML default parameter image
 * (dm_xml_param_defaults, registered by device_model_load_xml()). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "device_model.h"
#include "device_model_xml.h"
#include "knx_app.h"

static const char *TAG = "device_ui";

#define DM_UI_HOME_MAX 2
#define DM_UI_PAGE_MAX 15
#define UI_TEXT_LEN 24

static bool s_ets;
static dm_ui_home_item_t s_home[DM_UI_HOME_MAX];
static int s_home_count;
static dm_ui_page_t s_pages[DM_UI_PAGE_MAX];
static int s_page_count;
static uint8_t s_nav[DM_UI_NAV_COUNT];
static dm_ui_location_t s_location;

static void copy_text(char *dst, size_t dst_len, const char *src)
{
    if (dst == NULL || dst_len == 0) {
        return;
    }
    snprintf(dst, dst_len, "%s", src != NULL ? src : "");
}

/* Copies an ETS parameter string (NUL padded fixed-size field). */
static void param_text(uint32_t addr, char *dst, size_t dst_len)
{
    char buf[DM_XML_PARAM_DESC_LEN + 1];
    memset(buf, 0, sizeof(buf));
    const char *src = knx.paramString(addr, DM_XML_PARAM_DESC_LEN);
    if (src == NULL) {
        copy_text(dst, dst_len, "");
        return;
    }
    memcpy(buf, src, DM_XML_PARAM_DESC_LEN);
    buf[DM_XML_PARAM_DESC_LEN] = '\0';
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == ' ' || buf[len - 1] == '\t')) {
        buf[--len] = '\0';
    }
    copy_text(dst, dst_len, buf);
}

static const char *home_kind_text(uint8_t kind)
{
    if (kind < DM_XML_HOME_KIND_COUNT && dm_xml_home_kind_names[kind][0] != '\0') {
        return dm_xml_home_kind_names[kind];
    }
    return "";
}

static const char *home_kind_unit(uint8_t kind)
{
    switch (kind) {
    case 1:
    case 3:
        return ParamTemperature_display_units == 1 ? "°F" : "°C";
    case 2:
    case 4:
        return "%";
    case 5:
    case 6:
        return "μg/m³";
    case 8:
        return "ppm";
    case 10:
        return "lx";
    case 11:
        return "m/s";
    default:
        return "";
    }
}

/* Finds the device that carries a home page measurement: the internal sensor
 * for 内部温度 / 内部湿度 / PM2.5 / CO2; the external items have no object in
 * the model yet. */
static uint8_t resolve_home_device(uint8_t kind, uint8_t *field_type)
{
    dm_field_type_t type;
    switch (kind) {
    case 1:
        type = DM_FIELD_CURRENT_TEMP;
        break;
    case 2:
        type = DM_FIELD_HUMIDITY;
        break;
    case 5:
        type = DM_FIELD_PM25;
        break;
    case 8:
        type = DM_FIELD_CO2;
        break;
    case 3:
    case 4:
        *field_type = (uint8_t)(kind == 3 ? DM_FIELD_CURRENT_TEMP : DM_FIELD_HUMIDITY);
        return 0xFF;
    default:
        return 0xFF;
    }
    *field_type = (uint8_t)type;
    for (int i = 0; i < dm_device_count(); i++) {
        const dm_device_t *dev = dm_device_get(i);
        if (dev == NULL || dev->channel != 0) {
            continue;
        }
        if (dm_field_find(dev->id, type) >= 0) {
            return dev->id;
        }
    }
    return 0xFF;
}

static void add_home_item(uint8_t kind, const char *name, const char *unit)
{
    if (kind == 0 || s_home_count >= DM_UI_HOME_MAX) {
        return;
    }
    dm_ui_home_item_t *item = &s_home[s_home_count++];
    memset(item, 0, sizeof(*item));
    item->kind = kind;
    copy_text(item->name, sizeof(item->name),
              (name != NULL && name[0] != '\0') ? name : home_kind_text(kind));
    copy_text(item->unit, sizeof(item->unit), unit);
    uint8_t field_type = 0xFF;
    item->device_id = resolve_home_device(kind, &field_type);
    item->field_type = field_type;
}

/* Page module instances: Number_of_pages_Max_15 pages at
 * DM_XML_PAGE_PARAM_BASE + DM_XML_PAGE_PARAM_STRIDE * (n - 1). */
static void load_pages(void)
{
    uint8_t count = ParamNumber_of_pages_Max_15;
    if (count == 0) {
        count = 1;
    }
    if (count > DM_UI_PAGE_MAX) {
        count = DM_UI_PAGE_MAX;
    }
    for (uint8_t i = 0; i < count; i++) {
        uint16_t base = (uint16_t)(DM_XML_PAGE_PARAM_BASE + DM_XML_PAGE_PARAM_STRIDE * i);
        dm_ui_page_t *page = &s_pages[s_page_count++];
        memset(page, 0, sizeof(*page));
        page->number = (uint8_t)(i + 1);
        param_text((uint16_t)(base + DM_XML_PAGE_OFF_DESC), page->name, sizeof(page->name));
        if (page->name[0] == '\0') {
            snprintf(page->name, sizeof(page->name), "页面 %u", (unsigned)page->number);
        }
        uint8_t mode = (uint8_t)((knx.paramByte((uint16_t)(base + DM_XML_PAGE_OFF_MODE)) >>
                                  DM_XML_PAGE_MODE_SHIFT) & 0x0F);
        page->display_mode = mode != 0 ? 1 : 0;
        uint8_t show_menu = (uint8_t)((knx.paramByte((uint16_t)(base + DM_XML_PAGE_OFF_SHOW_MENU)) >>
                                       DM_XML_PAGE_SHOW_MENU_SHIFT) & 0x0F);
        page->show_in_menu = show_menu != 0 ? 1 : 0;
        uint8_t slots = knx.paramByte((uint16_t)(base + DM_XML_PAGE_OFF_ICON_COUNT));
        page->icon_slots = slots > 6 ? 6 : slots;
        uint8_t first = knx.paramByte((uint16_t)(base + DM_XML_PAGE_OFF_ICON1));
        if (page->display_mode == 0) {
            page->single_channel = first <= 80 ? first : 0;
        } else {
            page->icons[0] = first <= 95 ? first : 0;
            for (int k = 1; k < page->icon_slots; k++) {
                uint8_t value = knx.paramByte((uint16_t)(base + DM_XML_PAGE_OFF_ICON2 + (k - 1)));
                page->icons[k] = value <= 95 ? value : 0;
            }
        }
    }
}

/* Panel position: "地点经纬度设置" - hemisphere bit, degrees and minutes for both
 * latitude and longitude and the free text location name. */
static void load_location(void)
{
    memset(&s_location, 0, sizeof(s_location));
    param_text(Latitude_longitude_setting_location, s_location.name, sizeof(s_location.name));

    uint8_t lat_deg = (uint8_t)ParamLatitude_in_degrees_0_90;
    uint8_t lat_min = (uint8_t)ParamLatitude_in_minutes_0_59;
    uint8_t lon_deg = (uint8_t)ParamLongitude_in_degrees_0_180;
    uint8_t lon_min = (uint8_t)ParamLongitude_in_minutes_0_59;
    if (lat_deg > 90) {
        lat_deg = 90;
    }
    if (lat_min > 59) {
        lat_min = 59;
    }
    if (lon_deg > 180) {
        lon_deg = 180;
    }
    if (lon_min > 59) {
        lon_min = 59;
    }
    s_location.latitude = (float)lat_deg + (float)lat_min / 60.0f;
    if (ParamLatitude != 0) { /* 0 = north, 1 = south */
        s_location.latitude = -s_location.latitude;
    }
    s_location.longitude = (float)lon_deg + (float)lon_min / 60.0f;
    if (ParamLongitude != 0) { /* 0 = east, 1 = west */
        s_location.longitude = -s_location.longitude;
    }
}

/* UTC offsets of the ETS parameter "Time difference from Universal Time (UTC+)"
 * (8-bit enum G_UTC, values 0..32), in minutes east of UTC. */
static const int16_t k_utc_offsets[] = {
    -12 * 60, -11 * 60, -10 * 60, -9 * 60, -8 * 60, -7 * 60, -6 * 60, /*  0.. 6 */
    -5 * 60,  -4 * 60,  -4 * 60,  -210,   -180,    -120,    -60,      /*  7..13 */
    0,        60,       120,      180,    210,     240,     270,      /* 14..20 */
    300,      330,      345,      360,    390,     420,     480,      /* 21..27 */
    540,      570,      600,      660,    720,                        /* 28..32 */
};

static int16_t s_utc_minutes;

/* Time zone: lets the status bar clock show the local time that ETS configured
 * in the "Coordinates location setting" parameter block. */
static void load_timezone(void)
{
    uint8_t v = (uint8_t)ParamTime_difference_from_Universal_Time_UTC;
    if (v < sizeof(k_utc_offsets) / sizeof(k_utc_offsets[0])) {
        s_utc_minutes = k_utc_offsets[v];
    } else {
        ESP_LOGW(TAG, "UTC offset %u out of range: using UTC+8", (unsigned)v);
        s_utc_minutes = 8 * 60;
    }
}

static void load_structure(void)
{
    uint8_t kind = ParamDisplay_function;
    if (kind != 0) {
        char name[UI_TEXT_LEN];
        param_text(DM_XML_PARAM_DESC_ITEM1, name, sizeof(name));
        add_home_item(kind, name, home_kind_unit(kind));
    }
    kind = ParamDisplay_function_2;
    if (kind != 0) {
        char name[UI_TEXT_LEN];
        param_text(DM_XML_PARAM_DESC_ITEM2, name, sizeof(name));
        add_home_item(kind, name, home_kind_unit(kind));
    }
    const uint8_t nav[DM_UI_NAV_COUNT] = {
        ParamAssociated_function_1,
        ParamAssociated_function_2,
        ParamAssociated_function_3,
        ParamAssociated_function_4,
    };
    for (int i = 0; i < DM_UI_NAV_COUNT; i++) {
        s_nav[i] = nav[i] <= 95 ? nav[i] : 0;
    }
    load_pages();
}

void dm_ui_refresh(void)
{
    memset(s_home, 0, sizeof(s_home));
    memset(s_pages, 0, sizeof(s_pages));
    memset(s_nav, 0, sizeof(s_nav));
    s_home_count = 0;
    s_page_count = 0;
    s_ets = knx_app_param_is_ets();
    load_structure();
    load_location();
    load_timezone();
    ESP_LOGI(TAG, "UI structure from %s: %d home item(s), %d page(s), nav %u/%u/%u/%u, location \"%s\" %.4f, %.4f, "
                  "UTC%+d:%02d",
             s_ets ? "ETS parameters" : "XML default parameters", s_home_count, s_page_count,
             (unsigned)s_nav[0], (unsigned)s_nav[1], (unsigned)s_nav[2], (unsigned)s_nav[3], s_location.name,
             (double)s_location.latitude, (double)s_location.longitude, s_utc_minutes / 60,
             abs(s_utc_minutes % 60));
}

bool dm_ui_uses_ets(void)
{
    return s_ets;
}

int dm_ui_home_item_count(void)
{
    return s_home_count;
}

const dm_ui_home_item_t *dm_ui_home_item(int index)
{
    if (index < 0 || index >= s_home_count) {
        return NULL;
    }
    return &s_home[index];
}

int dm_ui_page_count(void)
{
    return s_page_count;
}

const dm_ui_page_t *dm_ui_page(int index)
{
    if (index < 0 || index >= s_page_count) {
        return NULL;
    }
    return &s_pages[index];
}

uint8_t dm_ui_nav_function(int index)
{
    if (index < 0 || index >= DM_UI_NAV_COUNT) {
        return 0;
    }
    return s_nav[index];
}

void dm_ui_location(dm_ui_location_t *out)
{
    if (out != NULL) {
        *out = s_location;
    }
}

int16_t dm_ui_timezone_minutes(void)
{
    return s_utc_minutes;
}

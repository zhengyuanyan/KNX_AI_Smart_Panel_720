#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "device_model.h"
#include "device_model_xml.h"
#include "knx_app.h"
#include "knx_dpt.h"
#include "ui_event.h"

static const char *TAG = "device_model";

#define DM_FIELD_MASK(t) (1u << (unsigned)(t))

/* The three tables are ~17 KB together, so they live in PSRAM (allocated once in
 * device_model_init(), never freed) instead of internal SRAM. They are only
 * touched from task context, never from an ISR. */
static dm_room_t *s_rooms;
static int s_room_count;
static dm_device_t *s_devices;
static int s_device_count;
static dm_field_t *s_fields;
static int s_field_count;
static SemaphoreHandle_t s_lock;
static bool s_inited;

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

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static bool is_valid_device(uint8_t device_id)
{
    return s_devices != NULL && device_id < DM_DEVICE_MAX && s_devices[device_id].id == device_id &&
           s_devices[device_id].room_id != 0xFF;
}

static bool is_valid_field(uint8_t field_id)
{
    return s_fields != NULL && field_id < DM_FIELD_MAX && s_fields[field_id].type != DM_FIELD_COUNT;
}

static int32_t value_to_int(const knx_value_t *v)
{
    if (v == NULL) {
        return 0;
    }
    switch (v->type) {
    case KNX_VAL_BOOL:
        return v->v.boolean ? 1 : 0;
    case KNX_VAL_UINT8:
        return (int32_t)v->v.u8;
    case KNX_VAL_UINT16:
        return (int32_t)v->v.u16;
    case KNX_VAL_INT16:
        return (int32_t)v->v.i16;
    case KNX_VAL_UINT32:
        return (int32_t)v->v.u32;
    case KNX_VAL_INT32:
        return v->v.i32;
    case KNX_VAL_FLOAT:
        return (int32_t)lroundf(v->v.f32);
    case KNX_VAL_SCENE:
        return (int32_t)v->v.scene.number;
    case KNX_VAL_CONTROL:
        return (int32_t)v->v.control.value;
    case KNX_VAL_COLOR_RGBW:
    case KNX_VAL_COLOR_RGB:
        return ((int32_t)v->v.color.r << 16) | ((int32_t)v->v.color.g << 8) | (int32_t)v->v.color.b;
    default:
        return 0;
    }
}

static void post_field_event(const dm_field_t *field, bool valid)
{
    ui_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = UI_EVENT_DEVICE_VALUE;
    evt.id = field->id;
    evt.value = value_to_int(&field->value);
    evt.aux = ((int32_t)field->type) | (valid ? 0x200 : 0);
    knx_dpt_value_to_string(&field->dpt, &field->value, evt.text, sizeof(evt.text));
    ui_event_post(&evt);

    memset(&evt, 0, sizeof(evt));
    evt.type = UI_EVENT_DEVICE_STATE;
    evt.id = field->device_id;
    evt.value = valid ? 1 : 0;
    evt.aux = (int32_t)field->type;
    snprintf(evt.text, sizeof(evt.text), "%s", valid ? "ok" : "invalid");
    ui_event_post(&evt);
}

/* Called from the KNX task when a bound group object was updated from the bus. */
static void dm_on_rx(uint16_t ko, const knx_value_t *value, void *user_data)
{
    uint8_t field_id = (uint8_t)((uintptr_t)user_data);
    if (value == NULL) {
        return;
    }
    lock();
    if (!is_valid_field(field_id) || (s_fields[field_id].ko != ko && s_fields[field_id].ko_fb != ko)) {
        unlock();
        return;
    }
    dm_field_t *field = &s_fields[field_id];
    dm_field_t snapshot = *field;
    snapshot.value = *value;
    snapshot.valid = true;
    snapshot.last_update_ms = now_ms();
    snapshot.rx_count = field->rx_count + 1;
    *field = snapshot;
    unlock();
    post_field_event(&snapshot, true);
}

/* ---------- panel level objects (dm_system_t) ---------- */

typedef struct {
    dm_system_t id;
    dm_system_field_t field;
} dm_system_entry_t;

static dm_system_entry_t s_systems[DM_SYSTEM_MAX];
static int s_system_count;

static int system_index(dm_system_t id)
{
    for (int i = 0; i < s_system_count; i++) {
        if (s_systems[i].id == id) {
            return i;
        }
    }
    return -1;
}

static void post_system_event(dm_system_t id, const dm_system_field_t *field, bool valid)
{
    ui_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = UI_EVENT_SYSTEM_VALUE;
    evt.id = (uint32_t)id;
    evt.value = value_to_int(&field->value);
    evt.aux = ((int32_t)id) | (valid ? 0x200 : 0);
    knx_dpt_value_to_string(&field->dpt, &field->value, evt.text, sizeof(evt.text));
    ui_event_post(&evt);
}

/* Called from the KNX task when a panel object was updated from the bus. */
static void dm_on_system_rx(uint16_t ko, const knx_value_t *value, void *user_data)
{
    int index = (int)(uintptr_t)user_data;
    if (value == NULL || index < 0 || index >= s_system_count) {
        return;
    }
    dm_system_field_t snapshot;
    lock();
    if (s_systems[index].field.ko == ko) {
        s_systems[index].field.value = *value;
        s_systems[index].field.valid = true;
    }
    snapshot = s_systems[index].field;
    dm_system_t id = s_systems[index].id;
    unlock();
    post_system_event(id, &snapshot, true);
}

static bool system_add(dm_system_t id, const char *name, uint16_t ko, const char *dpt_text)
{
    if (s_system_count >= DM_SYSTEM_MAX || ko == 0) {
        return false;
    }
    knx_dpt_t dpt;
    if (!knx_dpt_parse(dpt_text, &dpt)) {
        ESP_LOGE(TAG, "panel object \"%s\": invalid DPT \"%s\"", name != NULL ? name : "?", dpt_text);
        return false;
    }
    int index = s_system_count++;
    dm_system_entry_t *entry = &s_systems[index];
    memset(entry, 0, sizeof(*entry));
    entry->id = id;
    entry->field.id = id;
    entry->field.name = name;
    entry->field.ko = ko;
    entry->field.dpt = dpt;
    entry->field.value = knx_value_none();
    if (knx_go_bind(ko, &dpt, dm_on_system_rx, (void *)(uintptr_t)index) != ESP_OK) {
        ESP_LOGW(TAG, "panel object \"%s\": KO %u bind failed", name != NULL ? name : "?", (unsigned)ko);
    }
    return true;
}

esp_err_t device_model_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    s_rooms = heap_caps_calloc(DM_ROOM_MAX, sizeof(*s_rooms), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_devices = heap_caps_calloc(DM_DEVICE_MAX, sizeof(*s_devices), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_fields = heap_caps_calloc(DM_FIELD_MAX, sizeof(*s_fields), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_rooms == NULL || s_devices == NULL || s_fields == NULL) {
        ESP_LOGE(TAG, "no PSRAM for the device model tables");
        return ESP_ERR_NO_MEM;
    }
    s_lock = xSemaphoreCreateRecursiveMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    lock();
    memset(s_systems, 0, sizeof(s_systems));
    s_system_count = 0;
    for (int i = 0; i < DM_DEVICE_MAX; i++) {
        s_devices[i].room_id = 0xFF;
    }
    for (int i = 0; i < DM_FIELD_MAX; i++) {
        s_fields[i].type = DM_FIELD_COUNT;
    }
    s_room_count = 0;
    s_device_count = 0;
    s_field_count = 0;
    unlock();
    s_inited = true;
    ESP_LOGI(TAG, "initialized (rooms %d, devices %d, fields %d capacity)", DM_ROOM_MAX, DM_DEVICE_MAX,
             DM_FIELD_MAX);
    return ESP_OK;
}

int dm_room_add(const char *name)
{
    if (name == NULL || !s_inited) {
        return -1;
    }
    lock();
    if (s_room_count >= DM_ROOM_MAX) {
        unlock();
        ESP_LOGE(TAG, "room table full");
        return -1;
    }
    int id = s_room_count++;
    dm_room_t *room = &s_rooms[id];
    room->id = (uint8_t)id;
    snprintf(room->name, sizeof(room->name), "%s", name);
    unlock();
    return id;
}

int dm_device_add(uint8_t room_id, dm_device_kind_t kind, const char *name, const char *icon)
{
    if (!s_inited || name == NULL || room_id >= s_room_count) {
        return -1;
    }
    lock();
    int id = s_device_count;
    if (id >= DM_DEVICE_MAX) {
        unlock();
        ESP_LOGE(TAG, "device table full");
        return -1;
    }
    s_device_count++;
    dm_device_t *dev = &s_devices[id];
    memset(dev, 0, sizeof(*dev));
    dev->id = (uint8_t)id;
    dev->room_id = room_id;
    dev->kind = kind;
    snprintf(dev->name, sizeof(dev->name), "%s", name);
    snprintf(dev->icon, sizeof(dev->icon), "%s", icon != NULL ? icon : "");
    unlock();
    return id;
}

int dm_field_add(uint8_t device_id, dm_field_type_t type, const char *name, uint16_t ko,
                 const char *dpt_text)
{
    return dm_field_add_ex(device_id, type, name, ko, 0, dpt_text);
}

void dm_device_configure(uint8_t device_id, const char *glyph, uint8_t channel, uint8_t function)
{
    if (!is_valid_device(device_id)) {
        return;
    }
    lock();
    dm_device_t *dev = &s_devices[device_id];
    snprintf(dev->glyph, sizeof(dev->glyph), "%s", glyph != NULL ? glyph : "");
    dev->channel = channel;
    dev->function = function;
    unlock();
}

int dm_field_add_ex(uint8_t device_id, dm_field_type_t type, const char *name, uint16_t ko, uint16_t ko_fb,
                    const char *dpt_text)
{
    if (!s_inited || dpt_text == NULL || type >= DM_FIELD_COUNT || ko == 0 || ko >= KNX_KO_MAX ||
        ko_fb >= KNX_KO_MAX) {
        return -1;
    }
    knx_dpt_t dpt;
    if (!knx_dpt_parse(dpt_text, &dpt)) {
        ESP_LOGE(TAG, "field \"%s\": invalid DPT \"%s\"", name != NULL ? name : "?", dpt_text);
        return -1;
    }

    lock();
    if (!is_valid_device(device_id)) {
        unlock();
        return -1;
    }
    if (s_field_count >= DM_FIELD_MAX) {
        unlock();
        ESP_LOGE(TAG, "field table full");
        return -1;
    }
    int field_id = s_field_count++;
    dm_field_t *field = &s_fields[field_id];
    memset(field, 0, sizeof(*field));
    field->id = (uint8_t)field_id;
    field->device_id = device_id;
    field->type = type;
    snprintf(field->name, sizeof(field->name), "%s", name != NULL ? name : "");
    field->ko = ko;
    field->ko_fb = (ko_fb == ko) ? 0 : ko_fb;
    field->dpt = dpt;
    field->value = knx_value_none();
    s_devices[device_id].field_mask |= DM_FIELD_MASK(type);
    unlock();

    esp_err_t err = knx_go_bind(ko, &dpt, dm_on_rx, (void *)(uintptr_t)field_id);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "field #%u (\"%s\"): KO %u bind failed: %s", (unsigned)field_id, field->name, (unsigned)ko,
                 esp_err_to_name(err));
    } else {
        lock();
        s_fields[field_id].bound = true;
        uint16_t fb = s_fields[field_id].ko_fb;
        unlock();
        if (fb != 0) {
            esp_err_t fb_err = knx_go_bind(fb, &dpt, dm_on_rx, (void *)(uintptr_t)field_id);
            if (fb_err != ESP_OK) {
                ESP_LOGW(TAG, "field #%u (\"%s\"): feedback KO %u bind failed: %s", (unsigned)field_id,
                         field->name, (unsigned)fb, esp_err_to_name(fb_err));
            }
        }
    }
    ESP_LOGD(TAG, "field #%u \"%s\" dev#%u -> KO %u%s DPT %s", (unsigned)field_id, field->name,
             (unsigned)device_id, (unsigned)ko, ko_fb != 0 ? " (status on KO)" : "", dpt_text);
    return field_id;
}

int dm_room_count(void)
{
    return s_room_count;
}

const dm_room_t *dm_room_get(int index)
{
    if (index < 0 || index >= s_room_count) {
        return NULL;
    }
    return &s_rooms[index];
}

int dm_device_count(void)
{
    return s_device_count;
}

const dm_device_t *dm_device_get(int index)
{
    if (index < 0 || index >= s_device_count) {
        return NULL;
    }
    return &s_devices[index];
}

const dm_device_t *dm_device_find(uint8_t device_id)
{
    if (!is_valid_device(device_id)) {
        return NULL;
    }
    return &s_devices[device_id];
}

const dm_device_t *dm_device_find_channel(uint8_t channel)
{
    if (channel == 0) {
        return NULL;
    }
    for (int i = 0; i < s_device_count; i++) {
        if (is_valid_device((uint8_t)i) && s_devices[i].channel == channel) {
            return &s_devices[i];
        }
    }
    return NULL;
}

int dm_field_count(void)
{
    return s_field_count;
}

const dm_field_t *dm_field_get(uint8_t field_id)
{
    if (!is_valid_field(field_id)) {
        return NULL;
    }
    return &s_fields[field_id];
}

int dm_field_find(uint8_t device_id, dm_field_type_t type)
{
    if (!is_valid_device(device_id) || type >= DM_FIELD_COUNT) {
        return -1;
    }
    lock();
    int found = -1;
    for (int i = 0; i < s_field_count; i++) {
        if (s_fields[i].type == type && s_fields[i].device_id == device_id) {
            found = i;
            break;
        }
    }
    unlock();
    return found;
}

esp_err_t dm_field_write(uint8_t field_id, const knx_value_t *value)
{
    if (value == NULL || !is_valid_field(field_id)) {
        return ESP_ERR_INVALID_ARG;
    }
    lock();
    dm_field_t *field = &s_fields[field_id];
    uint16_t ko = field->ko;
    uint8_t device_id = field->device_id;
    dm_field_type_t type = field->type;
    unlock();

    esp_err_t err = ESP_OK;
    if (knx_service_configured()) {
        err = knx_go_write(ko, value);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "KNX write KO %u failed: %s", (unsigned)ko, esp_err_to_name(err));
        }
    } else {
        ESP_LOGD(TAG, "KNX not configured: KO %u value kept local", (unsigned)ko);
    }

    lock();
    dm_field_t snapshot = *field;
    snapshot.value = *value;
    snapshot.valid = true;
    snapshot.last_update_ms = now_ms();
    *field = snapshot;
    unlock();

    char text[48];
    knx_dpt_value_to_string(&snapshot.dpt, value, text, sizeof(text));
    ESP_LOGI(TAG, "write dev#%u field %u (KO %u) = %s", (unsigned)device_id, (unsigned)type, (unsigned)ko, text);
    post_field_event(&snapshot, true);
    return err;
}

esp_err_t dm_field_request_read(uint8_t field_id)
{
    if (!is_valid_field(field_id)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!knx_service_configured()) {
        return ESP_ERR_INVALID_STATE;
    }
    return knx_go_request_read(s_fields[field_id].ko);
}

esp_err_t dm_set_power(uint8_t device_id, bool on)
{
    int field_id = dm_field_find(device_id, DM_FIELD_POWER);
    if (field_id < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    knx_value_t v = knx_value_bool(on);
    return dm_field_write((uint8_t)field_id, &v);
}

esp_err_t dm_set_level(uint8_t device_id, uint8_t level)
{
    if (level > 100) {
        level = 100;
    }
    int field_id = dm_field_find(device_id, DM_FIELD_LEVEL);
    if (field_id < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    knx_value_t v = knx_value_u8(level);
    return dm_field_write((uint8_t)field_id, &v);
}

esp_err_t dm_set_position(uint8_t device_id, uint8_t position)
{
    if (position > 100) {
        position = 100;
    }
    int field_id = dm_field_find(device_id, DM_FIELD_POSITION);
    if (field_id < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    knx_value_t v = knx_value_u8(position);
    return dm_field_write((uint8_t)field_id, &v);
}

esp_err_t dm_set_target_temp(uint8_t device_id, float celsius)
{
    int field_id = dm_field_find(device_id, DM_FIELD_TARGET_TEMP);
    if (field_id < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    knx_value_t v = knx_value_float(celsius);
    return dm_field_write((uint8_t)field_id, &v);
}

esp_err_t dm_set_mode(uint8_t device_id, uint8_t mode)
{
    int field_id = dm_field_find(device_id, DM_FIELD_MODE);
    if (field_id < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    knx_value_t v = knx_value_u8(mode);
    return dm_field_write((uint8_t)field_id, &v);
}

esp_err_t dm_set_fan(uint8_t device_id, uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    int field_id = dm_field_find(device_id, DM_FIELD_FAN);
    if (field_id < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    knx_value_t v = knx_value_u8(percent);
    return dm_field_write((uint8_t)field_id, &v);
}

esp_err_t dm_activate_scene(uint8_t device_id, uint8_t scene_number)
{
    if (scene_number < 1 || scene_number > 64) {
        return ESP_ERR_INVALID_ARG;
    }
    int field_id = dm_field_find(device_id, DM_FIELD_SCENE);
    if (field_id < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    knx_value_t v = knx_value_scene((uint8_t)(scene_number - 1), false);
    return dm_field_write((uint8_t)field_id, &v);
}

esp_err_t dm_set_color(uint8_t device_id, uint8_t r, uint8_t g, uint8_t b, uint8_t w)
{
    int field_id = dm_field_find(device_id, DM_FIELD_COLOR);
    if (field_id < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    knx_value_t v = (s_fields[field_id].dpt.main == 251) ? knx_value_rgbw(r, g, b, w) : knx_value_rgb(r, g, b);
    return dm_field_write((uint8_t)field_id, &v);
}

bool dm_field_get_value(uint8_t field_id, knx_value_t *out)
{
    if (out == NULL || !is_valid_field(field_id)) {
        return false;
    }
    lock();
    bool valid = s_fields[field_id].valid;
    *out = s_fields[field_id].value;
    unlock();
    return valid;
}

bool dm_get_bool(uint8_t device_id, dm_field_type_t type, bool *out)
{
    int field_id = dm_field_find(device_id, type);
    if (field_id < 0) {
        return false;
    }
    knx_value_t v;
    if (!dm_field_get_value((uint8_t)field_id, &v)) {
        return false;
    }
    if (out != NULL) {
        *out = (v.type == KNX_VAL_BOOL) ? v.v.boolean : (value_to_int(&v) != 0);
    }
    return true;
}

bool dm_get_int(uint8_t device_id, dm_field_type_t type, int32_t *out)
{
    int field_id = dm_field_find(device_id, type);
    if (field_id < 0) {
        return false;
    }
    knx_value_t v;
    if (!dm_field_get_value((uint8_t)field_id, &v)) {
        return false;
    }
    if (out != NULL) {
        *out = value_to_int(&v);
    }
    return true;
}

bool dm_get_float(uint8_t device_id, dm_field_type_t type, float *out)
{
    int field_id = dm_field_find(device_id, type);
    if (field_id < 0) {
        return false;
    }
    knx_value_t v;
    if (!dm_field_get_value((uint8_t)field_id, &v)) {
        return false;
    }
    if (out != NULL) {
        *out = (v.type == KNX_VAL_FLOAT) ? v.v.f32 : (float)value_to_int(&v);
    }
    return true;
}

bool dm_field_is_valid(uint8_t field_id)
{
    if (!is_valid_field(field_id)) {
        return false;
    }
    return s_fields[field_id].valid;
}

int dm_system_count(void)
{
    return s_system_count;
}

const dm_system_field_t *dm_system_get(int index)
{
    if (index < 0 || index >= s_system_count) {
        return NULL;
    }
    return &s_systems[index].field;
}

const dm_system_field_t *dm_system_get_by_id(dm_system_t id)
{
    int index = system_index(id);
    return (index < 0) ? NULL : &s_systems[index].field;
}

bool dm_system_value(dm_system_t id, knx_value_t *out)
{
    int index = system_index(id);
    if (index < 0) {
        return false;
    }
    lock();
    bool valid = s_systems[index].field.valid;
    if (valid && out != NULL) {
        *out = s_systems[index].field.value;
    }
    unlock();
    return valid;
}

esp_err_t dm_system_write(dm_system_t id, const knx_value_t *value)
{
    int index = system_index(id);
    if (index < 0 || value == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    uint16_t ko = s_systems[index].field.ko;
    knx_dpt_t dpt = s_systems[index].field.dpt;

    esp_err_t err = ESP_OK;
    if (knx_service_configured()) {
        err = knx_go_write(ko, value);
    } else {
        ESP_LOGD(TAG, "KNX not configured: panel object KO %u kept local", (unsigned)ko);
    }

    lock();
    s_systems[index].field.value = *value;
    s_systems[index].field.valid = true;
    dm_system_field_t snapshot = s_systems[index].field;
    unlock();

    char text[48];
    knx_dpt_value_to_string(&dpt, value, text, sizeof(text));
    ESP_LOGI(TAG, "panel object KO %u = %s", (unsigned)ko, text);
    post_system_event(id, &snapshot, true);
    return err;
}

esp_err_t dm_system_request_read(dm_system_t id)
{
    int index = system_index(id);
    if (index < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    if (!knx_service_configured()) {
        return ESP_ERR_INVALID_STATE;
    }
    return knx_go_request_read(s_systems[index].field.ko);
}

/* Builds the runtime model (rooms -> devices -> fields + panel objects) from
 * the generated tables and the ETS parameters (knxprod.h). */
static const dm_xml_channel_function_t *channel_template(uint8_t function)
{
    for (int i = 0; i < DM_XML_CHANNEL_FUNCTION_COUNT; i++) {
        const dm_xml_channel_function_t *fn = &dm_xml_channel_functions[i];
        if (fn->function == function && fn->field_count > 0) {
            return fn;
        }
    }
    return NULL;
}

static uint8_t page_of_channel(uint8_t channel)
{
    for (int i = 0; i < dm_ui_page_count(); i++) {
        const dm_ui_page_t *page = dm_ui_page(i);
        if (page == NULL) {
            continue;
        }
        if (page->display_mode == 0 && page->single_channel == channel) {
            return (uint8_t)i;
        }
        for (int k = 0; k < 6; k++) {
            if (page->icons[k] == channel) {
                return (uint8_t)i;
            }
        }
    }
    return 0;
}

/* Builds the KNX channel devices from the ETS parameters: Number_of_channels
 * channels, per channel the KNX Channel module instance (Function_2,
 * Function_icon, Function_description) and the fields of the matching channel
 * function template with KO = channel object base + relative KO. */
static int load_channels(const int *room_ids, int room_count)
{
    int count = 0;
    uint8_t channels = ParamNumber_of_channels;
    if (channels < 1) {
        channels = 1;
    }
    if (channels > 80) {
        channels = 80;
    }
    for (uint8_t n = 1; n <= channels; n++) {
        uint16_t base = (uint16_t)(DM_XML_CHANNEL_PARAM_BASE + DM_XML_CHANNEL_PARAM_STRIDE * (n - 1));
        uint8_t function = knx.paramByte((uint16_t)(base + DM_XML_CHANNEL_OFF_FUNCTION));
        const dm_xml_channel_function_t *tmpl = channel_template(function);
        if (tmpl == NULL) {
            ESP_LOGW(TAG, "ets channel %u: function %u has no object template, channel skipped", (unsigned)n,
                     (unsigned)function);
            continue;
        }
        char desc[DM_XML_PARAM_DESC_LEN + 1];
        memset(desc, 0, sizeof(desc));
        snprintf(desc, sizeof(desc), "%s",
                 knx.paramString((uint16_t)(base + DM_XML_CHANNEL_OFF_DESC), DM_XML_PARAM_DESC_LEN));
        char name[24];
        if (desc[0] != '\0') {
            snprintf(name, sizeof(name), "%s", desc);
        } else {
            snprintf(name, sizeof(name), "KNX 通道 %u-%s", (unsigned)n, tmpl->name);
        }
        uint8_t page = page_of_channel(n);
        uint8_t room = (page < room_count && room_ids[page] >= 0) ? (uint8_t)room_ids[page] : 0;
        dm_device_kind_t kind = (tmpl->kind < DM_KIND_MAX) ? (dm_device_kind_t)tmpl->kind : DM_KIND_LIGHT;
        int dev_id = dm_device_add(room, kind, name, "channel");
        if (dev_id < 0) {
            ESP_LOGE(TAG, "device table full at \"%s\"", name);
            return count;
        }
        uint8_t icon = knx.paramByte((uint16_t)(base + DM_XML_CHANNEL_OFF_ICON));
        const char *glyph = tmpl->glyph;
        if (icon < DM_XML_ICON_COUNT && dm_xml_icon_glyphs[icon][0] != '\0') {
            glyph = dm_xml_icon_glyphs[icon];
        }
        dm_device_configure((uint8_t)dev_id, glyph, n, function);

        uint16_t obj_base = (uint16_t)(DM_XML_CHANNEL_OBJ_BASE + DM_XML_CHANNEL_OBJ_STRIDE * (n - 1));
        for (int i = 0; i < tmpl->field_count; i++) {
            const dm_xml_channel_field_t *f = &dm_xml_channel_fields[tmpl->field_first + i];
            uint16_t ko = (uint16_t)(obj_base + f->ko_rel);
            uint16_t ko_fb = (f->ko_fb_rel == 0xFF) ? 0 : (uint16_t)(obj_base + f->ko_fb_rel);
            if (ko == 0 || ko >= KNX_KO_MAX || ko_fb >= KNX_KO_MAX) {
                ESP_LOGW(TAG, "ETS channel %u field \"%s\": KO %u out of range", (unsigned)n, f->name,
                         (unsigned)ko);
                continue;
            }
            if (f->type >= DM_FIELD_COUNT) {
                continue;
            }
            if (dm_field_add_ex((uint8_t)dev_id, (dm_field_type_t)f->type, f->name, ko, ko_fb, f->dpt) < 0) {
                ESP_LOGW(TAG, "ETS channel %u: field \"%s\" (KO %u) skipped", (unsigned)n, f->name,
                         (unsigned)ko);
            }
        }
        count++;
    }
    return count;
}

/* Devices of the generated XML default tables; `only_non_channels` restricts
 * the list to the panel's own sensor devices (used next to the ETS channels). */
static int load_default_devices(const int *room_ids, int room_count, bool only_non_channels)
{
    int device_ids[DM_XML_DEVICE_COUNT];
    for (int i = 0; i < DM_XML_DEVICE_COUNT; i++) {
        device_ids[i] = -1;
    }
    for (int i = 0; i < DM_XML_DEVICE_COUNT && i < DM_DEVICE_MAX; i++) {
        const dm_xml_device_t *src = &dm_xml_devices[i];
        if (only_non_channels && src->channel != 0) {
            continue;
        }
        uint8_t room = (src->room < room_count && room_ids[src->room] >= 0) ? (uint8_t)room_ids[src->room] : 0;
        if (src->kind >= DM_KIND_MAX) {
            ESP_LOGW(TAG, "device \"%s\": unknown kind %u, using light", src->name, (unsigned)src->kind);
        }
        dm_device_kind_t kind = (src->kind < DM_KIND_MAX) ? (dm_device_kind_t)src->kind : DM_KIND_LIGHT;
        device_ids[i] = dm_device_add(room, kind, src->name, src->icon);
        if (device_ids[i] < 0) {
            ESP_LOGE(TAG, "device table full at \"%s\"", src->name);
            return -1;
        }
        dm_device_configure((uint8_t)device_ids[i], src->glyph, src->channel, src->function);
    }

    for (int i = 0; i < DM_XML_FIELD_COUNT; i++) {
        const dm_xml_field_t *src = &dm_xml_fields[i];
        if (src->device >= DM_XML_DEVICE_COUNT || device_ids[src->device] < 0) {
            continue;
        }
        if (src->type >= DM_FIELD_COUNT) {
            ESP_LOGW(TAG, "field \"%s\": unknown type %u", src->name, (unsigned)src->type);
            continue;
        }
        if (dm_field_add_ex((uint8_t)device_ids[src->device], (dm_field_type_t)src->type, src->name, src->ko,
                            src->ko_fb, src->dpt) < 0) {
            ESP_LOGE(TAG, "failed to add field \"%s\" (KO %u)", src->name, (unsigned)src->ko);
            return -1;
        }
    }
    return 0;
}

esp_err_t device_model_load_xml(void)
{
    esp_err_t err = device_model_init();
    if (err != ESP_OK) {
        return err;
    }
    if (dm_device_count() > 0) {
        return ESP_OK; /* already loaded */
    }

    /* Parameter image used while the device has no ETS download: the XML
     * defaults laid out with the addresses of KNX_Smart_Panel_720.h. */
    knx_app_set_param_defaults(dm_xml_param_defaults, DM_XML_PARAM_SIZE);

    /* Function pages / home items, read from the ETS parameters. */
    dm_ui_refresh();
    bool ets = dm_ui_uses_ets();

    int room_ids[DM_ROOM_MAX];
    int room_count = dm_ui_page_count();
    if (room_count <= 0) {
        room_ids[0] = dm_room_add("默认");
        room_count = room_ids[0] >= 0 ? 1 : 0;
    } else {
        if (room_count > DM_ROOM_MAX) {
            room_count = DM_ROOM_MAX;
        }
        for (int i = 0; i < room_count; i++) {
            const dm_ui_page_t *page = dm_ui_page(i);
            room_ids[i] = dm_room_add(page != NULL ? page->name : "页面");
            if (room_ids[i] < 0) {
                ESP_LOGE(TAG, "room table full at page %d", i + 1);
                return ESP_ERR_NO_MEM;
            }
        }
    }

    int channels = load_channels(room_ids, room_count);
    if (channels == 0) {
        ESP_LOGW(TAG, "no KNX channel configured, using the XML default devices");
    }
    if (channels > 0) {
        if (load_default_devices(room_ids, room_count, true) < 0) {
            return ESP_ERR_NO_MEM;
        }
    } else if (load_default_devices(room_ids, room_count, false) < 0) {
        return ESP_ERR_NO_MEM;
    }

    int system_added = 0;
    for (int i = 0; i < DM_XML_SYSTEM_COUNT; i++) {
        const dm_xml_system_t *src = &dm_xml_systems[i];
        if (src->id >= DM_SYS_COUNT) {
            ESP_LOGW(TAG, "panel object \"%s\": unknown id %u", src->name, (unsigned)src->id);
            continue;
        }
        if (system_add(src->id, src->name, src->ko, src->dpt)) {
            system_added++;
        }
    }

    /* Resolve the home page items against the devices created above. */
    dm_ui_refresh();

    ESP_LOGI(TAG,
             "model loaded (%s, app %s v%d, xml %.16s): %d room(s), %d device(s), %d field(s), "
             "%d panel object(s), %d channel(s)",
             ets ? "ETS parameters" : "XML default parameters", DM_XML_APP_ID, DM_XML_APP_VERSION,
             DM_XML_SOURCE_SHA256, dm_room_count(), dm_device_count(), dm_field_count(), system_added,
             channels);
    for (int i = 0; i < dm_device_count(); i++) {
        const dm_device_t *dev = dm_device_get(i);
        if (dev == NULL) {
            continue;
        }
        ESP_LOGI(TAG, "  device #%u room #%u kind %u \"%s\" icon \"%s\" glyph \"%s\" channel %u function %u fields 0x%08" PRIX32,
                 (unsigned)dev->id, (unsigned)dev->room_id, (unsigned)dev->kind, dev->name, dev->icon,
                 dev->glyph, (unsigned)dev->channel, (unsigned)dev->function, (uint32_t)dev->field_mask);
    }
    for (int i = 0; i < dm_field_count(); i++) {
        const dm_field_t *field = dm_field_get((uint8_t)i);
        if (field == NULL) {
            continue;
        }
        ESP_LOGI(TAG, "  field #%u dev #%u type %u \"%s\" KO %u%s DPT %u.%03u bound=%d", (unsigned)field->id,
                 (unsigned)field->device_id, (unsigned)field->type, field->name, (unsigned)field->ko,
                 field->ko_fb != 0 ? " (+status)" : "", (unsigned)field->dpt.main, (unsigned)field->dpt.sub,
                 field->bound ? 1 : 0);
    }
    return ESP_OK;
}

/* Emulates an ETS parameter image (addresses of KNX_Smart_Panel_720.h) and
 * checks that the UI structure and the channel templates follow it:
 *  - Home page: Item 1 内部温度, Item 2 内部湿度, temperature unit °F
 *  - Navigation: Associated_function_1 = channel 1, _2 = linked page 2
 *  - Pages: "客厅" (multiple functions, icons channel 1 + 2),
 *           "餐厅" (single function, channel 2)
 *  - Channels: 1 = "客厅主灯" 开关 (icon 2 吸顶灯),
 *              2 = "餐厅吊灯" 亮度调光 (icon 6 吊灯) -> LEVEL KO 464 + 4 */
static void image_put_string(uint8_t *image, uint16_t addr, const char *text)
{
    size_t len = strlen(text);
    if (len > DM_XML_PARAM_DESC_LEN) {
        len = DM_XML_PARAM_DESC_LEN;
    }
    memcpy(image + addr, text, len);
}

static bool ets_ui_selftest(void)
{
    uint8_t *image = (uint8_t *)calloc(1, DM_XML_PARAM_SIZE);
    if (image == NULL) {
        ESP_LOGE(TAG, "ets self-test: out of memory");
        return false;
    }
    /* Home page items */
    image[Display_function] = 1;
    image[Display_function_2] = 2;
    image_put_string(image, DM_XML_PARAM_DESC_ITEM1, "室内温度");
    image_put_string(image, DM_XML_PARAM_DESC_ITEM2, "室内湿度");
    image[Temperature_display_units] = 1; /* 华氏度 */
    /* Location: 22°30' S, 114°10' W ("上海" as the location text) */
    image[Latitude] = (uint8_t)((1u << LatitudeShift) | (1u << LongitudeShift));
    image[Latitude_in_degrees_0_90] = 22;
    image[Latitude_in_minutes_0_59] = 30;
    image[Longitude_in_degrees_0_180] = 114;
    image[Longitude_in_minutes_0_59] = 10;
    image_put_string(image, Latitude_longitude_setting_location, "上海");
    /* Navigation functions */
    image[Associated_function_1] = 1;
    image[Associated_function_2] = 82;
    /* Function pages */
    image[Number_of_pages_Max_15] = 2;
    uint16_t page0 = DM_XML_PAGE_PARAM_BASE;
    uint16_t page1 = (uint16_t)(DM_XML_PAGE_PARAM_BASE + DM_XML_PAGE_PARAM_STRIDE);
    image_put_string(image, (uint16_t)(page0 + DM_XML_PAGE_OFF_DESC), "客厅");
    image[page0 + DM_XML_PAGE_OFF_MODE] = (uint8_t)(1 << DM_XML_PAGE_MODE_SHIFT);
    image[page0 + DM_XML_PAGE_OFF_ICON_COUNT] = 2;
    image[page0 + DM_XML_PAGE_OFF_ICON1] = 1;
    image[page0 + DM_XML_PAGE_OFF_ICON2] = 2;
    image[page0 + DM_XML_PAGE_OFF_SHOW_MENU] = (uint8_t)(1 << DM_XML_PAGE_SHOW_MENU_SHIFT);
    image_put_string(image, (uint16_t)(page1 + DM_XML_PAGE_OFF_DESC), "餐厅");
    image[page1 + DM_XML_PAGE_OFF_ICON_COUNT] = 2;
    image[page1 + DM_XML_PAGE_OFF_ICON1] = 2; /* Function_4 = channel 2 */
    /* page 1 keeps Show_in_bottom_menu = 0 (opened by a link as a sub-page) */
    /* KNX channels */
    image[Number_of_channels] = 2;
    uint16_t ch1 = DM_XML_CHANNEL_PARAM_BASE;
    uint16_t ch2 = (uint16_t)(DM_XML_CHANNEL_PARAM_BASE + DM_XML_CHANNEL_PARAM_STRIDE);
    image[ch1 + DM_XML_CHANNEL_OFF_FUNCTION] = 2; /* 开关 */
    image[ch1 + DM_XML_CHANNEL_OFF_ICON] = 2;     /* 吸顶灯 */
    image_put_string(image, (uint16_t)(ch1 + DM_XML_CHANNEL_OFF_DESC), "客厅主灯");
    image[ch2 + DM_XML_CHANNEL_OFF_FUNCTION] = 4; /* 亮度调光 */
    image[ch2 + DM_XML_CHANNEL_OFF_ICON] = 6;     /* 吊灯 */
    image_put_string(image, (uint16_t)(ch2 + DM_XML_CHANNEL_OFF_DESC), "餐厅吊灯");

    knx_param_set_override(image, DM_XML_PARAM_SIZE);
    dm_ui_refresh();

    bool ok = dm_ui_uses_ets();
    const dm_ui_page_t *p0 = dm_ui_page(0);
    const dm_ui_page_t *p1 = dm_ui_page(1);
    const dm_ui_home_item_t *h0 = dm_ui_home_item(0);
    const dm_ui_home_item_t *h1 = dm_ui_home_item(1);
    ok = ok && dm_ui_page_count() == 2 && p0 != NULL && p1 != NULL;
    ok = ok && p0->name[0] != '\0' && strcmp(p0->name, "客厅") == 0 && p0->display_mode == 1 &&
         p0->icon_slots == 2 && p0->icons[0] == 1 && p0->icons[1] == 2;
    ok = ok && strcmp(p1->name, "餐厅") == 0 && p1->display_mode == 0 && p1->single_channel == 2;
    ok = ok && p0->show_in_menu == 1 && p1->show_in_menu == 0;
    ok = ok && dm_ui_home_item_count() == 2 && h0 != NULL && h1 != NULL;
    ok = ok && h0->kind == 1 && strcmp(h0->name, "室内温度") == 0 && strcmp(h0->unit, "°F") == 0;
    ok = ok && h1->kind == 2 && strcmp(h1->name, "室内湿度") == 0 && strcmp(h1->unit, "%") == 0;
    ok = ok && dm_ui_nav_function(0) == 1 && dm_ui_nav_function(1) == 82 && dm_ui_nav_function(2) == 0 &&
         dm_ui_nav_function(3) == 0;

    /* Location of the weather card (south / west hemisphere bits). */
    dm_ui_location_t loc;
    dm_ui_location(&loc);
    ok = ok && fabsf(loc.latitude + 22.5f) < 0.01f && fabsf(loc.longitude + 114.1667f) < 0.01f &&
         strcmp(loc.name, "上海") == 0;

    /* Channel function templates: function 4 (亮度调光) has its dimming object
     * at relative KO 4 -> channel 2 KO 443 + 21 * 1 + 4 = 468 with status 472. */
    const dm_xml_channel_function_t *dimmer = channel_template(4);
    const dm_xml_channel_function_t *switch_fn = channel_template(2);
    const dm_xml_channel_field_t *level = NULL;
    if (dimmer != NULL) {
        for (int i = 0; i < dimmer->field_count; i++) {
            const dm_xml_channel_field_t *f = &dm_xml_channel_fields[dimmer->field_first + i];
            if (f->type == DM_FIELD_LEVEL) {
                level = f;
            }
        }
    }
    ok = ok && switch_fn != NULL && switch_fn->kind == DM_KIND_LIGHT && switch_fn->field_count >= 2;
    ok = ok && dimmer != NULL && dimmer->kind == DM_KIND_DIMMER && level != NULL && level->ko_rel == 4 &&
         level->ko_fb_rel == 8;
    if (ok) {
        uint16_t base = (uint16_t)(DM_XML_CHANNEL_OBJ_BASE + DM_XML_CHANNEL_OBJ_STRIDE);
        ok = (uint16_t)(base + level->ko_rel) == 468 && (uint16_t)(base + level->ko_fb_rel) == 472;
    }

    knx_param_set_override(NULL, 0);
    dm_ui_refresh();
    ok = ok && !dm_ui_uses_ets() && dm_ui_page_count() == DM_XML_PAGE_COUNT;
    /* XML default of Show_in_bottom_menu is 1: the configured pages are listed
     * in the bottom navigation bar. */
    ok = ok && dm_ui_page(0) != NULL && dm_ui_page(0)->show_in_menu == 1;
    /* XML default position of the weather card: 39°56' N 116°20' E, "Beijing, China". */
    dm_ui_location(&loc);
    ok = ok && fabsf(loc.latitude - 39.9333f) < 0.01f && fabsf(loc.longitude - 116.3333f) < 0.01f &&
         strcmp(loc.name, "Beijing, China") == 0;
    free(image);
    ESP_LOGI(TAG, "ETS parameter self-test %s (pages=%d, home items=%d, channel templates=%d)",
             ok ? "PASSED" : "FAILED", dm_ui_page_count(), dm_ui_home_item_count(),
             DM_XML_CHANNEL_FUNCTION_COUNT);
    return ok;
}

bool device_model_selftest(void)
{
    if (!s_inited || s_device_count == 0) {
        ESP_LOGE(TAG, "selftest: model is empty");
        return false;
    }
    int field_id = dm_field_find(0, DM_FIELD_POWER);
    if (field_id < 0) {
        ESP_LOGE(TAG, "selftest: device #0 has no power field");
        return false;
    }

    lock();
    bool current = s_fields[field_id].valid && s_fields[field_id].value.type == KNX_VAL_BOOL &&
                   s_fields[field_id].value.v.boolean;
    uint16_t ko = s_fields[field_id].ko;
    unlock();
    bool target = !current;

    esp_err_t err = dm_set_power(0, target);
    bool value_now = false;
    bool got = dm_get_bool(0, DM_FIELD_POWER, &value_now);
    bool ok = (err == ESP_OK) && got && (value_now == target);

    bool ets_ok = ets_ui_selftest();
    ok = ok && ets_ok;
    ESP_LOGI(TAG,
             "device model self-test %s: dev#0 \"%s\" KO=%u power=%d knx_configured=%d | %d room(s) %d device(s) "
             "%d field(s) %d panel object(s) %d KNX binding(s) ets_params=%d",
             ok ? "PASSED" : "FAILED", s_devices[0].name, (unsigned)ko, value_now ? 1 : 0,
             knx_service_configured() ? 1 : 0, dm_room_count(), dm_device_count(), dm_field_count(), s_system_count,
             knx_go_binding_count(), ets_ok ? 1 : 0);
    return ok;
}

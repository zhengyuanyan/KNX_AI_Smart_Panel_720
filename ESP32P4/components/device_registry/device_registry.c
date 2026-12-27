/* Unified device information layer (PDF section 8).
 *
 * Built from device_model, i.e. from the ETS application definition (XML
 * defaults while the device is not programmed, ETS parameters afterwards). */
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "device_model.h"
#include "device_registry.h"

static const char *TAG = "device_registry";

/* The tables are read-only after device_registry_init() and are read from the
 * console task and the Lua job tasks, so they live in PSRAM: 48 devices + 160
 * group objects would otherwise be ~23 KB of internal RAM (PDF section 12:
 * PSRAM for non real-time data, internal SRAM stays for drivers/audio). */
static dr_device_t *s_devices;
static knx_device_info_t *s_fields;
static uint8_t *s_field_types;
static int s_device_count;
static int s_field_count;

static dr_device_t *device_by_id(uint32_t device_id)
{
    for (int i = 0; i < s_device_count; i++) {
        if (s_devices[i].device_id == device_id) {
            return &s_devices[i];
        }
    }
    return NULL;
}

const char *device_registry_kind_name(dm_device_kind_t kind)
{
    switch (kind) {
    case DM_KIND_LIGHT:
        return "light";
    case DM_KIND_DIMMER:
        return "dimmer";
    case DM_KIND_AIR_CONDITIONER:
        return "air_conditioner";
    case DM_KIND_CURTAIN:
        return "curtain";
    case DM_KIND_SCENE_PANEL:
        return "scene_panel";
    case DM_KIND_SENSOR:
        return "sensor";
    case DM_KIND_FLOOR_HEATING:
        return "floor_heating";
    case DM_KIND_SOCKET:
        return "socket";
    default:
        return "unknown";
    }
}

const char *device_registry_field_name(uint8_t field_type)
{
    switch ((dm_field_type_t)field_type) {
    case DM_FIELD_POWER:
        return "power";
    case DM_FIELD_LEVEL:
        return "level";
    case DM_FIELD_POSITION:
        return "position";
    case DM_FIELD_TARGET_TEMP:
        return "target_temp";
    case DM_FIELD_CURRENT_TEMP:
        return "current_temp";
    case DM_FIELD_MODE:
        return "mode";
    case DM_FIELD_FAN:
        return "fan";
    case DM_FIELD_HUMIDITY:
        return "humidity";
    case DM_FIELD_PM25:
        return "pm25";
    case DM_FIELD_CO2:
        return "co2";
    case DM_FIELD_SCENE:
        return "scene";
    case DM_FIELD_COLOR:
        return "color";
    case DM_FIELD_ACTIVE:
        return "active";
    case DM_FIELD_LOCK:
        return "lock";
    default:
        return "unknown";
    }
}

/* Fields the Agent may write (PDF section 13: read-only and writable tools are
 * separate, a device lock or a sensor value is never written by the Agent). */
static bool field_is_command(uint8_t type)
{
    switch ((dm_field_type_t)type) {
    case DM_FIELD_POWER:
    case DM_FIELD_LEVEL:
    case DM_FIELD_POSITION:
    case DM_FIELD_TARGET_TEMP:
    case DM_FIELD_MODE:
    case DM_FIELD_FAN:
    case DM_FIELD_SCENE:
    case DM_FIELD_COLOR:
        return true;
    default:
        return false;
    }
}

esp_err_t device_registry_init(void)
{
    s_device_count = 0;
    s_field_count = 0;

    if (s_devices == NULL) {
        s_devices = (dr_device_t *)heap_caps_calloc(DM_DEVICE_MAX, sizeof(*s_devices), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_fields == NULL) {
        s_fields = (knx_device_info_t *)heap_caps_calloc(DM_FIELD_MAX, sizeof(*s_fields), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_field_types == NULL) {
        s_field_types = (uint8_t *)heap_caps_calloc(DM_FIELD_MAX, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_devices == NULL || s_fields == NULL || s_field_types == NULL) {
        ESP_LOGE(TAG, "no PSRAM for the device registry (%d bytes wanted)",
                 (int)(DM_DEVICE_MAX * sizeof(*s_devices) + DM_FIELD_MAX * sizeof(*s_fields)));
        return ESP_ERR_NO_MEM;
    }

    int devices = dm_device_count();
    for (int i = 0; i < devices && s_device_count < DM_DEVICE_MAX; i++) {
        const dm_device_t *dev = dm_device_get(i);
        if (dev == NULL) {
            continue;
        }
        dr_device_t *entry = &s_devices[s_device_count++];
        memset(entry, 0, sizeof(*entry));
        entry->device_id = dev->id;
        entry->kind = dev->kind;
        snprintf(entry->name, sizeof(entry->name), "%s", dev->name);
        const dm_room_t *room = dm_room_get(dev->room_id);
        if (room != NULL) {
            snprintf(entry->room, sizeof(entry->room), "%s", room->name);
        }
    }

    for (int i = 0; i < dm_field_count() && s_field_count < DM_FIELD_MAX; i++) {
        const dm_field_t *field = dm_field_get((uint8_t)i);
        if (field == NULL || !field->bound || field->ko == 0) {
            continue;
        }
        dr_device_t *dev = device_by_id(field->device_id);
        if (dev == NULL) {
            continue;
        }
        bool writable = field_is_command((uint8_t)field->type) && field->dpt.main != 0;
        bool readable = (field->ko_fb != 0) || field->ko != 0;

        knx_device_info_t *info = &s_fields[s_field_count];
        memset(info, 0, sizeof(*info));
        info->device_id = field->device_id;
        snprintf(info->name, sizeof(info->name), "%s", dev->name);
        snprintf(info->room, sizeof(info->room), "%s", dev->room);
        info->group_address = field->ko;
        info->dpt_type = (uint8_t)(field->dpt.main & 0xFF);
        info->readable = readable;
        info->writable = writable;
        s_field_types[s_field_count] = (uint8_t)field->type;
        s_field_count++;

        dr_device_t *mutable_dev = dev;
        uint32_t bit = 1u << (unsigned)field->type;
        if (writable) {
            mutable_dev->writable_mask |= bit;
        }
        if (readable) {
            mutable_dev->readable_mask |= bit;
        }
    }

    for (int i = 0; i < s_device_count; i++) {
        ESP_LOGI(TAG, "device #%u \"%s\" room \"%s\" kind %s writable_mask 0x%08" PRIX32,
                 (unsigned)s_devices[i].device_id, s_devices[i].name, s_devices[i].room,
                 device_registry_kind_name(s_devices[i].kind), s_devices[i].writable_mask);
    }
    for (int i = 0; i < s_field_count; i++) {
        ESP_LOGI(TAG, "group object %u (DPT %u) dev #%u \"%s\" field %s readable=%d writable=%d",
                 (unsigned)s_fields[i].group_address, (unsigned)s_fields[i].dpt_type,
                 (unsigned)s_fields[i].device_id, s_fields[i].name,
                 device_registry_field_name(s_field_types[i]), s_fields[i].readable ? 1 : 0,
                 s_fields[i].writable ? 1 : 0);
    }
    ESP_LOGI(TAG, "registry ready: %d device(s), %d group object(s) from %s", s_device_count, s_field_count,
             dm_ui_uses_ets() ? "ETS parameters" : "XML default parameters");
    return ESP_OK;
}

int device_registry_device_count(void)
{
    return s_device_count;
}

const dr_device_t *device_registry_device_get(int index)
{
    if (index < 0 || index >= s_device_count) {
        return NULL;
    }
    return &s_devices[index];
}

const dr_device_t *device_registry_device_find(uint32_t device_id)
{
    for (int i = 0; i < s_device_count; i++) {
        if (s_devices[i].device_id == device_id) {
            return &s_devices[i];
        }
    }
    return NULL;
}

int device_registry_field_count(void)
{
    return s_field_count;
}

const knx_device_info_t *device_registry_field_get(int index)
{
    if (index < 0 || index >= s_field_count) {
        return NULL;
    }
    return &s_fields[index];
}

const knx_device_info_t *device_registry_field_find(uint32_t device_id, uint8_t field_type)
{
    for (int i = 0; i < s_field_count; i++) {
        if (s_fields[i].device_id == device_id && s_field_types[i] == field_type) {
            return &s_fields[i];
        }
    }
    return NULL;
}

bool device_registry_can_write(uint32_t device_id, uint8_t field_type)
{
    const knx_device_info_t *info = device_registry_field_find(device_id, field_type);
    return info != NULL && info->writable;
}

/* --- name matching --------------------------------------------------------- */

/* Lower case ASCII and drop the separators a spoken name does not carry. */
static size_t normalize(char *dst, size_t size, const char *src)
{
    size_t n = 0;
    if (src == NULL) {
        if (size > 0) {
            dst[0] = '\0';
        }
        return 0;
    }
    for (const unsigned char *p = (const unsigned char *)src; *p != '\0' && n + 1 < size; p++) {
        if (*p == ' ' || *p == '\t' || *p == '-' || *p == '_' || *p == '\r' || *p == '\n') {
            continue;
        }
        dst[n++] = (char)((*p >= 'A' && *p <= 'Z') ? (*p - 'A' + 'a') : *p);
    }
    dst[n] = '\0';
    return n;
}

dr_match_t device_registry_resolve(const char *query, const dr_device_t **out, int *match_count)
{
    if (out != NULL) {
        *out = NULL;
    }
    if (match_count != NULL) {
        *match_count = 0;
    }
    char key[64];
    if (normalize(key, sizeof(key), query) == 0) {
        return DR_MATCH_NOT_FOUND;
    }

    /* 1. exact device name / room + device name */
    for (int i = 0; i < s_device_count; i++) {
        char name[64];
        char joined[96];
        normalize(name, sizeof(name), s_devices[i].name);
        snprintf(joined, sizeof(joined), "%s%s", s_devices[i].room, s_devices[i].name);
        char room_name[96];
        normalize(room_name, sizeof(room_name), joined);
        if (strcmp(name, key) == 0 || strcmp(room_name, key) == 0) {
            if (out != NULL) {
                *out = &s_devices[i];
            }
            if (match_count != NULL) {
                *match_count = 1;
            }
            return DR_MATCH_OK;
        }
    }

    /* 2. substring in either direction ("灯" / "客厅灯" / "客厅 灯") */
    const dr_device_t *found = NULL;
    int count = 0;
    for (int i = 0; i < s_device_count; i++) {
        char name[64];
        char joined[96];
        char room_name[96];
        normalize(name, sizeof(name), s_devices[i].name);
        snprintf(joined, sizeof(joined), "%s%s", s_devices[i].room, s_devices[i].name);
        normalize(room_name, sizeof(room_name), joined);
        if (strstr(name, key) != NULL || strstr(room_name, key) != NULL || strstr(key, name) != NULL) {
            if (found == NULL) {
                found = &s_devices[i];
            }
            count++;
        }
    }
    if (match_count != NULL) {
        *match_count = count;
    }
    if (count == 1) {
        if (out != NULL) {
            *out = found;
        }
        return DR_MATCH_OK;
    }
    return (count > 1) ? DR_MATCH_AMBIGUOUS : DR_MATCH_NOT_FOUND;
}

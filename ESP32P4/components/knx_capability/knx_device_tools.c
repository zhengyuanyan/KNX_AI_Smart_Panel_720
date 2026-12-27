/* KNX device query tools of the Agent: knx.device.list / status / search
 * (PDF section 7 "设备查询"). Reads only, no KNX object is written. */
#include <string.h>

#include "knx_service.h"
#include "knx_tools_internal.h"

#define DEVICE_SCHEMA_HEAD "{\"type\":\"object\",\"properties\":{"

static const char s_list_schema[] =
    DEVICE_SCHEMA_HEAD
    "\"room\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":31},"
    "\"kind\":{\"type\":\"string\",\"enum\":[\"light\",\"dimmer\",\"air_conditioner\",\"curtain\","
    "\"scene_panel\",\"sensor\",\"floor_heating\",\"socket\"]}},"
    "\"additionalProperties\":false}";

static const char s_device_schema[] =
    DEVICE_SCHEMA_HEAD
    "\"device\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":63}},"
    "\"required\":[\"device\"],\"additionalProperties\":false}";

static const char s_search_schema[] =
    DEVICE_SCHEMA_HEAD
    "\"query\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":63}},"
    "\"required\":[\"query\"],\"additionalProperties\":false}";

static bool contains_ci(const char *haystack, const char *needle)
{
    size_t needle_len = strlen(needle);
    if (needle_len == 0) {
        return true;
    }
    for (const char *p = haystack; *p != '\0'; p++) {
        size_t i = 0;
        while (i < needle_len && p[i] != '\0') {
            char a = p[i];
            char b = needle[i];
            if (a >= 'A' && a <= 'Z') {
                a = (char)(a - 'A' + 'a');
            }
            if (b >= 'A' && b <= 'Z') {
                b = (char)(b - 'A' + 'a');
            }
            if (a != b) {
                break;
            }
            i++;
        }
        if (i == needle_len) {
            return true;
        }
    }
    return false;
}

static void device_list(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    (void)st;
    const cJSON *room = cJSON_GetObjectItemCaseSensitive(args, "room");
    const cJSON *kind = cJSON_GetObjectItemCaseSensitive(args, "kind");
    cJSON *devices = cJSON_CreateArray();
    int count = 0;
    for (int i = 0; i < device_registry_device_count(); i++) {
        const dr_device_t *dev = device_registry_device_get(i);
        if (dev == NULL) {
            continue;
        }
        if (cJSON_IsString(room) && strcmp(dev->room, room->valuestring) != 0) {
            continue;
        }
        if (cJSON_IsString(kind) && strcmp(device_registry_kind_name(dev->kind), kind->valuestring) != 0) {
            continue;
        }
        cJSON *item = cJSON_CreateObject();
        knx_tool_add_device(item, dev);
        cJSON_AddItemToArray(devices, item);
        count++;
    }
    cJSON_AddNumberToObject(result, "count", count);
    cJSON_AddItemToObject(result, "devices", devices);
    cJSON_AddBoolToObject(result, "knx_programmed", knx_service_configured());
    cJSON_AddBoolToObject(result, "knx_online", knx_service_online());
}

static void device_status(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    const dr_device_t *dev = knx_tool_resolve_device(args, KNX_KIND_ANY, st);
    if (dev == NULL) {
        return;
    }
    knx_tool_add_device(result, dev);
    cJSON *fields = cJSON_CreateObject();
    for (unsigned type = 0; type < DM_FIELD_COUNT; type++) {
        knx_tool_add_field(fields, dev, (uint8_t)type);
    }
    cJSON_AddItemToObject(result, "status", fields);
    cJSON_AddBoolToObject(result, "knx_programmed", knx_service_configured());
    cJSON_AddBoolToObject(result, "knx_online", knx_service_online());
}

static void device_search(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    (void)st;
    const cJSON *query = cJSON_GetObjectItemCaseSensitive(args, "query");
    const char *text = cJSON_IsString(query) ? query->valuestring : "";
    cJSON *matches = cJSON_CreateArray();
    int count = 0;
    for (int i = 0; i < device_registry_device_count(); i++) {
        const dr_device_t *dev = device_registry_device_get(i);
        if (dev == NULL) {
            continue;
        }
        if (!contains_ci(dev->name, text) && !contains_ci(dev->room, text) &&
            !contains_ci(device_registry_kind_name(dev->kind), text)) {
            continue;
        }
        cJSON *item = cJSON_CreateObject();
        knx_tool_add_device(item, dev);
        cJSON_AddItemToArray(matches, item);
        count++;
    }
    cJSON_AddStringToObject(result, "query", text);
    cJSON_AddNumberToObject(result, "count", count);
    cJSON_AddItemToObject(result, "devices", matches);
}

static const knx_tool_t s_device_tools[] = {
    { "knx.device.list", "列出 ETS 配置的 KNX 设备（可按房间/类型过滤）", s_list_schema, true, 1000, device_list },
    { "knx.device.status", "查询一台设备的所有组对象当前值", s_device_schema, true, 1000, device_status },
    { "knx.device.search", "按名称/房间关键字搜索设备", s_search_schema, true, 1000, device_search },
};

const knx_tool_t *knx_device_tools(size_t *count)
{
    *count = sizeof(s_device_tools) / sizeof(s_device_tools[0]);
    return s_device_tools;
}

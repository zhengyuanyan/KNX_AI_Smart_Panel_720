/* KNX climate tools of the Agent: knx.climate.set_temperature / set_mode /
 * set_fan_speed / get_status (PDF section 7 "空调控制"). */
#include <string.h>

#include "cJSON.h"

#include "knx_tools_internal.h"

#define CLIMATE_DEVICE "\"device\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":63}"

static const char s_temp_schema[] =
    "{\"type\":\"object\",\"properties\":{" CLIMATE_DEVICE ","
    "\"temperature\":{\"type\":\"number\",\"minimum\":5,\"maximum\":35}},"
    "\"required\":[\"device\",\"temperature\"],\"additionalProperties\":false}";

static const char s_mode_schema[] =
    "{\"type\":\"object\",\"properties\":{" CLIMATE_DEVICE ","
    "\"mode\":{\"type\":\"string\",\"enum\":[\"auto\",\"comfort\",\"standby\",\"economy\",\"protection\","
    "\"heat\",\"preheat\",\"cool\",\"precool\",\"night_purge\",\"off\",\"test\",\"emergency_heat\","
    "\"fan_only\",\"free_cooling\"]}},"
    "\"required\":[\"device\",\"mode\"],\"additionalProperties\":false}";

static const char s_fan_schema[] =
    "{\"type\":\"object\",\"properties\":{" CLIMATE_DEVICE ","
    "\"speed\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":100}},"
    "\"required\":[\"device\",\"speed\"],\"additionalProperties\":false}";

static const char s_status_schema[] =
    "{\"type\":\"object\",\"properties\":{" CLIMATE_DEVICE "},"
    "\"required\":[\"device\"],\"additionalProperties\":false}";

/* DPT 20.102 (HVAC mode) and DPT 20.105 (HVAC control) names, same order as
 * the values on the bus. */
static const char *const s_hvac_mode[] = { "auto", "comfort", "standby", "economy", "protection" };
static const char *const s_hvac_control[] = { "auto",      "heat",      "preheat",         "cool",
                                              "precool",   "night_purge", "off",           "test",
                                              "emergency_heat", "fan_only", "free_cooling" };

static void mode_names(const dm_field_t *field, const char *const **names, size_t *count)
{
    if (field->dpt.main == 20 && field->dpt.sub == 105) {
        *names = s_hvac_control;
        *count = sizeof(s_hvac_control) / sizeof(s_hvac_control[0]);
        return;
    }
    *names = s_hvac_mode;
    *count = sizeof(s_hvac_mode) / sizeof(s_hvac_mode[0]);
}

static const dm_field_t *climate_field(const dr_device_t *dev, dm_field_type_t type, int *field_id)
{
    int id = dm_field_find(dev->device_id, type);
    *field_id = id;
    return (id >= 0) ? dm_field_get((uint8_t)id) : NULL;
}

static void climate_set_temperature(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    const dr_device_t *dev = knx_tool_resolve_device(args, KNX_KIND_CLIMATE, st);
    if (dev == NULL) {
        return;
    }
    knx_value_t value = knx_value_float((float)knx_tool_number_arg(args, "temperature", 0));
    knx_tool_write_field(dev, DM_FIELD_TARGET_TEMP, &value, result, st);
}

static void climate_set_mode(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    const dr_device_t *dev = knx_tool_resolve_device(args, KNX_KIND_CLIMATE, st);
    if (dev == NULL) {
        return;
    }
    int field_id = -1;
    const dm_field_t *field = climate_field(dev, DM_FIELD_MODE, &field_id);
    if (field == NULL) {
        knx_tool_fail(st, KNX_ERR_FIELD_NOT_AVAILABLE, "设备 \"%s\" 没有配置模式组对象", dev->name);
        return;
    }
    const cJSON *mode = cJSON_GetObjectItemCaseSensitive(args, "mode");
    const char *name = cJSON_IsString(mode) ? mode->valuestring : "";
    const char *const *names = NULL;
    size_t count = 0;
    mode_names(field, &names, &count);
    int value = -1;
    for (size_t i = 0; i < count; i++) {
        if (strcmp(names[i], name) == 0) {
            value = (int)i;
            break;
        }
    }
    if (value < 0) {
        knx_tool_fail(st, KNX_ERR_INVALID_ARGUMENT, "这台空调（DPT %u.%03u）不支持模式 \"%s\"", (unsigned)field->dpt.main,
                      (unsigned)field->dpt.sub, name);
        return;
    }
    knx_value_t v = knx_value_u8((uint8_t)value);
    knx_tool_write_field(dev, DM_FIELD_MODE, &v, result, st);
}

static void climate_set_fan_speed(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    const dr_device_t *dev = knx_tool_resolve_device(args, KNX_KIND_CLIMATE, st);
    if (dev == NULL) {
        return;
    }
    knx_value_t value = knx_value_u8((uint8_t)knx_tool_int_arg(args, "speed", 0));
    knx_tool_write_field(dev, DM_FIELD_FAN, &value, result, st);
}

static void climate_get_status(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    const dr_device_t *dev = knx_tool_resolve_device(args, KNX_KIND_CLIMATE, st);
    if (dev == NULL) {
        return;
    }
    knx_tool_add_device(result, dev);
    cJSON *status = cJSON_AddObjectToObject(result, "status");
    if (status == NULL) {
        return;
    }
    bool any = knx_tool_add_field(status, dev, DM_FIELD_CURRENT_TEMP);
    any = knx_tool_add_field(status, dev, DM_FIELD_TARGET_TEMP) || any;
    any = knx_tool_add_field(status, dev, DM_FIELD_MODE) || any;
    any = knx_tool_add_field(status, dev, DM_FIELD_FAN) || any;
    any = knx_tool_add_field(status, dev, DM_FIELD_POWER) || any;
    if (!any) {
        knx_tool_fail(st, KNX_ERR_FIELD_NOT_AVAILABLE, "设备 \"%s\" 没有空调组对象", dev->name);
        return;
    }
    int field_id = -1;
    const dm_field_t *field = climate_field(dev, DM_FIELD_MODE, &field_id);
    int32_t mode_value = 0;
    if (field != NULL && dm_get_int(dev->device_id, DM_FIELD_MODE, &mode_value)) {
        const char *const *names = NULL;
        size_t count = 0;
        mode_names(field, &names, &count);
        if (mode_value >= 0 && (size_t)mode_value < count) {
            cJSON_AddStringToObject(result, "mode_name", names[mode_value]);
        }
    }
}

static const knx_tool_t s_climate_tools[] = {
    { "knx.climate.set_temperature", "设置目标温度 5..35 ℃", s_temp_schema, false, 2000, climate_set_temperature },
    { "knx.climate.set_mode", "设置运行模式（auto/comfort/standby/economy/protection，或 DPT 20.105 的 heat/cool…）",
      s_mode_schema, false, 2000, climate_set_mode },
    { "knx.climate.set_fan_speed", "设置风速 0..100%", s_fan_schema, false, 2000, climate_set_fan_speed },
    { "knx.climate.get_status", "读取空调的当前温度/目标温度/模式/风速", s_status_schema, true, 1000,
      climate_get_status },
};

const knx_tool_t *knx_climate_tools(size_t *count)
{
    *count = sizeof(s_climate_tools) / sizeof(s_climate_tools[0]);
    return s_climate_tools;
}

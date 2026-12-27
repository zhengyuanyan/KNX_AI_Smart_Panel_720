/* KNX light tools of the Agent: knx.light.on / off / set_brightness /
 * get_status (PDF section 7 "灯光控制"). Every write goes through the device
 * model -> KNX manager. */
#include "cJSON.h"

#include "knx_tools_internal.h"

static const char s_on_schema[] =
    "{\"type\":\"object\",\"properties\":{\"device\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":63}},"
    "\"required\":[\"device\"],\"additionalProperties\":false}";

static const char s_brightness_schema[] =
    "{\"type\":\"object\",\"properties\":{"
    "\"device\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":63},"
    "\"level\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":100}},"
    "\"required\":[\"device\",\"level\"],\"additionalProperties\":false}";

static void light_on(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    const dr_device_t *dev = knx_tool_resolve_device(args, KNX_KIND_LIGHT, st);
    if (dev == NULL) {
        return;
    }
    knx_value_t value = knx_value_bool(true);
    knx_tool_write_field(dev, DM_FIELD_POWER, &value, result, st);
}

static void light_off(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    const dr_device_t *dev = knx_tool_resolve_device(args, KNX_KIND_LIGHT, st);
    if (dev == NULL) {
        return;
    }
    knx_value_t value = knx_value_bool(false);
    knx_tool_write_field(dev, DM_FIELD_POWER, &value, result, st);
}

static void light_set_brightness(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    const dr_device_t *dev = knx_tool_resolve_device(args, KNX_KIND_LIGHT, st);
    if (dev == NULL) {
        return;
    }
    int level = knx_tool_int_arg(args, "level", 0);
    knx_value_t value = knx_value_u8((uint8_t)level);
    if (!knx_tool_write_field(dev, DM_FIELD_LEVEL, &value, result, st)) {
        return;
    }
    /* "打开客厅灯，亮度调到 60%" (PDF section 16): a level above 0 also turns
     * the switch object on; dimmers without a switch object just get the level. */
    if (level > 0 && (dev->writable_mask & (1u << DM_FIELD_POWER)) != 0) {
        knx_value_t on = knx_value_bool(true);
        knx_tool_write_field(dev, DM_FIELD_POWER, &on, result, st);
    }
}

static void light_get_status(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    const dr_device_t *dev = knx_tool_resolve_device(args, KNX_KIND_LIGHT, st);
    if (dev == NULL) {
        return;
    }
    knx_tool_add_device(result, dev);
    cJSON *status = cJSON_AddObjectToObject(result, "status");
    if (status != NULL) {
        bool any = knx_tool_add_field(status, dev, DM_FIELD_POWER);
        any = knx_tool_add_field(status, dev, DM_FIELD_LEVEL) || any;
        if (!any) {
            knx_tool_fail(st, KNX_ERR_FIELD_NOT_AVAILABLE, "设备 \"%s\" 没有开关或亮度组对象", dev->name);
        }
    }
}

static const knx_tool_t s_light_tools[] = {
    { "knx.light.on", "打开灯（写开关对象）", s_on_schema, false, 2000, light_on },
    { "knx.light.off", "关闭灯（写开关对象）", s_on_schema, false, 2000, light_off },
    { "knx.light.set_brightness", "设置亮度 0..100%（调光灯，同时接通开关）", s_brightness_schema, false, 2000,
      light_set_brightness },
    { "knx.light.get_status", "读取灯的开关/亮度状态", s_on_schema, true, 1000, light_get_status },
};

const knx_tool_t *knx_light_tools(size_t *count)
{
    *count = sizeof(s_light_tools) / sizeof(s_light_tools[0]);
    return s_light_tools;
}

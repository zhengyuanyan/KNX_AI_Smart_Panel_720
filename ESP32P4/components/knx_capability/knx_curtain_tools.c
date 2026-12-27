/* KNX curtain tools of the Agent: knx.curtain.open / close / set_position /
 * get_status (PDF section 7 "窗帘控制"). The position value follows the panel
 * and the ETS function description: 0 % = closed, 100 % = open. */
#include "cJSON.h"

#include "knx_tools_internal.h"

#define CURTAIN_DEVICE "\"device\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":63}"

static const char s_move_schema[] =
    "{\"type\":\"object\",\"properties\":{" CURTAIN_DEVICE "},"
    "\"required\":[\"device\"],\"additionalProperties\":false}";

static const char s_position_schema[] =
    "{\"type\":\"object\",\"properties\":{" CURTAIN_DEVICE ","
    "\"position\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":100}},"
    "\"required\":[\"device\",\"position\"],\"additionalProperties\":false}";

static void curtain_position(const cJSON *args, uint8_t position, cJSON *result, knx_tool_status_t *st)
{
    const dr_device_t *dev = knx_tool_resolve_device(args, KNX_KIND_CURTAIN, st);
    if (dev == NULL) {
        return;
    }
    knx_value_t value = knx_value_u8(position);
    knx_tool_write_field(dev, DM_FIELD_POSITION, &value, result, st);
}

static void curtain_open(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    curtain_position(args, 100, result, st);
}

static void curtain_close(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    curtain_position(args, 0, result, st);
}

static void curtain_set_position(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    curtain_position(args, (uint8_t)knx_tool_int_arg(args, "position", 0), result, st);
}

static void curtain_get_status(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    const dr_device_t *dev = knx_tool_resolve_device(args, KNX_KIND_CURTAIN, st);
    if (dev == NULL) {
        return;
    }
    knx_tool_add_device(result, dev);
    cJSON *status = cJSON_AddObjectToObject(result, "status");
    if (status != NULL && !knx_tool_add_field(status, dev, DM_FIELD_POSITION)) {
        knx_tool_fail(st, KNX_ERR_FIELD_NOT_AVAILABLE, "设备 \"%s\" 没有配置窗帘位置组对象", dev->name);
    }
}

static const knx_tool_t s_curtain_tools[] = {
    { "knx.curtain.open", "打开窗帘（位置 100%）", s_move_schema, false, 2000, curtain_open },
    { "knx.curtain.close", "关闭窗帘（位置 0%）", s_move_schema, false, 2000, curtain_close },
    { "knx.curtain.set_position", "设置窗帘位置 0..100%（0 关，100 开）", s_position_schema, false, 2000,
      curtain_set_position },
    { "knx.curtain.get_status", "读取窗帘位置", s_move_schema, true, 1000, curtain_get_status },
};

const knx_tool_t *knx_curtain_tools(size_t *count)
{
    *count = sizeof(s_curtain_tools) / sizeof(s_curtain_tools[0]);
    return s_curtain_tools;
}

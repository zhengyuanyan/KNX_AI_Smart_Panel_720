/* KNX scene tools of the Agent: knx.scene.list / knx.scene.activate
 * (PDF section 7 "场景控制"). A scene is a critical operation: activating one
 * needs the explicit confirmation flag (PDF section 13). */
#include "cJSON.h"

#include "knx_tools_internal.h"

static const char s_list_schema[] =
    "{\"type\":\"object\",\"properties\":{},\"additionalProperties\":false}";

static const char s_activate_schema[] =
    "{\"type\":\"object\",\"properties\":{"
    "\"device\":{\"type\":\"string\",\"minLength\":1,\"maxLength\":63},"
    "\"scene\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":64},"
    "\"confirm\":{\"type\":\"boolean\"}},"
    "\"required\":[\"device\",\"scene\"],\"additionalProperties\":false}";

static void scene_list(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    (void)args;
    (void)st;
    cJSON *scenes = cJSON_CreateArray();
    int count = 0;
    for (int i = 0; i < device_registry_device_count(); i++) {
        const dr_device_t *dev = device_registry_device_get(i);
        if (dev == NULL || (dev->writable_mask & (1u << DM_FIELD_SCENE)) == 0) {
            continue;
        }
        cJSON *item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "id", (double)dev->device_id);
        cJSON_AddStringToObject(item, "name", dev->name);
        cJSON_AddStringToObject(item, "room", dev->room);
        cJSON_AddStringToObject(item, "kind", device_registry_kind_name(dev->kind));
        cJSON_AddItemToArray(scenes, item);
        count++;
    }
    cJSON_AddNumberToObject(result, "count", count);
    cJSON_AddItemToObject(result, "scenes", scenes);
    cJSON_AddStringToObject(result, "note", "场景号 1..64 由执行器定义，用 knx.scene.activate 触发");
}

static void scene_activate(const cJSON *args, cJSON *result, knx_tool_status_t *st)
{
    const dr_device_t *dev = knx_tool_resolve_device(args, KNX_KIND_SCENE, st);
    if (dev == NULL) {
        return;
    }
    int scene = knx_tool_int_arg(args, "scene", 0);
    const cJSON *confirm = cJSON_GetObjectItemCaseSensitive(args, "confirm");
    if (!cJSON_IsTrue(confirm)) {
        knx_tool_fail(st, KNX_ERR_CONFIRMATION_REQUIRED,
                      "执行场景 %d 需要确认：先告诉用户要执行哪台设备的哪个场景，用户同意后再调用 "
                      "knx.scene.activate{device=\"%s\", scene=%d, confirm=true}",
                      scene, dev->name, scene);
        return;
    }
    esp_err_t err = dm_activate_scene((uint8_t)dev->device_id, (uint8_t)scene);
    if (err == ESP_ERR_NOT_FOUND) {
        knx_tool_fail(st, KNX_ERR_FIELD_NOT_AVAILABLE, "设备 \"%s\" 没有配置场景组对象", dev->name);
        return;
    }
    if (err != ESP_OK) {
        knx_tool_fail(st, KNX_ERR_KNX_WRITE_FAILED, "执行场景失败：%s", esp_err_to_name(err));
        return;
    }
    bool programmed = knx_service_configured();
    cJSON_AddStringToObject(result, "device", dev->name);
    cJSON_AddStringToObject(result, "room", dev->room);
    cJSON_AddNumberToObject(result, "scene", scene);
    cJSON_AddBoolToObject(result, "sent", programmed);
    cJSON_AddBoolToObject(result, "knx_programmed", programmed);
    if (!programmed) {
        cJSON_AddStringToObject(result, "note",
                                "设备还没有被 ETS 编程（无物理地址/组对象表），这次场景触发只保存在面板本地；"
                                "ETS 下载参数后同样的调用会真实发到 KNX 总线");
    }
}

static const knx_tool_t s_scene_tools[] = {
    { "knx.scene.list", "列出可以执行场景的设备", s_list_schema, true, 1000, scene_list },
    { "knx.scene.activate", "执行场景 1..64（需要用户确认：confirm=true）", s_activate_schema, false, 2000,
      scene_activate },
};

const knx_tool_t *knx_scene_tools(size_t *count)
{
    *count = sizeof(s_scene_tools) / sizeof(s_scene_tools[0]);
    return s_scene_tools;
}

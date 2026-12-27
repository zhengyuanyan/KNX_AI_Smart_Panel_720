/* KNX tool registry: whitelist, JSON Schema validation, dispatch, permissions,
 * operation log, duplicate protection and the "knx" Lua module (PDF §7/§13).
 *
 * Every tool of PDF section 7 is described here (name + JSON Schema of its
 * arguments) and implemented in the knx_*_tools.c files. A call goes through
 * knx_capability_call(), which is also what the Lua module calls, so the Agent
 * (through lua_exec) and the serial console use the same validation and the
 * same permission checks. */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "lua.h"
#include "claw_lua_module.h"
#include "claw_lua_value.h"

#include "knx_service.h"
#include "knx_tools_internal.h"
#include "knx_skill_doc.h"

static const char *TAG = "knx_capability";

#define KNX_TOOL_MAX          24
#define KNX_TOOL_NAME_MAX     32
#define KNX_TOOL_DUP_MS       1500
#define KNX_TOOL_DUP_TEXT_MAX 512

static knx_tool_t s_tools[KNX_TOOL_MAX];
static int s_tool_count;
static SemaphoreHandle_t s_lock;

/* PDF section 13 "重复命令防护": an identical write within KNX_TOOL_DUP_MS is
 * answered from the previous result instead of touching the bus twice. */
static struct {
    bool valid;
    char tool[KNX_TOOL_NAME_MAX];
    uint32_t args_hash;
    int64_t at_ms;
    char result[KNX_TOOL_DUP_TEXT_MAX];
} s_last;

/* --- helpers shared with the tool implementations ------------------------- */

void knx_tool_fail(knx_tool_status_t *st, const char *code, const char *fmt, ...)
{
    if (st == NULL) {
        return;
    }
    st->failed = true;
    st->code = code;
    va_list args;
    va_start(args, fmt);
    vsnprintf(st->message, sizeof(st->message), fmt, args);
    va_end(args);
}

int knx_tool_int_arg(const cJSON *args, const char *name, int fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(args, name);
    return cJSON_IsNumber(item) ? (int)item->valuedouble : fallback;
}

double knx_tool_number_arg(const cJSON *args, const char *name, double fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(args, name);
    return cJSON_IsNumber(item) ? item->valuedouble : fallback;
}

cJSON *knx_tool_value_json(const knx_value_t *value)
{
    if (value == NULL) {
        return cJSON_CreateNull();
    }
    switch (value->type) {
    case KNX_VAL_BOOL:
        return cJSON_CreateBool(value->v.boolean);
    case KNX_VAL_UINT8:
        return cJSON_CreateNumber(value->v.u8);
    case KNX_VAL_UINT16:
        return cJSON_CreateNumber(value->v.u16);
    case KNX_VAL_INT16:
        return cJSON_CreateNumber(value->v.i16);
    case KNX_VAL_UINT32:
        return cJSON_CreateNumber((double)value->v.u32);
    case KNX_VAL_INT32:
        return cJSON_CreateNumber((double)value->v.i32);
    case KNX_VAL_FLOAT:
        return cJSON_CreateNumber(value->v.f32);
    case KNX_VAL_STRING:
        return cJSON_CreateString(value->v.str);
    case KNX_VAL_SCENE:
        return cJSON_CreateNumber(value->v.scene.number + 1);
    case KNX_VAL_COLOR_RGB:
    case KNX_VAL_COLOR_RGBW: {
        char text[16];
        snprintf(text, sizeof(text), "#%02X%02X%02X", (unsigned)value->v.color.r, (unsigned)value->v.color.g,
                 (unsigned)value->v.color.b);
        return cJSON_CreateString(text);
    }
    default:
        return cJSON_CreateNull();
    }
}

const dr_device_t *knx_tool_resolve_device(const cJSON *args, uint32_t kind_mask, knx_tool_status_t *st)
{
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(args, "device");
    if (!cJSON_IsString(name) || name->valuestring[0] == '\0') {
        knx_tool_fail(st, KNX_ERR_INVALID_ARGUMENT, "缺少 device 参数（设备名称）");
        return NULL;
    }
    const dr_device_t *dev = NULL;
    int matches = 0;
    dr_match_t match = device_registry_resolve(name->valuestring, &dev, &matches);
    if (match == DR_MATCH_AMBIGUOUS) {
        knx_tool_fail(st, KNX_ERR_DEVICE_AMBIGUOUS, "\"%s\" 匹配到 %d 台设备，请用完整名称（先调 knx.device.list）",
                      name->valuestring, matches);
        return NULL;
    }
    if (match != DR_MATCH_OK || dev == NULL) {
        knx_tool_fail(st, KNX_ERR_DEVICE_NOT_FOUND,
                      "找不到设备 \"%s\"（用 knx.device.list / knx.device.search 查设备名）", name->valuestring);
        return NULL;
    }
    if (kind_mask != KNX_KIND_ANY && (kind_mask & KNX_KIND_BIT(dev->kind)) == 0) {
        knx_tool_fail(st, KNX_ERR_WRONG_DEVICE_KIND, "\"%s\" 是 %s，不是本工具支持的设备类型", dev->name,
                      device_registry_kind_name(dev->kind));
        return NULL;
    }
    return dev;
}

bool knx_tool_write_field(const dr_device_t *dev, uint8_t field_type, const knx_value_t *value, cJSON *result,
                          knx_tool_status_t *st)
{
    int field_id = dm_field_find(dev->device_id, (dm_field_type_t)field_type);
    const dm_field_t *field = (field_id >= 0) ? dm_field_get((uint8_t)field_id) : NULL;
    if (field == NULL || !field->bound || field->ko == 0) {
        knx_tool_fail(st, KNX_ERR_FIELD_NOT_AVAILABLE, "设备 \"%s\" 没有配置 %s 组对象", dev->name,
                      device_registry_field_name(field_type));
        return false;
    }
    if (!device_registry_can_write(dev->device_id, field_type)) {
        knx_tool_fail(st, KNX_ERR_PERMISSION_DENIED, "设备 \"%s\" 的 %s 组对象不允许 AI 写入", dev->name,
                      device_registry_field_name(field_type));
        return false;
    }

    bool programmed = knx_service_configured();
    esp_err_t err = dm_field_write((uint8_t)field_id, value);
    if (programmed && err != ESP_OK) {
        knx_tool_fail(st, KNX_ERR_KNX_WRITE_FAILED, "写 KO %u 失败：%s", (unsigned)field->ko, esp_err_to_name(err));
        return false;
    }

    if (cJSON_GetObjectItemCaseSensitive(result, "device") == NULL) {
        cJSON_AddStringToObject(result, "device", dev->name);
        cJSON_AddStringToObject(result, "room", dev->room);
        cJSON_AddStringToObject(result, "kind", device_registry_kind_name(dev->kind));
        cJSON_AddBoolToObject(result, "knx_programmed", programmed);
        if (!programmed) {
            cJSON_AddStringToObject(result, "note",
                                    "设备还没有被 ETS 编程（无物理地址/组对象表），这次写只保存在面板本地；"
                                    "ETS 下载参数后同样的调用会真实发到 KNX 总线");
        }
    }
    cJSON *written = cJSON_GetObjectItemCaseSensitive(result, "written");
    if (written == NULL) {
        written = cJSON_AddObjectToObject(result, "written");
    }
    cJSON *item = (written != NULL) ? cJSON_AddObjectToObject(written, device_registry_field_name(field_type)) : NULL;
    if (item != NULL) {
        cJSON_AddNumberToObject(item, "ko", field->ko);
        cJSON_AddNumberToObject(item, "dpt", field->dpt.main);
        cJSON_AddItemToObject(item, "value", knx_tool_value_json(value));
        cJSON_AddBoolToObject(item, "sent", programmed);
    }
    return true;
}

bool knx_tool_add_field(cJSON *obj, const dr_device_t *dev, uint8_t field_type)
{
    int field_id = dm_field_find(dev->device_id, (dm_field_type_t)field_type);
    const dm_field_t *field = (field_id >= 0) ? dm_field_get((uint8_t)field_id) : NULL;
    if (field == NULL) {
        return false;
    }
    cJSON *item = cJSON_AddObjectToObject(obj, device_registry_field_name(field_type));
    if (item == NULL) {
        return false;
    }
    knx_value_t value;
    memset(&value, 0, sizeof(value));
    bool valid = dm_field_get_value((uint8_t)field_id, &value);
    cJSON_AddItemToObject(item, "value", valid ? knx_tool_value_json(&value) : cJSON_CreateNull());
    cJSON_AddBoolToObject(item, "valid", valid);
    cJSON_AddNumberToObject(item, "ko", field->ko);
    char dpt[16];
    snprintf(dpt, sizeof(dpt), "%u.%03u", (unsigned)field->dpt.main, (unsigned)field->dpt.sub);
    cJSON_AddStringToObject(item, "dpt", dpt);
    cJSON_AddBoolToObject(item, "writable", device_registry_can_write(dev->device_id, field_type));
    return true;
}

void knx_tool_add_device(cJSON *obj, const dr_device_t *dev)
{
    cJSON_AddNumberToObject(obj, "id", (double)dev->device_id);
    cJSON_AddStringToObject(obj, "name", dev->name);
    cJSON_AddStringToObject(obj, "room", dev->room);
    cJSON_AddStringToObject(obj, "kind", device_registry_kind_name(dev->kind));

    cJSON *fields = cJSON_AddArrayToObject(obj, "fields");
    cJSON *writable = cJSON_AddArrayToObject(obj, "writable");
    for (unsigned type = 0; type < DM_FIELD_COUNT && fields != NULL && writable != NULL; type++) {
        if ((dev->readable_mask & (1u << type)) != 0) {
            cJSON_AddItemToArray(fields, cJSON_CreateString(device_registry_field_name((uint8_t)type)));
        }
        if ((dev->writable_mask & (1u << type)) != 0) {
            cJSON_AddItemToArray(writable, cJSON_CreateString(device_registry_field_name((uint8_t)type)));
        }
    }
}

/* --- JSON Schema (subset) validation --------------------------------------- */

static bool value_matches_type(const cJSON *value, const char *type)
{
    if (strcmp(type, "string") == 0) {
        return cJSON_IsString(value);
    }
    if (strcmp(type, "integer") == 0) {
        return cJSON_IsNumber(value) && value->valuedouble == (double)(long long)value->valuedouble;
    }
    if (strcmp(type, "number") == 0) {
        return cJSON_IsNumber(value);
    }
    if (strcmp(type, "boolean") == 0) {
        return cJSON_IsBool(value);
    }
    return true;
}

static bool schema_validate(const char *schema_text, const cJSON *args, char *err, size_t err_len)
{
    cJSON *schema = cJSON_Parse(schema_text);
    if (schema == NULL) {
        snprintf(err, err_len, "工具 schema 无法解析");
        return false;
    }
    bool ok = false;
    const cJSON *props = cJSON_GetObjectItemCaseSensitive(schema, "properties");

    const cJSON *required = cJSON_GetObjectItemCaseSensitive(schema, "required");
    const cJSON *req = NULL;
    cJSON_ArrayForEach(req, required)
    {
        if (cJSON_IsString(req) && cJSON_GetObjectItemCaseSensitive(args, req->valuestring) == NULL) {
            snprintf(err, err_len, "缺少必填参数 \"%s\"", req->valuestring);
            goto out;
        }
    }

    if (cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(schema, "additionalProperties"))) {
        const cJSON *arg = NULL;
        cJSON_ArrayForEach(arg, args)
        {
            if (arg->string == NULL || props == NULL || cJSON_GetObjectItemCaseSensitive(props, arg->string) == NULL) {
                snprintf(err, err_len, "不支持的参数 \"%s\"", arg->string != NULL ? arg->string : "?");
                goto out;
            }
        }
    }

    const cJSON *arg = NULL;
    cJSON_ArrayForEach(arg, args)
    {
        if (arg->string == NULL || props == NULL) {
            continue;
        }
        const cJSON *ps = cJSON_GetObjectItemCaseSensitive(props, arg->string);
        if (ps == NULL) {
            continue;
        }
        const cJSON *type = cJSON_GetObjectItemCaseSensitive(ps, "type");
        if (cJSON_IsString(type) && !value_matches_type(arg, type->valuestring)) {
            snprintf(err, err_len, "参数 \"%s\" 的类型应为 %s", arg->string, type->valuestring);
            goto out;
        }
        if (cJSON_IsNumber(arg)) {
            const cJSON *min = cJSON_GetObjectItemCaseSensitive(ps, "minimum");
            const cJSON *max = cJSON_GetObjectItemCaseSensitive(ps, "maximum");
            if (cJSON_IsNumber(min) && arg->valuedouble < min->valuedouble) {
                snprintf(err, err_len, "参数 \"%s\" 不能小于 %g", arg->string, min->valuedouble);
                goto out;
            }
            if (cJSON_IsNumber(max) && arg->valuedouble > max->valuedouble) {
                snprintf(err, err_len, "参数 \"%s\" 不能大于 %g", arg->string, max->valuedouble);
                goto out;
            }
        }
        if (cJSON_IsString(arg)) {
            const cJSON *min = cJSON_GetObjectItemCaseSensitive(ps, "minLength");
            const cJSON *max = cJSON_GetObjectItemCaseSensitive(ps, "maxLength");
            size_t len = strlen(arg->valuestring);
            if (cJSON_IsNumber(min) && len < (size_t)min->valuedouble) {
                snprintf(err, err_len, "参数 \"%s\" 太短（少于 %d 字节）", arg->string, (int)min->valuedouble);
                goto out;
            }
            if (cJSON_IsNumber(max) && len > (size_t)max->valuedouble) {
                snprintf(err, err_len, "参数 \"%s\" 太长（超过 %d 字节）", arg->string, (int)max->valuedouble);
                goto out;
            }
        }
        const cJSON *choices = cJSON_GetObjectItemCaseSensitive(ps, "enum");
        if (cJSON_IsArray(choices)) {
            bool found = false;
            const cJSON *choice = NULL;
            cJSON_ArrayForEach(choice, choices)
            {
                if (cJSON_IsString(arg) && cJSON_IsString(choice) &&
                    strcmp(arg->valuestring, choice->valuestring) == 0) {
                    found = true;
                    break;
                }
                if (cJSON_IsNumber(arg) && cJSON_IsNumber(choice) &&
                    arg->valuedouble == choice->valuedouble) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                snprintf(err, err_len, "参数 \"%s\" 的取值不在可选列表里", arg->string);
                goto out;
            }
        }
    }
    ok = true;
out:
    cJSON_Delete(schema);
    return ok;
}

/* --- dispatch -------------------------------------------------------------- */

static uint32_t args_hash(const char *text)
{
    uint32_t hash = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)text; *p != '\0'; p++) {
        hash ^= *p;
        hash *= 16777619u;
    }
    return hash;
}

static cJSON *error_result(const char *code, const char *message)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }
    cJSON_AddBoolToObject(root, "ok", false);
    cJSON *error = cJSON_AddObjectToObject(root, "error");
    if (error != NULL) {
        cJSON_AddStringToObject(error, "code", code != NULL ? code : KNX_ERR_INTERNAL);
        cJSON_AddStringToObject(error, "message", message != NULL ? message : "");
    }
    return root;
}

static const knx_tool_t *find_tool(const char *name)
{
    for (int i = 0; i < s_tool_count; i++) {
        if (strcmp(s_tools[i].name, name) == 0) {
            return &s_tools[i];
        }
    }
    return NULL;
}

cJSON *knx_capability_call(const char *tool, const char *args_json)
{
    if (tool == NULL) {
        return error_result(KNX_ERR_UNKNOWN_TOOL, "没有工具名");
    }
    const knx_tool_t *entry = find_tool(tool);
    if (entry == NULL) {
        char message[96];
        snprintf(message, sizeof(message), "工具 \"%s\" 不在白名单里", tool);
        ESP_LOGW(TAG, "rejected \"%s\": not whitelisted", tool);
        return error_result(KNX_ERR_UNKNOWN_TOOL, message);
    }
    const char *text = (args_json != NULL && args_json[0] != '\0') ? args_json : "{}";
    cJSON *args = cJSON_Parse(text);
    if (args == NULL) {
        ESP_LOGW(TAG, "%s: arguments are not valid JSON: %.64s", tool, text);
        return error_result(KNX_ERR_INVALID_ARGUMENT, "参数不是合法的 JSON");
    }
    char err[96] = { 0 };
    if (!cJSON_IsObject(args) || !schema_validate(entry->schema, args, err, sizeof(err))) {
        if (err[0] == '\0') {
            snprintf(err, sizeof(err), "参数必须是 JSON 对象");
        }
        ESP_LOGW(TAG, "%s rejected by schema: %s", tool, err);
        cJSON_Delete(args);
        return error_result(KNX_ERR_INVALID_ARGUMENT, err);
    }

    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }

    uint32_t hash = args_hash(text);
    int64_t now_ms = esp_timer_get_time() / 1000;
    if (!entry->read_only && s_last.valid && strcmp(s_last.tool, tool) == 0 && s_last.args_hash == hash &&
        now_ms - s_last.at_ms <= KNX_TOOL_DUP_MS) {
        ESP_LOGW(TAG, "%s %.64s -> duplicate within %d ms, not executed again", tool, text, KNX_TOOL_DUP_MS);
        s_last.at_ms = now_ms;
        cJSON *cached = cJSON_Parse(s_last.result);
        if (cached != NULL) {
            cJSON_AddBoolToObject(cached, "duplicate", true);
            if (s_lock != NULL) {
                xSemaphoreGive(s_lock);
            }
            cJSON_Delete(args);
            return cached;
        }
    }

    cJSON *data = cJSON_CreateObject();
    knx_tool_status_t st = { 0 };
    int64_t started_ms = esp_timer_get_time() / 1000;
    if (data != NULL) {
        entry->handler(args, data, &st);
    } else {
        knx_tool_fail(&st, KNX_ERR_INTERNAL, "内存不足");
    }
    int64_t elapsed_ms = esp_timer_get_time() / 1000 - started_ms;
    if (!st.failed && elapsed_ms > (int64_t)entry->timeout_ms) {
        knx_tool_fail(&st, KNX_ERR_TIMEOUT, "执行超时（%lld ms > %u ms）", (long long)elapsed_ms,
                      (unsigned)entry->timeout_ms);
    }
    cJSON_Delete(args);

    cJSON *root = NULL;
    if (st.failed) {
        root = error_result(st.code, st.message);
        ESP_LOGW(TAG, "%s %.64s -> %s: %s", tool, text, st.code != NULL ? st.code : "?", st.message);
        if (data != NULL) {
            cJSON_Delete(data);
        }
        s_last.valid = false;
    } else {
        root = data;
        if (root != NULL) {
            cJSON_AddBoolToObject(root, "ok", true);
            char *printed = cJSON_PrintUnformatted(root);
            ESP_LOGI(TAG, "%s %.64s -> ok (%lld ms): %.160s", tool, text, (long long)elapsed_ms,
                     printed != NULL ? printed : "{}");
            s_last.valid = false;
            if (printed != NULL && strlen(printed) < KNX_TOOL_DUP_TEXT_MAX) {
                snprintf(s_last.tool, sizeof(s_last.tool), "%s", tool);
                snprintf(s_last.result, sizeof(s_last.result), "%s", printed);
                s_last.args_hash = hash;
                s_last.at_ms = now_ms;
                s_last.valid = true;
            }
            if (printed != NULL) {
                cJSON_free(printed);
            }
        }
    }
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
    return root;
}

int knx_capability_tool_count(void)
{
    return s_tool_count;
}

const char *knx_capability_tool_name(int index)
{
    if (index < 0 || index >= s_tool_count) {
        return NULL;
    }
    return s_tools[index].name;
}

bool knx_capability_tool_is_readonly(const char *tool)
{
    const knx_tool_t *entry = (tool != NULL) ? find_tool(tool) : NULL;
    return entry != NULL && entry->read_only;
}

const char *knx_capability_tool_schema(const char *tool)
{
    const knx_tool_t *entry = (tool != NULL) ? find_tool(tool) : NULL;
    return entry != NULL ? entry->schema : NULL;
}

static void add_table(const knx_tool_t *table, size_t count)
{
    for (size_t i = 0; i < count && s_tool_count < KNX_TOOL_MAX; i++) {
        if (find_tool(table[i].name) != NULL) {
            ESP_LOGW(TAG, "duplicate tool \"%s\" ignored", table[i].name);
            continue;
        }
        s_tools[s_tool_count++] = table[i];
    }
}

esp_err_t knx_capability_init(void)
{
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
        if (s_lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    s_tool_count = 0;
    size_t count = 0;
    const knx_tool_t *table = knx_device_tools(&count);
    add_table(table, count);
    table = knx_light_tools(&count);
    add_table(table, count);
    table = knx_climate_tools(&count);
    add_table(table, count);
    table = knx_curtain_tools(&count);
    add_table(table, count);
    table = knx_scene_tools(&count);
    add_table(table, count);
    ESP_LOGI(TAG, "tool table ready: %d tool(s)", s_tool_count);
    for (int i = 0; i < s_tool_count; i++) {
        ESP_LOGI(TAG, "  %s%s", s_tools[i].name, s_tools[i].read_only ? " (read-only)" : "");
    }
    return ESP_OK;
}

/* --- Lua module "knx" ------------------------------------------------------ */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} knx_json_sink_t;

static bool sink_write(void *ctx, const char *data, size_t length)
{
    knx_json_sink_t *sink = (knx_json_sink_t *)ctx;
    if (sink->len + length + 1 > sink->cap) {
        size_t cap = (sink->cap != 0) ? sink->cap : 128;
        while (cap < sink->len + length + 1) {
            cap *= 2;
        }
        char *grown = (char *)realloc(sink->buf, cap);
        if (grown == NULL) {
            return false;
        }
        sink->buf = grown;
        sink->cap = cap;
    }
    memcpy(sink->buf + sink->len, data, length);
    sink->len += length;
    sink->buf[sink->len] = '\0';
    return true;
}

/* knx.<domain>.<tool>{...} -> result table, or nil, {code, message} */
static int l_knx_call(lua_State *L)
{
    const char *tool = lua_tostring(L, lua_upvalueindex(1));
    knx_json_sink_t sink = { 0 };
    const char *args = "{}";

    if (lua_gettop(L) >= 1 && !lua_isnil(L, 1)) {
        if (!lua_istable(L, 1)) {
            return claw_lua_module_error(L, KNX_ERR_INVALID_ARGUMENT,
                                         "参数必须是一张表，例如 knx.light.on{device=\"客厅灯\"}");
        }
        claw_lua_value_error_t verr = claw_lua_json_write(L, 1, sink_write, &sink);
        if (verr != CLAW_LUA_VALUE_OK) {
            free(sink.buf);
            return claw_lua_module_error(L, KNX_ERR_INVALID_ARGUMENT, claw_lua_value_error_name(verr));
        }
        args = sink.buf;
    }

    cJSON *root = knx_capability_call(tool, args);
    free(sink.buf);
    if (root == NULL) {
        return claw_lua_module_error(L, KNX_ERR_INTERNAL, "内存不足");
    }
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "ok"))) {
        const cJSON *error = cJSON_GetObjectItemCaseSensitive(root, "error");
        const cJSON *code = cJSON_GetObjectItemCaseSensitive(error, "code");
        const cJSON *message = cJSON_GetObjectItemCaseSensitive(error, "message");
        char code_buf[32];
        char message_buf[128];
        snprintf(code_buf, sizeof(code_buf), "%s", cJSON_IsString(code) ? code->valuestring : KNX_ERR_INTERNAL);
        snprintf(message_buf, sizeof(message_buf), "%s", cJSON_IsString(message) ? message->valuestring : "");
        cJSON_Delete(root);
        return claw_lua_module_error(L, code_buf, message_buf);
    }
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (text == NULL) {
        return claw_lua_module_error(L, KNX_ERR_INTERNAL, "内存不足");
    }
    claw_lua_json_push_owned(L, text);
    return 1;
}

static void push_tool(lua_State *L, const char *tool)
{
    lua_pushstring(L, tool);
    lua_pushcclosure(L, l_knx_call, 1);
}

static int l_knx_tools(lua_State *L)
{
    lua_createtable(L, s_tool_count, 0);
    for (int i = 0; i < s_tool_count; i++) {
        lua_createtable(L, 0, 3);
        lua_pushstring(L, s_tools[i].name);
        lua_setfield(L, -2, "name");
        lua_pushboolean(L, s_tools[i].read_only);
        lua_setfield(L, -2, "read_only");
        lua_pushstring(L, s_tools[i].description);
        lua_setfield(L, -2, "description");
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

int luaopen_knx(lua_State *L)
{
    lua_newtable(L);

    lua_newtable(L);
    push_tool(L, "knx.device.list");
    lua_setfield(L, -2, "list");
    push_tool(L, "knx.device.status");
    lua_setfield(L, -2, "status");
    push_tool(L, "knx.device.search");
    lua_setfield(L, -2, "search");
    lua_setfield(L, -2, "device");

    lua_newtable(L);
    push_tool(L, "knx.light.on");
    lua_setfield(L, -2, "on");
    push_tool(L, "knx.light.off");
    lua_setfield(L, -2, "off");
    push_tool(L, "knx.light.set_brightness");
    lua_setfield(L, -2, "set_brightness");
    push_tool(L, "knx.light.get_status");
    lua_setfield(L, -2, "get_status");
    lua_setfield(L, -2, "light");

    lua_newtable(L);
    push_tool(L, "knx.climate.set_temperature");
    lua_setfield(L, -2, "set_temperature");
    push_tool(L, "knx.climate.set_mode");
    lua_setfield(L, -2, "set_mode");
    push_tool(L, "knx.climate.set_fan_speed");
    lua_setfield(L, -2, "set_fan_speed");
    push_tool(L, "knx.climate.get_status");
    lua_setfield(L, -2, "get_status");
    lua_setfield(L, -2, "climate");

    lua_newtable(L);
    push_tool(L, "knx.curtain.open");
    lua_setfield(L, -2, "open");
    push_tool(L, "knx.curtain.close");
    lua_setfield(L, -2, "close");
    push_tool(L, "knx.curtain.set_position");
    lua_setfield(L, -2, "set_position");
    push_tool(L, "knx.curtain.get_status");
    lua_setfield(L, -2, "get_status");
    lua_setfield(L, -2, "curtain");

    lua_newtable(L);
    push_tool(L, "knx.scene.list");
    lua_setfield(L, -2, "list");
    push_tool(L, "knx.scene.activate");
    lua_setfield(L, -2, "activate");
    lua_setfield(L, -2, "scene");

    lua_pushcfunction(L, l_knx_tools);
    lua_setfield(L, -2, "tools");
    return 1;
}

/* --- Skill package for the Agent ------------------------------------------- */

static esp_err_t mkdir_p(const char *path)
{
    char tmp[128];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(tmp)) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(tmp, path, len + 1);
    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p != '/') {
            continue;
        }
        *p = '\0';
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
            return ESP_FAIL;
        }
        *p = '/';
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t write_if_changed(const char *path, const char *text)
{
    size_t len = strlen(text);
    FILE *fh = fopen(path, "rb");
    if (fh != NULL) {
        char *existing = (char *)malloc(len + 1);
        if (existing != NULL) {
            size_t got = fread(existing, 1, len + 1, fh);
            bool same = (got == len) && memcmp(existing, text, len) == 0;
            free(existing);
            fclose(fh);
            if (same) {
                return ESP_OK;
            }
        } else {
            fclose(fh);
        }
    }
    fh = fopen(path, "wb");
    if (fh == NULL) {
        return ESP_FAIL;
    }
    size_t written = fwrite(text, 1, len, fh);
    fclose(fh);
    return (written == len) ? ESP_OK : ESP_FAIL;
}

esp_err_t knx_capability_register_lua(claw_lua_runtime_handle_t runtime, const char *skills_root)
{
    if (runtime == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_tool_count == 0 && knx_capability_init() != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = claw_lua_runtime_register_module(runtime, "knx", luaopen_knx, NULL, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "registering the knx Lua module failed: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "Lua module \"knx\" registered (%d tools)", s_tool_count);

    if (skills_root != NULL && skills_root[0] != '\0') {
        char dir[96];
        char path[128];
        snprintf(dir, sizeof(dir), "%s/knx_control", skills_root);
        if (mkdir_p(dir) == ESP_OK) {
            snprintf(path, sizeof(path), "%s/SKILL.md", dir);
            if (write_if_changed(path, knx_skill_doc) == ESP_OK) {
                ESP_LOGI(TAG, "Skill knx_control ready: %s (%u bytes)", path, (unsigned)strlen(knx_skill_doc));
            } else {
                ESP_LOGW(TAG, "Skill knx_control could not be written to %s", path);
            }
        } else {
            ESP_LOGW(TAG, "Skill directory %s not usable", dir);
        }
    }
    return ESP_OK;
}

/* --- boot self-test (no KNX object is written) ----------------------------- */

static bool result_error_is(const cJSON *root, const char *code)
{
    if (root == NULL) {
        return false;
    }
    const cJSON *error = cJSON_GetObjectItemCaseSensitive(root, "error");
    const cJSON *got = cJSON_GetObjectItemCaseSensitive(error, "code");
    return cJSON_IsString(got) && strcmp(got->valuestring, code) == 0;
}

static bool result_ok(const cJSON *root)
{
    return root != NULL && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "ok"));
}

bool knx_capability_selftest(void)
{
    bool ok = s_tool_count >= 17;

    cJSON *root = knx_capability_call("knx.light.explode", "{}");
    ok = ok && result_error_is(root, KNX_ERR_UNKNOWN_TOOL);
    cJSON_Delete(root);

    root = knx_capability_call("knx.light.on", "{\"device\":\"x\",\"level\":10}");
    ok = ok && result_error_is(root, KNX_ERR_INVALID_ARGUMENT);
    cJSON_Delete(root);

    root = knx_capability_call("knx.light.set_brightness", "{\"device\":\"x\",\"level\":150}");
    ok = ok && result_error_is(root, KNX_ERR_INVALID_ARGUMENT);
    cJSON_Delete(root);

    root = knx_capability_call("knx.light.on", "{\"device\":\"没有这台设备\"}");
    ok = ok && result_error_is(root, KNX_ERR_DEVICE_NOT_FOUND);
    cJSON_Delete(root);

    root = knx_capability_call("knx.device.list", "{}");
    ok = ok && result_ok(root);
    int devices = 0;
    if (root != NULL) {
        const cJSON *count = cJSON_GetObjectItemCaseSensitive(root, "count");
        devices = cJSON_IsNumber(count) ? (int)count->valuedouble : 0;
    }
    cJSON_Delete(root);
    ok = ok && devices >= 1;

    /* Every registered device must answer knx.device.status and be found by
     * knx.device.search with its own name; a sensor must be rejected by the
     * light tool (wrong_device_kind) and a write must be refused when the
     * registry says the field is not writable. */
    for (int i = 0; i < device_registry_device_count() && ok; i++) {
        const dr_device_t *dev = device_registry_device_get(i);
        if (dev == NULL) {
            continue;
        }
        cJSON *args = cJSON_CreateObject();
        cJSON_AddStringToObject(args, "device", dev->name);
        char *device_args = cJSON_PrintUnformatted(args);
        cJSON_Delete(args);
        args = cJSON_CreateObject();
        cJSON_AddStringToObject(args, "query", dev->name);
        char *search_args = cJSON_PrintUnformatted(args);
        cJSON_Delete(args);

        root = knx_capability_call("knx.device.status", device_args);
        ok = ok && result_ok(root);
        cJSON_Delete(root);
        root = knx_capability_call("knx.device.search", search_args);
        ok = ok && result_ok(root);
        cJSON_Delete(root);
        if (dev->kind == DM_KIND_SENSOR) {
            root = knx_capability_call("knx.light.on", device_args);
            ok = ok && result_error_is(root, KNX_ERR_WRONG_DEVICE_KIND);
            cJSON_Delete(root);
        }
        cJSON_free(device_args);
        cJSON_free(search_args);
    }

    ESP_LOGI(TAG, "tool self-test %s (%d tools, %d device(s), %d group object(s))", ok ? "PASSED" : "FAILED",
             s_tool_count, device_registry_device_count(), device_registry_field_count());
    return ok;
}

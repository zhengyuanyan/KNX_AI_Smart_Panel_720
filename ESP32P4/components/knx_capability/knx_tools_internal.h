/* Shared internals of the KNX tools (knx_tool_registry.c and knx_*_tools.c). */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

#include "device_model.h"
#include "device_registry.h"
#include "knx_types.h"
#include "knx_capability.h"

/* Error codes handed back to the Agent (also the Lua `err.code`). */
#define KNX_ERR_UNKNOWN_TOOL          "unknown_tool"
#define KNX_ERR_INVALID_ARGUMENT      "invalid_argument"
#define KNX_ERR_DEVICE_NOT_FOUND      "device_not_found"
#define KNX_ERR_DEVICE_AMBIGUOUS      "device_ambiguous"
#define KNX_ERR_WRONG_DEVICE_KIND     "wrong_device_kind"
#define KNX_ERR_FIELD_NOT_AVAILABLE   "field_not_available"
#define KNX_ERR_PERMISSION_DENIED     "permission_denied"
#define KNX_ERR_KNX_WRITE_FAILED      "knx_write_failed"
#define KNX_ERR_CONFIRMATION_REQUIRED "confirmation_required"
#define KNX_ERR_TIMEOUT               "timeout"
#define KNX_ERR_INTERNAL              "internal"

typedef struct {
    bool failed;
    const char *code;
    char message[128];
} knx_tool_status_t;

typedef void (*knx_tool_fn_t)(const cJSON *args, cJSON *result, knx_tool_status_t *st);

typedef struct {
    const char *name;        /* PDF tool name, e.g. "knx.light.on" */
    const char *description; /* one line, shown by knx.tools() and the logs */
    const char *schema;      /* JSON Schema of the argument object */
    bool read_only;          /* PDF section 13: read-only and writable tools are separate */
    uint32_t timeout_ms;     /* dispatch deadline of the tool */
    knx_tool_fn_t handler;
} knx_tool_t;

/* kind masks for knx_tool_resolve_device() */
#define KNX_KIND_BIT(_k) (1u << (unsigned)(_k))
#define KNX_KIND_ANY     0xFFFFFFFFu
#define KNX_KIND_LIGHT   (KNX_KIND_BIT(DM_KIND_LIGHT) | KNX_KIND_BIT(DM_KIND_DIMMER) | KNX_KIND_BIT(DM_KIND_SOCKET))
#define KNX_KIND_CLIMATE (KNX_KIND_BIT(DM_KIND_AIR_CONDITIONER) | KNX_KIND_BIT(DM_KIND_FLOOR_HEATING))
#define KNX_KIND_CURTAIN KNX_KIND_BIT(DM_KIND_CURTAIN)
#define KNX_KIND_SCENE   KNX_KIND_BIT(DM_KIND_SCENE_PANEL)

/* knx_tool_registry.c */
void knx_tool_fail(knx_tool_status_t *st, const char *code, const char *fmt, ...);
const dr_device_t *knx_tool_resolve_device(const cJSON *args, uint32_t kind_mask, knx_tool_status_t *st);
bool knx_tool_write_field(const dr_device_t *dev, uint8_t field_type, const knx_value_t *value, cJSON *result,
                          knx_tool_status_t *st);
bool knx_tool_add_field(cJSON *obj, const dr_device_t *dev, uint8_t field_type);
void knx_tool_add_device(cJSON *obj, const dr_device_t *dev);
cJSON *knx_tool_value_json(const knx_value_t *value);
/* Parses an integer argument that the schema already validated. */
int knx_tool_int_arg(const cJSON *args, const char *name, int fallback);
double knx_tool_number_arg(const cJSON *args, const char *name, double fallback);

/* domain tables */
const knx_tool_t *knx_device_tools(size_t *count);
const knx_tool_t *knx_light_tools(size_t *count);
const knx_tool_t *knx_climate_tools(size_t *count);
const knx_tool_t *knx_curtain_tools(size_t *count);
const knx_tool_t *knx_scene_tools(size_t *count);

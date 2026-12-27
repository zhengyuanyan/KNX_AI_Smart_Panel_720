/* KNX capability for the ESP-Claw Agent (PDF sections 7, 13, 14 Phase 3).
 *
 * The Agent's tool surface of ESP-Claw is Lua modules plus Skills: the Rust
 * Agent System registers only the fixed lua_exec / lua_run / lua_jobs tools and
 * every hardware or business API lives in a Lua module
 * (claw_lua_runtime_register_module()). This component therefore
 *
 *   1. implements the KNX tools of PDF section 7 in C (knx_*_tools.c) on top of
 *      the existing device model / KNX manager,
 *   2. validates and dispatches them through one whitelist registry
 *      (knx_tool_registry.c: JSON Schema, permissions, timeout, duplicate
 *      protection, operation log),
 *   3. exposes the same tools as the Lua module "knx" so the Agent can call
 *      them from lua_exec, and
 *   4. ships the model-facing Skill package that documents that module.
 *
 * Nothing here talks to the KNX bus directly: every write goes through
 * dm_field_write()/knx_go_write() of the existing KNX manager. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "cJSON.h"
#include "claw_lua_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Builds the tool table (call after device_registry_init()). */
esp_err_t knx_capability_init(void);

/* Registers the "knx" Lua module into the ESP-Claw Lua runtime (must happen
 * before claw_lua_runtime_start()) and writes the Skill package into the
 * SYSTEM skill root of the Agent. */
esp_err_t knx_capability_register_lua(claw_lua_runtime_handle_t runtime, const char *skills_root);

/* Calls one KNX tool by its PDF name (e.g. "knx.light.on") with a JSON object
 * of arguments. Returns {"ok":true,...} or
 * {"ok":false,"error":{"code":...,"message":...}}; the caller owns the result. */
cJSON *knx_capability_call(const char *tool, const char *args_json);

int knx_capability_tool_count(void);
const char *knx_capability_tool_name(int index);
bool knx_capability_tool_is_readonly(const char *tool);
/* JSON Schema of one tool's arguments, NULL when the tool is not registered. */
const char *knx_capability_tool_schema(const char *tool);

/* Boot self-test of the tool chain (whitelist, schema validation, device
 * resolution, permissions). No KNX object is written. */
bool knx_capability_selftest(void);

#ifdef __cplusplus
}
#endif

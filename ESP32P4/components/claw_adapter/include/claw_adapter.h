/*
 * ESP-Claw adapter: the project-owned wrapper around Espressif ESP-Claw.
 *
 * This header is the PROJECT interface required by the ESP-Claw integration
 * plan (PDF section 5). It is NOT an ESP-Claw API: every function below calls
 * the official claw-cabi C ABI (claw_agent.h) and the official Agent Host C API
 * (agent_host.h) inside, following their documented lifecycle.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "claw_lua_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct claw_adapter claw_adapter_t;

typedef enum {
    CLAW_EVENT_READY,        /* agent host is up and the session is open */
    CLAW_EVENT_TEXT,         /* complete assistant output of one turn (OUTPUT_END) */
    CLAW_EVENT_TOOL_CALL,    /* a tool was dispatched (TOOL_STARTED / INPUT_REQUESTED) */
    CLAW_EVENT_TOOL_RESULT,  /* a tool returned (TOOL_RESULT / AGENT_HOST_RESPONDED) */
    CLAW_EVENT_TURN_END,     /* turn finished (TURN_ENDED / AGENT_HOST_DELETED) */
    CLAW_EVENT_ERROR,        /* error event from the agent (data.error.message) */
    CLAW_EVENT_DISCONNECTED, /* session stream closed (CLOSED) */
    CLAW_EVENT_TEXT_DELTA,   /* assistant output fragment (OUTPUT_DELTA), streaming */
} claw_event_type_t;

typedef struct {
    claw_event_type_t type;
    uint32_t session_id;
    uint32_t turn_id;
    uint32_t request_id;
    const char *text; /* owned copy, valid for the duration of the callback only */
    int error_code;
} claw_event_t;

typedef void (*claw_event_callback_t)(const claw_event_t *event, void *user_data);

/* Lifecycle: create (allocates, nothing started) -> start (Agent Host + session)
 * -> stop (drains and tears the agent down, adapter can be started again) ->
 * destroy (frees everything). All calls are made from the caller's task. */
esp_err_t claw_adapter_create(claw_adapter_t **out);
esp_err_t claw_adapter_start(claw_adapter_t *adapter);
esp_err_t claw_adapter_session_create(claw_adapter_t *adapter);
esp_err_t claw_adapter_submit(claw_adapter_t *adapter, const char *text);
esp_err_t claw_adapter_interrupt(claw_adapter_t *adapter);
esp_err_t claw_adapter_register_callback(claw_adapter_t *adapter, claw_event_callback_t callback, void *user_data);
esp_err_t claw_adapter_stop(claw_adapter_t *adapter);
void claw_adapter_destroy(claw_adapter_t *adapter);

/* Project helpers (not part of the PDF interface, used by ui_ai / diagnostics). */
uint32_t claw_adapter_session_id(const claw_adapter_t *adapter);
bool claw_adapter_is_started(const claw_adapter_t *adapter);
uint32_t claw_adapter_dropped_events(const claw_adapter_t *adapter);

/* Closes the current session and opens a fresh one (also used by the automatic
 * disconnect recovery and by the console "/new" command). */
esp_err_t claw_adapter_session_restart(claw_adapter_t *adapter);

/* --- LLM endpoint configuration (PDF section 11) ---
 * The values live in the official ESP-Claw llm_settings_t record (NVS
 * namespace "claw_llm"); the API key is never logged or returned unmasked. */
bool claw_adapter_llm_ready(const claw_adapter_t *adapter);
/* `field` is an official llm_settings field name ("llm_api_key",
 * "llm_model", "llm_base_url", "llm_backend_type", ...). */
esp_err_t claw_adapter_llm_set(claw_adapter_t *adapter, const char *field, const char *value);
/* Validates + persists the draft and links it to a running agent. `message`
 * receives the validator text when it rejects the configuration. */
esp_err_t claw_adapter_llm_apply(claw_adapter_t *adapter, const char **message);
/* Comma separated list of the fields still missing; "" when ready. */
const char *claw_adapter_llm_missing(const claw_adapter_t *adapter);
/* Masked one-line description, safe for logs. */
esp_err_t claw_adapter_llm_summary(const claw_adapter_t *adapter, char *buf, size_t size);
/* JSON of every LLM field; with `secrets` false the API key is masked. */
esp_err_t claw_adapter_llm_json(const claw_adapter_t *adapter, bool secrets, char *buf, size_t size);

/* Applies the LLM endpoint configured in ETS (General page, "AI model
 * setting") to the LLM record and links it to a running agent. Only the fields
 * the ETS parameters fill are written; an empty API key keeps the stored key.
 * Returns ESP_ERR_INVALID_STATE while the device has no ETS download. */
esp_err_t claw_adapter_llm_apply_ets(claw_adapter_t *adapter);
/* Reads one field of the official llm_settings record ("llm_base_url",
 * "llm_api_key", ...); used by the voice capability as the ASR/TTS fallback
 * endpoint while no dedicated voice endpoint is configured. */
esp_err_t claw_adapter_llm_field(const char *field, char *buf, size_t size);
/* Masked description of what the ETS LLM parameters hold, safe for logs. */
esp_err_t claw_adapter_llm_ets_summary(char *buf, size_t size);
/* Boot self-test of the ETS parameter -> LLM field mapping (no NVS write). */
bool claw_adapter_llm_ets_selftest(void);
/* True when the KNX parameters come from an ETS download. */
bool claw_adapter_ets_present(void);

/* --- capability modules (PDF section 7/8, used by knx_capability) ---
 * The Lua runtime exists right after claw_adapter_create(); native Lua modules
 * (claw_lua_runtime_register_module) have to be registered before the agent
 * starts (claw_adapter_start), exactly like the official edge_agent app. */
claw_lua_runtime_handle_t claw_adapter_lua_runtime(const claw_adapter_t *adapter);
/* SYSTEM skill root of the Agent (model-facing skill packages live here). */
const char *claw_adapter_system_skills_dir(void);
/* Model-visible skill catalog, for the console and diagnostics. */
esp_err_t claw_adapter_skills_catalog(char *buf, size_t size);

#ifdef __cplusplus
}
#endif

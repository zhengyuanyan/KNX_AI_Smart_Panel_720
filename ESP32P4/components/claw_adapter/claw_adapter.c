/*
 * ESP-Claw adapter lifecycle (PDF sections 3, 5, 6).
 *
 * Wraps the official ESP-Claw stack:
 *   - claw_lua_runtime_*  (components/runtime/claw_lua_runtime)
 *   - claw_hw_registry_*  (components/foundation/claw_hw_registry)
 *   - agent_host_*        (components/runtime/agent_host, Agent Host C API)
 *   - claw_agent_*        (agent-framework/crates/claw-cabi, C ABI)
 * Nothing here re-implements ESP-Claw: the call order is the one the official
 * application/edge_agent (app_runtime.c) uses.
 */
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "claw_adapter_internal.h"

static const char *TAG = "claw_adapter";

/* Tight Agent Host limits for the panel: one chat at a time, bounded output.
 * See docs/esp_claw/02_resource_budget.md (values marked "to be calibrated"). */
#define CLAW_ADAPTER_MAX_SESSIONS      2
#define CLAW_ADAPTER_MAX_STREAMS       2
#define CLAW_ADAPTER_MAX_PENDING_INPUT 4
#define CLAW_ADAPTER_MAX_OUTPUT_BYTES  (8 * 1024)
#define CLAW_ADAPTER_STOP_TIMEOUT_MS   5000
/* PDF section 12: degrade when PSRAM is not usable, keep KNX and the base UI. */
#define CLAW_ADAPTER_PSRAM_MIN         (1024 * 1024)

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
            ESP_LOGW(TAG, "mkdir %s: errno %d", tmp, errno);
        }
        *p = '/';
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        ESP_LOGE(TAG, "mkdir %s failed: errno %d", tmp, errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* The Agent calls this when a detached tool needs the reply route of a turn.
 * agent_host owns the routing table, so this is a straight delegation, exactly
 * like the official edge_agent app (app_runtime.c: resolve_tool_route). */
static esp_err_t adapter_resolve_tool_route(void *ctx, uint32_t session_id, uint32_t turn_id,
                                            claw_agent_tool_route_cb_t callback, void *callback_ctx)
{
    return agent_host_resolve_route((agent_host_handle_t)ctx, session_id, turn_id, callback, callback_ctx);
}

esp_err_t claw_adapter_create(claw_adapter_t **out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;

    size_t psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    if (psram < CLAW_ADAPTER_PSRAM_MIN) {
        ESP_LOGW(TAG, "only %u bytes PSRAM free: AI stays disabled, KNX and UI keep working", (unsigned)psram);
        return ESP_ERR_NO_MEM;
    }

    claw_adapter_t *adapter = heap_caps_calloc(1, sizeof(*adapter), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (adapter == NULL) {
        ESP_LOGE(TAG, "out of PSRAM for the adapter");
        return ESP_ERR_NO_MEM;
    }

    static const char *const dirs[] = {
        CLAW_ADAPTER_ROOT, CLAW_ADAPTER_SYSTEM_DIR, CLAW_ADAPTER_SYS_SKILLS, CLAW_ADAPTER_DATA_DIR,
        CLAW_ADAPTER_SKILLS_DIR, CLAW_ADAPTER_RESULTS_DIR, CLAW_ADAPTER_TMP_DIR, CLAW_ADAPTER_AGENT_DIR,
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        if (mkdir_p(dirs[i]) != ESP_OK) {
            ESP_LOGW(TAG, "storage %s not usable: AI payloads will not persist", dirs[i]);
            break;
        }
    }

    esp_err_t err = claw_hw_registry_create(&adapter->hw_registry);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "claw_hw_registry_create failed: %s", esp_err_to_name(err));
        goto fail;
    }

    claw_lua_runtime_config_t lua_cfg = CLAW_LUA_RUNTIME_DEFAULT_CONFIG();
    lua_cfg.system_root = CLAW_ADAPTER_SYSTEM_DIR;
    lua_cfg.data_root = CLAW_ADAPTER_DATA_DIR;
    lua_cfg.temp_root = CLAW_ADAPTER_TMP_DIR;
    lua_cfg.results_dir = CLAW_ADAPTER_RESULTS_DIR;
    lua_cfg.command_module = NULL;
    lua_cfg.hw_registry = adapter->hw_registry;
    err = claw_lua_runtime_create(&lua_cfg, &adapter->lua);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "claw_lua_runtime_create failed: %s", esp_err_to_name(err));
        goto fail;
    }

    err = claw_event_init(adapter);
    if (err != ESP_OK) {
        goto fail;
    }

    ESP_LOGI(TAG, "adapter created (persistence %s, PSRAM %u B free)", CLAW_ADAPTER_AGENT_DIR, (unsigned)psram);
    *out = adapter;
    return ESP_OK;

fail:
    claw_adapter_destroy(adapter);
    return err;
}

esp_err_t claw_adapter_session_create(claw_adapter_t *adapter)
{
    if (adapter == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (adapter->host == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (adapter->session_id != 0) {
        /* replace the current session (close + delete, then a fresh one) */
        claw_session_close(adapter, adapter->session_id);
        claw_session_delete(adapter, adapter->session_id);
        adapter->session_id = 0;
    }
    /* agent_host_session_delete() is asynchronous: the stream slot is released
     * when the host worker has seen the deletion (AGENT_HOST_DELETED), so a
     * replacing session may briefly get ESP_ERR_NO_MEM. Retry a little. */
    esp_err_t err = ESP_FAIL;
    uint32_t id = 0;
    for (int i = 0; i < CLAW_ADAPTER_SESSION_RETRIES; i++) {
        err = claw_session_open(adapter, &id);
        if (err == ESP_OK) {
            break;
        }
        if (err != ESP_ERR_NO_MEM && err != ESP_ERR_INVALID_STATE) {
            return err;
        }
        vTaskDelay(pdMS_TO_TICKS(CLAW_ADAPTER_SESSION_RETRY_MS));
    }
    if (err != ESP_OK) {
        return err;
    }
    adapter->session_id = id;
    return ESP_OK;
}

esp_err_t claw_adapter_start(claw_adapter_t *adapter)
{
    if (adapter == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (adapter->started) {
        return ESP_OK;
    }
    esp_err_t err;

    /* 1. Lua runtime: must be running before the Agent uses it. */
    if (adapter->lua != NULL && !adapter->lua_started) {
        err = claw_lua_runtime_start(adapter->lua);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "claw_lua_runtime_start failed: %s", esp_err_to_name(err));
            return err;
        }
        adapter->lua_started = true;
    }

    /* 2. Agent Host (event polling worker; our sink only copies events). */
    if (adapter->host == NULL) {
        agent_host_config_t host_cfg = AGENT_HOST_DEFAULT_CONFIG();
        host_cfg.max_sessions = CLAW_ADAPTER_MAX_SESSIONS;
        host_cfg.max_streams = CLAW_ADAPTER_MAX_STREAMS;
        host_cfg.max_pending_inputs = CLAW_ADAPTER_MAX_PENDING_INPUT;
        host_cfg.max_output_bytes = CLAW_ADAPTER_MAX_OUTPUT_BYTES;
        host_cfg.on_event = claw_event_on_host_event;
        host_cfg.user_ctx = adapter;
        host_cfg.emit_output_deltas = false;
        err = agent_host_create(&host_cfg, &adapter->host);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "agent_host_create failed: %s", esp_err_to_name(err));
            adapter->host = NULL;
            return err;
        }
    }

    /* 3. Agent system (claw-cabi). Unbound until Phase 2 links an LLM API. */
    if (!adapter->agent_inited) {
        claw_agent_config_t agent_cfg = {0};
        agent_cfg.persistence_dir = CLAW_ADAPTER_AGENT_DIR;
        agent_cfg.skills_root_dir = CLAW_ADAPTER_SKILLS_DIR;
        agent_cfg.system_skills_root_dir = CLAW_ADAPTER_SYS_SKILLS;
        agent_cfg.data_root_dir = CLAW_ADAPTER_DATA_DIR;
        agent_cfg.lua_runtime = adapter->lua;
        agent_cfg.resolve_tool_route = adapter_resolve_tool_route;
        agent_cfg.tool_route_ctx = adapter->host;
        agent_cfg.lua_exec_yield_ms = 0;
        err = claw_agent_init(&agent_cfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "claw_agent_init failed: %s", esp_err_to_name(err));
            return err;
        }
        adapter->agent_inited = true;
    }
    err = claw_agent_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "claw_agent_start failed: %s", esp_err_to_name(err));
        return err;
    }

    /* 4. Session (create + open) so the host starts polling its stream. */
    err = claw_adapter_session_create(adapter);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "session creation failed: %s", esp_err_to_name(err));
        claw_adapter_stop(adapter);
        return err;
    }

    adapter->started = true;
    ESP_LOGI(TAG, "agent started (ESP-Claw, session %u, LLM unbound)", (unsigned)adapter->session_id);
    claw_event_post(adapter, CLAW_EVENT_READY, adapter->session_id, 0, 0, "agent ready", 0);
    return ESP_OK;
}

esp_err_t claw_adapter_submit(claw_adapter_t *adapter, const char *text)
{
    if (adapter == NULL || text == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!adapter->started || adapter->session_id == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    return claw_session_submit(adapter, adapter->session_id, text);
}

esp_err_t claw_adapter_interrupt(claw_adapter_t *adapter)
{
    if (adapter == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!adapter->started || adapter->session_id == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    return claw_session_interrupt(adapter, adapter->session_id);
}

esp_err_t claw_adapter_register_callback(claw_adapter_t *adapter, claw_event_callback_t callback, void *user_data)
{
    if (adapter == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    adapter->callback = callback;
    adapter->callback_ctx = user_data;
    return ESP_OK;
}

esp_err_t claw_adapter_stop(claw_adapter_t *adapter)
{
    if (adapter == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!adapter->started && adapter->host == NULL && !adapter->agent_inited && !adapter->lua_started) {
        return ESP_OK;
    }

    /* Official teardown order (application/edge_agent/main/app_runtime.c):
     * session close/delete -> agent_host_stop -> claw_agent_stop/deinit ->
     * claw_lua_runtime_stop. */
    if (adapter->session_id != 0 && adapter->host != NULL) {
        claw_session_close(adapter, adapter->session_id);
        claw_session_delete(adapter, adapter->session_id);
        adapter->session_id = 0;
    }
    if (adapter->host != NULL) {
        esp_err_t err = agent_host_stop(adapter->host, CLAW_ADAPTER_STOP_TIMEOUT_MS);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "agent_host_stop: %s", esp_err_to_name(err));
        }
    }
    if (adapter->agent_inited) {
        esp_err_t err = claw_agent_stop();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "claw_agent_stop: %s", esp_err_to_name(err));
        }
        err = claw_agent_deinit();
        adapter->agent_inited = false; /* the C ABI releases state even when deinit reports an error */
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "claw_agent_deinit: %s", esp_err_to_name(err));
        }
    }
    /* A stopped host stays in its "stopping" state: session APIs refuse to work
     * until a fresh host is created, so delete it here and let start() build the
     * next one (the official app deletes the host at the very end for the same
     * reason). */
    if (adapter->host != NULL) {
        esp_err_t err = agent_host_delete(adapter->host);
        adapter->host = NULL;
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "agent_host_delete: %s", esp_err_to_name(err));
        }
    }
    if (adapter->lua_started && adapter->lua != NULL) {
        esp_err_t err = claw_lua_runtime_stop(adapter->lua, CLAW_ADAPTER_STOP_TIMEOUT_MS);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "claw_lua_runtime_stop: %s", esp_err_to_name(err));
        }
        adapter->lua_started = false;
    }
    adapter->started = false;
    ESP_LOGI(TAG, "agent stopped");
    return ESP_OK;
}

void claw_adapter_destroy(claw_adapter_t *adapter)
{
    if (adapter == NULL) {
        return;
    }
    claw_adapter_stop(adapter);
    claw_event_deinit(adapter);
    if (adapter->host != NULL) {
        esp_err_t err = agent_host_delete(adapter->host);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "agent_host_delete: %s", esp_err_to_name(err));
        }
        adapter->host = NULL;
    }
    if (adapter->lua != NULL) {
        esp_err_t err = claw_lua_runtime_delete(adapter->lua);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "claw_lua_runtime_delete: %s", esp_err_to_name(err));
        }
        adapter->lua = NULL;
    }
    if (adapter->hw_registry != NULL) {
        claw_hw_registry_delete(adapter->hw_registry);
        adapter->hw_registry = NULL;
    }
    heap_caps_free(adapter);
}

uint32_t claw_adapter_session_id(const claw_adapter_t *adapter)
{
    return adapter != NULL ? adapter->session_id : 0;
}

bool claw_adapter_is_started(const claw_adapter_t *adapter)
{
    return adapter != NULL && adapter->started;
}

uint32_t claw_adapter_dropped_events(const claw_adapter_t *adapter)
{
    return adapter != NULL ? adapter->evt_dropped : 0;
}

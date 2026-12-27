/*
 * Session helpers of the ESP-Claw adapter: thin wrappers over the official
 * Agent Host session API (agent_host.h), always with the adapter's trusted
 * execution context (a native service, unrestricted session visibility).
 */
#include <stddef.h>

#include "esp_log.h"

#include "claw_adapter_internal.h"

static const char *TAG = "claw_session";

esp_err_t claw_session_open(claw_adapter_t *adapter, uint32_t *out_id)
{
    if (adapter == NULL || adapter->host == NULL || out_id == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const claw_execution_context_t ctx = claw_adapter_context();
    uint32_t id = 0;
    /* Ephemeral for now: nothing is written to LittleFS until the persistence
     * path is validated (Phase 2 switches to PERSISTENT if wanted). */
    esp_err_t err = agent_host_session_create(adapter->host, &ctx, CLAW_AGENT_SESSION_PERSISTENCE_EPHEMERAL, &id);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "agent_host_session_create failed: %s", esp_err_to_name(err));
        return err;
    }
    err = agent_host_session_open(adapter->host, &ctx, id);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "agent_host_session_open(%u) failed: %s", (unsigned)id, esp_err_to_name(err));
        agent_host_session_delete(adapter->host, &ctx, id);
        return err;
    }
    ESP_LOGI(TAG, "session %u created and open", (unsigned)id);
    *out_id = id;
    return ESP_OK;
}

esp_err_t claw_session_close(claw_adapter_t *adapter, uint32_t id)
{
    if (adapter == NULL || adapter->host == NULL || id == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const claw_execution_context_t ctx = claw_adapter_context();
    return agent_host_session_close(adapter->host, &ctx, id);
}

esp_err_t claw_session_delete(claw_adapter_t *adapter, uint32_t id)
{
    if (adapter == NULL || adapter->host == NULL || id == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const claw_execution_context_t ctx = claw_adapter_context();
    return agent_host_session_delete(adapter->host, &ctx, id);
}

esp_err_t claw_session_submit(claw_adapter_t *adapter, uint32_t id, const char *text)
{
    if (adapter == NULL || adapter->host == NULL || id == 0 || text == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const claw_execution_context_t ctx = claw_adapter_context();
    return agent_host_session_submit(adapter->host, &ctx, id, text);
}

esp_err_t claw_session_interrupt(claw_adapter_t *adapter, uint32_t id)
{
    if (adapter == NULL || adapter->host == NULL || id == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const claw_execution_context_t ctx = claw_adapter_context();
    return agent_host_session_interrupt(adapter->host, &ctx, id);
}

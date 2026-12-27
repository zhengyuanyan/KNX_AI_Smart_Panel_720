/* Internals shared by claw_adapter.c / claw_session.c / claw_event.c. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "agent_host.h"
#include "claw_agent.h"
#include "claw_execution_context.h"
#include "claw_hw_registry.h"
#include "claw_lua_runtime.h"

#include "claw_adapter.h"

/* Everything ESP-Claw keeps on disk lives under the internal LittleFS volume
 * (sys_storage mounts it at /littlefs). Created by claw_adapter_create(). */
#define CLAW_ADAPTER_ROOT        "/littlefs/claw"
#define CLAW_ADAPTER_SYSTEM_DIR  CLAW_ADAPTER_ROOT "/system"
#define CLAW_ADAPTER_SYS_SKILLS  CLAW_ADAPTER_SYSTEM_DIR "/skills"
#define CLAW_ADAPTER_DATA_DIR    CLAW_ADAPTER_ROOT "/data"
#define CLAW_ADAPTER_SKILLS_DIR  CLAW_ADAPTER_DATA_DIR "/skills"
#define CLAW_ADAPTER_RESULTS_DIR CLAW_ADAPTER_DATA_DIR "/results"
#define CLAW_ADAPTER_TMP_DIR     CLAW_ADAPTER_ROOT "/tmp"
#define CLAW_ADAPTER_AGENT_DIR   CLAW_ADAPTER_ROOT "/agent"

/* Event queue between the Agent Host callback (must stay short, borrowed
 * strings) and the adapter task that runs the user callback. */
#define CLAW_ADAPTER_EVT_QUEUE_LEN 16
#define CLAW_ADAPTER_TEXT_MAX      512 /* longer texts are truncated (byte-wise, UTF-8 safe enough) */
#define CLAW_ADAPTER_EVT_TASK_STACK 6144
#define CLAW_ADAPTER_EVT_TASK_PRIO 4

/* A session delete is asynchronous in agent_host (AGENT_HOST_DELETED arrives
 * later), so a replacing session may hit a momentarily busy stream slot.
 * session_create() retries this many times, 20 ms apart. */
#define CLAW_ADAPTER_SESSION_RETRIES 50
#define CLAW_ADAPTER_SESSION_RETRY_MS 20

typedef struct {
    claw_event_t event;
    char text[CLAW_ADAPTER_TEXT_MAX];
} claw_evt_item_t;

struct claw_adapter {
    claw_hw_registry_handle_t hw_registry;
    claw_lua_runtime_handle_t lua;
    agent_host_handle_t host;
    bool lua_started;
    bool agent_inited;
    bool started;
    uint32_t session_id; /* current open session, 0 = none */
    bool llm_linked;     /* an LLM endpoint is linked to the running agent */

    claw_event_callback_t callback;
    void *callback_ctx;

    QueueHandle_t evt_queue;
    TaskHandle_t evt_task;
    volatile bool evt_task_run;
    volatile uint32_t evt_dropped;

    SemaphoreHandle_t session_lock; /* serializes session open/close against restart + recovery */
    TaskHandle_t recover_task;      /* internal-RAM task: recreates a lost session */
    volatile bool recover_task_run;
};

/* The trusted execution context this adapter submits with: a native service
 * (unrestricted session visibility), approval policy DENY until Phase 3 wires
 * the confirmation UI. */
static inline claw_execution_context_t claw_adapter_context(void)
{
    claw_execution_context_t ctx = {0};
    ctx.source = CLAW_EXECUTION_SERVICE;
    ctx.approval_policy = CLAW_APPROVAL_DENY;
    ctx.principal = "panel";
    return ctx;
}

/* claw_event.c */
esp_err_t claw_event_init(claw_adapter_t *adapter);
void claw_event_deinit(claw_adapter_t *adapter);
esp_err_t claw_event_post(claw_adapter_t *adapter, claw_event_type_t type, uint32_t session_id, uint32_t turn_id,
                          uint32_t request_id, const char *text, int error_code);
/* Agent Host event sink -> adapter events (runs inside the agent host worker). */
esp_err_t claw_event_on_host_event(const agent_host_event_t *event, void *user_ctx);

/* claw_session.c */
esp_err_t claw_session_open(claw_adapter_t *adapter, uint32_t *out_id);
esp_err_t claw_session_close(claw_adapter_t *adapter, uint32_t id);
esp_err_t claw_session_delete(claw_adapter_t *adapter, uint32_t id);
esp_err_t claw_session_submit(claw_adapter_t *adapter, uint32_t id, const char *text);
esp_err_t claw_session_interrupt(claw_adapter_t *adapter, uint32_t id);

/* claw_adapter.c: asks the recovery task to rebuild the session (called from
 * the agent host event sink when a stream closes). */
void claw_adapter_request_recovery(claw_adapter_t *adapter);

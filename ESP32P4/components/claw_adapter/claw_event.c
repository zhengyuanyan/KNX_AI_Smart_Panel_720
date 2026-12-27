/*
 * Event path of the ESP-Claw adapter (PDF section 6).
 *
 * The official Agent Host delivers events synchronously from its stream worker
 * with BORROWED strings (agent_host.h: "Borrowed event view ... complete
 * aggregated output text at OUTPUT_END"). This file copies what the UI needs
 * into a fixed-size queue item, and a separate adapter task runs the user
 * callback, so:
 *   - the host callback stays bounded and never touches LVGL,
 *   - no short-lived pointer is handed to the UI (PDF section 6),
 *   - the callback can freely call back into the adapter (the observer rule of
 *     agent_host.h is respected: our copy happens in on_event, not in an
 *     observer).
 */
#include <string.h>

#include "esp_log.h"
#include "freertos/idf_additions.h"

#include "claw_adapter_internal.h"

static const char *TAG = "claw_event";

/* Copies `src` into `dst` (NUL terminated), truncating on a UTF-8 boundary. */
static void copy_text_utf8(char *dst, size_t dst_size, const char *src)
{
    if (dst_size == 0) {
        return;
    }
    dst[0] = '\0';
    if (src == NULL) {
        return;
    }
    size_t len = strlen(src);
    if (len >= dst_size) {
        len = dst_size - 1;
        /* never cut a multi-byte sequence in half */
        while (len > 0 && ((unsigned char)src[len] & 0xC0) == 0x80) {
            len--;
        }
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void evt_task(void *arg)
{
    claw_adapter_t *adapter = arg;
    claw_evt_item_t item;
    while (adapter->evt_task_run) {
        if (xQueueReceive(adapter->evt_queue, &item, pdMS_TO_TICKS(200)) != pdTRUE) {
            continue;
        }
        item.event.text = (item.text[0] != '\0') ? item.text : NULL;
        claw_event_callback_t cb = adapter->callback;
        if (cb != NULL) {
            cb(&item.event, adapter->callback_ctx);
        }
    }
    vTaskDelete(NULL);
}

esp_err_t claw_event_init(claw_adapter_t *adapter)
{
    adapter->evt_queue = xQueueCreateWithCaps(CLAW_ADAPTER_EVT_QUEUE_LEN, sizeof(claw_evt_item_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (adapter->evt_queue == NULL) {
        ESP_LOGE(TAG, "event queue allocation failed");
        return ESP_ERR_NO_MEM;
    }
    adapter->evt_task_run = true;
    if (xTaskCreateWithCaps(evt_task, "claw_evt", CLAW_ADAPTER_EVT_TASK_STACK, adapter, CLAW_ADAPTER_EVT_TASK_PRIO,
                            &adapter->evt_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "event task creation failed");
        adapter->evt_task_run = false;
        adapter->evt_task = NULL;
        vQueueDeleteWithCaps(adapter->evt_queue);
        adapter->evt_queue = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void claw_event_deinit(claw_adapter_t *adapter)
{
    adapter->evt_task_run = false;
    /* the task leaves on its next 200 ms timeout */
    for (int i = 0; i < 30 && adapter->evt_task != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (adapter->evt_queue != NULL) {
        vQueueDeleteWithCaps(adapter->evt_queue);
        adapter->evt_queue = NULL;
    }
}

esp_err_t claw_event_post(claw_adapter_t *adapter, claw_event_type_t type, uint32_t session_id, uint32_t turn_id,
                          uint32_t request_id, const char *text, int error_code)
{
    if (adapter->evt_queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    claw_evt_item_t item;
    memset(&item, 0, sizeof(item));
    item.event.type = type;
    item.event.session_id = session_id;
    item.event.turn_id = turn_id;
    item.event.request_id = request_id;
    item.event.error_code = error_code;
    copy_text_utf8(item.text, sizeof(item.text), text);
    /* Never block the agent host worker: drop and count when the UI is behind. */
    if (xQueueSend(adapter->evt_queue, &item, 0) != pdTRUE) {
        adapter->evt_dropped++;
        ESP_LOGW(TAG, "event queue full, dropped type %d", (int)type);
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

/* Maps one official host event onto the project event (PDF section 6:
 * AGENT_HOST_STREAM / AGENT_HOST_RESPONDED / AGENT_HOST_DELETED, OUTPUT_END,
 * session id, turn id, request id, tool calling, success/failure/cancel). */
esp_err_t claw_event_on_host_event(const agent_host_event_t *event, void *user_ctx)
{
    claw_adapter_t *adapter = user_ctx;
    if (event == NULL || adapter == NULL) {
        return ESP_OK;
    }
    const uint32_t sid = event->session_id;
    const uint32_t tid = event->turn_id;
    const uint32_t rid = event->request_id;

    switch (event->kind) {
    case AGENT_HOST_RESPONDED:
        /* a pending input request was answered by the host */
        return claw_event_post(adapter, CLAW_EVENT_TOOL_RESULT, sid, tid, rid, event->text, 0);

    case AGENT_HOST_DELETED:
        return claw_event_post(adapter, CLAW_EVENT_TURN_END, sid, 0, 0, NULL, 0);

    case AGENT_HOST_STREAM: {
        const claw_agent_event_t *ev = event->event;
        if (ev == NULL) {
            return ESP_OK;
        }
        switch (ev->kind) {
        case CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA:
            /* streaming fragment (emit_output_deltas is on): payload in data.text_delta */
            return claw_event_post(adapter, CLAW_EVENT_TEXT_DELTA, sid, tid, rid, ev->data.text_delta.text, 0);

        case CLAW_AGENT_EVENT_KIND_OUTPUT_END:
            /* event->text = complete aggregated assistant output of the turn */
            return claw_event_post(adapter, CLAW_EVENT_TEXT, sid, tid, rid, event->text, 0);

        case CLAW_AGENT_EVENT_KIND_TOOL_STARTED:
            return claw_event_post(adapter, CLAW_EVENT_TOOL_CALL, sid, tid, rid,
                                   ev->data.tool_call.name != NULL ? ev->data.tool_call.name : "", 0);

        case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED:
            /* the PDF event set has no separate approval type; carry the request id so a
             * later phase can answer it with claw_adapter / agent_host_session_respond() */
            return claw_event_post(adapter, CLAW_EVENT_TOOL_CALL, sid, tid,
                                   ev->data.input_requested.request_id != 0 ? ev->data.input_requested.request_id : rid,
                                   ev->data.input_requested.reason != NULL ? ev->data.input_requested.reason
                                                                            : "approval requested",
                                   0);

        case CLAW_AGENT_EVENT_KIND_TOOL_RESULT:
            return claw_event_post(adapter, CLAW_EVENT_TOOL_RESULT, sid, tid, rid,
                                   ev->data.tool_result.summary != NULL ? ev->data.tool_result.summary : "",
                                   ev->data.tool_result.ok ? 0 : -1);

        case CLAW_AGENT_EVENT_KIND_TURN_ENDED:
            return claw_event_post(adapter, CLAW_EVENT_TURN_END, sid,
                                   ev->data.turn_ended.turn_id != 0 ? ev->data.turn_ended.turn_id : tid, 0, NULL, 0);

        case CLAW_AGENT_EVENT_KIND_ERROR:
            return claw_event_post(adapter, CLAW_EVENT_ERROR, sid, tid, rid,
                                   ev->data.error.message != NULL ? ev->data.error.message : "agent error", -1);

        case CLAW_AGENT_EVENT_KIND_CLOSED: {
            /* terminal for this stream (error recovery, PDF section 11): report
             * it and let the recovery task rebuild the session. */
            claw_adapter_request_recovery(adapter);
            return claw_event_post(adapter, CLAW_EVENT_DISCONNECTED, sid, tid, 0, NULL, 0);
        }

        default:
            /* TURN_STARTED / ITERATION_* / deltas / USAGE / CANCELLED / INTERRUPTED ...
             * either have no adapter event or are covered by TURN_ENDED */
            return ESP_OK;
        }
    }

    default:
        return ESP_OK;
    }
}

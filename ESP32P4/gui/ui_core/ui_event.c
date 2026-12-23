#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "ui_event.h"

static const char *TAG = "ui_event";

typedef struct {
    bool used;
    ui_event_type_t type;
    ui_event_handler_t handler;
    void *user_data;
} ui_event_sub_t;

static QueueHandle_t s_queue;
static ui_event_sub_t s_subs[UI_EVENT_MAX_SUBSCRIBERS];
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_dropped;

esp_err_t ui_event_init(void)
{
    if (s_queue != NULL) {
        return ESP_OK;
    }
    s_queue = xQueueCreate(UI_EVENT_QUEUE_LENGTH, sizeof(ui_event_t));
    if (s_queue == NULL) {
        ESP_LOGE(TAG, "create event queue failed");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "event queue ready (length=%u)", (unsigned)UI_EVENT_QUEUE_LENGTH);
    return ESP_OK;
}

esp_err_t ui_event_subscribe(ui_event_type_t type, ui_event_handler_t handler, void *user_data)
{
    if (handler == NULL || type == UI_EVENT_NONE) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_ERR_NO_MEM;
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; i < UI_EVENT_MAX_SUBSCRIBERS; i++) {
        if (!s_subs[i].used) {
            s_subs[i].used = true;
            s_subs[i].type = type;
            s_subs[i].handler = handler;
            s_subs[i].user_data = user_data;
            err = ESP_OK;
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "subscriber table full, cannot subscribe type=%d", (int)type);
    }
    return err;
}

esp_err_t ui_event_unsubscribe(ui_event_type_t type, ui_event_handler_t handler, void *user_data)
{
    if (handler == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_ERR_NOT_FOUND;
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; i < UI_EVENT_MAX_SUBSCRIBERS; i++) {
        if (s_subs[i].used && s_subs[i].type == type && s_subs[i].handler == handler &&
            s_subs[i].user_data == user_data) {
            memset(&s_subs[i], 0, sizeof(s_subs[i]));
            err = ESP_OK;
            break;
        }
    }
    portEXIT_CRITICAL(&s_lock);
    return err;
}

esp_err_t ui_event_post(const ui_event_t *evt)
{
    if (evt == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xQueueSend(s_queue, evt, 0) != pdTRUE) {
        portENTER_CRITICAL(&s_lock);
        uint32_t dropped = ++s_dropped;
        portEXIT_CRITICAL(&s_lock);
        if ((dropped % 32U) == 1U) {
            ESP_LOGW(TAG, "event queue full, dropped type=%d (total dropped=%u)",
                     (int)evt->type, (unsigned)dropped);
        }
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

void ui_event_dispatch(void)
{
    if (s_queue == NULL) {
        return;
    }
    ui_event_t evt;
    while (xQueueReceive(s_queue, &evt, 0) == pdTRUE) {
        ui_event_sub_t snapshot[UI_EVENT_MAX_SUBSCRIBERS];
        int count = 0;
        portENTER_CRITICAL(&s_lock);
        for (int i = 0; i < UI_EVENT_MAX_SUBSCRIBERS; i++) {
            if (s_subs[i].used && s_subs[i].type == evt.type) {
                snapshot[count++] = s_subs[i];
            }
        }
        portEXIT_CRITICAL(&s_lock);
        for (int i = 0; i < count; i++) {
            snapshot[i].handler(&evt, snapshot[i].user_data);
        }
    }
}

uint32_t ui_event_dropped_count(void)
{
    uint32_t dropped;
    portENTER_CRITICAL(&s_lock);
    dropped = s_dropped;
    portEXIT_CRITICAL(&s_lock);
    return dropped;
}

/* Serial chat console for the ESP-Claw agent (Phase 2 acceptance: "通过串口或 UI
 * 可以完成一次完整中文对话").
 *
 * It is the text front end used until the LVGL page of Phase 5 exists: UTF-8
 * lines typed on the USB serial console are submitted to the agent, and the
 * agent events are rendered back on the same console (streamed assistant text,
 * tool calls, errors). It only talks to claw_adapter.h - it never touches the
 * ESP-Claw API or LVGL.
 */
#pragma once

#include "claw_adapter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Starts the console task (USB serial stdin/stdout). Safe to call once. */
esp_err_t claw_console_start(claw_adapter_t *adapter);

/* Renders one adapter event on the console (called from the adapter callback,
 * i.e. from the claw_evt task; safe before claw_console_start()). */
void claw_console_on_event(const claw_event_t *event);

#ifdef __cplusplus
}
#endif

/*
 * Panel log (面板日志).
 *
 * Every log line of the firmware goes through one hook:
 *   - 串口日志 (serial log)   -> the USB serial console, on by default. Switching
 *                                it off silences the console completely, which
 *                                is what a production unit wants.
 *   - 本地日志 (local log)    -> a ring buffer in PSRAM; a task appends it to
 *                                /sdcard/log/panel_N.log while the switch is on
 *                                and an SD card is mounted. The folder is
 *                                created on demand.
 *
 * Both switches live in the settings sheet and are kept in NVS (namespace
 * "panel", keys "log_uart" / "log_sd"); the NVS write runs in a tiny internal
 * RAM task because a flash write disables the cache (and with it PSRAM).
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PANEL_LOG_DIR "/sdcard/log"

/* Installs the log hook and starts the writer task. */
esp_err_t panel_log_init(void);

void panel_log_set_local(bool on);
bool panel_log_local(void);

void panel_log_set_uart(bool on);
bool panel_log_uart(void);

#ifdef __cplusplus
}
#endif

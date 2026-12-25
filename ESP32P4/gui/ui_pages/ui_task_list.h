#pragma once

/* Task stack view of the settings sheet (设置 -> 系统信息 -> 任务栈).
 *
 * A modal on the top layer that lists every task of the system with its
 * details: state, priority, core, stack size, stack high-water mark (smallest
 * free stack ever seen), whether the stack lives in PSRAM or in internal RAM
 * and the CPU share from the FreeRTOS run time statistics. The list refreshes
 * itself once per second while it is open. */

#include <stddef.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

void ui_task_list_open(void);
void ui_task_list_close(void);
bool ui_task_list_is_open(void);

/* Measures the stack size of every task once and caches it (the heap lookup
 * walks the whole heap, so it must not run inside a per-second refresh).
 * Call it once while the UI is idle, e.g. right after the pages were built. */
void ui_task_list_prewarm(void);

/* One line summary for the settings row of the system information, e.g.
 * "14 个任务 · 内部 RAM 18 KB · 剩余 300 KB". */
void ui_task_list_summary(char *buf, size_t len);

#ifdef __cplusplus
}
#endif

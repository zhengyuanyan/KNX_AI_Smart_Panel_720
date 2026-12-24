/* Task stack view of the settings sheet, see ui_task_list.h.
 *
 * Layout of the modal (built on lv_layer_top(), like the network dialogs):
 *
 *   +------------------------------------------------+
 *   | 任务栈                                          |
 *   | 21 个任务 · 栈合计 96 KB（PSRAM 72 / 内部 24）    |
 *   | +--------------------------------------------+ |
 *   | | lvgl                               运行 12% | |
 *   | | 32 KB PSRAM · 已用 24 KB · 峰值余量 8 KB      | |
 *   | |     优先级 5 · Core 1                      | |
 *   | +--------------------------------------------+ |
 *   | | bt_audio ...                               | |
 *   | +--------------------------------------------+ |
 *   |                                      [关闭]    |
 *   +------------------------------------------------+
 *
 * The FreeRTOS run time statistics (CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS)
 * and the core id in TaskStatus_t (CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID)
 * supply the CPU share and the core column; the stack size of a task is the
 * size of the heap block of its stack (pxStackBase, which is where FreeRTOS
 * allocated the stack) and its "high water mark" is the smallest free stack
 * ever measured. */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_pages_common.h"
#include "ui_task_list.h"

#define TL_MAX_TASKS  40
#define TL_ROW_HEIGHT 86
#define TL_REFRESH_MS 1000

typedef struct {
    char name[configMAX_TASK_NAME_LEN + 2];
    const char *state;
    uint32_t prio;
    int32_t core; /* -1 = not pinned */
    uint32_t stack;      /* bytes */
    uint32_t free_min;   /* stack high water mark, bytes */
    bool in_psram;
    uint32_t permille;   /* CPU share, 0..1000 */
} tl_task_t;

typedef struct {
    lv_obj_t *dlg;
    lv_obj_t *summary;
    lv_obj_t *list;
    lv_timer_t *tick;
    int count;
    lv_obj_t *detail[TL_MAX_TASKS];
    lv_obj_t *cpu[TL_MAX_TASKS];
    char names[TL_MAX_TASKS][configMAX_TASK_NAME_LEN + 2];
} tl_ctx_t;

static tl_ctx_t *s_ctx; /* PSRAM: only alive while the dialog is open */
static tl_task_t *s_rows; /* PSRAM */
static TaskStatus_t *s_status; /* PSRAM */

static const char *state_text(eTaskState state)
{
    switch (state) {
    case eRunning:
        return "运行";
    case eReady:
        return "就绪";
    case eBlocked:
        return "阻塞";
    case eSuspended:
        return "挂起";
    case eDeleted:
        return "已删除";
    default:
        return "--";
    }
}

/* Reads all tasks of the system into s_rows (biggest stack first) and returns
 * their number. */
static int collect(void)
{
    if (s_rows == NULL) {
        s_rows = heap_caps_calloc(TL_MAX_TASKS, sizeof(tl_task_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_status == NULL) {
        s_status = heap_caps_calloc(TL_MAX_TASKS, sizeof(TaskStatus_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_status == NULL || s_rows == NULL) {
        return 0;
    }
    configRUN_TIME_COUNTER_TYPE total = 0;
    UBaseType_t n = uxTaskGetSystemState(s_status, TL_MAX_TASKS, &total);
    if (total == 0) {
        total = 1;
    }
    int count = 0;
    for (UBaseType_t i = 0; i < n && count < TL_MAX_TASKS; i++) {
        const TaskStatus_t *st = &s_status[i];
        tl_task_t *t = &s_rows[count];
        memset(t, 0, sizeof(*t));
        snprintf(t->name, sizeof(t->name), "%s", st->pcTaskName);
        t->state = state_text(st->eCurrentState);
        t->prio = (uint32_t)st->uxCurrentPriority;
        t->core = (int32_t)st->xCoreID;
        t->free_min = (uint32_t)st->usStackHighWaterMark;
        t->in_psram = esp_ptr_external_ram(st->pxStackBase);
        /* FreeRTOS allocates the stack as its own heap block (dynamic creation
         * and xTaskCreateWithCaps alike), so the block size is the stack size. */
        t->stack = (uint32_t)heap_caps_get_containing_block_size(st->pxStackBase);
        t->permille = (uint32_t)(((uint64_t)st->ulRunTimeCounter * 1000u) / (uint64_t)total);
        count++;
    }
    /* Biggest stacks first: those are the ones worth moving to PSRAM. */
    for (int i = 1; i < count; i++) {
        tl_task_t key = s_rows[i];
        int j = i - 1;
        while (j >= 0 && s_rows[j].stack < key.stack) {
            s_rows[j + 1] = s_rows[j];
            j--;
        }
        s_rows[j + 1] = key;
    }
    return count;
}

static void detail_text(const tl_task_t *t, char *buf, size_t len)
{
    uint32_t used = t->stack > t->free_min ? t->stack - t->free_min : 0;
    char core[16];
    if (t->core < 0 || t->core == (int32_t)tskNO_AFFINITY || t->core >= configNUMBER_OF_CORES) {
        snprintf(core, sizeof(core), "任意");
    } else {
        snprintf(core, sizeof(core), "%d", (int)t->core);
    }
    snprintf(buf, len, "栈 %.1f KB %s · 已用 %.1f KB · 峰值余量 %.1f KB · 优先级 %u · Core %s",
             (double)t->stack / 1024.0, t->in_psram ? "PSRAM" : "内部 RAM", (double)used / 1024.0,
             (double)t->free_min / 1024.0, (unsigned)t->prio, core);
}

static void cpu_text(const tl_task_t *t, char *buf, size_t len)
{
    snprintf(buf, len, "%s %u.%u%%", t->state, (unsigned)(t->permille / 10),
             (unsigned)(t->permille % 10));
}

/* ---------------- dialog ---------------- */

static lv_obj_t *dialog_overlay(void)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *dlg = lv_obj_create(lv_layer_top());
    if (dlg == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(dlg);
    lv_obj_set_size(dlg, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(dlg, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(dlg, LV_OPA_50, 0);
    lv_obj_set_flex_flow(dlg, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(dlg, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(dlg, th->metrics.screen_pad, 0);
    lv_obj_set_scrollable(dlg, false);
    return dlg;
}

static lv_obj_t *dialog_card(lv_obj_t *dlg)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *card = lv_obj_create(dlg);
    if (card == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, LV_PCT(96), LV_PCT(92));
    lv_obj_set_style_bg_color(card, th->color.surface, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, th->metrics.card_radius, 0);
    lv_obj_set_style_pad_all(card, th->metrics.card_pad, 0);
    lv_obj_set_style_pad_row(card, 8, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scrollable(card, false);
    return card;
}

static void summary_update(int count)
{
    const ui_theme_t *th = ui_theme_get();
    uint32_t psram = 0;
    uint32_t internal = 0;
    for (int i = 0; i < count; i++) {
        if (s_rows[i].in_psram) {
            psram += s_rows[i].stack;
        } else {
            internal += s_rows[i].stack;
        }
    }
    char buf[128];
    snprintf(buf, sizeof(buf),
             "%d 个任务 · 栈合计 %u KB（PSRAM %u / 内部 %u KB）· 内部 RAM 剩余 %u KB",
             count, (unsigned)((psram + internal) / 1024), (unsigned)(psram / 1024),
             (unsigned)(internal / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024));
    if (s_ctx->summary != NULL) {
        lv_label_set_text(s_ctx->summary, buf);
        lv_obj_set_style_text_color(s_ctx->summary, th->color.text_muted, 0);
    }
}

static void rebuild(void)
{
    const ui_theme_t *th = ui_theme_get();
    if (s_ctx == NULL || s_ctx->list == NULL) {
        return;
    }
    int count = collect();
    lv_obj_clean(s_ctx->list);
    s_ctx->count = 0;
    for (int i = 0; i < count && i < TL_MAX_TASKS; i++) {
        const tl_task_t *t = &s_rows[i];
        lv_obj_t *row = lv_obj_create(s_ctx->list);
        if (row == NULL) {
            break;
        }
        lv_obj_remove_style_all(row);
        lv_obj_add_style(row, &th->button_secondary, 0);
        lv_obj_set_size(row, LV_PCT(100), TL_ROW_HEIGHT);
        lv_obj_set_style_pad_hor(row, 14, 0);
        lv_obj_set_style_pad_ver(row, 8, 0);
        lv_obj_set_style_pad_column(row, 10, 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(row, false);
        lv_obj_set_clickable(row, false);

        lv_obj_t *col = lv_obj_create(row);
        if (col != NULL) {
            lv_obj_remove_style_all(col);
            lv_obj_set_flex_grow(col, 1);
            lv_obj_set_height(col, LV_SIZE_CONTENT);
            lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
            lv_obj_set_style_pad_row(col, 4, 0);
            lv_obj_set_scrollable(col, false);

            lv_obj_t *name = lv_label_create(col);
            if (name != NULL) {
                lv_obj_set_style_text_color(name, th->color.text, 0);
                lv_obj_set_style_text_font(name, th->font.body, 0);
                lv_label_set_text(name, t->name);
            }
            lv_obj_t *detail = lv_label_create(col);
            if (detail != NULL) {
                char buf[128];
                detail_text(t, buf, sizeof(buf));
                lv_obj_set_width(detail, LV_PCT(100));
                lv_label_set_long_mode(detail, LV_LABEL_LONG_DOT);
                lv_obj_set_style_text_color(detail, th->color.text_muted, 0);
                lv_obj_set_style_text_font(detail, th->font.small, 0);
                lv_label_set_text(detail, buf);
                s_ctx->detail[s_ctx->count] = detail;
            }
        }
        lv_obj_t *cpu = lv_label_create(row);
        if (cpu != NULL) {
            char buf[32];
            cpu_text(t, buf, sizeof(buf));
            lv_obj_set_style_text_color(cpu, th->color.primary, 0);
            lv_obj_set_style_text_font(cpu, th->font.small, 0);
            lv_label_set_text(cpu, buf);
            s_ctx->cpu[s_ctx->count] = cpu;
        }
        snprintf(s_ctx->names[s_ctx->count], sizeof(s_ctx->names[s_ctx->count]), "%s", t->name);
        s_ctx->count++;
    }
    summary_update(count);
}

/* Refreshes the texts of the existing rows; rebuilds the list when the set of
 * tasks changed (a task was started or deleted). */
static void refresh(void)
{
    if (s_ctx == NULL) {
        return;
    }
    int count = collect();
    bool same = (count == s_ctx->count);
    for (int i = 0; same && i < count; i++) {
        if (strcmp(s_ctx->names[i], s_rows[i].name) != 0) {
            same = false;
        }
    }
    if (!same) {
        rebuild();
        return;
    }
    for (int i = 0; i < count; i++) {
        if (s_ctx->detail[i] != NULL) {
            char buf[128];
            detail_text(&s_rows[i], buf, sizeof(buf));
            lv_label_set_text(s_ctx->detail[i], buf);
        }
        if (s_ctx->cpu[i] != NULL) {
            char buf[32];
            cpu_text(&s_rows[i], buf, sizeof(buf));
            lv_label_set_text(s_ctx->cpu[i], buf);
        }
    }
    summary_update(count);
}

static void tick_cb(lv_timer_t *timer)
{
    (void)timer;
    if (s_ctx == NULL || s_ctx->dlg == NULL) {
        return;
    }
    refresh();
}

static void close_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        ui_task_list_close();
    }
}

/* ---------------- public API ---------------- */

void ui_task_list_open(void)
{
    const ui_theme_t *th = ui_theme_get();
    if (s_ctx != NULL) {
        return;
    }
    if (collect() == 0) {
        return; /* no PSRAM for the task table */
    }
    s_ctx = heap_caps_calloc(1, sizeof(tl_ctx_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_ctx == NULL) {
        return;
    }
    lv_obj_t *dlg = dialog_overlay();
    if (dlg == NULL) {
        heap_caps_free(s_ctx);
        s_ctx = NULL;
        return;
    }
    lv_obj_t *card = dialog_card(dlg);
    if (card == NULL) {
        lv_obj_delete(dlg);
        heap_caps_free(s_ctx);
        s_ctx = NULL;
        return;
    }
    lv_obj_t *title = lv_label_create(card);
    if (title != NULL) {
        lv_obj_set_style_text_color(title, th->color.text, 0);
        lv_obj_set_style_text_font(title, th->font.title, 0);
        lv_label_set_text(title, "任务栈");
    }
    s_ctx->summary = lv_label_create(card);
    if (s_ctx->summary != NULL) {
        lv_obj_set_width(s_ctx->summary, LV_PCT(100));
        lv_label_set_long_mode(s_ctx->summary, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_color(s_ctx->summary, th->color.text_muted, 0);
        lv_obj_set_style_text_font(s_ctx->summary, th->font.small, 0);
        lv_label_set_text(s_ctx->summary, "");
    }

    s_ctx->list = lv_obj_create(card);
    if (s_ctx->list != NULL) {
        lv_obj_remove_style_all(s_ctx->list);
        lv_obj_set_width(s_ctx->list, LV_PCT(100));
        lv_obj_set_flex_grow(s_ctx->list, 1);
        lv_obj_set_flex_flow(s_ctx->list, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(s_ctx->list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(s_ctx->list, 6, 0);
        lv_obj_set_scrollable(s_ctx->list, true);
        lv_obj_set_scroll_dir(s_ctx->list, LV_DIR_VER);
    }

    lv_obj_t *footer = pg_row(card);
    if (footer != NULL) {
        lv_obj_set_height(footer, 52);
        pg_pill(footer, "关闭", false, close_cb, NULL);
    }

    s_ctx->dlg = dlg;
    rebuild();
    s_ctx->tick = lv_timer_create(tick_cb, TL_REFRESH_MS, NULL);
}

void ui_task_list_close(void)
{
    if (s_ctx == NULL) {
        return;
    }
    if (s_ctx->tick != NULL) {
        lv_timer_delete(s_ctx->tick);
        s_ctx->tick = NULL;
    }
    if (s_ctx->dlg != NULL) {
        lv_obj_delete(s_ctx->dlg);
    }
    heap_caps_free(s_ctx);
    s_ctx = NULL;
}

bool ui_task_list_is_open(void)
{
    return s_ctx != NULL && s_ctx->dlg != NULL;
}

void ui_task_list_summary(char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return;
    }
    int count = collect();
    uint32_t psram = 0;
    uint32_t internal = 0;
    for (int i = 0; i < count; i++) {
        if (s_rows[i].in_psram) {
            psram += s_rows[i].stack;
        } else {
            internal += s_rows[i].stack;
        }
    }
    snprintf(buf, len, "%d 个任务 · 内部 %u KB · 点此查看 ›", count, (unsigned)(internal / 1024));
}

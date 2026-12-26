/* Task stack view of the settings sheet, see ui_task_list.h.
 *
 * Layout of the modal (built on lv_layer_top(), like the network dialogs):
 *
 *   +------------------------------------------------+
 *   | 任务栈                                          |
 *   | 32 个任务 · 栈合计 183 KB（PSRAM 82 / 内部 101）  |
 *   | [ 内部 RAM (25) ] [ PSRAM (7) ]                 |
 *   | +--------------------------------------------+ |
 *   | | 1   lvgl                           运行 12% | |
 *   | |     32 KB PSRAM · 优先级 5 · Core 1         | |
 *   | |     已用 24 KB · 峰值余量 8 KB               | |
 *   | +--------------------------------------------+ |
 *   | | bt_audio ...                               | |
 *   | +--------------------------------------------+ |
 *   |                                      [关闭]    |
 *   +------------------------------------------------+
 *
 * The two tabs split the tasks by where their stack lives: internal RAM and
 * PSRAM. Each tab has its own scrolling list, numbered and ordered by stack
 * size (biggest first) once, when the dialog opens. The one-second refresh
 * only rewrites the texts: a task that is gone keeps its row (marked "已退出")
 * and a new task is appended, so a list never reorders itself and never
 * flickers.
 *
 * The FreeRTOS run time statistics (CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS)
 * and the core id in TaskStatus_t (CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID)
 * supply the CPU share and the core column; the stack size of a task is the
 * size of the heap block of its stack (pxStackBase, which is where FreeRTOS
 * allocated the stack) and its "high water mark" is the smallest free stack
 * ever measured. */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_memory_utils.h"
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_pages_common.h"
#include "ui_task_list.h"

static const char *TAG = "ui_task_list";

#define TL_MAX_TASKS  72 /* tasks read per sample */
#define TL_MAX_ROWS   72 /* rows per group the dialog can hold, exited tasks keep theirs */
#define TL_MAX_STACK_CACHE 96 /* distinct task names whose stack size is cached */
#define TL_GROUPS     2  /* 0 = tasks whose stack is in internal RAM, 1 = in PSRAM */
#define TL_ROW_HEIGHT 86
#define TL_REFRESH_MS 1000
/* uxTaskGetSystemState() walks every stack of the system to find its high water
 * mark (~2 ms with the PSRAM stacks), so the one second refreshes share a
 * sample: the PSRAM burst is what makes the DSI scanout glitch. */
#define TL_SAMPLE_MS  3000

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

/* One row of the list: the widgets are created once and keep their position
 * (and their number) for as long as the dialog is open. */
typedef struct {
    char name[configMAX_TASK_NAME_LEN + 2];
    lv_obj_t *detail;
    lv_obj_t *cpu;
    bool seen; /* the task is part of the current sample */
} tl_row_t;

typedef struct {
    lv_obj_t *dlg;
    lv_obj_t *summary;
    lv_obj_t *tab[TL_GROUPS];      /* 内部 RAM / PSRAM switch */
    lv_obj_t *tab_label[TL_GROUPS];
    lv_obj_t *list[TL_GROUPS];     /* one scrolling list per group */
    lv_timer_t *tick;
    int active;                    /* group on screen */
    int count[TL_GROUPS];          /* rows holding a task or a task that has exited */
    tl_row_t rows[TL_GROUPS][TL_MAX_ROWS];
} tl_ctx_t;

static const char *const s_group_name[TL_GROUPS] = {"内部 RAM", "PSRAM"};

static int group_of(const tl_task_t *t)
{
    return t->in_psram ? 1 : 0;
}

static tl_ctx_t *s_ctx; /* PSRAM: only alive while the dialog is open */
static tl_task_t *s_rows; /* PSRAM */
static TaskStatus_t *s_status; /* PSRAM */
/* Tasks that exist according to the last sample; bigger than the collected
 * count only when the system outgrew TL_MAX_TASKS. */
static int s_task_total;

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

/* FreeRTOS allocates the stack as its own heap block (dynamic creation and
 * xTaskCreateWithCaps alike), so the block size is the stack size. Looking that
 * block up walks the whole TLSF block list of the heap (~100 us per task with
 * LVGL's thousands of PSRAM allocations), and that PSRAM burst starves the DSI
 * scanout, which turns the panel blue. The size per task name is measured once
 * and cached. */
typedef struct {
    char name[configMAX_TASK_NAME_LEN + 2];
    uint32_t stack;
    bool in_psram;
} tl_stack_cache_t;

static tl_stack_cache_t *s_stack_cache; /* PSRAM */
static int s_stack_cache_count;

static void stack_size_lookup(const TaskStatus_t *st, uint32_t *stack, bool *in_psram)
{
    if (s_stack_cache == NULL) {
        s_stack_cache = heap_caps_calloc(TL_MAX_STACK_CACHE, sizeof(tl_stack_cache_t),
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_stack_cache != NULL) {
        for (int i = 0; i < s_stack_cache_count; i++) {
            if (strcmp(s_stack_cache[i].name, st->pcTaskName) == 0) {
                *stack = s_stack_cache[i].stack;
                *in_psram = s_stack_cache[i].in_psram;
                return;
            }
        }
    }
    *stack = (uint32_t)heap_caps_get_containing_block_size(st->pxStackBase);
    *in_psram = esp_ptr_external_ram(st->pxStackBase);
    if (s_stack_cache != NULL && s_stack_cache_count < TL_MAX_STACK_CACHE) {
        tl_stack_cache_t *entry = &s_stack_cache[s_stack_cache_count++];
        snprintf(entry->name, sizeof(entry->name), "%s", st->pcTaskName);
        entry->stack = *stack;
        entry->in_psram = *in_psram;
    }
}

/* Reads all tasks of the system into s_rows and returns their number. */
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
    UBaseType_t existing = uxTaskGetNumberOfTasks();
    configRUN_TIME_COUNTER_TYPE total = 0;
    UBaseType_t n = uxTaskGetSystemState(s_status, TL_MAX_TASKS, &total);
    s_task_total = (int)existing;
    if (existing > n && n >= TL_MAX_TASKS) {
        static bool s_warned;
        if (!s_warned) {
            s_warned = true;
            ESP_LOGW(TAG, "only %u of %u tasks fit into the task list (raise TL_MAX_TASKS)",
                     (unsigned)n, (unsigned)existing);
        }
    }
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
        stack_size_lookup(st, &t->stack, &t->in_psram);
        t->permille = (uint32_t)(((uint64_t)st->ulRunTimeCounter * 1000u) / (uint64_t)total);
        count++;
    }
    return count;
}

static int64_t s_sample_time;
static int s_sample_count;
static bool s_have_sample;

/* Returns the sample, reading a new one only when it is stale (or when `force`
 * asks for it, e.g. when the dialog opens). */
static int sample(bool force)
{
    int64_t now = esp_timer_get_time();
    if (!force && s_have_sample && (now - s_sample_time) < (int64_t)TL_SAMPLE_MS * 1000) {
        return s_sample_count;
    }
    s_sample_count = collect();
    s_sample_time = now;
    s_have_sample = true;
    return s_sample_count;
}

/* Biggest stacks first (those are the ones worth moving to PSRAM); tasks with
 * the same stack size are ordered by name so the numbering is reproducible. */
static void sort_rows(int count)
{
    for (int i = 1; i < count; i++) {
        tl_task_t key = s_rows[i];
        int j = i - 1;
        while (j >= 0 && (s_rows[j].stack < key.stack ||
                          (s_rows[j].stack == key.stack && strcmp(s_rows[j].name, key.name) > 0))) {
            s_rows[j + 1] = s_rows[j];
            j--;
        }
        s_rows[j + 1] = key;
    }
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

static void label_set_if_changed(lv_obj_t *label, const char *text)
{
    if (label == NULL) {
        return;
    }
    const char *current = lv_label_get_text(label);
    if (current != NULL && strcmp(current, text) == 0) {
        return;
    }
    lv_label_set_text(label, text);
}

/* "37 个任务", or "72 / 80 个任务（列表已满）" when the system outgrew
 * TL_MAX_TASKS: then the list is cut off instead of silently dropping tasks. */
static void task_count_text(int count, char *buf, size_t len)
{
    if (s_task_total > count) {
        snprintf(buf, len, "%d/%.*d 个任务（列表已满）", count, 3, s_task_total);
    } else {
        snprintf(buf, len, "%d 个任务", count);
    }
}

static void summary_update(int count)
{
    uint32_t psram = 0;
    uint32_t internal = 0;
    for (int i = 0; i < count; i++) {
        if (s_rows[i].in_psram) {
            psram += s_rows[i].stack;
        } else {
            internal += s_rows[i].stack;
        }
    }
    char buf[160];
    char head[56];
    task_count_text(count, head, sizeof(head));
    snprintf(buf, sizeof(buf), "%.40s · 栈合计 %u KB（PSRAM %u / 内部 %u KB）· 内部 RAM 剩余 %u KB", head,
             (unsigned)((psram + internal) / 1024), (unsigned)(psram / 1024),
             (unsigned)(internal / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024));
    label_set_if_changed(s_ctx->summary, buf);
}

/* ESP-GMF names its worker thread "TSK_<handle>" (esp_gmf_task.c), which says
 * nothing on screen; the raw name stays the key of the row. */
static const char *display_name(const char *name)
{
    return (name != NULL && strncmp(name, "TSK_0x", 6) == 0) ? "GMF 音频管线" : name;
}

/* Appends one row at the end of the list of `group`; the row position is also
 * the number shown in front of the task name. */
static bool add_row(int group, const tl_task_t *t)
{
    const ui_theme_t *th = ui_theme_get();
    if (s_ctx == NULL || s_ctx->list[group] == NULL || s_ctx->count[group] >= TL_MAX_ROWS) {
        return false;
    }
    lv_obj_t *row = lv_obj_create(s_ctx->list[group]);
    if (row == NULL) {
        return false;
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

    tl_row_t *entry = &s_ctx->rows[group][s_ctx->count[group]];
    memset(entry, 0, sizeof(*entry));
    snprintf(entry->name, sizeof(entry->name), "%s", t->name);
    entry->seen = true;

    lv_obj_t *seq = lv_label_create(row);
    if (seq != NULL) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", s_ctx->count[group] + 1);
        lv_obj_set_width(seq, 30);
        lv_obj_set_style_text_align(seq, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(seq, th->color.text_muted, 0);
        lv_obj_set_style_text_font(seq, th->font.body, 0);
        lv_label_set_text(seq, buf);
    }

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
            lv_label_set_text(name, display_name(t->name));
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
            entry->detail = detail;
        }
    }
    lv_obj_t *cpu = lv_label_create(row);
    if (cpu != NULL) {
        char buf[32];
        cpu_text(t, buf, sizeof(buf));
        lv_obj_set_style_text_color(cpu, th->color.primary, 0);
        lv_obj_set_style_text_font(cpu, th->font.small, 0);
        lv_label_set_text(cpu, buf);
        entry->cpu = cpu;
    }
    s_ctx->count[group]++;
    return true;
}

/* First row of `group` that holds this task and was not matched by the current
 * sample. */
static int find_row(int group, const char *name)
{
    for (int i = 0; i < s_ctx->count[group]; i++) {
        if (!s_ctx->rows[group][i].seen && strcmp(s_ctx->rows[group][i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

static void row_update(int group, int idx, const tl_task_t *t)
{
    const ui_theme_t *th = ui_theme_get();
    tl_row_t *entry = &s_ctx->rows[group][idx];
    char detail[128];
    detail_text(t, detail, sizeof(detail));
    label_set_if_changed(entry->detail, detail);
    if (entry->cpu == NULL) {
        return;
    }
    char cpu[32];
    cpu_text(t, cpu, sizeof(cpu));
    const char *current = lv_label_get_text(entry->cpu);
    if (current != NULL && strcmp(current, cpu) == 0) {
        return;
    }
    if (current != NULL && strcmp(current, "已退出") == 0) {
        lv_obj_set_style_text_color(entry->cpu, th->color.primary, 0);
    }
    lv_label_set_text(entry->cpu, cpu);
}

static void row_mark_exited(int group, int idx)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *cpu = s_ctx->rows[group][idx].cpu;
    if (cpu == NULL) {
        return;
    }
    const char *current = lv_label_get_text(cpu);
    if (current != NULL && strcmp(current, "已退出") == 0) {
        return;
    }
    lv_obj_set_style_text_color(cpu, th->color.text_muted, 0);
    lv_label_set_text(cpu, "已退出");
}

/* Tab captions carry the number of tasks of the group. */
static void tabs_update(void)
{
    for (int g = 0; g < TL_GROUPS; g++) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%s (%d)", s_group_name[g], s_ctx->count[g]);
        label_set_if_changed(s_ctx->tab_label[g], buf);
        pg_pill_set_active(s_ctx->tab[g], g == s_ctx->active);
    }
}

static void tabs_apply(void)
{
    for (int g = 0; g < TL_GROUPS; g++) {
        if (s_ctx->list[g] != NULL) {
            lv_obj_set_hidden(s_ctx->list[g], g != s_ctx->active);
        }
        pg_pill_set_active(s_ctx->tab[g], g == s_ctx->active);
    }
}

static void tab_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED || s_ctx == NULL) {
        return;
    }
    s_ctx->active = (int)(intptr_t)lv_event_get_user_data(e);
    tabs_apply();
}

/* Fills both lists once, biggest stack first inside each group; the numbers
 * follow that order. */
static void build_rows(void)
{
    if (s_ctx == NULL) {
        return;
    }
    int count = sample(false);
    sort_rows(count);
    for (int g = 0; g < TL_GROUPS; g++) {
        if (s_ctx->list[g] != NULL) {
            lv_obj_clean(s_ctx->list[g]);
        }
        s_ctx->count[g] = 0;
    }
    for (int i = 0; i < count; i++) {
        if (!add_row(group_of(&s_rows[i]), &s_rows[i])) {
            break;
        }
    }
    tabs_update();
    summary_update(count);
}

/* Refreshes the tasks already listed; one that started later is appended at
 * the end of its group and one that exited keeps its row and is marked as
 * gone, so the order (and with it the numbering) never changes while the
 * dialog is open. */
static void refresh(void)
{
    if (s_ctx == NULL) {
        return;
    }
    int count = sample(false);
    for (int g = 0; g < TL_GROUPS; g++) {
        for (int i = 0; i < s_ctx->count[g]; i++) {
            s_ctx->rows[g][i].seen = false;
        }
    }
    for (int i = 0; i < count; i++) {
        int group = group_of(&s_rows[i]);
        int idx = find_row(group, s_rows[i].name);
        if (idx >= 0) {
            s_ctx->rows[group][idx].seen = true;
            row_update(group, idx, &s_rows[i]);
        } else if (!add_row(group, &s_rows[i])) {
            break;
        }
    }
    for (int g = 0; g < TL_GROUPS; g++) {
        for (int i = 0; i < s_ctx->count[g]; i++) {
            if (!s_ctx->rows[g][i].seen) {
                row_mark_exited(g, i);
            }
        }
    }
    tabs_update();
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

void ui_task_list_prewarm(void)
{
    sample(true);
}

void ui_task_list_open(void)
{
    const ui_theme_t *th = ui_theme_get();
    if (s_ctx != NULL) {
        return;
    }
    if (sample(true) == 0) {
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

    lv_obj_t *tabs = pg_row_start(card);
    if (tabs != NULL) {
        lv_obj_set_height(tabs, 46);
        for (int g = 0; g < TL_GROUPS; g++) {
            s_ctx->tab[g] = pg_pill(tabs, s_group_name[g], g == s_ctx->active, tab_cb,
                                    (void *)(intptr_t)g);
            if (s_ctx->tab[g] == NULL) {
                continue;
            }
            lv_obj_set_flex_grow(s_ctx->tab[g], 1);
            lv_obj_set_height(s_ctx->tab[g], 46);
            s_ctx->tab_label[g] = lv_obj_get_child(s_ctx->tab[g], 0);
        }
    }

    for (int g = 0; g < TL_GROUPS; g++) {
        s_ctx->list[g] = lv_obj_create(card);
        if (s_ctx->list[g] == NULL) {
            continue;
        }
        lv_obj_remove_style_all(s_ctx->list[g]);
        lv_obj_set_width(s_ctx->list[g], LV_PCT(100));
        lv_obj_set_flex_grow(s_ctx->list[g], 1);
        lv_obj_set_flex_flow(s_ctx->list[g], LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(s_ctx->list[g], LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(s_ctx->list[g], 6, 0);
        lv_obj_set_scrollable(s_ctx->list[g], true);
        lv_obj_set_scroll_dir(s_ctx->list[g], LV_DIR_VER);
        lv_obj_set_hidden(s_ctx->list[g], g != s_ctx->active);
    }

    lv_obj_t *footer = pg_row(card);
    if (footer != NULL) {
        lv_obj_set_height(footer, 52);
        pg_pill(footer, "关闭", false, close_cb, NULL);
    }

    s_ctx->dlg = dlg;
    build_rows();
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
    int count = sample(false);
    uint32_t psram = 0;
    uint32_t internal = 0;
    for (int i = 0; i < count; i++) {
        if (s_rows[i].in_psram) {
            psram += s_rows[i].stack;
        } else {
            internal += s_rows[i].stack;
        }
    }
    char head[56];
    task_count_text(count, head, sizeof(head));
    snprintf(buf, len, "%.40s · 内部 %u KB · 点此查看 ›", head, (unsigned)(internal / 1024));
}

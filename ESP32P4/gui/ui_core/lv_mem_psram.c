/* LVGL heap in PSRAM.
 *
 * LVGL's widget trees, styles, draw layers and glyph scratch buffers are many
 * small allocations; with the C library allocator they ended up in internal
 * SRAM (CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL = 16 KB) and took the memory the
 * DMA buffers need. This custom LVGL allocator (enabled with
 * CONFIG_LV_USE_CUSTOM_MALLOC) serves every LVGL allocation from PSRAM.
 *
 * It is safe because only the LVGL task allocates and renders, it never
 * touches flash (see ui_core.c) and the software renderer's speed relies on
 * the draw buffers - which stay in internal SRAM, allocated in ui_core.c. */
#include <string.h>
#include "esp_heap_caps.h"
#include "lvgl.h"

#define LV_MEM_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

void lv_mem_init(void)
{
}

void lv_mem_deinit(void)
{
}

lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes)
{
    (void)mem;
    (void)bytes;
    return NULL;
}

void lv_mem_remove_pool(lv_mem_pool_t pool)
{
    (void)pool;
}

void *lv_malloc_core(size_t size)
{
    return heap_caps_malloc(size > 0 ? size : 1, LV_MEM_CAPS);
}

void *lv_realloc_core(void *p, size_t new_size)
{
    if (p == NULL) {
        return lv_malloc_core(new_size);
    }
    if (new_size == 0) {
        heap_caps_free(p);
        return NULL;
    }
    return heap_caps_realloc(p, new_size, LV_MEM_CAPS);
}

void lv_free_core(void *p)
{
    if (p != NULL) {
        heap_caps_free(p);
    }
}

void lv_mem_monitor_core(lv_mem_monitor_t *mon_p)
{
    if (mon_p == NULL) {
        return;
    }
    memset(mon_p, 0, sizeof(*mon_p));
    size_t total = heap_caps_get_total_size(LV_MEM_CAPS);
    size_t free_size = heap_caps_get_free_size(LV_MEM_CAPS);
    mon_p->total_size = total;
    mon_p->free_size = free_size;
    mon_p->free_biggest_size = heap_caps_get_largest_free_block(LV_MEM_CAPS);
    mon_p->max_used = total > free_size ? total - free_size : 0;
    mon_p->used_pct = total ? (uint8_t)((total - free_size) * 100 / total) : 0;
}

lv_result_t lv_mem_test_core(void)
{
    return LV_RESULT_OK;
}

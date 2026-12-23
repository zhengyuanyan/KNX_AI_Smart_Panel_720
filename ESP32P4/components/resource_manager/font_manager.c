#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "font_manager.h"
#include "font_storage.h"

static const char *TAG = "font_manager";
static lv_fs_drv_t s_fs_drv;
static bool s_initialized;

/* Small per-open-file read-ahead window. Glyph bitmaps are read from the W25Q128
 * on demand and then kept in the glyph cache below. */
#define FM_FS_CACHE_SIZE FONT_STORAGE_FILE_CACHE_SIZE

/* ---------------- glyph bitmap cache ----------------
 *
 * The binfont loader of LVGL decodes a glyph bitmap on every draw: it seeks in
 * the font file on the W25Q128, reads the compressed bitmap and unpacks it to an
 * A8 mask. While a page is scrolled every visible label is redrawn each frame,
 * which means hundreds of flash reads (and 2/4 bpp unpacks) per frame and only a
 * few frames per second.
 *
 * Every loaded font therefore gets a small LRU cache of decoded glyph masks
 * living in PSRAM: font->get_glyph_bitmap is wrapped, the decoded A8 mask is
 * copied once into the cache and returned directly on the following draws. A
 * cache entry is only evicted when another glyph is inserted, so the pointer
 * handed to the renderer stays valid until that glyph has been drawn. */
#define FM_GLYPH_CACHE_SLOTS 512 /* per font, ~256..800 B per entry in PSRAM */
#define FM_GLYPH_CACHE_FONTS 4
#define FM_GLYPH_CACHE_FREE  0xFFFFFFFFu

typedef struct {
    uint32_t gid; /* glyph index in the font file, FM_GLYPH_CACHE_FREE = empty */
    lv_draw_buf_t *buf;
    uint32_t stamp; /* LRU stamp */
} fm_glyph_slot_t;

typedef struct {
    const lv_font_t *font;
    const void *(*orig_get_bitmap)(lv_font_glyph_dsc_t *, lv_draw_buf_t *);
    fm_glyph_slot_t *slots;
    uint32_t stamp;
} fm_font_cache_t;

static fm_font_cache_t s_caches[FM_GLYPH_CACHE_FONTS];

static void glyph_buf_free(lv_draw_buf_t *db)
{
    if (db == NULL) {
        return;
    }
    heap_caps_free(db->data);
    lv_free(db);
}

static lv_draw_buf_t *glyph_buf_create(uint32_t w, uint32_t h, uint32_t stride, const uint8_t *src)
{
    size_t size = (size_t)stride * h;
    void *data = heap_caps_aligned_alloc(64, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (data == NULL) {
        return NULL;
    }
    memcpy(data, src, size);
    lv_draw_buf_t *db = (lv_draw_buf_t *)lv_malloc(sizeof(lv_draw_buf_t));
    if (db == NULL) {
        heap_caps_free(data);
        return NULL;
    }
    if (lv_draw_buf_init(db, w, h, LV_COLOR_FORMAT_A8, stride, data, (uint32_t)size) != LV_RESULT_OK) {
        lv_free(db);
        heap_caps_free(data);
        return NULL;
    }
    return db;
}

static fm_font_cache_t *cache_for_font(const lv_font_t *font)
{
    for (int i = 0; i < FM_GLYPH_CACHE_FONTS; i++) {
        if (s_caches[i].font == font) {
            return &s_caches[i];
        }
    }
    return NULL;
}

/* Slot holding `gid`, or a free / least recently used slot to store it in. */
static fm_glyph_slot_t *slot_for(fm_font_cache_t *fc, uint32_t gid, bool *hit)
{
    uint32_t mask = FM_GLYPH_CACHE_SLOTS - 1;
    uint32_t idx = ((gid * 2654435761u) >> 20) & mask;
    fm_glyph_slot_t *lru = NULL;
    for (uint32_t probe = 0; probe < 8; probe++) {
        fm_glyph_slot_t *s = &fc->slots[(idx + probe) & mask];
        if (s->gid == gid) {
            *hit = true;
            return s;
        }
        if (s->gid == FM_GLYPH_CACHE_FREE) {
            return s;
        }
        if (lru == NULL || s->stamp < lru->stamp) {
            lru = s;
        }
    }
    return lru;
}

static const void *fm_cached_get_bitmap(lv_font_glyph_dsc_t *g_dsc, lv_draw_buf_t *draw_buf)
{
    fm_font_cache_t *fc = cache_for_font(g_dsc->resolved_font);
    if (fc == NULL || fc->slots == NULL) {
        return NULL;
    }
    if (g_dsc->req_raw_bitmap || g_dsc->box_w == 0 || g_dsc->box_h == 0 || g_dsc->gid.index == 0) {
        return fc->orig_get_bitmap(g_dsc, draw_buf);
    }

    bool hit = false;
    fm_glyph_slot_t *slot = slot_for(fc, g_dsc->gid.index, &hit);
    if (hit) {
        slot->stamp = ++fc->stamp;
        return slot->buf;
    }
    if (slot == NULL) {
        return fc->orig_get_bitmap(g_dsc, draw_buf);
    }

    const void *res = fc->orig_get_bitmap(g_dsc, draw_buf);
    if (res == NULL || draw_buf == NULL) {
        return res;
    }

    /* The decoded A8 mask is in `draw_buf` now: keep a copy in the cache. */
    uint32_t w = draw_buf->header.w;
    uint32_t h = draw_buf->header.h;
    if (w == 0 || h == 0) {
        return res;
    }
    lv_draw_buf_t *copy = glyph_buf_create(w, h, draw_buf->header.stride, draw_buf->data);
    if (copy == NULL) {
        return res;
    }
    glyph_buf_free(slot->buf);
    slot->gid = g_dsc->gid.index;
    slot->buf = copy;
    slot->stamp = ++fc->stamp;
    return copy;
}

static void cache_attach(lv_font_t *font)
{
    fm_font_cache_t *fc = NULL;
    for (int i = 0; i < FM_GLYPH_CACHE_FONTS; i++) {
        if (s_caches[i].font == NULL) {
            fc = &s_caches[i];
            break;
        }
    }
    if (fc == NULL) {
        ESP_LOGW(TAG, "glyph cache table full, this font is decoded on every draw");
        return;
    }
    fm_glyph_slot_t *slots = (fm_glyph_slot_t *)heap_caps_calloc(FM_GLYPH_CACHE_SLOTS, sizeof(fm_glyph_slot_t),
                                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (slots == NULL) {
        ESP_LOGW(TAG, "no memory for the glyph cache, glyphs are decoded on every draw");
        return;
    }
    for (int i = 0; i < FM_GLYPH_CACHE_SLOTS; i++) {
        slots[i].gid = FM_GLYPH_CACHE_FREE;
    }
    fc->slots = slots;
    fc->font = font;
    fc->orig_get_bitmap = font->get_glyph_bitmap;
    fc->stamp = 0;
    font->get_glyph_bitmap = fm_cached_get_bitmap;
}

/* ---------------- LVGL file system drive over the W25Q128 ---------------- */

static void *fs_open_cb(lv_fs_drv_t *drv, const char *path, lv_fs_mode_t mode)
{
    (void)drv;
    if ((mode & LV_FS_MODE_WR) != 0) {
        ESP_LOGW(TAG, "font storage is read-only: %s", path);
        return NULL;
    }
    font_storage_file_t *file = font_storage_open(path);
    if (file == NULL) {
        ESP_LOGW(TAG, "open failed: %s", path);
    }
    return file;
}

static lv_fs_res_t fs_close_cb(lv_fs_drv_t *drv, void *file_p)
{
    (void)drv;
    if (file_p == NULL) {
        return LV_FS_RES_INV_PARAM;
    }
    font_storage_close((font_storage_file_t *)file_p);
    return LV_FS_RES_OK;
}

static lv_fs_res_t fs_read_cb(lv_fs_drv_t *drv, void *file_p, void *buf, uint32_t btr, uint32_t *br)
{
    (void)drv;
    if (file_p == NULL || buf == NULL || br == NULL) {
        return LV_FS_RES_INV_PARAM;
    }
    *br = (uint32_t)font_storage_read((font_storage_file_t *)file_p, buf, btr);
    return LV_FS_RES_OK;
}

static lv_fs_res_t fs_seek_cb(lv_fs_drv_t *drv, void *file_p, uint32_t pos, lv_fs_whence_t whence)
{
    (void)drv;
    if (file_p == NULL) {
        return LV_FS_RES_INV_PARAM;
    }
    font_storage_seek_origin_t origin = FONT_STORAGE_SEEK_SET;
    if (whence == LV_FS_SEEK_CUR) {
        origin = FONT_STORAGE_SEEK_CUR;
    } else if (whence == LV_FS_SEEK_END) {
        origin = FONT_STORAGE_SEEK_END;
    }
    return font_storage_seek((font_storage_file_t *)file_p, (int32_t)pos, origin) ? LV_FS_RES_OK : LV_FS_RES_UNKNOWN;
}

static lv_fs_res_t fs_tell_cb(lv_fs_drv_t *drv, void *file_p, uint32_t *pos_p)
{
    (void)drv;
    if (file_p == NULL || pos_p == NULL) {
        return LV_FS_RES_INV_PARAM;
    }
    *pos_p = (uint32_t)font_storage_tell((font_storage_file_t *)file_p);
    return LV_FS_RES_OK;
}

esp_err_t font_manager_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }
    lv_fs_drv_init(&s_fs_drv);
    s_fs_drv.letter = FONT_MANAGER_DRIVE[0];
    s_fs_drv.cache_size = FM_FS_CACHE_SIZE;
    s_fs_drv.open_cb = fs_open_cb;
    s_fs_drv.close_cb = fs_close_cb;
    s_fs_drv.read_cb = fs_read_cb;
    s_fs_drv.seek_cb = fs_seek_cb;
    s_fs_drv.tell_cb = fs_tell_cb;
    lv_fs_drv_register(&s_fs_drv);
    s_initialized = true;
    if (font_storage_is_ready()) {
        ESP_LOGI(TAG, "LVGL drive %s -> W25Q128 LittleFS (%uB read-ahead, %u glyph cache slots per font in PSRAM)",
                 FONT_MANAGER_DRIVE, (unsigned)FM_FS_CACHE_SIZE, (unsigned)FM_GLYPH_CACHE_SLOTS);
    } else {
        ESP_LOGW(TAG, "LVGL drive %s registered but font storage (W25Q128) is not ready", FONT_MANAGER_DRIVE);
    }
    return ESP_OK;
}

lv_font_t *font_manager_load(const char *path)
{
    if (path == NULL) {
        return NULL;
    }
    lv_binfont_dsc_t dsc = {
        .path = path,
        .buffer = NULL,
        .buffer_size = 0,
        .dynamic_glyph_load = true,
    };
    lv_font_t *font = lv_binfont_create_ex(&dsc);
    if (font == NULL) {
        ESP_LOGE(TAG, "load bin font failed: %s", path);
        return NULL;
    }
    cache_attach(font);
    ESP_LOGI(TAG, "bin font loaded: %s (glyphs decoded on demand, cached in PSRAM)", path);
    return font;
}

void font_manager_unload(lv_font_t *font)
{
    if (font == NULL) {
        return;
    }
    for (int i = 0; i < FM_GLYPH_CACHE_FONTS; i++) {
        fm_font_cache_t *fc = &s_caches[i];
        if (fc->font != font) {
            continue;
        }
        for (int s = 0; s < FM_GLYPH_CACHE_SLOTS; s++) {
            glyph_buf_free(fc->slots[s].buf);
        }
        heap_caps_free(fc->slots);
        memset(fc, 0, sizeof(*fc));
    }
    lv_binfont_destroy(font);
}

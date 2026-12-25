#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "lvgl.h"
#include "ui_lottie.h"

#if LV_USE_LOTTIE && LV_USE_THORVG_INTERNAL

#include "libs/thorvg/thorvg_capi.h"

static const char *TAG = "ui_lottie";

struct ui_lottie {
    lv_obj_t *canvas;
    lv_draw_buf_t *draw_buf;
    Tvg_Animation *anim;
    Tvg_Paint *paint;
    Tvg_Canvas *tvg_canvas;
    lv_timer_t *timer;
    int32_t size;
    uint8_t fps;
    float total_frames;
    float duration_s;
    uint32_t elapsed_ms;
    bool playing;
};

static void render_frame(ui_lottie_t *lottie, float frame)
{
    lv_draw_buf_clear(lottie->draw_buf, NULL);
    /* The canvas image is cached by its buffer address, so the cached copy of
     * the previous frame has to be dropped before the new one is drawn. */
    lv_image_cache_drop(lottie->draw_buf);
    tvg_animation_set_frame(lottie->anim, frame);
    tvg_canvas_update(lottie->tvg_canvas);
    tvg_canvas_draw(lottie->tvg_canvas);
    tvg_canvas_sync(lottie->tvg_canvas);
    lv_obj_invalidate(lottie->canvas);
}

/* True when an object drawn after `target` covers its whole area, e.g. the
 * settings sheet or a modal dialog. Rendering behind it would only burn PSRAM
 * bandwidth, which the DSI scanout needs (a starved DSI turns the panel blue). */
static bool covered_by_later_sibling(const lv_area_t *area, lv_obj_t *from)
{
    lv_obj_t *parent = lv_obj_get_parent(from);
    if (parent == NULL) {
        return false;
    }
    uint32_t n = lv_obj_get_child_count(parent);
    bool later = false;
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *sibling = lv_obj_get_child(parent, (int32_t)i);
        if (sibling == from) {
            later = true;
            continue;
        }
        if (!later || sibling == NULL || !lv_obj_is_visible(sibling)) {
            continue;
        }
        lv_area_t cover;
        lv_obj_get_coords(sibling, &cover);
        if (cover.x1 <= area->x1 && cover.y1 <= area->y1 && cover.x2 >= area->x2 && cover.y2 >= area->y2) {
            return true;
        }
    }
    return false;
}

static bool canvas_covered(lv_obj_t *canvas)
{
    lv_area_t area;
    lv_obj_get_coords(canvas, &area);
    /* Modals (task list, network, keyboard, ...) live on the top layer. */
    lv_obj_t *top = lv_layer_top();
    if (top != NULL) {
        uint32_t n = lv_obj_get_child_count(top);
        for (uint32_t i = 0; i < n; i++) {
            lv_obj_t *child = lv_obj_get_child(top, (int32_t)i);
            if (child == NULL || !lv_obj_is_visible(child)) {
                continue;
            }
            lv_area_t cover;
            lv_obj_get_coords(child, &cover);
            if (cover.x1 <= area.x1 && cover.y1 <= area.y1 && cover.x2 >= area.x2 &&
                cover.y2 >= area.y2) {
                return true;
            }
        }
    }
    for (lv_obj_t *o = canvas; o != NULL; o = lv_obj_get_parent(o)) {
        if (covered_by_later_sibling(&area, o)) {
            return true;
        }
    }
    return false;
}

static void lottie_timer_cb(lv_timer_t *timer)
{
    ui_lottie_t *lottie = (ui_lottie_t *)lv_timer_get_user_data(timer);
    if (lottie == NULL || !lottie->playing || lottie->anim == NULL || lottie->total_frames <= 0.0f) {
        return;
    }
    if (!lv_obj_is_visible(lottie->canvas) || canvas_covered(lottie->canvas)) {
        return;
    }
    uint32_t period_ms = 1000U / (lottie->fps > 0 ? lottie->fps : 1);
    uint32_t duration_ms = (uint32_t)(lottie->duration_s * 1000.0f);
    if (duration_ms == 0) {
        duration_ms = 2000;
    }
    lottie->elapsed_ms = (lottie->elapsed_ms + period_ms) % duration_ms;
    float frame = (float)lottie->elapsed_ms * lottie->total_frames / (float)duration_ms;
    render_frame(lottie, frame);
}

ui_lottie_t *ui_lottie_create(lv_obj_t *parent, int32_t size, uint8_t fps)
{
    if (parent == NULL || size <= 0) {
        return NULL;
    }
    ui_lottie_t *lottie = calloc(1, sizeof(*lottie));
    if (lottie == NULL) {
        return NULL;
    }
    lottie->size = size;
    lottie->fps = fps > 0 ? fps : 12;

    lottie->draw_buf = lv_draw_buf_create(size, size, LV_COLOR_FORMAT_ARGB8888_PREMULTIPLIED, 0);
    if (lottie->draw_buf == NULL) {
        ESP_LOGW(TAG, "no memory for the %dx%d animation buffer", (int)size, (int)size);
        free(lottie);
        return NULL;
    }
    /* ThorVG renders premultiplied ARGB8888, the draw buffer is cleared to full
     * transparency before every frame. */
    lv_draw_buf_set_flag(lottie->draw_buf, LV_IMAGE_FLAGS_PREMULTIPLIED);
    lv_draw_buf_clear(lottie->draw_buf, NULL);

    lottie->canvas = lv_canvas_create(parent);
    if (lottie->canvas == NULL) {
        lv_draw_buf_destroy(lottie->draw_buf);
        free(lottie);
        return NULL;
    }
    lv_obj_remove_style_all(lottie->canvas);
    lv_canvas_set_draw_buf(lottie->canvas, lottie->draw_buf);
    lv_obj_set_size(lottie->canvas, size, size);

    lottie->anim = tvg_animation_new();
    if (lottie->anim == NULL) {
        lv_obj_delete(lottie->canvas);
        lv_draw_buf_destroy(lottie->draw_buf);
        free(lottie);
        return NULL;
    }
    lottie->paint = tvg_animation_get_picture(lottie->anim);
    lottie->tvg_canvas = tvg_swcanvas_create();
    if (lottie->tvg_canvas == NULL) {
        tvg_animation_del(lottie->anim);
        lv_obj_delete(lottie->canvas);
        lv_draw_buf_destroy(lottie->draw_buf);
        free(lottie);
        return NULL;
    }
    tvg_swcanvas_set_target(lottie->tvg_canvas, (uint32_t *)lottie->draw_buf->data,
                            lottie->draw_buf->header.stride / 4, size, size, TVG_COLORSPACE_ARGB8888);
    tvg_canvas_push(lottie->tvg_canvas, lottie->paint);
    tvg_picture_set_size(lottie->paint, size, size);

    lottie->timer = lv_timer_create(lottie_timer_cb, 1000U / lottie->fps, lottie);
    return lottie;
}

bool ui_lottie_load_json(ui_lottie_t *lottie, const void *json, size_t len)
{
    if (lottie == NULL || json == NULL || len == 0) {
        return false;
    }
    lottie->playing = false;
    tvg_picture_load_data(lottie->paint, (const char *)json, (uint32_t)len, "lottie", true);
    tvg_picture_set_size(lottie->paint, lottie->size, lottie->size);
    if (tvg_animation_get_total_frame(lottie->anim, &lottie->total_frames) != TVG_RESULT_SUCCESS ||
        lottie->total_frames <= 0.0f) {
        ESP_LOGW(TAG, "animation has no frames");
        return false;
    }
    if (tvg_animation_get_duration(lottie->anim, &lottie->duration_s) != TVG_RESULT_SUCCESS ||
        lottie->duration_s <= 0.0f) {
        lottie->duration_s = 2.0f;
    }
    lottie->elapsed_ms = 0;
    lottie->playing = true;
    render_frame(lottie, 0.0f);
    return true;
}

void ui_lottie_set_playing(ui_lottie_t *lottie, bool playing)
{
    if (lottie != NULL) {
        lottie->playing = playing;
    }
}

void ui_lottie_delete(ui_lottie_t *lottie)
{
    if (lottie == NULL) {
        return;
    }
    if (lottie->timer != NULL) {
        lv_timer_delete(lottie->timer);
        lottie->timer = NULL;
    }
    if (lottie->canvas != NULL) {
        /* The canvas may be deleted together with its parent page, in which
         * case LVGL already removed it; only drop the cached frame here. */
        lv_image_cache_drop(lottie->draw_buf);
        lv_obj_delete(lottie->canvas);
        lottie->canvas = NULL;
    }
    if (lottie->anim != NULL) {
        tvg_animation_del(lottie->anim);
        lottie->anim = NULL;
    }
    if (lottie->tvg_canvas != NULL) {
        tvg_canvas_destroy(lottie->tvg_canvas);
        lottie->tvg_canvas = NULL;
    }
    if (lottie->draw_buf != NULL) {
        lv_draw_buf_destroy(lottie->draw_buf);
        lottie->draw_buf = NULL;
    }
    free(lottie);
}

lv_obj_t *ui_lottie_obj(ui_lottie_t *lottie)
{
    return (lottie != NULL) ? lottie->canvas : NULL;
}

#else /* !(LV_USE_LOTTIE && LV_USE_THORVG_INTERNAL) */

ui_lottie_t *ui_lottie_create(lv_obj_t *parent, int32_t size, uint8_t fps)
{
    (void)parent;
    (void)size;
    (void)fps;
    return NULL;
}

bool ui_lottie_load_json(ui_lottie_t *lottie, const void *json, size_t len)
{
    (void)lottie;
    (void)json;
    (void)len;
    return false;
}

void ui_lottie_set_playing(ui_lottie_t *lottie, bool playing)
{
    (void)lottie;
    (void)playing;
}

void ui_lottie_delete(ui_lottie_t *lottie)
{
    (void)lottie;
}

lv_obj_t *ui_lottie_obj(ui_lottie_t *lottie)
{
    (void)lottie;
    return NULL;
}

#endif

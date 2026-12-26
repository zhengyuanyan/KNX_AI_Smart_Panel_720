#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "nvs.h"
#include "driver/ppa.h"
#include "lvgl.h"
#include "ui_core.h"
#include "ui_event.h"
#include "ui_theme.h"
#include "board_touch_ft5x06.h"
#include "font_manager.h"
#include "touch_sound.h"
#include "haptic.h"

static const char *TAG = "ui_core";

#define UI_HOR_RES          UI_CORE_HOR_RES
#define UI_VER_RES          UI_CORE_VER_RES
#define UI_FB_BYTES_PER_PIXEL 3 /* DPI frame buffer is always RGB888 */
/* Two RGB565 draw buffers of 24 lines (34 KB each) live in PSRAM: all LVGL
 * memory (heap, draw buffers, task stack) is kept out of the internal RAM, so
 * the internal RAM stays free for the KNX stack's peers, the audio buffers and
 * everything the DSI scanout needs. They fall back to internal SRAM if the
 * PSRAM allocation fails. The chunk is flushed into the DSI frame buffer by
 * the PPA right after it was rendered. 48 lines (69 KB per buffer in RGB565)
 * instead of 24 cuts the number of PPA transfers of a full screen redraw from
 * 30 to 15, which measured ~6 % faster on the home page. */
#define UI_DRAW_BUF_LINES   48
#define UI_DRAW_BUF_CAPS    (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define UI_DMA_ALIGN        64 /* cache line size */
/* Render in RGB565 (2 bytes/px) and let the PPA rotate + convert to RGB888 on its
 * way into the DPI frame buffer. Set to 0 to render in RGB888 for full colour depth. */
#define UI_RENDER_RGB565    1
#define UI_LVGL_TICK_MS     2
/* 32 KB: the weather card's Lottie animations are parsed and rasterised by
 * ThorVG on this task, which needs far more stack than the LVGL widgets. The
 * stack lives in PSRAM, so the size costs nothing but address space. */
#define UI_TASK_STACK_SIZE  32768
#define UI_TASK_PRIORITY    5
#define UI_TASK_CORE        1 /* keep rendering off core 0 (touch polling, system tasks) */
#define UI_TASK_STACK_CAPS  (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)

static board_fl7702ni_t s_board;
static lv_display_t *s_display;
static lv_indev_t *s_indev;
static SemaphoreHandle_t s_lvgl_mutex;
static esp_timer_handle_t s_tick_timer;
static bool s_initialized;

static uint8_t *s_draw_buf1;
static uint8_t *s_draw_buf2;
static uint8_t *s_rot_buf1;
static uint8_t *s_rot_buf2;
static size_t s_rot_buf_size;
static lv_color_format_t s_draw_cf = LV_COLOR_FORMAT_RGB888;
static size_t s_draw_bpp = UI_FB_BYTES_PER_PIXEL;

/* Hardware rotation path: PPA SRM rotates the rendered buffer 180 degrees and
 * writes it straight into the DPI frame buffer, replacing the CPU rotate plus
 * the DMA2D copy. */
static ppa_client_handle_t s_ppa_srm;
static uint8_t *s_fb;
static size_t s_fb_size;

static bool IRAM_ATTR ppa_trans_done_cb(ppa_client_handle_t client, ppa_event_data_t *edata, void *user_data)
{
    (void)client;
    (void)edata;
    lv_display_flush_ready((lv_display_t *)user_data);
    return false;
}

/* Returns true when PPA accepted the transfer (flush_ready is then called from
 * the PPA done callback). */
static bool flush_rotate180_ppa(lv_display_t *disp, const lv_area_t *area, const uint8_t *px_map, lv_area_t *out_area)
{
    if (s_ppa_srm == NULL || s_fb == NULL) {
        return false;
    }
    int32_t src_w = lv_area_get_width(area);
    int32_t src_h = lv_area_get_height(area);
    lv_display_rotate_area(disp, out_area);

    ppa_srm_oper_config_t cfg = {
        .in = {
            .buffer = (void *)px_map,
            .pic_w = (uint32_t)src_w,
            .pic_h = (uint32_t)src_h,
            .block_w = (uint32_t)src_w,
            .block_h = (uint32_t)src_h,
            .block_offset_x = 0,
            .block_offset_y = 0,
            .srm_cm = (s_draw_cf == LV_COLOR_FORMAT_RGB565) ? PPA_SRM_COLOR_MODE_RGB565 : PPA_SRM_COLOR_MODE_RGB888,
        },
        .out = {
            .buffer = s_fb,
            .buffer_size = (uint32_t)s_fb_size,
            .pic_w = UI_HOR_RES,
            .pic_h = UI_VER_RES,
            .block_offset_x = (uint32_t)out_area->x1,
            .block_offset_y = (uint32_t)out_area->y1,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB888,
        },
        .rotation_angle = PPA_SRM_ROTATION_ANGLE_180,
        .scale_x = 1.0f,
        .scale_y = 1.0f,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
        .user_data = disp,
    };
    return ppa_do_scale_rotate_mirror(s_ppa_srm, &cfg) == ESP_OK;
}

static lv_display_rotation_t ui_rotation_from_config(void)
    {
#if CONFIG_UI_DISPLAY_ROTATION_90
    return LV_DISPLAY_ROTATION_90;
#elif CONFIG_UI_DISPLAY_ROTATION_180
    return LV_DISPLAY_ROTATION_180;
#elif CONFIG_UI_DISPLAY_ROTATION_270
    return LV_DISPLAY_ROTATION_270;
#else
    return LV_DISPLAY_ROTATION_0;
#endif
}

static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    board_fl7702ni_t *board = (board_fl7702ni_t *)lv_display_get_user_data(disp);
    lv_area_t flush_area = *area;
    const uint8_t *data = px_map;

    lv_display_rotation_t rotation = lv_display_get_rotation(disp);
    if (rotation == LV_DISPLAY_ROTATION_180 && flush_rotate180_ppa(disp, area, px_map, &flush_area)) {
        return;
    }
    if (rotation != LV_DISPLAY_ROTATION_0) {
        /* Software rotation: rotate the rendered partial buffer into a scratch
         * buffer owned by the same draw buffer and mirror the destination area. */
        uint8_t *rot = (px_map == s_draw_buf2) ? s_rot_buf2 : s_rot_buf1;
        if (rot != NULL) {
            const lv_color_format_t cf = s_draw_cf;
            int32_t src_w = lv_area_get_width(area);
            int32_t src_h = lv_area_get_height(area);
            uint32_t src_stride = lv_draw_buf_width_to_stride(src_w, cf);
            lv_display_rotate_area(disp, &flush_area);
            uint32_t dest_stride = lv_draw_buf_width_to_stride(lv_area_get_width(&flush_area), cf);
            size_t need = (size_t)dest_stride * (size_t)lv_area_get_height(&flush_area);
            if (need <= s_rot_buf_size) {
                lv_draw_rotate(px_map, rot, src_w, src_h, src_stride, dest_stride, rotation, cf);
                data = rot;
            } else {
                ESP_LOGE(TAG, "rotation buffer too small: need %u, have %u",
                         (unsigned)need, (unsigned)s_rot_buf_size);
                lv_display_flush_ready(disp);
                return;
            }
        }
    }

    esp_err_t err = esp_lcd_panel_draw_bitmap(board->panel, flush_area.x1, flush_area.y1,
                                              flush_area.x2 + 1, flush_area.y2 + 1, data);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "draw bitmap failed: %s", esp_err_to_name(err));
        lv_display_flush_ready(disp);
    }
}

static bool IRAM_ATTR dpi_color_trans_done_cb(esp_lcd_panel_handle_t panel, esp_lcd_dpi_panel_event_data_t *edata, void *user_ctx)
{
    (void)panel;
    (void)edata;
    lv_display_t *disp = (lv_display_t *)user_ctx;
    lv_display_flush_ready(disp);
    return false;
}

static void lvgl_tick_cb(void *arg)
{
    (void)arg;
    lv_tick_inc(UI_LVGL_TICK_MS);
}

static void lvgl_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    board_touch_state_t state;
    static bool s_touch_down;
    board_touch_get_state(&state);
    data->point.x = state.x;
    data->point.y = state.y;
    data->state = state.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    /* Touch sound on the press edge (touch_sound_play() only pokes a task). */
    if (state.pressed && !s_touch_down) {
        touch_sound_play();
        haptic_play();
    }
    s_touch_down = state.pressed;
}

/* The light theme fills the screen with bright surfaces, so it runs the panel
 * at a lower share of the configured brightness. */
#define UI_LIGHT_THEME_BACKLIGHT_PCT 55

#define SCREEN_TIMEOUT_DEFAULT_S 60
#define SCREEN_TIMEOUT_MAX_S 3600
#define SCREEN_NVS_NS "panel"
#define SCREEN_TIMEOUT_NVS_KEY "scr_off" /* u16: no-touch timeout, seconds */
#define SCREEN_MODE_NVS_KEY "scr_on"     /* u8: 1 = 亮屏 (always on), 0 = 灭屏 */
#define SCREEN_SAVER_NVS_KEY "scr_sv"    /* u8: 1 = 屏保 (idle shows the clock) */
#define SCREEN_IDLE_POLL_MS 250
#define SCREEN_SAVE_POLLS 8 /* ~2 s after the last value change */

static uint8_t s_backlight_percent = 80;
static uint16_t s_screen_timeout_s = SCREEN_TIMEOUT_DEFAULT_S;
static bool s_screen_asleep;
static bool s_screen_always_on; /* 亮屏: the no-touch timeout is ignored */
static bool s_saver_on;         /* 屏保: idle shows the clock instead of blanking */
static bool s_timeout_dirty;
static uint8_t s_timeout_dirty_polls;
static bool s_mode_dirty;
static uint8_t s_mode_dirty_polls;
static bool s_saver_dirty;
static uint8_t s_saver_dirty_polls;
static lv_timer_t *s_idle_timer;
static TaskHandle_t s_nvs_task;
static volatile bool s_lvgl_stack_in_psram;

static uint8_t backlight_output(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    if (ui_theme_mode() == UI_THEME_LIGHT) {
        return (uint8_t)((percent * UI_LIGHT_THEME_BACKLIGHT_PCT + 50) / 100);
    }
    return percent;
}

static void backlight_apply(void)
{
    board_fl7702ni_backlight_set(s_screen_asleep ? 0 : backlight_output(s_backlight_percent));
}

void ui_core_backlight_set(uint8_t percent)
{
    if (percent > 100) {
        percent = 100;
    }
    s_backlight_percent = percent;
    backlight_apply();
}

uint8_t ui_core_backlight_percent(void)
{
    return s_backlight_percent;
}

void ui_core_backlight_refresh(void)
{
    backlight_apply();
}

/* The LVGL task stack is in PSRAM, and the flash cache (and with it all of
 * PSRAM) is disabled while NVS reads or writes the flash. The save therefore
 * runs in this small task whose stack stays in internal RAM: the LVGL task
 * only pokes it. */
static void nvs_save_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        nvs_handle_t handle;
        if (nvs_open(SCREEN_NVS_NS, NVS_READWRITE, &handle) != ESP_OK) {
            continue;
        }
        nvs_set_u16(handle, SCREEN_TIMEOUT_NVS_KEY, s_screen_timeout_s);
        nvs_set_u8(handle, SCREEN_MODE_NVS_KEY, s_screen_always_on ? 1 : 0);
        nvs_set_u8(handle, SCREEN_SAVER_NVS_KEY, s_saver_on ? 1 : 0);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

static void screen_settings_save(void)
{
    if (s_nvs_task != NULL) {
        xTaskNotifyGive(s_nvs_task);
    }
}

static void screen_timeout_load(void)
{
    nvs_handle_t handle;
    if (nvs_open(SCREEN_NVS_NS, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    uint16_t value = 0;
    if (nvs_get_u16(handle, SCREEN_TIMEOUT_NVS_KEY, &value) == ESP_OK &&
        value <= SCREEN_TIMEOUT_MAX_S) {
        s_screen_timeout_s = value;
    }
    nvs_close(handle);
}

/* 灭屏/亮屏: restored before the UI exists so the panel comes back in the mode
 * it was left in (a value the KNX bus writes later wins, see ui_pages.c). */
static void screen_mode_load(void)
{
    nvs_handle_t handle;
    if (nvs_open(SCREEN_NVS_NS, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    uint8_t value = 0;
    if (nvs_get_u8(handle, SCREEN_MODE_NVS_KEY, &value) == ESP_OK) {
        s_screen_always_on = value != 0;
        ESP_LOGI(TAG, "screen mode from NVS: %s", s_screen_always_on ? "亮屏" : "灭屏");
    }
    nvs_close(handle);
}

/* 屏保: restored like the mode above. It needs the panel to stay lit, so 亮屏 is
 * forced when the stored mode disagrees (e.g. after the 灭屏/亮屏 object was
 * written from the bus while the panel was off). */
static void screen_saver_load(void)
{
    nvs_handle_t handle;
    if (nvs_open(SCREEN_NVS_NS, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    uint8_t value = 0;
    if (nvs_get_u8(handle, SCREEN_SAVER_NVS_KEY, &value) == ESP_OK) {
        s_saver_on = value != 0;
        ESP_LOGI(TAG, "screensaver from NVS: %s", s_saver_on ? "on (idle shows the clock)" : "off");
    }
    nvs_close(handle);
    if (s_saver_on && !s_screen_always_on) {
        s_screen_always_on = true;
        ESP_LOGI(TAG, "screen mode forced to 亮屏 by the screensaver");
    }
}

void ui_core_screen_timeout_set(uint16_t seconds)
{
    if (seconds > SCREEN_TIMEOUT_MAX_S) {
        seconds = SCREEN_TIMEOUT_MAX_S;
    }
    s_screen_timeout_s = seconds;
    s_timeout_dirty = true;
    s_timeout_dirty_polls = 0;
}

uint16_t ui_core_screen_timeout(void)
{
    return s_screen_timeout_s;
}

void ui_core_screen_always_on_set(bool on)
{
    if (s_screen_always_on == on) {
        return;
    }
    s_screen_always_on = on;
    if (!on && s_saver_on) {
        /* 灭屏 and 屏保 contradict each other: the clock needs a lit screen. */
        s_saver_on = false;
        s_saver_dirty = true;
        s_saver_dirty_polls = 0;
        ESP_LOGI(TAG, "screensaver off (灭屏)");
    }
    if (on && s_screen_asleep) {
        s_screen_asleep = false;
        backlight_apply();
    }
    s_mode_dirty = true;
    s_mode_dirty_polls = 0;
    ESP_LOGI(TAG, "screen mode: %s", on ? "亮屏 (no-touch timeout ignored)" : "灭屏 (no-touch timeout applies)");
}

bool ui_core_screen_always_on(void)
{
    return s_screen_always_on;
}

void ui_core_saver_set(bool on)
{
    if (s_saver_on == on) {
        return;
    }
    s_saver_on = on;
    s_saver_dirty = true;
    s_saver_dirty_polls = 0;
    if (on) {
        /* 屏保打开 -> 灭屏/亮屏 opens to 亮屏: the idle screen stays lit and
         * shows the clock instead of going dark. */
        ui_core_screen_always_on_set(true);
    }
    ESP_LOGI(TAG, "screensaver: %s", on ? "on (idle shows the clock)" : "off");
}

bool ui_core_saver(void)
{
    return s_saver_on;
}

bool ui_core_lvgl_stack_in_psram(void)
{
    return s_lvgl_stack_in_psram;
}

/* Switching the panel off after the configured time without touch input and
 * back on with the next touch (LVGL resets the inactivity time on every
 * input event). */
static void screen_idle_cb(lv_timer_t *timer)
{
    (void)timer;
    if (s_timeout_dirty) {
        if (++s_timeout_dirty_polls >= SCREEN_SAVE_POLLS) {
            screen_settings_save();
            s_timeout_dirty = false;
            s_timeout_dirty_polls = 0;
        }
    }
    if (s_mode_dirty) {
        if (++s_mode_dirty_polls >= SCREEN_SAVE_POLLS) {
            screen_settings_save();
            s_mode_dirty = false;
            s_mode_dirty_polls = 0;
        }
    }
    if (s_saver_dirty) {
        if (++s_saver_dirty_polls >= SCREEN_SAVE_POLLS) {
            screen_settings_save();
            s_saver_dirty = false;
            s_saver_dirty_polls = 0;
        }
    }
    lv_display_t *disp = lv_display_get_default();
    if (disp == NULL) {
        return;
    }
    if (s_screen_always_on) {
        /* 亮屏: the panel stays lit whatever the no-touch timeout says. */
        if (s_screen_asleep) {
            s_screen_asleep = false;
            backlight_apply();
            ESP_LOGI(TAG, "screen on (亮屏)");
        }
        return;
    }
    uint32_t inactive = lv_display_get_inactive_time(disp);
    if (s_screen_asleep) {
        if (inactive < (uint32_t)SCREEN_IDLE_POLL_MS * 2U) {
            s_screen_asleep = false;
            backlight_apply();
            ESP_LOGI(TAG, "screen on (touch)");
        }
        return;
    }
    if (s_screen_timeout_s > 0 && inactive >= (uint32_t)s_screen_timeout_s * 1000U) {
        s_screen_asleep = true;
        board_fl7702ni_backlight_set(0);
        ESP_LOGI(TAG, "screen off: %u s without touch", (unsigned)s_screen_timeout_s);
    }
}

static void lvgl_task(void *arg)
{
    (void)arg;
    volatile uint32_t stack_probe = 0;
    s_lvgl_stack_in_psram = esp_ptr_external_ram((void *)&stack_probe);
    ESP_LOGI(TAG, "LVGL task started, stack in %s RAM", s_lvgl_stack_in_psram ? "PSRAM" : "internal");
    ui_core_lock();
    if (s_idle_timer == NULL) {
        s_idle_timer = lv_timer_create(screen_idle_cb, SCREEN_IDLE_POLL_MS, NULL);
    }
    ui_core_unlock();
    while (1) {
        ui_core_lock();
        uint32_t time_till_next = lv_timer_handler();
        /* Deliver queued application events on the UI thread (LVGL locked). */
        ui_event_dispatch();
        ui_core_unlock();
        if (time_till_next == 0) {
            time_till_next = 1;
        } else if (time_till_next > 10) {
            time_till_next = 10;
        }
        vTaskDelay(pdMS_TO_TICKS(time_till_next));
    }
}

void ui_core_lock(void)
{
    if (s_lvgl_mutex != NULL) {
        xSemaphoreTakeRecursive(s_lvgl_mutex, portMAX_DELAY);
    }
}

void ui_core_unlock(void)
{
    if (s_lvgl_mutex != NULL) {
        xSemaphoreGiveRecursive(s_lvgl_mutex);
    }
}

lv_display_t *ui_core_display(void)
{
    return s_display;
}

int32_t ui_core_hor_res(void)
{
    return UI_HOR_RES;
}

int32_t ui_core_ver_res(void)
{
    return UI_VER_RES;
}

bool ui_core_is_initialized(void)
{
    return s_initialized;
}

esp_err_t ui_core_init(const board_fl7702ni_t *board)
{
    if (board == NULL || board->panel == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_initialized) {
        return ESP_OK;
    }
    s_board = *board;

    s_lvgl_mutex = xSemaphoreCreateRecursiveMutex();
    if (s_lvgl_mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }

    lv_init();

    esp_err_t err = font_manager_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "font manager init failed: %s", esp_err_to_name(err));
    }

    s_display = lv_display_create(UI_HOR_RES, UI_VER_RES);
    if (s_display == NULL) {
        ESP_LOGE(TAG, "create LVGL display failed");
        return ESP_ERR_NO_MEM;
    }

    lv_display_set_user_data(s_display, &s_board);

    lv_display_rotation_t rotation = ui_rotation_from_config();
    if (rotation != LV_DISPLAY_ROTATION_0) {
        lv_display_set_rotation(s_display, rotation);
    }

    /* Prefer the PPA path: it rotates (and optionally colour-converts) straight into
     * the DPI frame buffer, replacing the CPU rotate plus the DMA2D copy. */
    if (rotation == LV_DISPLAY_ROTATION_180) {
        void *fb = NULL;
        err = esp_lcd_dpi_panel_get_frame_buffer(s_board.panel, 1, &fb);
        if (err != ESP_OK || fb == NULL) {
            ESP_LOGW(TAG, "get DPI frame buffer failed (%s), keeping software rotation", esp_err_to_name(err));
        } else {
            ppa_client_config_t ppa_cfg = {
                .oper_type = PPA_OPERATION_SRM,
                .max_pending_trans_num = 2,
            };
            err = ppa_register_client(&ppa_cfg, &s_ppa_srm);
            if (err != ESP_OK) {
                s_ppa_srm = NULL;
                ESP_LOGW(TAG, "register PPA client failed (%s), keeping software rotation", esp_err_to_name(err));
            } else {
                ppa_event_callbacks_t pcbs = {
                    .on_trans_done = ppa_trans_done_cb,
                };
                err = ppa_client_register_event_callbacks(s_ppa_srm, &pcbs);
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "register PPA callbacks failed (%s), keeping software rotation", esp_err_to_name(err));
                    ppa_unregister_client(s_ppa_srm);
                    s_ppa_srm = NULL;
                } else {
                    s_fb = (uint8_t *)fb;
                    s_fb_size = (size_t)UI_HOR_RES * UI_VER_RES * UI_FB_BYTES_PER_PIXEL;
                    ESP_LOGI(TAG, "PPA 180-degree rotation into frame buffer %p enabled", s_fb);
                }
            }
        }
    }

    if (UI_RENDER_RGB565 && s_ppa_srm != NULL && rotation == LV_DISPLAY_ROTATION_180) {
        s_draw_cf = LV_COLOR_FORMAT_RGB565;
        s_draw_bpp = 2;
    } else {
        s_draw_cf = LV_COLOR_FORMAT_RGB888;
        s_draw_bpp = UI_FB_BYTES_PER_PIXEL;
    }
    lv_display_set_color_format(s_display, s_draw_cf);

    uint32_t draw_buf_lines = UI_DRAW_BUF_LINES;
    size_t draw_buf_size = (size_t)UI_HOR_RES * draw_buf_lines * s_draw_bpp;
    const char *draw_buf_where = "PSRAM";
    s_draw_buf1 = heap_caps_aligned_alloc(UI_DMA_ALIGN, draw_buf_size, UI_DRAW_BUF_CAPS);
    s_draw_buf2 = heap_caps_aligned_alloc(UI_DMA_ALIGN, draw_buf_size, UI_DRAW_BUF_CAPS);
    if (s_draw_buf1 == NULL || s_draw_buf2 == NULL) {
        ESP_LOGW(TAG, "no PSRAM for the draw buffers (%u bytes each), using internal SRAM",
                 (unsigned)draw_buf_size);
        free(s_draw_buf1);
        free(s_draw_buf2);
        draw_buf_where = "internal SRAM";
        s_draw_buf1 = heap_caps_aligned_alloc(UI_DMA_ALIGN, draw_buf_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        s_draw_buf2 = heap_caps_aligned_alloc(UI_DMA_ALIGN, draw_buf_size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (s_draw_buf1 == NULL || s_draw_buf2 == NULL) {
        ESP_LOGE(TAG, "allocate LVGL draw buffers failed (%u bytes each)", (unsigned)draw_buf_size);
        free(s_draw_buf1);
        free(s_draw_buf2);
        s_draw_buf1 = NULL;
        s_draw_buf2 = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "draw buffers at %p/%p (%s, %u bytes each)", s_draw_buf1, s_draw_buf2, draw_buf_where,
             (unsigned)draw_buf_size);
    lv_display_set_buffers(s_display, s_draw_buf1, s_draw_buf2, (uint32_t)draw_buf_size, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_display, lvgl_flush_cb);

    if (rotation != LV_DISPLAY_ROTATION_0 && s_ppa_srm == NULL) {
        /* Software rotation fallback needs its own scratch buffers. */
        s_rot_buf_size = draw_buf_size;
        s_rot_buf1 = heap_caps_malloc(draw_buf_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_rot_buf2 = heap_caps_malloc(draw_buf_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_rot_buf1 == NULL || s_rot_buf2 == NULL) {
            ESP_LOGE(TAG, "allocate rotation buffers failed (%u bytes each)", (unsigned)draw_buf_size);
            free(s_rot_buf1);
            free(s_rot_buf2);
            s_rot_buf1 = NULL;
            s_rot_buf2 = NULL;
            return ESP_ERR_NO_MEM;
        }
    }

    esp_lcd_dpi_panel_event_callbacks_t cbs = {
        .on_color_trans_done = dpi_color_trans_done_cb,
    };
    err = esp_lcd_dpi_panel_register_event_callbacks(s_board.panel, &cbs, s_display);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "register DPI callback failed: %s", esp_err_to_name(err));
    }

    err = ui_event_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "event bus init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = ui_theme_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "theme init failed: %s", esp_err_to_name(err));
        return err;
    }
    const ui_theme_t *theme = ui_theme_get();
    /* Provide sane defaults for raw LVGL widgets that we do not fully restyle. */
    lv_theme_default_init(s_display, theme->color.primary, theme->color.primary_dim,
                          theme->mode == UI_THEME_DARK, theme->font.body);

    if (board_touch_is_available()) {
        s_indev = lv_indev_create();
        if (s_indev != NULL) {
            lv_indev_set_type(s_indev, LV_INDEV_TYPE_POINTER);
            lv_indev_set_read_cb(s_indev, lvgl_touch_read_cb);
            lv_indev_set_display(s_indev, s_display);
        }
    }

    const esp_timer_create_args_t timer_args = {
        .callback = lvgl_tick_cb,
        .name = "lvgl_tick",
    };
    err = esp_timer_create(&timer_args, &s_tick_timer);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_timer_start_periodic(s_tick_timer, UI_LVGL_TICK_MS * 1000);
    if (err != ESP_OK) {
        return err;
    }

    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(lvgl_task, "lvgl", UI_TASK_STACK_SIZE, NULL, UI_TASK_PRIORITY,
                                                    NULL, UI_TASK_CORE, UI_TASK_STACK_CAPS);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "cannot create the LVGL task in PSRAM, trying internal RAM");
        ok = xTaskCreatePinnedToCore(lvgl_task, "lvgl", UI_TASK_STACK_SIZE, NULL, UI_TASK_PRIORITY, NULL,
                                     UI_TASK_CORE);
        if (ok != pdPASS) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (xTaskCreate(nvs_save_task, "ui_nvs", 2048, NULL, 2, &s_nvs_task) != pdPASS) {
        s_nvs_task = NULL;
        ESP_LOGW(TAG, "panel NVS task not created, screen timeout is not persisted");
    }

    screen_timeout_load();
    screen_mode_load();
    screen_saver_load();
    s_initialized = true;
    ESP_LOGI(TAG, "UI core initialized: %dx%d render=%s flush=%s, draw buffer %u lines, rotation=%d, theme=%s, touch=%s",
             UI_HOR_RES, UI_VER_RES, (s_draw_cf == LV_COLOR_FORMAT_RGB565) ? "RGB565" : "RGB888",
             (s_ppa_srm != NULL) ? "PPA->RGB888" : "SW", (unsigned)draw_buf_lines, (int)rotation, theme->name,
             board_touch_is_available() ? "enabled" : "unavailable");
    return ESP_OK;
}


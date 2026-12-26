/* Slide down settings & system information sheet (phone style).
 *
 * Opened by pulling the home page down, closed by swiping it up or tapping
 * 收起. The sheet is built on the navigation root and slides over the whole
 * screen. Content: appearance / screen controls, the KNX service state and
 * the system information (firmware, chip, uptime, RAM, PSRAM, font flash,
 * KNX, display, LVGL). Every row that mirrors an ETS object only exists when
 * the configuration defines it. */
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "ui_core.h"
#include "firmware_version.h"
#include "ui_theme.h"
#include "ui_event.h"
#include "ui_widgets.h"
#include "device_model.h"
#include "knx_service.h"
#include "font_storage.h"
#include "board_fl7702ni.h"
#include "board_touch_ft5x06.h"
#include "ui_pages_common.h"
#include "wifi_hosted.h"
#include "audio_manager.h"
#include "touch_sound.h"
#include "haptic.h"
#include "panel_log.h"
#include "ui_network.h"
#include "ui_task_list.h"
#include "ui_ota.h"
#include "ota_service.h"
#include "ui_screensaver.h"
#include "ui_settings_sheet.h"

#define SETTINGS_BRIGHTNESS_DEFAULT 80
#define SETTINGS_SCREEN_TIMEOUT_MAX 300
#define SHEET_ANIM_MS 220
#define SHEET_ROW_HEIGHT 56
#define PROG_LED_SIZE 22
#define PROG_BTN_WIDTH 110
#define PROG_BTN_HEIGHT 44

typedef struct {
    lv_obj_t *root;      /* full screen sheet, translated up while hidden */
    int32_t height;
    bool visible;
    lv_timer_t *tick;
    ui_button_t *theme_btn;
    ui_button_t *close_btn;
    lv_obj_t *theme_value;
    ui_slider_t *brightness;
    ui_slider_t *screen_timeout;
    ui_slider_t *touch_volume;
    lv_obj_t *haptic_sw;
    ui_slider_t *haptic_intensity;
    lv_obj_t *haptic_effect;
    lv_obj_t *haptic_motor;
    lv_obj_t *mute_sw;
    lv_obj_t *local_log_sw;
    lv_obj_t *uart_log_sw;
    lv_obj_t *saver_sw;
    lv_obj_t *clock_theme;
    lv_obj_t *screen_on_sw;
    lv_obj_t *lock_sw;
    lv_obj_t *prox_sw;
    lv_obj_t *knx_state;
    lv_obj_t *knx_addr;
    lv_obj_t *prog_btn;
    lv_obj_t *prog_led;
    bool prog_state;
    bool prog_state_valid;
    lv_obj_t *sys_uptime;
    lv_obj_t *sys_ram;
    lv_obj_t *sys_psram;
    lv_obj_t *sys_flash;
    lv_obj_t *sys_knx;
    lv_obj_t *sys_cp_chip;
    lv_obj_t *sys_cp_fw;
    lv_obj_t *sys_stacks;
    lv_obj_t *ota_p4;
    lv_obj_t *ota_pico;
    lv_obj_t *sys_ota;
} sheet_ctx_t;

static sheet_ctx_t s_ctx;
static int s_brightness = SETTINGS_BRIGHTNESS_DEFAULT;

static void refresh_theme(void);
static void refresh_system(void);
static void refresh_haptic(void);
static void refresh_knx(void);
static void refresh_system_info(void);
static void refresh_all(void);
static void label_set_if_changed(lv_obj_t *label, const char *text);
static void clock_dlg_open(void);
static void clock_theme_row_cb(lv_event_t *e);

/* ---------------- animation ---------------- */

static void sheet_anim_cb(void *var, int32_t value)
{
    lv_obj_set_style_translate_y((lv_obj_t *)var, value, 0);
}

static void sheet_hide_done_cb(lv_anim_t *anim)
{
    (void)anim;
    if (s_ctx.root != NULL) {
        lv_obj_set_hidden(s_ctx.root, true);
    }
}

static void sheet_animate(int32_t to, lv_anim_completed_cb_t done)
{
    if (s_ctx.root == NULL) {
        return;
    }
    int32_t from = lv_obj_get_style_translate_y(s_ctx.root, 0);
    lv_anim_delete(s_ctx.root, sheet_anim_cb);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_ctx.root);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, SHEET_ANIM_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_set_exec_cb(&a, sheet_anim_cb);
    if (done != NULL) {
        lv_anim_set_completed_cb(&a, done);
    }
    lv_anim_start(&a);
}

/* ---------------- event handlers ---------------- */

static void theme_toggle_async(void *user_data)
{
    (void)user_data;
    ui_theme_toggle_mode();
}

static void theme_button_cb(ui_button_t *btn, void *user_data)
{
    (void)btn;
    (void)user_data;
    /* Defer: the theme switch rebuilds the screen, including this sheet. */
    lv_async_call(theme_toggle_async, NULL);
}

static void close_button_cb(ui_button_t *btn, void *user_data)
{
    (void)btn;
    (void)user_data;
    ui_settings_sheet_hide();
}

static void sheet_gesture_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_GESTURE_UP) {
        ui_settings_sheet_hide();
    }
}

static void footer_click_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        ui_settings_sheet_hide();
    }
}

static void brightness_cb(ui_slider_t *slider, int32_t value, void *user_data)
{
    (void)slider;
    (void)user_data;
    if (pg_busy()) {
        return;
    }
    if (value < 1) {
        value = 1;
    }
    s_brightness = (int)value;
    ui_core_backlight_set((uint8_t)value);
    if (dm_system_get_by_id(DM_SYS_SCREEN_BRIGHTNESS) != NULL) {
        knx_value_t v = knx_value_u8((uint8_t)value);
        dm_system_write(DM_SYS_SCREEN_BRIGHTNESS, &v);
    }
}

static void screen_timeout_cb(ui_slider_t *slider, int32_t value, void *user_data)
{
    (void)slider;
    (void)user_data;
    if (pg_busy()) {
        return;
    }
    if (value < 0) {
        value = 0;
    }
    ui_core_screen_timeout_set((uint16_t)value);
}

/* 屏保: idle time from the 无触控熄屏 slider, clock theme from 时钟主题 below.
 * Turning it on also opens 灭屏/亮屏 to 亮屏: the clock needs a lit screen, so the
 * KNX object is written too (as if the switch of this card was tapped). */
static void saver_switch_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    lv_obj_t *sw = lv_event_get_current_target(e);
    bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
    ui_core_saver_set(on);
    if (on && dm_system_get_by_id(DM_SYS_SCREEN_ON) != NULL) {
        knx_value_t v = knx_value_bool(true);
        dm_system_write(DM_SYS_SCREEN_ON, &v);
    }
    refresh_system();
}

static void mute_switch_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    lv_obj_t *sw = lv_event_get_current_target(e);
    audio_manager_set_muted(lv_obj_has_state(sw, LV_STATE_CHECKED));
}

static void local_log_switch_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    lv_obj_t *sw = lv_event_get_current_target(e);
    panel_log_set_local(lv_obj_has_state(sw, LV_STATE_CHECKED));
}

static void uart_log_switch_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    lv_obj_t *sw = lv_event_get_current_target(e);
    panel_log_set_uart(lv_obj_has_state(sw, LV_STATE_CHECKED));
}

static void touch_volume_cb(ui_slider_t *slider, int32_t value, void *user_data)
{
    (void)slider;
    (void)user_data;
    if (pg_busy()) {
        return;
    }
    if (value < 0) {
        value = 0;
    } else if (value > 100) {
        value = 100;
    }
    touch_sound_set_volume((uint8_t)value);
    /* Let the user hear the level they just picked. */
    touch_sound_play();
}

static void haptic_switch_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    lv_obj_t *sw = lv_event_get_current_target(e);
    bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
    haptic_set_enabled(on);
    if (on) {
        haptic_play(); /* let the user feel that the motor is on */
    }
}

static void haptic_intensity_cb(ui_slider_t *slider, int32_t value, void *user_data)
{
    (void)slider;
    (void)user_data;
    if (pg_busy()) {
        return;
    }
    if (value < 0) {
        value = 0;
    } else if (value > 100) {
        value = 100;
    }
    haptic_set_intensity((uint8_t)value);
    /* Feel the level that was just picked (haptic_play() drops the repeats
     * while a waveform is still running). */
    haptic_play();
}

static void system_bool_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    lv_obj_t *sw = lv_event_get_current_target(e);
    dm_system_t id = (dm_system_t)(uintptr_t)lv_event_get_user_data(e);
    bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
    knx_value_t v = knx_value_bool(on);
    dm_system_write(id, &v);
}

/* Programming mode: one tap toggles it, the LED in the middle of the button
 * lights up green while the device answers ETS downloads and stays dark
 * otherwise. */
static void prog_state_apply(bool on)
{
    if (s_ctx.prog_led == NULL || (s_ctx.prog_state_valid && s_ctx.prog_state == on)) {
        return;
    }
    s_ctx.prog_state = on;
    s_ctx.prog_state_valid = true;
    const ui_theme_t *th = ui_theme_get();
    lv_obj_set_style_bg_color(s_ctx.prog_led, on ? th->color.success : th->color.track, 0);
    lv_obj_set_style_border_color(s_ctx.prog_led, on ? th->color.success : th->color.outline, 0);
    lv_obj_set_style_shadow_width(s_ctx.prog_led, on ? 12 : 0, 0);
    if (s_ctx.prog_btn != NULL) {
        lv_obj_set_style_border_color(s_ctx.prog_btn, on ? th->color.success : th->color.outline, 0);
    }
}

static void prog_button_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    knx_service_set_prog_mode(!knx_service_prog_mode());
    prog_state_apply(knx_service_prog_mode());
}

static void sheet_event_cb(const ui_event_t *evt, void *user_data)
{
    (void)user_data;
    if (evt == NULL || s_ctx.root == NULL) {
        return;
    }
    if (evt->type == UI_EVENT_SYSTEM_VALUE) {
        refresh_system();
    } else if (evt->type == UI_EVENT_KNX_STATUS) {
        refresh_knx();
    }
}

static void sheet_tick_cb(lv_timer_t *timer)
{
    (void)timer;
    refresh_system_info();
    ui_network_tick();
    /* Keeps the LED in sync when programming mode is toggled on the device. */
    prog_state_apply(knx_service_prog_mode());
}

/* ---------------- row helpers ---------------- */

static lv_obj_t *info_row(lv_obj_t *parent, const char *name, const char *value)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *row = pg_row(parent);
    if (row == NULL) {
        return NULL;
    }
    lv_obj_set_height(row, SHEET_ROW_HEIGHT - 12);
    pg_label(row, &th->text, name);
    lv_obj_t *label = pg_label(row, &th->text_small, value);
    if (label != NULL) {
        pg_label_fill(label);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_RIGHT, 0);
    }
    return label;
}

/* Info row that opens a dialog when tapped (value text on the right). */
static lv_obj_t *info_row_link(lv_obj_t *parent, const char *name, lv_event_cb_t cb)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *row = pg_row(parent);
    if (row == NULL) {
        return NULL;
    }
    lv_obj_set_height(row, SHEET_ROW_HEIGHT - 12);
    lv_obj_set_clickable(row, true);
    lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, NULL);
    pg_label(row, &th->text, name);
    lv_obj_t *label = pg_label(row, &th->text_small, "");
    if (label != NULL) {
        pg_label_fill(label);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_RIGHT, 0);
    }
    return label;
}

static void task_list_row_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        ui_task_list_open();
    }
}

static void ota_p4_row_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        ui_ota_open(OTA_TARGET_P4);
    }
}

static void ota_pico_row_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        ui_ota_open(OTA_TARGET_PICO);
    }
}

static lv_obj_t *switch_row(lv_obj_t *parent, const char *name, bool on, lv_event_cb_t cb, void *user_data)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *row = pg_row(parent);
    if (row == NULL) {
        return NULL;
    }
    lv_obj_set_height(row, SHEET_ROW_HEIGHT);
    pg_label_fill(pg_label(row, &th->text, name));
    return pg_switch(row, on, cb, user_data);
}

/* ---------------- refresh ---------------- */

static void refresh_theme(void)
{
    if (s_ctx.theme_value != NULL) {
        lv_label_set_text(s_ctx.theme_value, ui_theme_mode() == UI_THEME_LIGHT ? "浅色" : "深色");
    }
}

static void refresh_clock_theme(void)
{
    label_set_if_changed(s_ctx.clock_theme, ui_screensaver_clock_name(ui_screensaver_clock()));
}

static void refresh_system(void)
{
    if (s_ctx.root == NULL) {
        return;
    }
    pg_busy_set(true);
    knx_value_t v;
    memset(&v, 0, sizeof(v));
    if (dm_system_value(DM_SYS_SCREEN_BRIGHTNESS, &v) && v.type == KNX_VAL_UINT8) {
        int value = v.v.u8 > 0 ? v.v.u8 : SETTINGS_BRIGHTNESS_DEFAULT;
        s_brightness = value;
        if (s_ctx.brightness != NULL) {
            ui_slider_set_value(s_ctx.brightness, value);
        }
    }
    if (s_ctx.saver_sw != NULL) {
        pg_switch_set_on(s_ctx.saver_sw, ui_core_saver());
    }
    if (s_ctx.screen_on_sw != NULL) {
        /* 亮屏 is forced while the screensaver is on; the object follows it, so
         * the switch shows what the panel is doing even before ETS writes it. */
        bool on = ui_core_screen_always_on();
        if (dm_system_value(DM_SYS_SCREEN_ON, &v)) {
            on = v.v.boolean || ui_core_saver();
        }
        pg_switch_set_on(s_ctx.screen_on_sw, on);
    }
    refresh_clock_theme();
    if (s_ctx.mute_sw != NULL) {
        pg_switch_set_on(s_ctx.mute_sw, audio_manager_muted());
    }
    if (s_ctx.touch_volume != NULL) {
        ui_slider_set_value(s_ctx.touch_volume, (int32_t)touch_sound_volume());
    }
    if (s_ctx.lock_sw != NULL && dm_system_value(DM_SYS_SCREEN_LOCK, &v)) {
        pg_switch_set_on(s_ctx.lock_sw, v.v.boolean);
    }
    if (s_ctx.prox_sw != NULL && dm_system_value(DM_SYS_PROXIMITY_ENABLE, &v)) {
        pg_switch_set_on(s_ctx.prox_sw, v.v.boolean);
    }
    pg_busy_set(false);
    refresh_haptic();
}

/* 振动 of the 触控感知 card: the driver owns the values, the sheet only shows
 * them (also after the effect / motor dialog changed one of them). */
static void refresh_haptic(void)
{
    if (s_ctx.root == NULL) {
        return;
    }
    pg_busy_set(true);
    if (s_ctx.haptic_sw != NULL) {
        pg_switch_set_on(s_ctx.haptic_sw, haptic_enabled());
    }
    if (s_ctx.haptic_intensity != NULL) {
        ui_slider_set_value(s_ctx.haptic_intensity, (int32_t)haptic_intensity());
    }
    label_set_if_changed(s_ctx.haptic_effect, haptic_effect_name(haptic_effect_index()));
    label_set_if_changed(s_ctx.haptic_motor, haptic_motor_name(haptic_motor()));
    pg_busy_set(false);
}

/* The sheet refreshes once per second; setting the text unconditionally would
 * invalidate the label (and redraw it) even when nothing changed. */
static void label_set_if_changed(lv_obj_t *label, const char *text)
{
    if (label == NULL) {
        return;
    }
    const char *cur = lv_label_get_text(label);
    if (cur != NULL && strcmp(cur, text) == 0) {
        return;
    }
    lv_label_set_text(label, text);
}

static void refresh_knx(void)
{
    if (s_ctx.root == NULL) {
        return;
    }
    knx_service_status_t st;
    memset(&st, 0, sizeof(st));
    knx_service_get_status(&st);
    char buf[64];
    char addr[16] = "--";
    if (st.own_addr != KNX_ADDR_UNBOUND && st.own_addr != 0xFFFF) {
        knx_phys_addr_format(st.own_addr, addr, sizeof(addr));
    }
    if (s_ctx.knx_state != NULL) {
        label_set_if_changed(s_ctx.knx_state, st.online ? "在线" : "离线");
    }
    if (s_ctx.knx_addr != NULL) {
        label_set_if_changed(s_ctx.knx_addr, st.own_addr == KNX_ADDR_UNBOUND ? "未编程" : addr);
    }
    prog_state_apply(st.prog_mode);
    if (s_ctx.sys_knx != NULL) {
        snprintf(buf, sizeof(buf), "%s · %s · PA %s · RX %u / TX %u", st.configured ? "已配置" : "未配置",
                 st.online ? "在线" : "离线", st.own_addr == KNX_ADDR_UNBOUND ? "未编程" : addr,
                 (unsigned)st.rx_frames, (unsigned)st.tx_frames);
        label_set_if_changed(s_ctx.sys_knx, buf);
    }
}

static void refresh_system_info(void)
{
    if (s_ctx.root == NULL) {
        return;
    }
    char buf[96];
    if (s_ctx.sys_uptime != NULL) {
        uint32_t sec = (uint32_t)(esp_timer_get_time() / 1000000LL);
        snprintf(buf, sizeof(buf), "%u:%02u:%02u", (unsigned)(sec / 3600), (unsigned)((sec % 3600) / 60),
                 (unsigned)(sec % 60));
        label_set_if_changed(s_ctx.sys_uptime, buf);
    }
    if (s_ctx.sys_ram != NULL) {
        size_t free_b = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
        size_t total_b = heap_caps_get_total_size(MALLOC_CAP_INTERNAL);
        size_t min_b = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
        snprintf(buf, sizeof(buf), "%.0f / %.0f KB（最低 %.0f KB）", (double)free_b / 1024.0,
                 (double)total_b / 1024.0, (double)min_b / 1024.0);
        label_set_if_changed(s_ctx.sys_ram, buf);
    }
    if (s_ctx.sys_psram != NULL) {
        if (esp_psram_is_initialized()) {
            size_t total_b = esp_psram_get_size();
            size_t free_b = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
            snprintf(buf, sizeof(buf), "%.1f / %.1f MB", (double)free_b / (1024.0 * 1024.0),
                     (double)total_b / (1024.0 * 1024.0));
        } else {
            snprintf(buf, sizeof(buf), "未检测到");
        }
        label_set_if_changed(s_ctx.sys_psram, buf);
    }
    if (s_ctx.sys_cp_chip != NULL) {
        wifi_hosted_cp_info_t cp;
        memset(&cp, 0, sizeof(cp));
        if (wifi_hosted_cp_info(&cp) && cp.chip[0] != '\0') {
            snprintf(buf, sizeof(buf), "ESP32-PICO-D4 · %s", cp.chip);
        } else {
            snprintf(buf, sizeof(buf), "ESP32-PICO-D4（未读取）");
        }
        label_set_if_changed(s_ctx.sys_cp_chip, buf);
    }
    if (s_ctx.sys_cp_fw != NULL) {
        wifi_hosted_cp_info_t cp;
        memset(&cp, 0, sizeof(cp));
        if (wifi_hosted_cp_info(&cp)) {
            if (cp.hosted[0] != '\0') {
                snprintf(buf, sizeof(buf), "ESP-Hosted %s", cp.hosted);
            } else {
                snprintf(buf, sizeof(buf), "--");
            }
        } else {
            snprintf(buf, sizeof(buf), "未读取（协处理器上电后获取）");
        }
        label_set_if_changed(s_ctx.sys_cp_fw, buf);
    }
    if (s_ctx.sys_stacks != NULL) {
        char tasks[96];
        ui_task_list_summary(tasks, sizeof(tasks));
        label_set_if_changed(s_ctx.sys_stacks, tasks);
    }
    if (s_ctx.sys_flash != NULL) {
        if (font_storage_is_ready()) {
            snprintf(buf, sizeof(buf), "%.0f / %.0f KB（剩余 %.0f KB）",
                     (double)font_storage_used_bytes() / 1024.0, (double)font_storage_total_bytes() / 1024.0,
                     (double)font_storage_free_bytes() / 1024.0);
        } else {
            snprintf(buf, sizeof(buf), "未就绪");
        }
        label_set_if_changed(s_ctx.sys_flash, buf);
    }
    if (s_ctx.sys_ota != NULL) {
        const char *part = ota_service_running_partition();
        snprintf(buf, sizeof(buf), "%s（A/B 双系统）", part[0] != '\0' ? part : "--");
        label_set_if_changed(s_ctx.sys_ota, buf);
    }
    if (s_ctx.ota_p4 != NULL) {
        snprintf(buf, sizeof(buf), "%s", FIRMWARE_VERSION);
        label_set_if_changed(s_ctx.ota_p4, buf);
    }
    if (s_ctx.ota_pico != NULL) {
        wifi_hosted_cp_info_t cp;
        memset(&cp, 0, sizeof(cp));
        if (wifi_hosted_cp_info(&cp) && cp.hosted[0] != '\0') {
            snprintf(buf, sizeof(buf), "ESP-Hosted %s", cp.hosted);
        } else {
            snprintf(buf, sizeof(buf), "--");
        }
        label_set_if_changed(s_ctx.ota_pico, buf);
    }
}

static void refresh_all(void)
{
    refresh_theme();
    refresh_system();
    refresh_knx();
    refresh_system_info();
}

/* ---------------- content ---------------- */

static void build_appearance(lv_obj_t *root)
{
    const ui_theme_t *th = ui_theme_get();
    pg_section(root, "外观", NULL);
    lv_obj_t *card = pg_card(root);
    if (card == NULL) {
        return;
    }
    lv_obj_t *row = pg_row_start(card);
    if (row == NULL) {
        return;
    }
    pg_icon_box(row, "主", th->color.primary, 44);
    lv_obj_t *col = pg_column(row);
    if (col != NULL) {
        lv_obj_set_flex_grow(col, 1);
        pg_label(col, &th->text, "界面主题");
        s_ctx.theme_value = pg_label(col, &th->text_small, "深色");
    }
    s_ctx.theme_btn = ui_button_create(row, NULL, "切换", UI_BUTTON_STYLE_SECONDARY, theme_button_cb, NULL);
    lv_obj_t *button = ui_button_obj(s_ctx.theme_btn);
    if (button != NULL) {
        lv_obj_set_height(button, 44);
        lv_obj_set_style_min_height(button, 44, 0);
    }
}

static void build_screen(lv_obj_t *root)
{
    bool has_brightness = dm_system_get_by_id(DM_SYS_SCREEN_BRIGHTNESS) != NULL;
    bool has_on = dm_system_get_by_id(DM_SYS_SCREEN_ON) != NULL;
    bool has_lock = dm_system_get_by_id(DM_SYS_SCREEN_LOCK) != NULL;
    bool has_prox = dm_system_get_by_id(DM_SYS_PROXIMITY_ENABLE) != NULL;
    pg_section(root, "屏幕", NULL);
    lv_obj_t *card = pg_card(root);
    if (card == NULL) {
        return;
    }
    int brightness = SETTINGS_BRIGHTNESS_DEFAULT;
    knx_value_t v;
    memset(&v, 0, sizeof(v));
    if (has_brightness && dm_system_value(DM_SYS_SCREEN_BRIGHTNESS, &v) && v.v.u8 > 0) {
        brightness = v.v.u8;
    }
    s_brightness = brightness;
    s_ctx.brightness = ui_slider_create(card, NULL, "屏幕亮度", 1, 100, brightness, "%", brightness_cb,
                                        NULL);
    /* 屏幕未触控熄屏时间 (0 = 常亮), unit seconds. */
    s_ctx.screen_timeout = ui_slider_create(card, NULL, "无触控熄屏", 0, SETTINGS_SCREEN_TIMEOUT_MAX,
                                            (int32_t)ui_core_screen_timeout(), "s", screen_timeout_cb, NULL);
    /* 屏保: after the no-touch timeout above the panel shows the clock of the
     * 时钟主题 row instead of switching the screen off. */
    s_ctx.saver_sw = switch_row(card, "屏保", ui_core_saver(), saver_switch_cb, NULL);
    s_ctx.clock_theme = info_row_link(card, "时钟主题", clock_theme_row_cb);
    if (has_on) {
        const dm_system_field_t *f = dm_system_get_by_id(DM_SYS_SCREEN_ON);
        /* No value from the bus / ETS yet: show what the panel is doing
         * (灭屏, i.e. the no-touch timeout is in charge). */
        bool on = ui_core_screen_always_on();
        if (dm_system_value(DM_SYS_SCREEN_ON, &v)) {
            on = v.v.boolean || ui_core_saver();
        }
        s_ctx.screen_on_sw =
            switch_row(card, f != NULL ? f->name : "灭屏/亮屏", on, system_bool_cb, (void *)(uintptr_t)DM_SYS_SCREEN_ON);
    }
    if (has_lock) {
        const dm_system_field_t *f = dm_system_get_by_id(DM_SYS_SCREEN_LOCK);
        bool on = false;
        if (dm_system_value(DM_SYS_SCREEN_LOCK, &v)) {
            on = v.v.boolean;
        }
        s_ctx.lock_sw =
            switch_row(card, f != NULL ? f->name : "整机屏锁", on, system_bool_cb, (void *)(uintptr_t)DM_SYS_SCREEN_LOCK);
    }
    if (has_prox) {
        bool on = false;
        if (dm_system_value(DM_SYS_PROXIMITY_ENABLE, &v)) {
            on = v.v.boolean;
        }
        s_ctx.prox_sw = switch_row(card, "靠近感应", on, system_bool_cb,
                                   (void *)(uintptr_t)DM_SYS_PROXIMITY_ENABLE);
    }
}

/* ---------------- haptic dialogs (振动效果 / 振动电机) ---------------- */

#define HAPTIC_ROW_HEIGHT 56

typedef struct {
    lv_obj_t *dlg;
    lv_obj_t *list;
    bool motor; /* which list is on screen: 振动电机 (true) or 振动效果 (false) */
} haptic_dlg_t;

static haptic_dlg_t s_hd;

static void haptic_dlg_build(void);

static void haptic_dlg_close(void)
{
    if (s_hd.dlg != NULL) {
        lv_obj_delete(s_hd.dlg);
    }
    memset(&s_hd, 0, sizeof(s_hd));
}

static void haptic_dlg_close_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        haptic_dlg_close();
    }
}

/* A choice of the list: select it, let the user feel it, move the highlight. */
static void haptic_row_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_hd.motor) {
        haptic_set_motor(index == 0 ? HAPTIC_MOTOR_ECM : HAPTIC_MOTOR_LRA);
    } else {
        haptic_set_effect(index);
    }
    haptic_play();
    refresh_haptic();
    haptic_dlg_build();
}

/* One full width choice of the list; the current one uses the primary style. */
static void haptic_row(lv_obj_t *parent, const char *name, bool active, int index)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *btn = lv_button_create(parent);
    if (btn == NULL) {
        return;
    }
    lv_obj_remove_style_all(btn);
    lv_obj_add_style(btn, active ? &th->button : &th->button_secondary, 0);
    lv_obj_add_style(btn, active ? &th->button_pressed : &th->button_secondary_pressed, LV_STATE_PRESSED);
    lv_obj_set_size(btn, LV_PCT(100), HAPTIC_ROW_HEIGHT);
    lv_obj_set_style_pad_hor(btn, 16, 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(btn, false);
    lv_obj_add_event_cb(btn, haptic_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)index);
    lv_obj_t *label = lv_label_create(btn);
    if (label != NULL) {
        lv_obj_set_style_text_font(label, th->font.body, 0);
        lv_obj_set_style_text_color(label, active ? th->color.on_primary : th->color.text, 0);
        lv_label_set_text(label, name);
    }
}

static void haptic_dlg_build(void)
{
    if (s_hd.list == NULL) {
        return;
    }
    lv_obj_clean(s_hd.list);
    if (s_hd.motor) {
        for (int i = HAPTIC_MOTOR_ECM; i <= HAPTIC_MOTOR_LRA; i++) {
            haptic_row(s_hd.list, haptic_motor_name((haptic_motor_t)i), haptic_motor() == (haptic_motor_t)i, i);
        }
        return;
    }
    int current = haptic_effect_index();
    for (int i = 0; i < haptic_effect_count(); i++) {
        haptic_row(s_hd.list, haptic_effect_name(i), i == current, i);
    }
}

static void haptic_dlg_open(bool motor)
{
    const ui_theme_t *th = ui_theme_get();
    haptic_dlg_close();

    lv_obj_t *dlg = lv_obj_create(lv_layer_top());
    if (dlg == NULL) {
        return;
    }
    lv_obj_remove_style_all(dlg);
    lv_obj_set_size(dlg, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(dlg, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(dlg, LV_OPA_50, 0);
    lv_obj_set_flex_flow(dlg, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(dlg, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(dlg, th->metrics.screen_pad, 0);
    lv_obj_set_scrollable(dlg, false);

    lv_obj_t *card = lv_obj_create(dlg);
    if (card == NULL) {
        lv_obj_delete(dlg);
        return;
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

    lv_obj_t *title = lv_label_create(card);
    if (title != NULL) {
        lv_obj_set_style_text_color(title, th->color.text, 0);
        lv_obj_set_style_text_font(title, th->font.title, 0);
        lv_label_set_text(title, motor ? "振动电机" : "振动效果");
    }
    lv_obj_t *hint = lv_label_create(card);
    if (hint != NULL) {
        lv_obj_set_style_text_color(hint, th->color.text_muted, 0);
        lv_obj_set_style_text_font(hint, th->font.small, 0);
        lv_label_set_text(hint, motor ? "选择面板上的振动马达，点选即试振" : "点选即试振，可连续对比");
    }

    lv_obj_t *list = lv_obj_create(card);
    if (list == NULL) {
        lv_obj_delete(dlg);
        return;
    }
    lv_obj_remove_style_all(list);
    lv_obj_set_width(list, LV_PCT(100));
    lv_obj_set_flex_grow(list, 1);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(list, 8, 0);
    lv_obj_set_scrollable(list, true);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);

    lv_obj_t *footer = pg_row(card);
    if (footer != NULL) {
        lv_obj_set_height(footer, 52);
        pg_pill(footer, "关闭", false, haptic_dlg_close_cb, NULL);
    }

    s_hd.dlg = dlg;
    s_hd.list = list;
    s_hd.motor = motor;
    haptic_dlg_build();
}

static void haptic_effect_row_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        haptic_dlg_open(false);
    }
}

static void haptic_motor_row_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        haptic_dlg_open(true);
    }
}

/* ---------------- 时钟主题 dialog (screensaver clock) ---------------- */

static lv_obj_t *s_clock_dlg;

static const char *const k_clock_hint[UI_SAVER_CLOCK_COUNT] = {
    "深色表盘 · 白色秒针",
    "白色表盘 · 数字刻度",
    "大号数字 · 中文日期",
};

static void clock_dlg_close(void)
{
    if (s_clock_dlg != NULL) {
        lv_obj_delete(s_clock_dlg);
        s_clock_dlg = NULL;
    }
}

static void clock_dlg_close_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        clock_dlg_close();
    }
}

static void clock_dlg_row_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    ui_screensaver_clock_set((ui_saver_clock_t)index);
    refresh_clock_theme();
    clock_dlg_open(); /* rebuild the list so the highlight follows */
}

/* One choice of the list: theme name, hint under it; the current one is
 * highlighted with the primary style. */
static void clock_dlg_row(lv_obj_t *parent, int index, bool active)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *btn = lv_button_create(parent);
    if (btn == NULL) {
        return;
    }
    lv_obj_remove_style_all(btn);
    lv_obj_add_style(btn, active ? &th->button : &th->button_secondary, 0);
    lv_obj_add_style(btn, active ? &th->button_pressed : &th->button_secondary_pressed, LV_STATE_PRESSED);
    lv_obj_set_size(btn, LV_PCT(100), HAPTIC_ROW_HEIGHT + 12);
    lv_obj_set_style_pad_hor(btn, 16, 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(btn, false);
    lv_obj_add_event_cb(btn, clock_dlg_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)index);
    lv_obj_t *name = lv_label_create(btn);
    if (name != NULL) {
        lv_obj_set_style_text_font(name, th->font.body, 0);
        lv_obj_set_style_text_color(name, active ? th->color.on_primary : th->color.text, 0);
        lv_obj_set_width(name, LV_PCT(100));
        lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_LEFT, 0);
        lv_label_set_text(name, ui_screensaver_clock_name((ui_saver_clock_t)index));
    }
    lv_obj_t *hint = lv_label_create(btn);
    if (hint != NULL) {
        lv_obj_set_style_text_font(hint, th->font.small, 0);
        lv_obj_set_style_text_color(hint, active ? th->color.on_primary : th->color.text_muted, 0);
        lv_obj_set_width(hint, LV_PCT(100));
        lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_LEFT, 0);
        lv_label_set_text(hint, k_clock_hint[index]);
    }
}

static void clock_dlg_open(void)
{
    const ui_theme_t *th = ui_theme_get();
    clock_dlg_close();

    lv_obj_t *dlg = lv_obj_create(lv_layer_top());
    if (dlg == NULL) {
        return;
    }
    lv_obj_remove_style_all(dlg);
    lv_obj_set_size(dlg, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(dlg, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(dlg, LV_OPA_50, 0);
    lv_obj_set_flex_flow(dlg, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(dlg, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(dlg, th->metrics.screen_pad, 0);
    lv_obj_set_scrollable(dlg, false);

    lv_obj_t *card = lv_obj_create(dlg);
    if (card == NULL) {
        lv_obj_delete(dlg);
        return;
    }
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, LV_PCT(92), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(card, th->color.surface, 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, th->metrics.card_radius, 0);
    lv_obj_set_style_pad_all(card, th->metrics.card_pad, 0);
    lv_obj_set_style_pad_row(card, 8, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scrollable(card, false);

    lv_obj_t *title = lv_label_create(card);
    if (title != NULL) {
        lv_obj_set_style_text_color(title, th->color.text, 0);
        lv_obj_set_style_text_font(title, th->font.title, 0);
        lv_label_set_text(title, "时钟主题");
    }
    lv_obj_t *sub = lv_label_create(card);
    if (sub != NULL) {
        lv_obj_set_style_text_color(sub, th->color.text_muted, 0);
        lv_obj_set_style_text_font(sub, th->font.small, 0);
        lv_label_set_text(sub, "屏保显示的时钟");
    }

    lv_obj_t *list = lv_obj_create(card);
    if (list == NULL) {
        lv_obj_delete(dlg);
        return;
    }
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(list, 8, 0);
    lv_obj_set_scrollable(list, false);

    ui_saver_clock_t current = ui_screensaver_clock();
    for (int i = 0; i < UI_SAVER_CLOCK_COUNT; i++) {
        clock_dlg_row(list, i, current == (ui_saver_clock_t)i);
    }

    lv_obj_t *footer = pg_row(card);
    if (footer != NULL) {
        lv_obj_set_height(footer, 52);
        pg_pill(footer, "关闭", false, clock_dlg_close_cb, NULL);
    }

    s_clock_dlg = dlg;
}

static void clock_theme_row_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        clock_dlg_open();
    }
}

/* 触控感知: the amplifier mute (which also silences the touch clicks), the
 * touch click volume and the DRV2605 vibration. There is no separate touch
 * sound switch any more: volume 0 is silent. */
static void build_touch(lv_obj_t *root)
{
    pg_section(root, "触控感知", NULL);
    lv_obj_t *card = pg_card(root);
    if (card == NULL) {
        return;
    }
    /* 静音: switches the TC8002D amplifier enable (SHUTDOWN pin) as a whole -
     * the panel speaker is silent while it is on, touch sound included. */
    s_ctx.mute_sw = switch_row(card, "静音（关闭功放）", audio_manager_muted(), mute_switch_cb, NULL);
    s_ctx.touch_volume = ui_slider_create(card, NULL, "触控音量", 0, 100, (int32_t)touch_sound_volume(), "%",
                                          touch_volume_cb, NULL);
    /* 振动: the DRV2605 of the main board. 振动效果 and 振动电机 open a list
     * dialog and show the current choice on the right of the row. */
    s_ctx.haptic_sw = switch_row(card, "振动", haptic_enabled(), haptic_switch_cb, NULL);
    s_ctx.haptic_intensity = ui_slider_create(card, NULL, "振动强度", 0, 100, (int32_t)haptic_intensity(), "%",
                                              haptic_intensity_cb, NULL);
    s_ctx.haptic_effect = info_row_link(card, "振动效果", haptic_effect_row_cb);
    s_ctx.haptic_motor = info_row_link(card, "振动电机", haptic_motor_row_cb);
}

/* 日志: 本地日志 writes the log to /sdcard/log, 串口日志 to the USB console.
 * Both can be switched off on a production unit. */
static void build_log(lv_obj_t *root)
{
    pg_section(root, "日志", NULL);
    lv_obj_t *card = pg_card(root);
    if (card == NULL) {
        return;
    }
    s_ctx.local_log_sw = switch_row(card, "本地日志", panel_log_local(), local_log_switch_cb, NULL);
    s_ctx.uart_log_sw = switch_row(card, "串口日志", panel_log_uart(), uart_log_switch_cb, NULL);
}

static void build_prog_row(lv_obj_t *card)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *row = pg_row(card);
    if (row == NULL) {
        return;
    }
    lv_obj_set_height(row, SHEET_ROW_HEIGHT);
    pg_label_fill(pg_label(row, &th->text, "编程模式"));

    lv_obj_t *btn = lv_button_create(row);
    if (btn != NULL) {
        lv_obj_remove_style_all(btn);
        lv_obj_add_style(btn, &th->button_secondary, 0);
        lv_obj_add_style(btn, &th->button_secondary_pressed, LV_STATE_PRESSED);
        lv_obj_set_size(btn, PROG_BTN_WIDTH, PROG_BTN_HEIGHT);
        lv_obj_set_style_border_width(btn, 2, 0);
        lv_obj_set_style_border_color(btn, th->color.outline, 0);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(btn, false);
        lv_obj_add_event_cb(btn, prog_button_cb, LV_EVENT_CLICKED, NULL);
        s_ctx.prog_btn = btn;

        lv_obj_t *led = lv_obj_create(btn);
        if (led != NULL) {
            lv_obj_remove_style_all(led);
            lv_obj_set_size(led, PROG_LED_SIZE, PROG_LED_SIZE);
            lv_obj_set_style_radius(led, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_opa(led, LV_OPA_COVER, 0);
            lv_obj_set_style_bg_color(led, th->color.track, 0);
            lv_obj_set_style_border_width(led, 2, 0);
            lv_obj_set_style_border_color(led, th->color.outline, 0);
            lv_obj_set_style_shadow_color(led, th->color.success, 0);
            lv_obj_set_style_shadow_opa(led, LV_OPA_70, 0);
            lv_obj_set_scrollable(led, false);
            s_ctx.prog_led = led;
        }
    }
    s_ctx.prog_state_valid = false;
    prog_state_apply(knx_service_prog_mode());
}

static void build_knx(lv_obj_t *root)
{
    pg_section(root, "KNX", NULL);
    lv_obj_t *card = pg_card(root);
    if (card == NULL) {
        return;
    }
    s_ctx.knx_state = info_row(card, "总线状态", "--");
    s_ctx.knx_addr = info_row(card, "物理地址", "--");
    build_prog_row(card);
}

static const char *reset_reason_text(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON:
        return "上电复位";
    case ESP_RST_SW:
        return "软件复位";
    case ESP_RST_PANIC:
        return "异常复位";
    case ESP_RST_INT_WDT:
        return "中断看门狗";
    case ESP_RST_TASK_WDT:
        return "任务看门狗";
    case ESP_RST_WDT:
        return "看门狗";
    case ESP_RST_DEEPSLEEP:
        return "深睡唤醒";
    case ESP_RST_BROWNOUT:
        return "欠压复位";
    case ESP_RST_EXT:
        return "外部复位";
#ifdef ESP_RST_USB
    case ESP_RST_USB:
        return "USB 复位";
#endif
    default:
        return "其他";
    }
}

/* 固件升级: the two OTA targets. Each row opens the firmware file picker of
 * ui_ota.c; the right hand side shows the version that is currently running. */
static void build_ota(lv_obj_t *root)
{
    const ui_theme_t *th = ui_theme_get();
    pg_section(root, "固件升级", NULL);
    lv_obj_t *card = pg_card(root);
    if (card == NULL) {
        return;
    }
    s_ctx.ota_p4 = info_row_link(card, "面板固件（ESP32-P4）", ota_p4_row_cb);
    s_ctx.ota_pico = info_row_link(card, "协处理器固件（ESP32-PICO-D4）", ota_pico_row_cb);
    lv_obj_t *hint = pg_label(card, &th->text_small,
                              "把 .bin 固件放到 SD 卡的 /firmware 目录（或根目录），点上面两行选文件升级。"
                              "两块芯片都是 A/B 双系统，升级失败自动回滚，不会变砖。");
    if (hint != NULL) {
        lv_obj_set_width(hint, LV_PCT(100));
        lv_label_set_long_mode(hint, LV_LABEL_LONG_MODE_WRAP);
    }
}

static void build_system_info(lv_obj_t *root)
{
    pg_section(root, "系统信息", NULL);
    lv_obj_t *card = pg_card(root);
    if (card == NULL) {
        return;
    }
    const esp_app_desc_t *app = esp_app_get_description();
    char buf[96];
    if (app != NULL) {
        snprintf(buf, sizeof(buf), "%s", app->project_name);
        info_row(card, "固件", buf);
        snprintf(buf, sizeof(buf), "%s (%s)", FIRMWARE_VERSION, app->version);
        info_row(card, "固件版本", buf);
    } else {
        info_row(card, "固件版本", FIRMWARE_VERSION);
    }
    esp_chip_info_t chip;
    memset(&chip, 0, sizeof(chip));
    esp_chip_info(&chip);
    snprintf(buf, sizeof(buf), "ESP32-P4 v%u.%u · %u 核 · %d MHz", (unsigned)(chip.revision / 100),
             (unsigned)(chip.revision % 100), (unsigned)chip.cores, (int)CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    info_row(card, "芯片", buf);
    s_ctx.sys_cp_chip = info_row(card, "协处理器", "--");
    s_ctx.sys_cp_fw = info_row(card, "协处理器固件", "--");

    s_ctx.sys_uptime = info_row(card, "运行时间", "--");
    s_ctx.sys_ram = info_row(card, "内部 RAM", "--");
    s_ctx.sys_psram = info_row(card, "PSRAM", "--");
    s_ctx.sys_stacks = info_row_link(card, "任务栈", task_list_row_cb);
    s_ctx.sys_ota = info_row(card, "启动分区", "--");
    s_ctx.sys_flash = info_row(card, "字库存储", "--");
    s_ctx.sys_knx = info_row(card, "KNX 总线", "--");
    info_row(card, "复位原因", reset_reason_text(esp_reset_reason()));
    snprintf(buf, sizeof(buf), "%dx%d RGB565 · 触摸 %s", (int)ui_core_hor_res(), (int)ui_core_ver_res(),
             board_touch_is_available() ? "FT6336U 就绪" : "未检测到");
    info_row(card, "显示", buf);
    snprintf(buf, sizeof(buf), "LVGL %d.%d.%d", LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH);
    info_row(card, "界面库", buf);
}

/* ---------------- layout ---------------- */

static void build_header(lv_obj_t *root)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *header = pg_flat(root);
    if (header == NULL) {
        return;
    }
    lv_obj_set_size(header, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(header, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(header, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_top(header, 10, 0);
    lv_obj_set_style_pad_bottom(header, 6, 0);
    lv_obj_set_style_pad_row(header, 8, 0);

    /* Grab handle, like the top of a phone control centre. */
    lv_obj_t *grab = lv_obj_create(header);
    if (grab != NULL) {
        lv_obj_remove_style_all(grab);
        lv_obj_set_size(grab, 72, 6);
        lv_obj_set_style_radius(grab, 3, 0);
        lv_obj_set_style_bg_color(grab, th->color.outline, 0);
        lv_obj_set_style_bg_opa(grab, LV_OPA_COVER, 0);
        lv_obj_set_scrollable(grab, false);
    }

    lv_obj_t *row = pg_row(header);
    if (row == NULL) {
        return;
    }
    lv_obj_set_style_pad_hor(row, th->metrics.screen_pad, 0);
    pg_label(row, &th->text_title, "设置");
    s_ctx.close_btn = ui_button_create(row, NULL, "收起", UI_BUTTON_STYLE_SECONDARY, close_button_cb, NULL);
    lv_obj_t *button = ui_button_obj(s_ctx.close_btn);
    if (button != NULL) {
        lv_obj_set_height(button, 44);
        lv_obj_set_style_min_height(button, 44, 0);
    }
}

static void build_footer(lv_obj_t *root)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *footer = pg_flat(root);
    if (footer == NULL) {
        return;
    }
    lv_obj_set_size(footer, LV_PCT(100), 44);
    lv_obj_set_flex_flow(footer, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(footer, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(footer, 6, 0);
    lv_obj_set_clickable(footer, true);
    lv_obj_add_event_cb(footer, footer_click_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *icon = pg_label(footer, &th->text_icon_small, LV_SYMBOL_UP);
    if (icon != NULL) {
        lv_obj_set_style_text_font(icon, th->font.icon, 0);
    }
    pg_label(footer, &th->text_small, "上滑收起");
}

void ui_settings_sheet_attach(lv_obj_t *parent)
{
    if (parent == NULL || s_ctx.root != NULL) {
        return;
    }
    memset(&s_ctx, 0, sizeof(s_ctx));
    const ui_theme_t *th = ui_theme_get();

    lv_obj_t *root = lv_obj_create(parent);
    if (root == NULL) {
        return;
    }
    s_ctx.root = root;
    /* The sheet floats over the whole screen: the navigation root lays its
     * children out with flex, so keep the sheet out of that layout, and offset
     * it by the parent padding to cover the screen pixel exactly. */
    lv_obj_set_floating(root, true);
    lv_obj_set_size(root, ui_core_hor_res(), ui_core_ver_res());
    lv_obj_set_pos(root, -lv_obj_get_style_pad_left(parent, LV_PART_MAIN),
                   -lv_obj_get_style_pad_top(parent, LV_PART_MAIN));
    lv_obj_set_style_bg_color(root, th->color.bg, 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(root, 0, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_shadow_width(root, 0, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(root, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_gesture_bubble(root, false);
    lv_obj_add_event_cb(root, sheet_gesture_cb, LV_EVENT_GESTURE_UP, NULL);

    build_header(root);

    lv_obj_t *content = pg_flat(root);
    if (content != NULL) {
        lv_obj_set_width(content, LV_PCT(100));
        lv_obj_set_flex_grow(content, 1);
        lv_obj_set_style_pad_hor(content, th->metrics.screen_pad, 0);
        lv_obj_set_style_pad_ver(content, 4, 0);
        lv_obj_set_style_pad_row(content, 12, 0);
        lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(content, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_scrollable(content, true);
        lv_obj_set_scroll_dir(content, LV_DIR_VER);

        build_appearance(content);
        build_screen(content);
        build_touch(content);
        build_log(content);
        ui_network_build(content);
        build_knx(content);
        build_ota(content);
        build_system_info(content);
    }

    build_footer(root);

    lv_obj_update_layout(root);
    int32_t height = lv_obj_get_height(root);
    if (height <= 0) {
        height = 720;
    }
    s_ctx.height = height;
    lv_obj_set_style_translate_y(root, -height, 0);
    lv_obj_set_hidden(root, true);

    ui_event_subscribe(UI_EVENT_SYSTEM_VALUE, sheet_event_cb, NULL);
    ui_event_subscribe(UI_EVENT_KNX_STATUS, sheet_event_cb, NULL);
    refresh_all();
}

void ui_settings_sheet_detach(void)
{
    if (s_ctx.root == NULL) {
        return;
    }
    ui_event_unsubscribe(UI_EVENT_SYSTEM_VALUE, sheet_event_cb, NULL);
    ui_event_unsubscribe(UI_EVENT_KNX_STATUS, sheet_event_cb, NULL);
    haptic_dlg_close();
    clock_dlg_close();
    ui_network_detach();
    if (s_ctx.tick != NULL) {
        lv_timer_delete(s_ctx.tick);
        s_ctx.tick = NULL;
    }
    lv_anim_delete(s_ctx.root, sheet_anim_cb);
    if (s_ctx.brightness != NULL) {
        ui_slider_destroy(s_ctx.brightness);
        s_ctx.brightness = NULL;
    }
    if (s_ctx.screen_timeout != NULL) {
        ui_slider_destroy(s_ctx.screen_timeout);
        s_ctx.screen_timeout = NULL;
    }
    if (s_ctx.touch_volume != NULL) {
        ui_slider_destroy(s_ctx.touch_volume);
        s_ctx.touch_volume = NULL;
    }
    if (s_ctx.haptic_intensity != NULL) {
        ui_slider_destroy(s_ctx.haptic_intensity);
        s_ctx.haptic_intensity = NULL;
    }
    if (s_ctx.theme_btn != NULL) {
        ui_button_destroy(s_ctx.theme_btn);
        s_ctx.theme_btn = NULL;
    }
    if (s_ctx.close_btn != NULL) {
        ui_button_destroy(s_ctx.close_btn);
        s_ctx.close_btn = NULL;
    }
    lv_obj_t *root = s_ctx.root;
    s_ctx.root = NULL;
    lv_obj_delete(root);
    memset(&s_ctx, 0, sizeof(s_ctx));
}

void ui_settings_sheet_show(void)
{
    if (s_ctx.root == NULL || s_ctx.visible) {
        return;
    }
    s_ctx.visible = true;
    refresh_all();
    lv_obj_set_hidden(s_ctx.root, false);
    lv_obj_move_foreground(s_ctx.root);
    sheet_animate(0, NULL);
    if (s_ctx.tick == NULL) {
        s_ctx.tick = lv_timer_create(sheet_tick_cb, 1000, NULL);
    }
}

void ui_settings_sheet_hide(void)
{
    if (s_ctx.root == NULL || !s_ctx.visible) {
        return;
    }
    s_ctx.visible = false;
    if (s_ctx.tick != NULL) {
        lv_timer_delete(s_ctx.tick);
        s_ctx.tick = NULL;
    }
    sheet_animate(-s_ctx.height, sheet_hide_done_cb);
}

bool ui_settings_sheet_is_visible(void)
{
    return s_ctx.visible;
}


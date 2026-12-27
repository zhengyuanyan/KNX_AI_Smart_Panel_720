/* Network section of the settings sheet: Wi-Fi and Bluetooth switches, the
 * access point picker with its on-screen password keyboard and the list of
 * pairable Bluetooth speakers.
 *
 * Both radios live on the ESP32-PICO-D4 co-processor, which the ESP32-P4 keeps
 * powered off (EN low) until one of the switches is turned on, so every switch
 * action runs in a worker task: the co-processor bring-up blocks for a couple
 * of seconds and must not freeze the touch UI. */
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_log.h"
#include "lvgl.h"

#include "ui_theme.h"
#include "ui_pages_common.h"
#include "wifi_hosted.h"
#include "bt_audio.h"
#include "ui_network.h"
#include "ui_ime_keyboard.h"

#define TAG "ui_network"

#define NET_DIALOG_REFRESH_MS 500
#define NET_ROW_HEIGHT 56
#define NET_LIST_ROW_HEIGHT 52

typedef struct {
    /* sheet rows */
    lv_obj_t *wifi_sw;
    lv_obj_t *wifi_detail;
    lv_obj_t *wifi_state;
    lv_obj_t *bt_sw;
    lv_obj_t *bt_detail;
    lv_obj_t *bt_state;
    bool wifi_busy;
    bool bt_busy;

    /* modal dialogs (built on lv_layer_top) */
    lv_obj_t *ap_dlg;
    lv_obj_t *ap_list;
    lv_obj_t *ap_status;
    uint16_t ap_shown;

    lv_obj_t *kb_dlg;
    lv_obj_t *kb_ta;
    char kb_ssid[WIFI_HOSTED_SSID_MAX];
    char kb_pass[65];

    lv_obj_t *bt_dlg;
    lv_obj_t *bt_list;
    lv_obj_t *bt_status;
    uint8_t bt_shown;
    uint32_t bt_sig;

    lv_timer_t *refresh_timer;
} net_ctx_t;

static net_ctx_t s_net;

/* ---------------- worker tasks ---------------- */

typedef enum {
    NET_JOB_WIFI_ON,
    NET_JOB_WIFI_OFF,
    NET_JOB_BT_ON,
    NET_JOB_BT_OFF,
    NET_JOB_WIFI_CONNECT,
} net_job_t;

static void net_job_task(void *arg)
{
    net_job_t job = (net_job_t)(intptr_t)arg;

    switch (job) {
    case NET_JOB_WIFI_ON: {
        esp_err_t err = wifi_hosted_wifi_start();
        ESP_LOGI(TAG, "Wi-Fi on: %s", esp_err_to_name(err));
        if (err == ESP_OK) {
            wifi_hosted_wifi_scan();
        }
        s_net.wifi_busy = false;
        break;
    }
    case NET_JOB_WIFI_OFF:
        wifi_hosted_wifi_stop();
        s_net.wifi_busy = false;
        break;
    case NET_JOB_BT_ON: {
        esp_err_t err = bt_audio_init();
        ESP_LOGI(TAG, "Bluetooth on: %s", esp_err_to_name(err));
        if (err == ESP_OK) {
            bt_audio_start();
        }
        s_net.bt_busy = false;
        break;
    }
    case NET_JOB_BT_OFF:
        bt_audio_deinit();
        s_net.bt_busy = false;
        break;
    case NET_JOB_WIFI_CONNECT: {
        esp_err_t err = wifi_hosted_wifi_connect(s_net.kb_ssid, s_net.kb_pass);
        ESP_LOGI(TAG, "connecting to \"%s\": %s", s_net.kb_ssid, esp_err_to_name(err));
        break;
    }
    }
    vTaskDelete(NULL);
}

static void net_job(net_job_t job)
{
    /* internal RAM: the job writes the Wi-Fi credentials to NVS */
    if (xTaskCreateWithCaps(net_job_task, "net_job", 6144, (void *)(intptr_t)job, 4, NULL,
                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "cannot start network job %d", (int)job);
    }
}

/* ---------------- small dialog helpers ---------------- */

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

static void dialog_close(lv_obj_t **dlg)
{
    if (*dlg != NULL) {
        lv_obj_delete(*dlg);
        *dlg = NULL;
    }
}

static void refresh_timer_start(void);
static void refresh_timer_stop_if_idle(void);

/* ---------------- Wi-Fi access point dialog ---------------- */

static void ap_row_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    uint16_t index = (uint16_t)(uintptr_t)lv_event_get_user_data(e);
    const wifi_hosted_ap_t *ap = wifi_hosted_ap(index);
    if (ap == NULL) {
        return;
    }
    ui_network_kb_open(ap->ssid);
}

static void ap_refresh(void)
{
    if (s_net.ap_dlg == NULL || s_net.ap_list == NULL) {
        return;
    }
    const ui_theme_t *th = ui_theme_get();
    uint16_t count = wifi_hosted_ap_count();
    char buf[80];

    if (s_net.ap_status != NULL) {
        if (count == 0) {
            lv_label_set_text(s_net.ap_status, "未发现网络，点“重新扫描”");
        } else {
            snprintf(buf, sizeof(buf), "发现 %u 个网络", (unsigned)count);
            lv_label_set_text(s_net.ap_status, buf);
        }
    }
    if (count == s_net.ap_shown) {
        return;
    }
    s_net.ap_shown = count;
    lv_obj_clean(s_net.ap_list);
    for (uint16_t i = 0; i < count; i++) {
        const wifi_hosted_ap_t *ap = wifi_hosted_ap(i);
        if (ap == NULL) {
            continue;
        }
        lv_obj_t *btn = lv_button_create(s_net.ap_list);
        if (btn == NULL) {
            continue;
        }
        lv_obj_remove_style_all(btn);
        lv_obj_add_style(btn, &th->button_secondary, 0);
        lv_obj_add_style(btn, &th->button_secondary_pressed, LV_STATE_PRESSED);
        lv_obj_set_size(btn, LV_PCT(100), NET_LIST_ROW_HEIGHT);
        lv_obj_set_style_pad_hor(btn, 14, 0);
        lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(btn, false);
        lv_obj_add_event_cb(btn, ap_row_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

        snprintf(buf, sizeof(buf), "%s", ap->ssid[0] != '\0' ? ap->ssid : "(隐藏网络)");
        lv_obj_t *name = lv_label_create(btn);
        if (name != NULL) {
            lv_obj_set_style_text_color(name, th->color.text, 0);
            lv_obj_set_style_text_font(name, th->font.body, 0);
            lv_label_set_text(name, buf);
            lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
            lv_obj_set_flex_grow(name, 1);
        }
        snprintf(buf, sizeof(buf), "%d dBm%s", (int)ap->rssi, ap->authmode == 0 ? "" : "  加密");
        lv_obj_t *meta = lv_label_create(btn);
        if (meta != NULL) {
            lv_obj_set_style_text_color(meta, th->color.text_muted, 0);
            lv_obj_set_style_text_font(meta, th->font.small, 0);
            lv_label_set_text(meta, buf);
        }
    }
}

static void ap_scan_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    if (s_net.ap_status != NULL) {
        lv_label_set_text(s_net.ap_status, "正在扫描…");
    }
    s_net.ap_shown = 0xFFFF; /* force a rebuild when the scan finishes */
    wifi_hosted_wifi_scan();
}

static void ap_close_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    ui_network_ap_close();
}

void ui_network_ap_open(void)
{
    const ui_theme_t *th = ui_theme_get();
    ui_network_ap_close();

    lv_obj_t *dlg = dialog_overlay();
    if (dlg == NULL) {
        return;
    }
    lv_obj_t *card = dialog_card(dlg);
    if (card == NULL) {
        lv_obj_delete(dlg);
        return;
    }
    lv_obj_t *title = lv_label_create(card);
    if (title != NULL) {
        lv_obj_set_style_text_color(title, th->color.text, 0);
        lv_obj_set_style_text_font(title, th->font.title, 0);
        lv_label_set_text(title, "选择 Wi-Fi 网络");
    }
    s_net.ap_status = lv_label_create(card);
    if (s_net.ap_status != NULL) {
        lv_obj_set_style_text_color(s_net.ap_status, th->color.text_muted, 0);
        lv_obj_set_style_text_font(s_net.ap_status, th->font.small, 0);
            lv_label_set_text(s_net.ap_status, "正在扫描…");
    }

    s_net.ap_list = lv_obj_create(card);
    if (s_net.ap_list != NULL) {
        lv_obj_remove_style_all(s_net.ap_list);
        lv_obj_set_width(s_net.ap_list, LV_PCT(100));
        lv_obj_set_flex_grow(s_net.ap_list, 1);
        lv_obj_set_flex_flow(s_net.ap_list, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(s_net.ap_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(s_net.ap_list, 8, 0);
        lv_obj_set_scrollable(s_net.ap_list, true);
        lv_obj_set_scroll_dir(s_net.ap_list, LV_DIR_VER);
    }

    lv_obj_t *footer = pg_row(card);
    if (footer != NULL) {
        lv_obj_set_height(footer, 52);
        pg_pill(footer, "重新扫描", false, ap_scan_cb, NULL);
        pg_pill(footer, "关闭", false, ap_close_cb, NULL);
    }

    s_net.ap_dlg = dlg;
    s_net.ap_shown = 0xFFFF;
    if (s_net.kb_dlg == NULL) {
        wifi_hosted_wifi_scan();
    }
    refresh_timer_start();
    ap_refresh();
}

void ui_network_ap_close(void)
{
    dialog_close(&s_net.ap_dlg);
    s_net.ap_list = NULL;
    s_net.ap_status = NULL;
    s_net.ap_shown = 0;
    refresh_timer_stop_if_idle();
}

/* ---------------- keyboard dialog (Wi-Fi password) ---------------- */

static void kb_refresh(void)
{
    /* Only the passphrase text area is written by the user; nothing to poll. */
}

static void kb_close_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    ui_network_kb_close();
}

static void kb_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_READY) {
        ui_network_kb_submit();
    } else if (code == LV_EVENT_CANCEL) {
        ui_network_kb_close();
    }
}

void ui_network_kb_open(const char *ssid)
{
    const ui_theme_t *th = ui_theme_get();
    if (ssid == NULL) {
        return;
    }
    ui_network_kb_close();

    lv_obj_t *dlg = dialog_overlay();
    if (dlg == NULL) {
        return;
    }
    lv_obj_t *card = dialog_card(dlg);
    if (card == NULL) {
        lv_obj_delete(dlg);
        return;
    }
    lv_obj_set_height(card, LV_SIZE_CONTENT); /* the keyboard has a fixed height */
    snprintf(s_net.kb_ssid, sizeof(s_net.kb_ssid), "%s", ssid);

    char title[64];
    snprintf(title, sizeof(title), "连接 %s", s_net.kb_ssid);
    lv_obj_t *label = lv_label_create(card);
    if (label != NULL) {
        lv_obj_set_style_text_color(label, th->color.text, 0);
        lv_obj_set_style_text_font(label, th->font.body, 0);
        lv_label_set_text(label, title);
    }

    lv_obj_t *ta = lv_textarea_create(card);
    if (ta == NULL) {
        lv_obj_delete(dlg);
        return;
    }
    lv_obj_set_width(ta, LV_PCT(100));
    lv_obj_set_height(ta, 60);
    lv_textarea_set_one_line(ta, true);
    lv_textarea_set_password_mode(ta, true);
    lv_textarea_set_placeholder_text(ta, "Wi-Fi 密码（开放网络留空）");
    lv_obj_set_style_text_font(ta, th->font.body, 0);
    lv_obj_set_style_text_color(ta, th->color.text, 0);
    lv_obj_set_style_bg_color(ta, th->color.surface_alt, 0);
    lv_obj_set_style_border_color(ta, th->color.outline, 0);
    s_net.kb_ta = ta;

    /* 中文拼音 26 键 / English QWERTY / 数字 / 符号 键盘，密码默认英文 */
    lv_obj_t *keyboard = ui_ime_keyboard_create(card, ta, false);
    if (keyboard != NULL) {
        lv_obj_add_event_cb(keyboard, kb_event_cb, LV_EVENT_READY, NULL);
        lv_obj_add_event_cb(keyboard, kb_event_cb, LV_EVENT_CANCEL, NULL);
    }

    lv_obj_t *footer = pg_row(card);
    if (footer != NULL) {
        lv_obj_set_height(footer, 48);
        pg_pill(footer, "取消", false, kb_close_cb, NULL);
    }

    s_net.kb_dlg = dlg;
}

void ui_network_kb_submit(void)
{
    if (s_net.kb_dlg == NULL) {
        return;
    }
    snprintf(s_net.kb_pass, sizeof(s_net.kb_pass), "%s",
             s_net.kb_ta != NULL ? lv_textarea_get_text(s_net.kb_ta) : "");
    net_job(NET_JOB_WIFI_CONNECT);
    ui_network_kb_close();
    ui_network_ap_close();
}

void ui_network_kb_close(void)
{
    dialog_close(&s_net.kb_dlg);
    s_net.kb_ta = NULL;
    refresh_timer_stop_if_idle();
}

/* ---------------- Bluetooth device dialog ---------------- */

static void bt_refresh(void);

static void bt_row_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    uint8_t index = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if (!bt_audio_connect(index)) {
        ESP_LOGW(TAG, "cannot connect to device #%u", (unsigned)index);
    }
}

static void bt_unpair_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    uint8_t index = (uint8_t)(uintptr_t)lv_event_get_user_data(e);
    if (bt_audio_unpair(index)) {
        s_net.bt_sig = 0; /* rebuild the list on the next refresh */
        bt_refresh();
    }
}

static void bt_section_label(const char *text)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *label = lv_label_create(s_net.bt_list);
    if (label != NULL) {
        lv_obj_set_style_text_color(label, th->color.text_muted, 0);
        lv_obj_set_style_text_font(label, th->font.small, 0);
        lv_label_set_text(label, text);
    }
}

/* One selectable discovered device row (tap = connect). */
static void bt_device_row(uint8_t index, const bt_audio_device_t *dev)
{
    const ui_theme_t *th = ui_theme_get();
    char buf[96];
    lv_obj_t *btn = lv_button_create(s_net.bt_list);
    if (btn == NULL) {
        return;
    }
    lv_obj_remove_style_all(btn);
    lv_obj_add_style(btn, &th->button_secondary, 0);
    lv_obj_add_style(btn, &th->button_secondary_pressed, LV_STATE_PRESSED);
    lv_obj_set_size(btn, LV_PCT(100), NET_LIST_ROW_HEIGHT);
    lv_obj_set_style_pad_hor(btn, 14, 0);
    lv_obj_set_flex_flow(btn, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(btn, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(btn, false);
    lv_obj_add_event_cb(btn, bt_row_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)index);

    lv_obj_t *name = lv_label_create(btn);
    if (name != NULL) {
        lv_obj_set_style_text_color(name, th->color.text, 0);
        lv_obj_set_style_text_font(name, th->font.body, 0);
        lv_label_set_text(name, dev->name[0] != '\0' ? dev->name : "(未知设备)");
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_flex_grow(name, 1);
    }
    snprintf(buf, sizeof(buf), "%d dBm%s", (int)dev->rssi, dev->audio_sink ? "  音频" : "");
    lv_obj_t *meta = lv_label_create(btn);
    if (meta != NULL) {
        lv_obj_set_style_text_color(meta, th->color.text_muted, 0);
        lv_obj_set_style_text_font(meta, th->font.small, 0);
        lv_label_set_text(meta, buf);
    }
}

/* One paired device row: the pairing can be removed here. */
static void bt_bond_row(uint8_t index, const bt_audio_bond_t *bond)
{
    const ui_theme_t *th = ui_theme_get();
    char buf[32];
    lv_obj_t *row = lv_obj_create(s_net.bt_list);
    if (row == NULL) {
        return;
    }
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_PCT(100), NET_LIST_ROW_HEIGHT);
    lv_obj_set_style_pad_hor(row, 14, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 8, 0);
    lv_obj_set_scrollable(row, false);

    lv_obj_t *name = lv_label_create(row);
    if (name != NULL) {
        lv_obj_set_style_text_color(name, th->color.text, 0);
        lv_obj_set_style_text_font(name, th->font.body, 0);
        lv_label_set_text(name, bond->name[0] != '\0' ? bond->name : "(已配对设备)");
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_flex_grow(name, 1);
    }
    snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x", bond->bda[0], bond->bda[1], bond->bda[2],
             bond->bda[3], bond->bda[4], bond->bda[5]);
    lv_obj_t *meta = lv_label_create(row);
    if (meta != NULL) {
        lv_obj_set_style_text_color(meta, th->color.text_muted, 0);
        lv_obj_set_style_text_font(meta, th->font.small, 0);
        lv_label_set_text(meta, buf);
    }
    pg_pill(row, "取消配对", false, bt_unpair_cb, (void *)(uintptr_t)index);
}

/* Changes whenever a device is paired / unpaired or the scan list grows. */
static uint32_t bt_signature(void)
{
    uint8_t bonds = bt_audio_bond_count();
    uint8_t devices = bt_audio_device_count();
    uint32_t sig = ((uint32_t)bonds << 24) | ((uint32_t)devices << 16);
    for (uint8_t i = 0; i < bonds && i < 4; i++) {
        const bt_audio_bond_t *b = bt_audio_bond(i);
        if (b != NULL) {
            sig ^= ((uint32_t)b->bda[5] << (i * 4)) ^ ((uint32_t)b->bda[0] << (i * 4 + 2));
        }
    }
    return sig;
}

static void bt_rebuild(void)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_clean(s_net.bt_list);

    uint8_t bonds = bt_audio_bond_count();
    uint8_t devices = bt_audio_device_count();

    if (bonds > 0) {
        bt_section_label("已配对设备（点击“取消配对”可删除配对）");
        for (uint8_t i = 0; i < bonds; i++) {
            const bt_audio_bond_t *bond = bt_audio_bond(i);
            if (bond != NULL) {
                bt_bond_row(i, bond);
            }
        }
    }
    if (devices > 0) {
        bt_section_label("附近设备（点击连接并播放测试音乐）");
        for (uint8_t i = 0; i < devices; i++) {
            const bt_audio_device_t *dev = bt_audio_device(i);
            if (dev != NULL) {
                bt_device_row(i, dev);
            }
        }
    }
    if (bonds == 0 && devices == 0) {
        lv_obj_t *empty = lv_label_create(s_net.bt_list);
        if (empty != NULL) {
            lv_obj_set_style_text_color(empty, th->color.text_muted, 0);
            lv_obj_set_style_text_font(empty, th->font.body, 0);
            lv_label_set_text(empty, "正在扫描附近的蓝牙设备，请稍候…");
        }
    }
}

static void bt_refresh(void)
{
    if (s_net.bt_dlg == NULL || s_net.bt_list == NULL) {
        return;
    }
    char buf[96];

    if (s_net.bt_status != NULL) {
        snprintf(buf, sizeof(buf), "状态：%s · %u 台附近设备", bt_audio_state_name(),
                 (unsigned)bt_audio_device_count());
        lv_label_set_text(s_net.bt_status, buf);
    }
    uint32_t sig = bt_signature();
    if (sig == s_net.bt_sig) {
        return;
    }
    s_net.bt_sig = sig;
    bt_rebuild();
}

static void bt_scan_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    bt_audio_scan();
}

static void bt_disc_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    bt_audio_disconnect();
}

static void bt_close_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    ui_network_bt_close();
}

void ui_network_bt_open(void)
{
    const ui_theme_t *th = ui_theme_get();
    ui_network_bt_close();

    lv_obj_t *dlg = dialog_overlay();
    if (dlg == NULL) {
        return;
    }
    lv_obj_t *card = dialog_card(dlg);
    if (card == NULL) {
        lv_obj_delete(dlg);
        return;
    }
    lv_obj_t *title = lv_label_create(card);
    if (title != NULL) {
        lv_obj_set_style_text_color(title, th->color.text, 0);
        lv_obj_set_style_text_font(title, th->font.title, 0);
        lv_label_set_text(title, "蓝牙设备");
    }
    s_net.bt_status = lv_label_create(card);
    if (s_net.bt_status != NULL) {
        lv_obj_set_style_text_color(s_net.bt_status, th->color.text_muted, 0);
        lv_obj_set_style_text_font(s_net.bt_status, th->font.small, 0);
        lv_label_set_text(s_net.bt_status, "正在扫描…");
    }

    s_net.bt_list = lv_obj_create(card);
    if (s_net.bt_list != NULL) {
        lv_obj_remove_style_all(s_net.bt_list);
        lv_obj_set_width(s_net.bt_list, LV_PCT(100));
        lv_obj_set_flex_grow(s_net.bt_list, 1);
        lv_obj_set_flex_flow(s_net.bt_list, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(s_net.bt_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(s_net.bt_list, 8, 0);
        lv_obj_set_scrollable(s_net.bt_list, true);
        lv_obj_set_scroll_dir(s_net.bt_list, LV_DIR_VER);
    }

    lv_obj_t *footer = pg_row(card);
    if (footer != NULL) {
        lv_obj_set_height(footer, 52);
        pg_pill(footer, "扫描", false, bt_scan_cb, NULL);
        pg_pill(footer, "断开", false, bt_disc_cb, NULL);
        pg_pill(footer, "关闭", false, bt_close_cb, NULL);
    }

    s_net.bt_dlg = dlg;
    s_net.bt_sig = 0;
    bt_audio_scan();
    refresh_timer_start();
    bt_refresh();
}

void ui_network_bt_close(void)
{
    dialog_close(&s_net.bt_dlg);
    s_net.bt_list = NULL;
    s_net.bt_status = NULL;
    s_net.bt_shown = 0;
    s_net.bt_sig = 0;
    refresh_timer_stop_if_idle();
}

/* ---------------- periodic refresh ---------------- */

static void net_refresh_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    ap_refresh();
    bt_refresh();
    kb_refresh();
}

static void refresh_timer_start(void)
{
    if (s_net.refresh_timer == NULL) {
        s_net.refresh_timer = lv_timer_create(net_refresh_timer_cb, NET_DIALOG_REFRESH_MS, NULL);
    }
}

static void refresh_timer_stop_if_idle(void)
{
    if (s_net.ap_dlg == NULL && s_net.bt_dlg == NULL && s_net.kb_dlg == NULL && s_net.refresh_timer != NULL) {
        lv_timer_delete(s_net.refresh_timer);
        s_net.refresh_timer = NULL;
    }
}

/* ---------------- settings sheet rows ---------------- */

static void set_label(lv_obj_t *label, const char *text)
{
    if (label != NULL) {
        lv_label_set_text(label, text);
    }
}

static void wifi_switch_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    lv_obj_t *sw = lv_event_get_current_target(e);
    bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
    s_net.wifi_busy = true;
    set_label(s_net.wifi_state, on ? "正在启动…" : "正在关闭…");
    net_job(on ? NET_JOB_WIFI_ON : NET_JOB_WIFI_OFF);
}

static void bt_switch_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    lv_obj_t *sw = lv_event_get_current_target(e);
    bool on = lv_obj_has_state(sw, LV_STATE_CHECKED);
    s_net.bt_busy = true;
    set_label(s_net.bt_state, on ? "正在启动…" : "正在关闭…");
    net_job(on ? NET_JOB_BT_ON : NET_JOB_BT_OFF);
}

static void wifi_dialog_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        ui_network_ap_open();
    }
}

static void bt_dialog_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_CLICKED) {
        ui_network_bt_open();
    }
}

static lv_obj_t *detail_row(lv_obj_t *card, lv_event_cb_t cb)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *row = pg_row(card);
    if (row == NULL) {
        return NULL;
    }
    lv_obj_set_height(row, NET_ROW_HEIGHT);
    lv_obj_t *state = pg_label(row, &th->text_small, "--");
    if (state != NULL) {
        pg_label_fill(state);
    }
    pg_pill(row, "选择", false, cb, NULL);
    return state;
}

void ui_network_build(lv_obj_t *parent)
{
    memset(&s_net, 0, sizeof(s_net));

    pg_section(parent, "网络", NULL);
    lv_obj_t *card = pg_card(parent);
    if (card == NULL) {
        return;
    }

    /* Wi-Fi */
    lv_obj_t *row = pg_row(card);
    if (row != NULL) {
        const ui_theme_t *th = ui_theme_get();
        lv_obj_set_height(row, NET_ROW_HEIGHT);
        pg_label_fill(pg_label(row, &th->text, "Wi-Fi"));
        s_net.wifi_sw = pg_switch(row, false, wifi_switch_cb, NULL);
    }
    s_net.wifi_state = detail_row(card, wifi_dialog_cb);
    s_net.wifi_detail = s_net.wifi_state != NULL ? lv_obj_get_parent(s_net.wifi_state) : NULL;

    /* Bluetooth */
    row = pg_row(card);
    if (row != NULL) {
        const ui_theme_t *th = ui_theme_get();
        lv_obj_set_height(row, NET_ROW_HEIGHT);
        pg_label_fill(pg_label(row, &th->text, "蓝牙"));
        s_net.bt_sw = pg_switch(row, false, bt_switch_cb, NULL);
    }
    s_net.bt_state = detail_row(card, bt_dialog_cb);
    s_net.bt_detail = s_net.bt_state != NULL ? lv_obj_get_parent(s_net.bt_state) : NULL;

    ui_network_tick();
}

void ui_network_tick(void)
{
    char buf[96];

    if (s_net.wifi_sw != NULL && !s_net.wifi_busy) {
        bool on = wifi_hosted_wifi_is_on();
        pg_switch_set_on(s_net.wifi_sw, on);
    }
    if (s_net.bt_sw != NULL && !s_net.bt_busy) {
        pg_switch_set_on(s_net.bt_sw, bt_audio_is_started());
    }
    bool wifi_on = wifi_hosted_wifi_is_on();
    if (s_net.wifi_detail != NULL) {
        lv_obj_set_hidden(s_net.wifi_detail, !wifi_on && !s_net.wifi_busy);
    }
    if (wifi_on && !s_net.wifi_busy) {
        if (wifi_hosted_is_connected()) {
            snprintf(buf, sizeof(buf), "已连接 %s · %s", wifi_hosted_ssid(), wifi_hosted_ip());
        } else if (wifi_hosted_ssid()[0] != '\0') {
            snprintf(buf, sizeof(buf), "正在连接 %s", wifi_hosted_ssid());
        } else {
            snprintf(buf, sizeof(buf), "未连接，点“选择”添加网络");
        }
        set_label(s_net.wifi_state, buf);
    }
    bool bt_on = bt_audio_is_started();
    if (s_net.bt_detail != NULL) {
        lv_obj_set_hidden(s_net.bt_detail, !bt_on && !s_net.bt_busy);
    }
    if (bt_on && !s_net.bt_busy) {
        set_label(s_net.bt_state, bt_audio_state_name());
    }
}

void ui_network_detach(void)
{
    ui_network_kb_close();
    ui_network_ap_close();
    ui_network_bt_close();
    if (s_net.refresh_timer != NULL) {
        lv_timer_delete(s_net.refresh_timer);
        s_net.refresh_timer = NULL;
    }
    memset(&s_net, 0, sizeof(s_net));
}

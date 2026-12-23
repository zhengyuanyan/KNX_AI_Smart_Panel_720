/*
 * Bluetooth Classic A2DP source for the ESP32-P4 panel.
 *
 * The Bluetooth controller runs on the ESP32-PICO-D4 co-processor; its HCI is
 * carried over the ESP-Hosted SDIO link (hosted BT). This file runs the
 * Bluetooth host stack (Bluedroid) on the ESP32-P4:
 *
 *   1. A discovery scan collects nearby Bluetooth speakers into a table
 *      (name, address, Class of Device, RSSI, "audio sink" flag).
 *   2. The panel UI connects to one of them (bt_audio_connect()).
 *   3. Once AVDTP is up the A2DP source streams the built-in melody (melody.c).
 *
 * The application state machine is adapted from the ESP-IDF
 * examples/bluetooth/bluedroid/classic_bt/a2dp_source example (CC0).
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "esp_log.h"
#include "esp_bt_main.h"
#include "esp_bt_device.h"
#include "esp_gap_bt_api.h"
#include "esp_a2dp_api.h"
#include "esp_avrc_api.h"
#include "esp_hosted_bt_host_stack.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "bt_app_core.h"
#include "melody.h"
#include "tone.h"
#include "bt_audio.h"
#include "ui_event.h"
#include "wifi_hosted.h"

#define TAG "bt_audio"

#ifndef CONFIG_BT_AUDIO_DEVICE_NAME
#define CONFIG_BT_AUDIO_DEVICE_NAME "KNX_Panel_720"
#endif

/* Discovery scan length in 1.28 s units (~10 s). */
#define BT_AUDIO_SCAN_UNITS 8
/* Heart beat period: drives the media start handshake and connect timeouts. */
#define BT_AUDIO_HEARTBEAT_MS 2000
/* Give up connecting / disconnecting after this many heart beats. */
#define BT_AUDIO_TIMEOUT_INTERVALS 3
/* Automatic reconnects after an unexpected disconnect (device came back). */
#define BT_AUDIO_RECONNECT_LIMIT 3
/* While not connected, retry the paired devices every N heart beats (30 s):
 * the speaker / earbuds may only be switched on later. */
#define BT_AUDIO_AUTO_RETRY_BEATS 15

/* NVS: the Bluetooth on/off switch (kept across reboot / power cycle) and the
 * names of paired devices (Bluedroid keeps the link keys, not the names). */
#define BT_NVS_NAMESPACE "bt_cfg"
#define BT_NVS_KEY_ENABLED "enabled"
#define BT_NVS_NAMESPACE_NAMES "bt_names"

/* Events dispatched to the application task. The A2DP callback events
 * (esp_a2d_cb_event_t) start at 0 and are less than 0x100, so the internal
 * events live in the 0xffxx range and never collide with them. */
enum {
    APP_EVT_HEART_BEAT = 0xff00,
    APP_EVT_CONNECT = 0xff01,
    APP_EVT_DISCONNECT = 0xff02,
    APP_EVT_SCAN = 0xff03,
    APP_EVT_SCAN_RESULT = 0xff04, /* param: bda of a discovered device */
    APP_EVT_BOND_NAME = 0xff05,   /* param: bt_audio_bond_t */
    APP_EVT_AUTO = 0xff06,        /* connect paired devices, else discovery */
    APP_EVT_UNPAIR = 0xff07,      /* param: bda to remove from the bonds */
    APP_EVT_BOND_NAMES = 0xff08,  /* refresh the paired device name cache */
};

/* A2DP global states */
enum {
    APP_STATE_IDLE,
    APP_STATE_DISCOVERING,
    APP_STATE_UNCONNECTED,
    APP_STATE_CONNECTING,
    APP_STATE_CONNECTED,
    APP_STATE_DISCONNECTING,
};

/* media sub states while connected */
enum {
    MEDIA_STATE_IDLE,
    MEDIA_STATE_STARTING,
    MEDIA_STATE_STARTED,
    MEDIA_STATE_STOPPING,
};

/* AVRCP transaction labels */
#define APP_RC_CT_TL_GET_CAPS 0
#define APP_RC_CT_TL_RN_VOLUME_CHANGE 1

static bt_audio_device_t s_devices[BT_AUDIO_MAX_DEVICES];
static uint8_t s_device_count;

static esp_bd_addr_t s_peer_bda;
static int s_state = APP_STATE_IDLE;
static int s_media_state = MEDIA_STATE_IDLE;
/* Channel count of the negotiated stream: 2 = stereo (stack default),
 * 1 = mono when our preferred codec configuration was applied. */
static uint8_t s_channels = 2;
static int s_timeout_intv;
static TimerHandle_t s_tmr;
static esp_avrc_rn_evt_cap_mask_t s_avrc_peer_rn_cap;
static bool s_stack_up;
static bt_audio_bond_t s_bond_cache;
/* Automatic connect to paired devices. */
static bool s_auto_active;
static int s_auto_index;
static bool s_user_disconnect;
static int s_reconnect_count;
/* The A2DP profile is initialised asynchronously after Bluedroid is enabled:
 * esp_a2d_source_connect() only works once ESP_A2D_PROF_STATE_EVT reported
 * ESP_A2D_INIT_SUCCESS. Auto-connect waits for that. */
static bool s_a2d_ready;
static bool s_auto_pending;
static int s_idle_beats;
/* PCM source of the local player (see bt_audio.h): when set, the A2DP stream
 * carries its PCM instead of the notification tone / test melody. */
static bt_audio_pcm_source_t s_pcm_source;

static void bt_audio_sm_hdlr(uint16_t event, void *param);
static void bt_audio_stack_up_hdlr(uint16_t event, void *param);
static void bt_audio_avrc_hdlr(uint16_t event, void *param);
static void bt_audio_avrc_ct_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param);
static void bt_audio_auto_next(void);
static void bt_audio_connect_failed(void);

/* Tells the UI that the A2DP state, the on/off switch or the device list
 * changed. */
static void bt_audio_post_event(void)
{
    ui_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = UI_EVENT_AUDIO_STATE;
    evt.id = 0;
    evt.value = s_state;
    evt.aux = (int32_t)s_device_count;
    snprintf(evt.text, sizeof(evt.text), "%s", bt_audio_state_name());
    ui_event_post(&evt);

    memset(&evt, 0, sizeof(evt));
    evt.type = UI_EVENT_BT_STATUS;
    evt.value = (s_stack_up ? 1 : 0) | (bt_audio_connected() ? 2 : 0) | (bt_audio_streaming() ? 4 : 0);
    ui_event_post(&evt);
}

/* ---------------- NVS: switch state and paired device names ---------------- */

static void bt_nvs_set_enabled(bool on)
{
    nvs_handle_t h;
    if (nvs_open(BT_NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_u8(h, BT_NVS_KEY_ENABLED, on ? 1 : 0);
    nvs_commit(h);
    nvs_close(h);
}

bool bt_audio_saved_enabled(void)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(BT_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    nvs_get_u8(h, BT_NVS_KEY_ENABLED, &v);
    nvs_close(h);
    return v != 0;
}

/* NVS keys are limited to 15 characters, so the device address (6 bytes) is
 * used as 12 hex digits. */
static void bond_name_key(const uint8_t *bda, char *key, size_t size)
{
    snprintf(key, size, "%02x%02x%02x%02x%02x%02x", bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
}

/* Paired device names are cached in RAM: the UI (LVGL task, stack in PSRAM)
 * asks for them, and the PSRAM stack cannot be used while NVS reads the flash
 * (the flash cache is disabled then). The cache is filled here and from NVS by
 * the Bluetooth application task. */
#define BT_BOND_NAME_CACHE 8
typedef struct {
    esp_bd_addr_t bda;
    char name[ESP_BT_GAP_MAX_BDNAME_LEN + 1];
    bool used;
} bond_name_entry_t;
static bond_name_entry_t s_bond_names[BT_BOND_NAME_CACHE];

static void bond_name_cache_set(const uint8_t *bda, const char *name)
{
    if (bda == NULL || name == NULL || name[0] == '\0') {
        return;
    }
    int free_index = -1;
    for (int i = 0; i < BT_BOND_NAME_CACHE; i++) {
        if (s_bond_names[i].used && memcmp(s_bond_names[i].bda, bda, ESP_BD_ADDR_LEN) == 0) {
            snprintf(s_bond_names[i].name, sizeof(s_bond_names[i].name), "%s", name);
            return;
        }
        if (!s_bond_names[i].used && free_index < 0) {
            free_index = i;
        }
    }
    if (free_index >= 0) {
        memcpy(s_bond_names[free_index].bda, bda, ESP_BD_ADDR_LEN);
        snprintf(s_bond_names[free_index].name, sizeof(s_bond_names[free_index].name), "%s", name);
        s_bond_names[free_index].used = true;
    }
}

static void bond_name_cache_clear(const uint8_t *bda)
{
    for (int i = 0; i < BT_BOND_NAME_CACHE; i++) {
        if (s_bond_names[i].used && memcmp(s_bond_names[i].bda, bda, ESP_BD_ADDR_LEN) == 0) {
            s_bond_names[i].used = false;
            s_bond_names[i].name[0] = '\0';
        }
    }
}

static const char *bond_name_cache_get(const uint8_t *bda)
{
    for (int i = 0; i < BT_BOND_NAME_CACHE; i++) {
        if (s_bond_names[i].used && memcmp(s_bond_names[i].bda, bda, ESP_BD_ADDR_LEN) == 0) {
            return s_bond_names[i].name;
        }
    }
    return NULL;
}

static void bond_name_save(const uint8_t *bda, const char *name)
{
    if (bda == NULL || name == NULL || name[0] == '\0') {
        return;
    }
    bond_name_cache_set(bda, name);
    nvs_handle_t h;
    if (nvs_open(BT_NVS_NAMESPACE_NAMES, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    char key[16];
    bond_name_key(bda, key, sizeof(key));
    if (nvs_set_str(h, key, name) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
}

static void bond_name_erase(const uint8_t *bda)
{
    bond_name_cache_clear(bda);
    nvs_handle_t h;
    if (nvs_open(BT_NVS_NAMESPACE_NAMES, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    char key[16];
    bond_name_key(bda, key, sizeof(key));
    if (nvs_erase_key(h, key) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
}

/* Only called from the Bluetooth application task (NVS read). */
static void bond_name_load_nvs(const uint8_t *bda, char *name, size_t size)
{
    nvs_handle_t h;
    if (nvs_open(BT_NVS_NAMESPACE_NAMES, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    char key[16];
    bond_name_key(bda, key, sizeof(key));
    size_t len = size;
    if (nvs_get_str(h, key, name, &len) == ESP_OK) {
        bond_name_cache_set(bda, name);
    } else {
        name[0] = '\0';
    }
    nvs_close(h);
}

/* Fills the RAM name cache for every bonded device (Bluetooth application
 * task only, after the stack is up). */
static void bond_names_refresh(void)
{
    esp_bd_addr_t list[BT_AUDIO_MAX_DEVICES];
    int n = BT_AUDIO_MAX_DEVICES;
    if (esp_bt_gap_get_bond_device_list(&n, list) != ESP_OK) {
        return;
    }
    char name[ESP_BT_GAP_MAX_BDNAME_LEN + 1];
    for (int i = 0; i < n; i++) {
        if (bond_name_cache_get(list[i]) != NULL) {
            continue;
        }
        name[0] = '\0';
        for (uint8_t d = 0; d < s_device_count; d++) {
            if (memcmp(s_devices[d].bda, list[i], ESP_BD_ADDR_LEN) == 0 && s_devices[d].name[0] != '\0') {
                snprintf(name, sizeof(name), "%s", s_devices[d].name);
                bond_name_cache_set(list[i], name);
                break;
            }
        }
        if (name[0] == '\0') {
            bond_name_load_nvs(list[i], name, sizeof(name));
        }
    }
}

/* True when this address is a paired device: it is then connected
 * automatically as soon as it answers a scan. */
static bool bda_is_bonded(const uint8_t *bda)
{
    if (!s_stack_up) {
        return false;
    }
    esp_bd_addr_t list[BT_AUDIO_MAX_DEVICES];
    int n = BT_AUDIO_MAX_DEVICES;
    if (esp_bt_gap_get_bond_device_list(&n, list) != ESP_OK) {
        return false;
    }
    for (int i = 0; i < n; i++) {
        if (memcmp(list[i], bda, ESP_BD_ADDR_LEN) == 0) {
            return true;
        }
    }
    return false;
}

/* ---------------- helpers ---------------- */

static char *bda2str(const uint8_t *bda, char *str, size_t size)
{
    if (bda == NULL || str == NULL || size < 18) {
        return NULL;
    }
    snprintf(str, size, "%02x:%02x:%02x:%02x:%02x:%02x", bda[0], bda[1], bda[2], bda[3], bda[4], bda[5]);
    return str;
}

static bool get_name_from_eir(uint8_t *eir, char *name, size_t size)
{
    uint8_t *rmt_bdname = NULL;
    uint8_t rmt_bdname_len = 0;

    if (eir == NULL || name == NULL) {
        return false;
    }
    rmt_bdname = esp_bt_gap_resolve_eir_data(eir, ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &rmt_bdname_len);
    if (rmt_bdname == NULL) {
        rmt_bdname = esp_bt_gap_resolve_eir_data(eir, ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME, &rmt_bdname_len);
    }
    if (rmt_bdname == NULL) {
        return false;
    }
    if (rmt_bdname_len > ESP_BT_GAP_MAX_BDNAME_LEN) {
        rmt_bdname_len = ESP_BT_GAP_MAX_BDNAME_LEN;
    }
    if ((size_t)rmt_bdname_len >= size) {
        rmt_bdname_len = (uint8_t)(size - 1);
    }
    memcpy(name, rmt_bdname, rmt_bdname_len);
    name[rmt_bdname_len] = '\0';
    return true;
}

static bool cod_is_audio_sink(uint32_t cod)
{
    return esp_bt_gap_is_valid_cod(cod) && (esp_bt_gap_get_cod_srvc(cod) & ESP_BT_COD_SRVC_RENDERING) != 0;
}

/* ---------------- device table ---------------- */

static void device_add(const uint8_t *bda, const char *name, uint32_t cod, int8_t rssi)
{
    char bda_str[18];
    int found = -1;

    for (uint8_t i = 0; i < s_device_count; i++) {
        if (memcmp(s_devices[i].bda, bda, ESP_BD_ADDR_LEN) == 0) {
            found = i;
            break;
        }
    }
    if (found < 0) {
        if (s_device_count >= BT_AUDIO_MAX_DEVICES) {
            return;
        }
        found = s_device_count++;
        memset(&s_devices[found], 0, sizeof(s_devices[found]));
        memcpy(s_devices[found].bda, bda, ESP_BD_ADDR_LEN);
        s_devices[found].rssi = -128;
    }

    bt_audio_device_t *d = &s_devices[found];
    bool changed = false;
    if (name != NULL && name[0] != '\0' && strcmp(d->name, name) != 0) {
        snprintf(d->name, sizeof(d->name), "%s", name);
        changed = true;
    }
    if (cod != 0 && d->cod != cod) {
        d->cod = cod;
        changed = true;
    }
    if (rssi > -128) {
        d->rssi = rssi;
    }
    bool sink = cod_is_audio_sink(d->cod);
    if (d->audio_sink != sink) {
        d->audio_sink = sink;
        changed = true;
    }
    if (changed) {
        ESP_LOGI(TAG, "device #%d %s \"%s\" COD=0x%06" PRIx32 " RSSI=%d%s", found,
                 bda2str(d->bda, bda_str, sizeof(bda_str)), d->name, d->cod, d->rssi,
                 d->audio_sink ? " [audio]" : "");
        bt_audio_post_event();
    }
}

static void filter_scan_result(esp_bt_gap_cb_param_t *param)
{
    uint32_t cod = 0;
    int8_t rssi = -128;
    uint8_t *eir = NULL;
    char name[ESP_BT_GAP_MAX_BDNAME_LEN + 1] = {0};

    for (int i = 0; i < param->disc_res.num_prop; i++) {
        esp_bt_gap_dev_prop_t *p = param->disc_res.prop + i;
        switch (p->type) {
        case ESP_BT_GAP_DEV_PROP_COD:
            cod = *(uint32_t *)(p->val);
            break;
        case ESP_BT_GAP_DEV_PROP_RSSI:
            rssi = *(int8_t *)(p->val);
            break;
        case ESP_BT_GAP_DEV_PROP_EIR:
            eir = (uint8_t *)(p->val);
            break;
        case ESP_BT_GAP_DEV_PROP_BDNAME: {
            int len = p->len;
            if (len > ESP_BT_GAP_MAX_BDNAME_LEN) {
                len = ESP_BT_GAP_MAX_BDNAME_LEN;
            }
            if (len > 0 && p->val != NULL) {
                memcpy(name, p->val, (size_t)len);
                name[len] = '\0';
            }
            break;
        }
        default:
            break;
        }
    }
    if (name[0] == '\0' && eir != NULL) {
        get_name_from_eir(eir, name, sizeof(name));
    }
    device_add(param->disc_res.bda, name, cod, rssi);
    /* A paired device that is online connects by itself (checked in the app
     * task: the Bluedroid callbacks must not call back into the stack). */
    bt_app_work_dispatch(bt_audio_sm_hdlr, APP_EVT_SCAN_RESULT, param->disc_res.bda, ESP_BD_ADDR_LEN, NULL, NULL);
}

/* ---------------- GAP callback ---------------- */

static void bt_audio_gap_cb(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param)
{
    switch (event) {
    case ESP_BT_GAP_DISC_RES_EVT:
        if (s_state == APP_STATE_DISCOVERING) {
            filter_scan_result(param);
        }
        break;
    case ESP_BT_GAP_DISC_STATE_CHANGED_EVT:
        if (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STARTED) {
            ESP_LOGI(TAG, "discovery started");
            bt_audio_post_event();
        } else if (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED) {
            if (s_state == APP_STATE_DISCOVERING) {
                s_state = APP_STATE_IDLE;
                ESP_LOGI(TAG, "discovery finished: %u device(s); use 'list' then 'connect <n>'",
                         (unsigned)s_device_count);
                         bt_audio_post_event();
            }
        }
        break;
    case ESP_BT_GAP_AUTH_CMPL_EVT:
        if (param->auth_cmpl.stat == ESP_BT_STATUS_SUCCESS) {
            ESP_LOGI(TAG, "authentication success: %s (bonded devices: %d)", param->auth_cmpl.device_name,
                     esp_bt_gap_get_bond_device_num());
            bt_audio_bond_t info;
            memset(&info, 0, sizeof(info));
            memcpy(info.bda, param->auth_cmpl.bda, ESP_BD_ADDR_LEN);
            snprintf(info.name, sizeof(info.name), "%s", (const char *)param->auth_cmpl.device_name);
            bt_app_work_dispatch(bt_audio_sm_hdlr, APP_EVT_BOND_NAME, &info, sizeof(info), NULL, NULL);
        } else {
            ESP_LOGE(TAG, "authentication failed, status: %d", param->auth_cmpl.stat);
        }
        break;
    case ESP_BT_GAP_PIN_REQ_EVT:
        if (param->pin_req.min_16_digit) {
            esp_bt_pin_code_t pin_code = {0};
            esp_bt_gap_pin_reply(param->pin_req.bda, true, 16, pin_code);
        } else {
            esp_bt_pin_code_t pin_code = {'1', '2', '3', '4'};
            esp_bt_gap_pin_reply(param->pin_req.bda, true, 4, pin_code);
        }
        break;
    case ESP_BT_GAP_CFM_REQ_EVT:
        ESP_LOGI(TAG, "confirm passkey %06" PRIu32, param->cfm_req.num_val);
        esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, true);
        break;
    case ESP_BT_GAP_KEY_NOTIF_EVT:
        ESP_LOGI(TAG, "passkey %06" PRIu32, param->key_notif.passkey);
        break;
    case ESP_BT_GAP_KEY_REQ_EVT:
        ESP_LOGI(TAG, "passkey requested");
        break;
    default:
        break;
    }
}

/* ---------------- A2DP source callbacks ---------------- */

static void bt_audio_a2d_cb(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param)
{
    bt_app_work_dispatch(bt_audio_sm_hdlr, (uint16_t)event, param, sizeof(esp_a2d_cb_param_t), NULL, NULL);
}

/* PCM data request from the A2DP source task: whichever PCM source is
 * registered (the MP3 player while it plays over Bluetooth) fills the buffer,
 * anything it cannot deliver is padded with silence so the stream never
 * underruns. Without a player the notification tone (from the W25Q128) plays
 * once per connection, followed by silence; without a tone file the built-in
 * melody is streamed instead. */
static int32_t bt_audio_a2d_data_cb(uint8_t *buf, int32_t len)
{
    if (buf == NULL || len <= 0) {
        return 0;
    }
    bt_audio_pcm_source_t source = s_pcm_source;
    if (source != NULL) {
        int32_t got = source(buf, len);
        if (got < 0) {
            got = 0;
        }
        if (got > len) {
            got = len;
        }
        if (got < len) {
            memset(buf + got, 0, (size_t)(len - got));
        }
        return len;
    }
    const uint8_t channels = s_channels;
    const size_t frames = (size_t)len / 2u / channels;
    if (frames == 0) {
        return 0;
    }
    if (tone_ready()) {
        tone_fill((int16_t *)buf, frames, channels);
    } else {
        melody_fill((int16_t *)buf, frames, channels);
    }
    return (int32_t)(frames * channels * 2u);
}

static void bt_audio_heart_beat(TimerHandle_t arg)
{
    (void)arg;
    bt_app_work_dispatch(bt_audio_sm_hdlr, APP_EVT_HEART_BEAT, NULL, 0, NULL, NULL);
}

/* ---------------- codec preference (same as the IDF example) ---------------- */

static bool is_one_bit_set_u8(uint8_t v)
{
    return (v != 0) && ((v & (uint8_t)(v - 1)) == 0);
}

static bool check_pref_mcc_against_sink_caps(const esp_a2d_mcc_t *sink_caps, const esp_a2d_mcc_t *pref_mcc)
{
    if (sink_caps == NULL || pref_mcc == NULL || sink_caps->type != pref_mcc->type ||
        pref_mcc->type != ESP_A2D_MCT_SBC) {
        return false;
    }
    const esp_a2d_cie_sbc_t *caps = &sink_caps->cie.sbc_info;
    const esp_a2d_cie_sbc_t *cfg = &pref_mcc->cie.sbc_info;

    if (!is_one_bit_set_u8(cfg->samp_freq) || ((cfg->samp_freq & caps->samp_freq) != cfg->samp_freq)) {
        return false;
    }
    if (!is_one_bit_set_u8(cfg->ch_mode) || ((cfg->ch_mode & caps->ch_mode) != cfg->ch_mode)) {
        return false;
    }
    if (!is_one_bit_set_u8(cfg->block_len) || ((cfg->block_len & caps->block_len) != cfg->block_len)) {
        return false;
    }
    if (!is_one_bit_set_u8(cfg->num_subbands) || ((cfg->num_subbands & caps->num_subbands) != cfg->num_subbands)) {
        return false;
    }
    if (!is_one_bit_set_u8(cfg->alloc_mthd) || ((cfg->alloc_mthd & caps->alloc_mthd) != cfg->alloc_mthd)) {
        return false;
    }
    if (cfg->min_bitpool < caps->min_bitpool || cfg->max_bitpool > caps->max_bitpool ||
        cfg->min_bitpool > cfg->max_bitpool) {
        return false;
    }
    return true;
}

static void set_pref_mcc(esp_a2d_conn_hdl_t conn_hdl, const esp_a2d_mcc_t *sink_caps)
{
    esp_a2d_mcc_t pref_mcc;
    memset(&pref_mcc, 0, sizeof(pref_mcc));
    pref_mcc.type = ESP_A2D_MCT_SBC;
    pref_mcc.cie.sbc_info.samp_freq = ESP_A2D_SBC_CIE_SF_44K;
    pref_mcc.cie.sbc_info.ch_mode = ESP_A2D_SBC_CIE_CH_MODE_MONO;
    pref_mcc.cie.sbc_info.block_len = ESP_A2D_SBC_CIE_BLOCK_LEN_16;
    pref_mcc.cie.sbc_info.num_subbands = ESP_A2D_SBC_CIE_NUM_SUBBANDS_8;
    pref_mcc.cie.sbc_info.alloc_mthd = ESP_A2D_SBC_CIE_ALLOC_MTHD_LOUDNESS;
    pref_mcc.cie.sbc_info.min_bitpool = 2;
    pref_mcc.cie.sbc_info.max_bitpool = 35;

    if (!check_pref_mcc_against_sink_caps(sink_caps, &pref_mcc)) {
        ESP_LOGW(TAG, "mono/44.1k preference not supported by the sink, using the stack default");
        return;
    }
    esp_err_t ret = esp_a2d_source_set_pref_mcc(conn_hdl, &pref_mcc);
    ESP_LOGD(TAG, "set_pref_mcc: %s", esp_err_to_name(ret));
}

/* ---------------- A2DP state machine ---------------- */

static void bt_audio_do_scan(void)
{
    if (s_state == APP_STATE_CONNECTED || s_state == APP_STATE_CONNECTING) {
        ESP_LOGW(TAG, "cannot scan while connected, disconnect first");
        return;
    }
    if (s_state == APP_STATE_DISCOVERING) {
        ESP_LOGI(TAG, "discovery is already running");
        return;
    }
    s_state = APP_STATE_DISCOVERING;
    esp_err_t ret = esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, BT_AUDIO_SCAN_UNITS, 0);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "start discovery failed: %s", esp_err_to_name(ret));
        s_state = APP_STATE_IDLE;
    }
}

static void bt_audio_do_connect(const uint8_t *bda)
{
    char bda_str[18];

    if (s_state == APP_STATE_CONNECTED || s_state == APP_STATE_CONNECTING) {
        ESP_LOGW(TAG, "already connected/connecting, disconnect first");
        return;
    }
    if (s_state == APP_STATE_DISCOVERING) {
        esp_bt_gap_cancel_discovery();
    }
    memcpy(s_peer_bda, bda, ESP_BD_ADDR_LEN);
    s_state = APP_STATE_CONNECTING;
    s_user_disconnect = false;
    s_idle_beats = 0;
    s_timeout_intv = 0;
    s_channels = 2;
    melody_reset();
    tone_restart();
    ESP_LOGI(TAG, "connecting to %s ...", bda2str(s_peer_bda, bda_str, sizeof(bda_str)));
    esp_err_t ret = esp_a2d_source_connect(s_peer_bda);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_a2d_source_connect: %s", esp_err_to_name(ret));
        bt_audio_connect_failed();
    }
}

static void bt_audio_do_disconnect(void)
{
    s_user_disconnect = true;
    s_auto_active = false;
    switch (s_state) {
    case APP_STATE_CONNECTED:
        if (s_media_state == MEDIA_STATE_STARTED || s_media_state == MEDIA_STATE_STARTING) {
            esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_SUSPEND);
            s_media_state = MEDIA_STATE_STOPPING;
        } else {
            esp_a2d_source_disconnect(s_peer_bda);
            s_state = APP_STATE_DISCONNECTING;
            s_timeout_intv = 0;
        }
        break;
    case APP_STATE_CONNECTING:
        esp_a2d_source_disconnect(s_peer_bda);
        s_state = APP_STATE_DISCONNECTING;
        s_timeout_intv = 0;
        break;
    default:
        ESP_LOGI(TAG, "not connected");
        break;
    }
}

static void bt_audio_media_proc(uint16_t event, const esp_a2d_cb_param_t *a2d)
{
    switch (s_media_state) {
    case MEDIA_STATE_IDLE:
        if (event == APP_EVT_HEART_BEAT) {
            esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);
        } else if (event == ESP_A2D_MEDIA_CTRL_ACK_EVT && a2d != NULL &&
                   a2d->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY &&
                   a2d->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
            ESP_LOGI(TAG, "AVDTP ready, starting media ...");
            s_media_state = MEDIA_STATE_STARTING;
            esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_START);
        }
        break;
    case MEDIA_STATE_STARTING:
        if (event == ESP_A2D_MEDIA_CTRL_ACK_EVT && a2d != NULL &&
            a2d->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_START) {
            if (a2d->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
                ESP_LOGI(TAG, "%s (%s, 44.1 kHz)", tone_ready() ? "playing the notification tone" : "streaming test melody",
                         s_channels == 1 ? "mono" : "stereo");
                s_media_state = MEDIA_STATE_STARTED;
                bt_audio_post_event();
            } else {
                ESP_LOGW(TAG, "media start failed (status %d), retrying", a2d->media_ctrl_stat.status);
                s_media_state = MEDIA_STATE_IDLE;
            }
        }
        break;
    case MEDIA_STATE_STARTED:
        /* Keep playing until "disconnect". */
        break;
    case MEDIA_STATE_STOPPING:
        if (event == ESP_A2D_MEDIA_CTRL_ACK_EVT && a2d != NULL &&
            a2d->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_SUSPEND) {
            if (a2d->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
                s_media_state = MEDIA_STATE_IDLE;
                esp_a2d_source_disconnect(s_peer_bda);
                s_state = APP_STATE_DISCONNECTING;
                s_timeout_intv = 0;
            } else {
                esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_SUSPEND);
            }
        }
        break;
    default:
        break;
    }
}

/* Try the paired (bonded) devices one after the other by paging them directly.
 * Many speakers / earbuds do not answer an inquiry once they are paired, so a
 * discovery scan alone is not enough to connect automatically. */
static void bt_audio_auto_next(void)
{
    esp_bd_addr_t list[BT_AUDIO_MAX_DEVICES];
    int n = BT_AUDIO_MAX_DEVICES;
    if (esp_bt_gap_get_bond_device_list(&n, list) != ESP_OK) {
        n = 0;
    }
    ESP_LOGI(TAG, "paired device list: %d device(s)", n);
    if (s_auto_index < 0) {
        s_auto_index = 0;
    }
    while (s_auto_index < n) {
        esp_bd_addr_t bda;
        memcpy(bda, list[s_auto_index], ESP_BD_ADDR_LEN);
        s_auto_index++;
        char bda_str[18];
        ESP_LOGI(TAG, "trying paired device %s (%d/%d)", bda2str(bda, bda_str, sizeof(bda_str)), s_auto_index, n);
        s_state = APP_STATE_UNCONNECTED;
        bt_audio_do_connect(bda);
        return;
    }
    s_auto_active = false;
    /* No discovery scan here: a general inquiry on the co-processor while Wi-Fi
     * is up loads the ESP-Hosted SDIO link until the host stack gives up and
     * reboots the panel. Scanning is a user action (设置 → 网络 → 蓝牙). */
    ESP_LOGI(TAG, "no paired device reachable; open the Bluetooth page to scan");
}

static void bt_audio_connect_failed(void)
{
    s_timeout_intv = 0;
    s_state = APP_STATE_UNCONNECTED;
    if (s_auto_active) {
        bt_audio_auto_next();
        return;
    }
    bt_audio_post_event();
}

static void bt_audio_connecting_hdlr(uint16_t event, const esp_a2d_cb_param_t *a2d)
{
    if (event == ESP_A2D_CONNECTION_STATE_EVT && a2d != NULL) {
        if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED) {
            ESP_LOGI(TAG, "A2DP connected");
            s_state = APP_STATE_CONNECTED;
            s_media_state = MEDIA_STATE_IDLE;
            s_auto_active = false;
            s_user_disconnect = false;
            s_reconnect_count = 0;
            bt_audio_post_event();
        } else if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
            ESP_LOGW(TAG, "A2DP connection failed");
            bt_audio_connect_failed();
        }
    } else if (event == APP_EVT_HEART_BEAT) {
        if (++s_timeout_intv >= BT_AUDIO_TIMEOUT_INTERVALS) {
            ESP_LOGW(TAG, "A2DP connect timeout");
            bt_audio_connect_failed();
        }
    }
}

static void bt_audio_connected_hdlr(uint16_t event, const esp_a2d_cb_param_t *a2d)
{
    switch (event) {
    case ESP_A2D_CONNECTION_STATE_EVT:
        if (a2d != NULL && a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
            ESP_LOGI(TAG, "A2DP disconnected");
            s_state = APP_STATE_UNCONNECTED;
            s_media_state = MEDIA_STATE_IDLE;
            if (!s_user_disconnect && s_reconnect_count < BT_AUDIO_RECONNECT_LIMIT) {
                /* Speaker went away and came back (or lost the link): try to
                 * connect to the paired device again. */
                s_reconnect_count++;
                s_auto_active = true;
                s_auto_index = 0;
                bt_audio_auto_next();
                break;
            }
            bt_audio_post_event();
        }
        break;
    case ESP_A2D_AUDIO_STATE_EVT:
        if (a2d != NULL) {
            ESP_LOGI(TAG, "A2DP audio state %d", a2d->audio_stat.state);
        }
        break;
    case ESP_A2D_AUDIO_CFG_EVT:
        break;
    case ESP_A2D_MEDIA_CTRL_ACK_EVT:
    case APP_EVT_HEART_BEAT:
        bt_audio_media_proc(event, a2d);
        break;
    case ESP_A2D_REPORT_SNK_CODEC_CAPS_EVT:
        if (a2d != NULL) {
            const esp_a2d_mcc_t *mcc = &a2d->a2d_report_snk_codec_caps_stat.mcc;
            ESP_LOGI(TAG, "sink codec type %d", mcc->type);
            if (mcc->type == ESP_A2D_MCT_SBC) {
                set_pref_mcc(a2d->a2d_report_snk_codec_caps_stat.conn_hdl, mcc);
            }
        }
        break;
    case ESP_A2D_SRC_SET_PREF_MCC_EVT:
        if (a2d != NULL) {
            const bool ok = a2d->a2d_set_pref_mcc_stat.set_status == ESP_BT_STATUS_SUCCESS;
            s_channels = ok ? 1 : 2;
            ESP_LOGI(TAG, "preferred codec %s (sink will receive 44.1 kHz %s)",
                     ok ? "applied" : "rejected", ok ? "mono" : "stereo");
        }
        break;
    case ESP_A2D_REPORT_SNK_DELAY_VALUE_EVT:
        if (a2d != NULL) {
            ESP_LOGD(TAG, "sink delay value: %u * 1/10 ms",
                     (unsigned)a2d->a2d_report_delay_value_stat.delay_value);
        }
        break;
    default:
        break;
    }
}

static void bt_audio_disconnecting_hdlr(uint16_t event, const esp_a2d_cb_param_t *a2d)
{
    if (event == ESP_A2D_CONNECTION_STATE_EVT && a2d != NULL) {
        if (a2d->conn_stat.state == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
            ESP_LOGI(TAG, "A2DP disconnected");
            s_state = APP_STATE_UNCONNECTED;
            s_media_state = MEDIA_STATE_IDLE;
        }
    } else if (event == APP_EVT_HEART_BEAT) {
        if (++s_timeout_intv >= BT_AUDIO_TIMEOUT_INTERVALS) {
            ESP_LOGW(TAG, "A2DP disconnect timeout");
            s_state = APP_STATE_UNCONNECTED;
            s_media_state = MEDIA_STATE_IDLE;
            s_timeout_intv = 0;
        }
    }
}

static void bt_audio_stack_up(void)
{
    char bda_str[18];
    const uint8_t *own = esp_bt_dev_get_address();

    esp_bt_gap_set_device_name(CONFIG_BT_AUDIO_DEVICE_NAME);
    esp_bt_gap_register_callback(bt_audio_gap_cb);

    esp_avrc_ct_init();
    esp_avrc_ct_register_callback(bt_audio_avrc_ct_cb);

    esp_a2d_source_init();
    esp_a2d_register_callback(bt_audio_a2d_cb);
    esp_a2d_source_register_data_callback(bt_audio_a2d_data_cb);

    esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);

    ESP_LOGI(TAG, "A2DP source ready: name \"%s\" address %s", CONFIG_BT_AUDIO_DEVICE_NAME,
             own != NULL ? bda2str(own, bda_str, sizeof(bda_str)) : "--");

    s_tmr = xTimerCreate("bt_hb", pdMS_TO_TICKS(BT_AUDIO_HEARTBEAT_MS), pdTRUE, NULL, bt_audio_heart_beat);
    if (s_tmr != NULL) {
        xTimerStart(s_tmr, 0);
    }
#if CONFIG_BT_AUDIO_SCAN_ON_BOOT
    bt_audio_do_scan();
#endif
}

/* Stack-up is dispatched to its own handler: the A2DP callback events start at
 * 0, so it must not share the event namespace of the A2DP state machine. */
static void bt_audio_stack_up_hdlr(uint16_t event, void *param)
{
    (void)event;
    (void)param;
    bt_audio_stack_up();
}

static void bt_audio_sm_hdlr(uint16_t event, void *param)
{
    const esp_a2d_cb_param_t *a2d = (const esp_a2d_cb_param_t *)param;

    if (event == ESP_A2D_PROF_STATE_EVT && a2d != NULL) {
        s_a2d_ready = a2d->a2d_prof_stat.init_state == ESP_A2D_INIT_SUCCESS;
        ESP_LOGI(TAG, "A2DP profile %s", s_a2d_ready ? "ready" : "stopped");
        if (s_a2d_ready && s_auto_pending && s_state != APP_STATE_CONNECTED &&
            s_state != APP_STATE_CONNECTING) {
            s_auto_pending = false;
            s_auto_active = true;
            s_auto_index = 0;
            bt_audio_auto_next();
        }
        return;
    }

    switch (event) {
    case APP_EVT_SCAN:
        bt_audio_do_scan();
        return;
    case APP_EVT_CONNECT:
        if (param != NULL) {
            bt_audio_do_connect((const uint8_t *)param);
        }
        return;
    case APP_EVT_DISCONNECT:
        bt_audio_do_disconnect();
        return;
    case APP_EVT_SCAN_RESULT:
        if (param != NULL && s_state == APP_STATE_DISCOVERING && bda_is_bonded((const uint8_t *)param)) {
            char bda_str[18];
            ESP_LOGI(TAG, "paired device %s is online, connecting automatically",
                     bda2str((const uint8_t *)param, bda_str, sizeof(bda_str)));
            bt_audio_do_connect((const uint8_t *)param);
        }
        return;
    case APP_EVT_BOND_NAME:
        if (param != NULL) {
            const bt_audio_bond_t *info = (const bt_audio_bond_t *)param;
            bond_name_save(info->bda, info->name);
        }
        return;
    case APP_EVT_UNPAIR:
        if (param != NULL) {
            esp_bd_addr_t bda;
            memcpy(bda, param, ESP_BD_ADDR_LEN);
            char bda_str[18];
            esp_err_t err = esp_bt_gap_remove_bond_device(bda);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "remove bond %s failed: %s", bda2str(bda, bda_str, sizeof(bda_str)),
                         esp_err_to_name(err));
            } else {
                ESP_LOGI(TAG, "pairing removed: %s", bda2str(bda, bda_str, sizeof(bda_str)));
            }
            bond_name_erase(bda);
        }
        return;
    case APP_EVT_BOND_NAMES:
        bond_names_refresh();
        return;
    case APP_EVT_AUTO:
        if (s_state == APP_STATE_CONNECTED || s_state == APP_STATE_CONNECTING) {
            return;
        }
        s_user_disconnect = false;
        s_reconnect_count = 0;
        if (!s_a2d_ready) {
            /* The profile comes up a moment after Bluedroid is enabled; the
             * ESP_A2D_PROF_STATE_EVT handler starts the automatic connect. */
            s_auto_pending = true;
            ESP_LOGI(TAG, "waiting for the A2DP profile before connecting");
            return;
        }
        s_auto_active = true;
        s_auto_index = 0;
        bt_audio_auto_next();
        return;
    default:
        break;
    }

    switch (s_state) {
    case APP_STATE_CONNECTING:
        bt_audio_connecting_hdlr(event, a2d);
        break;
    case APP_STATE_CONNECTED:
        bt_audio_connected_hdlr(event, a2d);
        break;
    case APP_STATE_DISCONNECTING:
        bt_audio_disconnecting_hdlr(event, a2d);
        break;
    case APP_STATE_IDLE:
    case APP_STATE_UNCONNECTED:
        /* Not connected: retry the paired devices every 30 s, the speaker or
         * earbuds may just have been switched on (unless the user asked for
         * the disconnect). */
        if (event == APP_EVT_HEART_BEAT && !s_user_disconnect && !s_auto_active) {
            if (++s_idle_beats >= BT_AUDIO_AUTO_RETRY_BEATS) {
                s_idle_beats = 0;
                if (bt_audio_bond_count() > 0) {
                    s_auto_active = true;
                    s_auto_index = 0;
                    bt_audio_auto_next();
                }
            }
        }
        break;
    default:
        break;
    }
}

/* ---------------- AVRCP controller (remote volume only) ---------------- */

static void bt_audio_avrc_ct_cb(esp_avrc_ct_cb_event_t event, esp_avrc_ct_cb_param_t *param)
{
    switch (event) {
    case ESP_AVRC_CT_CONNECTION_STATE_EVT:
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT:
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT:
    case ESP_AVRC_CT_REMOTE_FEATURES_EVT:
    case ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT:
        bt_app_work_dispatch(bt_audio_avrc_hdlr, (uint16_t)event, param, sizeof(esp_avrc_ct_cb_param_t), NULL, NULL);
        break;
    default:
        break;
    }
}

static void bt_audio_avrc_hdlr(uint16_t event, void *param)
{
    const esp_avrc_ct_cb_param_t *rc = (const esp_avrc_ct_cb_param_t *)param;
    if (rc == NULL) {
        return;
    }
    switch (event) {
    case ESP_AVRC_CT_CONNECTION_STATE_EVT:
        ESP_LOGI(TAG, "AVRCP %s", rc->conn_stat.connected ? "connected" : "disconnected");
        if (rc->conn_stat.connected) {
            esp_avrc_ct_send_get_rn_capabilities_cmd(APP_RC_CT_TL_GET_CAPS);
        } else {
            s_avrc_peer_rn_cap.bits = 0;
        }
        break;
    case ESP_AVRC_CT_GET_RN_CAPABILITIES_RSP_EVT:
        s_avrc_peer_rn_cap.bits = rc->get_rn_caps_rsp.evt_set.bits;
        ESP_LOGI(TAG, "AVRCP notification caps 0x%x", rc->get_rn_caps_rsp.evt_set.bits);
        break;
    case ESP_AVRC_CT_CHANGE_NOTIFY_EVT:
        if (rc->change_ntf.event_id == ESP_AVRC_RN_VOLUME_CHANGE) {
            ESP_LOGI(TAG, "speaker volume %d", rc->change_ntf.event_parameter.volume);
            if (esp_avrc_rn_evt_bit_mask_operation(ESP_AVRC_BIT_MASK_OP_TEST, &s_avrc_peer_rn_cap,
                                                   ESP_AVRC_RN_VOLUME_CHANGE)) {
                esp_avrc_ct_send_register_notification_cmd(APP_RC_CT_TL_RN_VOLUME_CHANGE, ESP_AVRC_RN_VOLUME_CHANGE,
                                                           0);
            }
        }
        break;
    case ESP_AVRC_CT_REMOTE_FEATURES_EVT:
        ESP_LOGD(TAG, "AVRCP remote features 0x%" PRIx32, rc->rmt_feats.feat_mask);
        break;
    case ESP_AVRC_CT_SET_ABSOLUTE_VOLUME_RSP_EVT:
        ESP_LOGD(TAG, "AVRCP absolute volume response %d", rc->set_volume_rsp.volume);
        break;
    default:
        break;
    }
}

/* ---------------- public API ---------------- */

esp_err_t bt_audio_init(void)
{
    esp_err_t ret;

    if (s_stack_up) {
        return ESP_OK;
    }
    melody_reset();
    /* The notification tone lives on the W25Q128 (provisioned from the internal
     * resource image on first use); without it the built-in melody is used. */
    tone_init();

    /* The Bluetooth controller lives on the ESP32-PICO-D4 co-processor: power
     * it up and bring the ESP-Hosted link up first. */
    ret = wifi_hosted_cp_acquire(WIFI_HOSTED_USER_BT);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "co-processor not available: %s", esp_err_to_name(ret));
        return ret;
    }

    /* Binds Bluedroid's HCI to the SDIO link: this brings the controller up
     * and enables it. The controller must be up before Bluedroid initialises. */
    esp_hosted_bt_host_stack_cfg_t bt_cfg = ESP_HOSTED_BT_HOST_STACK_CONFIG_DEFAULT();
    ret = esp_hosted_bt_host_stack_setup(&bt_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "hosted BT controller setup failed: %s", esp_err_to_name(ret));
        wifi_hosted_cp_release(WIFI_HOSTED_USER_BT);
        return ret;
    }

    esp_bluedroid_config_t bd_cfg = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
    ret = esp_bluedroid_init_with_cfg(&bd_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "bluedroid init failed: %s", esp_err_to_name(ret));
        esp_hosted_bt_host_stack_teardown();
        wifi_hosted_cp_release(WIFI_HOSTED_USER_BT);
        return ret;
    }
    ret = esp_bluedroid_enable();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "bluedroid enable failed: %s", esp_err_to_name(ret));
        esp_bluedroid_deinit();
        esp_hosted_bt_host_stack_teardown();
        wifi_hosted_cp_release(WIFI_HOSTED_USER_BT);
        return ret;
    }

    esp_bt_sp_param_t param_type = ESP_BT_SP_IOCAP_MODE;
    esp_bt_io_cap_t iocap = ESP_BT_IO_CAP_IO;
    esp_bt_gap_set_security_param(param_type, &iocap, sizeof(uint8_t));

    esp_bt_pin_type_t pin_type = ESP_BT_PIN_TYPE_VARIABLE;
    esp_bt_pin_code_t pin_code;
    memset(pin_code, 0, sizeof(pin_code));
    esp_bt_gap_set_pin(pin_type, 0, pin_code);

    bt_app_task_start_up();
    s_stack_up = true;
    bt_nvs_set_enabled(true);
    bt_app_work_dispatch(bt_audio_stack_up_hdlr, 0, NULL, 0, NULL, NULL);
    bt_audio_post_event();
    return ESP_OK;
}

void bt_audio_deinit(void)
{
    if (!s_stack_up) {
        return;
    }
    s_stack_up = false;
    bt_nvs_set_enabled(false);

    if (s_tmr != NULL) {
        xTimerStop(s_tmr, portMAX_DELAY);
        xTimerDelete(s_tmr, portMAX_DELAY);
        s_tmr = NULL;
    }
    bt_app_task_shut_down();

    esp_a2d_source_deinit();
    esp_avrc_ct_deinit();
    esp_bluedroid_disable();
    esp_bluedroid_deinit();
    esp_hosted_bt_host_stack_teardown();
    wifi_hosted_cp_release(WIFI_HOSTED_USER_BT);

    s_state = APP_STATE_IDLE;
    s_media_state = MEDIA_STATE_IDLE;
    s_device_count = 0;
    s_timeout_intv = 0;
    s_a2d_ready = false;
    s_auto_pending = false;
    s_auto_active = false;
    s_auto_index = 0;
    s_user_disconnect = false;
    s_reconnect_count = 0;
    s_idle_beats = 0;
    bt_audio_post_event();
}

esp_err_t bt_audio_restore(void)
{
    if (!bt_audio_saved_enabled()) {
        return ESP_OK;
    }
    esp_err_t err = bt_audio_init();
    if (err != ESP_OK) {
        return err;
    }
    /* Connects to a paired device when one answers; otherwise it starts a
     * discovery scan. */
    bt_audio_start();
    return ESP_OK;
}

uint8_t bt_audio_bond_count(void)
{
    if (!s_stack_up) {
        return 0;
    }
    int n = esp_bt_gap_get_bond_device_num();
    if (n <= 0) {
        return 0;
    }
    if (n > BT_AUDIO_MAX_DEVICES) {
        n = BT_AUDIO_MAX_DEVICES;
    }
    return (uint8_t)n;
}

const bt_audio_bond_t *bt_audio_bond(uint8_t index)
{
    if (!s_stack_up) {
        return NULL;
    }
    esp_bd_addr_t list[BT_AUDIO_MAX_DEVICES];
    int n = BT_AUDIO_MAX_DEVICES;
    if (esp_bt_gap_get_bond_device_list(&n, list) != ESP_OK || index >= n) {
        return NULL;
    }
    memset(&s_bond_cache, 0, sizeof(s_bond_cache));
    memcpy(s_bond_cache.bda, list[index], ESP_BD_ADDR_LEN);
    /* Names come from the RAM cache (filled by the Bluetooth application task);
     * this is called from the UI task, whose stack is in PSRAM and therefore
     * cannot read NVS while the flash cache is disabled. */
    const char *name = bond_name_cache_get(s_bond_cache.bda);
    if (name == NULL) {
        for (uint8_t i = 0; i < s_device_count; i++) {
            if (memcmp(s_devices[i].bda, s_bond_cache.bda, ESP_BD_ADDR_LEN) == 0 && s_devices[i].name[0] != '\0') {
                name = s_devices[i].name;
                break;
            }
        }
    }
    if (name != NULL) {
        snprintf(s_bond_cache.name, sizeof(s_bond_cache.name), "%s", name);
    }
    return &s_bond_cache;
}

bool bt_audio_unpair(uint8_t index)
{
    if (!s_stack_up) {
        return false;
    }
    esp_bd_addr_t list[BT_AUDIO_MAX_DEVICES];
    int n = BT_AUDIO_MAX_DEVICES;
    if (esp_bt_gap_get_bond_device_list(&n, list) != ESP_OK || index >= n) {
        return false;
    }
    /* The bond removal and the NVS clean-up run in the Bluetooth application
     * task: NVS writes must not happen on the UI task's PSRAM stack. */
    return bt_app_work_dispatch(bt_audio_sm_hdlr, APP_EVT_UNPAIR, list[index], ESP_BD_ADDR_LEN, NULL, NULL);
}

void bt_audio_scan(void)
{
    bt_app_work_dispatch(bt_audio_sm_hdlr, APP_EVT_SCAN, NULL, 0, NULL, NULL);
}

void bt_audio_start(void)
{
    /* Refresh the paired device name cache (NVS read) in the Bluetooth task. */
    bt_app_work_dispatch(bt_audio_sm_hdlr, APP_EVT_BOND_NAMES, NULL, 0, NULL, NULL);
    bt_app_work_dispatch(bt_audio_sm_hdlr, APP_EVT_AUTO, NULL, 0, NULL, NULL);
}

uint8_t bt_audio_device_count(void)
{
    return s_device_count;
}

const bt_audio_device_t *bt_audio_device(uint8_t index)
{
    if (index >= s_device_count) {
        return NULL;
    }
    return &s_devices[index];
}

bool bt_audio_connect(uint8_t index)
{
    if (index >= s_device_count) {
        ESP_LOGW(TAG, "no device #%u, run 'list' first", index);
        return false;
    }
    esp_bd_addr_t bda;
    memcpy(bda, s_devices[index].bda, ESP_BD_ADDR_LEN);
    return bt_app_work_dispatch(bt_audio_sm_hdlr, APP_EVT_CONNECT, bda, ESP_BD_ADDR_LEN, NULL, NULL);
}

void bt_audio_disconnect(void)
{
    bt_app_work_dispatch(bt_audio_sm_hdlr, APP_EVT_DISCONNECT, NULL, 0, NULL, NULL);
}

bool bt_audio_connected(void)
{
    return s_state == APP_STATE_CONNECTED;
}

bool bt_audio_streaming(void)
{
    return s_state == APP_STATE_CONNECTED && s_media_state == MEDIA_STATE_STARTED;
}

bool bt_audio_is_started(void)
{
    return s_stack_up;
}

void bt_audio_set_pcm_source(bt_audio_pcm_source_t source)
{
    s_pcm_source = source;
}

uint8_t bt_audio_stream_channels(void)
{
    return s_channels;
}

const char *bt_audio_state_name(void)
{
    switch (s_state) {
    case APP_STATE_IDLE:
        return "空闲";
    case APP_STATE_DISCOVERING:
        return "正在扫描";
    case APP_STATE_UNCONNECTED:
        return "未连接";
    case APP_STATE_CONNECTING:
        return "正在连接";
    case APP_STATE_CONNECTED:
        return s_media_state == MEDIA_STATE_STARTED ? "已连接，正在播放"
             : s_media_state == MEDIA_STATE_STOPPING ? "已连接，正在停止"
                                                     : "已连接";
    case APP_STATE_DISCONNECTING:
        return "正在断开";
    default:
        return "未知";
    }
}

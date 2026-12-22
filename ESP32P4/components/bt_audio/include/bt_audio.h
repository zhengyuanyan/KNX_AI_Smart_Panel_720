/*
 * Bluetooth Classic A2DP source for the ESP32-P4 panel.
 *
 * The Bluetooth controller is on the ESP32-PICO-D4 co-processor and reached
 * through ESP-Hosted (hosted BT); Bluedroid, the A2DP source and a built-in
 * test melody run on the ESP32-P4.
 *
 * A discovery scan fills a device list; the panel UI connects to one of the
 * discovered speakers and the melody is streamed to it.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_bt_defs.h"
#include "esp_gap_bt_api.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BT_AUDIO_MAX_DEVICES 12

typedef struct {
    esp_bd_addr_t bda;
    char name[ESP_BT_GAP_MAX_BDNAME_LEN + 1];
    uint32_t cod;        /* Class of Device */
    int8_t rssi;
    bool audio_sink;     /* COD announces an audio rendering device */
} bt_audio_device_t;

/* A device that has been paired (bonded) before. */
typedef struct {
    esp_bd_addr_t bda;
    char name[ESP_BT_GAP_MAX_BDNAME_LEN + 1];
} bt_audio_bond_t;

/* Bring up the co-processor BT controller (through ESP-Hosted), Bluedroid and
 * the A2DP source. Requires the co-processor to be powered already. */
esp_err_t bt_audio_init(void);

/* Tear the A2DP source, Bluedroid and the hosted BT link down again. */
void bt_audio_deinit(void);

/* The Bluetooth switch is remembered in NVS: `bt_audio_saved_enabled()` reads
 * it and `bt_audio_restore()` brings Bluetooth (and the auto-connect to a
 * paired device that is online) back after a reboot or power cycle. */
bool bt_audio_saved_enabled(void);
esp_err_t bt_audio_restore(void);

/* Paired (bonded) devices stored by Bluedroid. They connect automatically when
 * they are found online after Bluetooth is switched on. */
uint8_t bt_audio_bond_count(void);
const bt_audio_bond_t *bt_audio_bond(uint8_t index);
/* Remove one pairing (the device has to be paired again before reconnecting). */
bool bt_audio_unpair(uint8_t index);

/* Start a new discovery scan (~10 s); discovered devices are appended to the list. */
void bt_audio_scan(void);

/* Entry point after switching Bluetooth on: tries every paired device directly
 * (many speakers / earbuds do not answer a discovery inquiry once paired) and
 * falls back to a discovery scan when none is reachable. A paired device that
 * answers an inquiry is connected automatically as well. */
void bt_audio_start(void);

uint8_t bt_audio_device_count(void);
const bt_audio_device_t *bt_audio_device(uint8_t index);

/* Request an A2DP connection to device `index` (from the discovered list). */
bool bt_audio_connect(uint8_t index);

/* Disconnect the current speaker. */
void bt_audio_disconnect(void);

bool bt_audio_connected(void);
bool bt_audio_streaming(void);
/* True while the A2DP source (and the hosted BT link) is up. */
bool bt_audio_is_started(void);

/* Short text for the UI: idle / scanning / ready / connecting / ... */
const char *bt_audio_state_name(void);

#ifdef __cplusplus
}
#endif

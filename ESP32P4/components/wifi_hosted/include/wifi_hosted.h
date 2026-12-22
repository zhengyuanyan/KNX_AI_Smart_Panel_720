/*
 * ESP32-PICO-D4 co-processor power control + Wi-Fi for the ESP32-P4 panel.
 *
 * The co-processor (ESP-Hosted 3.x over SDIO) provides both Wi-Fi and the
 * Bluetooth controller. The ESP32-P4 owns its EN pin (GPIO27) and keeps it low
 * (chip off) while neither Wi-Fi nor Bluetooth is used; switching one of them
 * on powers the co-processor and brings the ESP-Hosted link up, switching both
 * off tears the link down and powers it off again.
 *
 * Wiring (host side, see sdkconfig.defaults):
 *   CLK=GPIO33, CMD=GPIO30, D0=GPIO29, D1=GPIO28, D2=GPIO32, D3=GPIO31,
 *   co-processor reset / power (EN) = GPIO27, 4-bit SDIO.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WIFI_HOSTED_SSID_MAX 33
#define WIFI_HOSTED_AP_MAX   20

/* Who keeps the co-processor powered. The chip is switched off when nobody
 * holds a claim. */
#define WIFI_HOSTED_USER_WIFI 0x01u
#define WIFI_HOSTED_USER_BT   0x02u

typedef struct {
    char ssid[WIFI_HOSTED_SSID_MAX];
    int8_t rssi;
    uint8_t authmode;
} wifi_hosted_ap_t;

/* Boot: park the co-processor with EN low (off) and release the SDIO pins.
 * Nothing touches the chip until a user (Wi-Fi or Bluetooth) is switched on. */
esp_err_t wifi_hosted_init(void);

/* Co-processor power + ESP-Hosted link (shared by Wi-Fi and Bluetooth). */
bool wifi_hosted_cp_is_on(void);
esp_err_t wifi_hosted_cp_acquire(uint32_t user_bit);
void wifi_hosted_cp_release(uint32_t user_bit);

/* What the ESP32-PICO-D4 co-processor reports about itself. The values are
 * read over ESP-Hosted when the link comes up and cached in NVS, so the
 * settings page can show them even while the co-processor is powered off. */
typedef struct {
    bool valid;       /* at least one successful query (possibly from NVS) */
    uint32_t chip_id; /* ESP-IDF FIRMWARE_CHIP_ID of the co-processor */
    char chip[16];    /* chip name, e.g. "ESP32" */
    char hosted[16];  /* ESP-Hosted slave firmware, e.g. "3.1.0" */
} wifi_hosted_cp_info_t;

/* Answers from the cache; returns false when the co-processor was never queried. */
bool wifi_hosted_cp_info(wifi_hosted_cp_info_t *out);

/* ---------------- Wi-Fi ---------------- */

/* Power the co-processor if needed, bring up station mode and connect to the
 * stored access point (if any). Non-blocking apart from the co-processor
 * bring-up; connection progress arrives as UI_EVENT_WIFI_STATUS: bit0 = Wi-Fi
 * switched on, bit1 = station connected. */
esp_err_t wifi_hosted_wifi_start(void);
esp_err_t wifi_hosted_wifi_stop(void);
bool wifi_hosted_wifi_is_on(void);

/* The Wi-Fi switch is stored in NVS by start()/stop(); after a reboot or power
 * cycle `wifi_hosted_wifi_saved_enabled()` tells whether Wi-Fi was on and
 * `wifi_hosted_wifi_start()` restores it (and reconnects to the stored AP). */
bool wifi_hosted_wifi_saved_enabled(void);

/* Start a scan in the background; UI_EVENT_WIFI_SCAN_DONE is posted when the
 * list below is ready. */
esp_err_t wifi_hosted_wifi_scan(void);
uint16_t wifi_hosted_ap_count(void);
const wifi_hosted_ap_t *wifi_hosted_ap(uint16_t index);

/* Connect to `ssid` / `password` and remember them in NVS. */
esp_err_t wifi_hosted_wifi_connect(const char *ssid, const char *password);

bool wifi_hosted_is_connected(void);
/* IPv4 address as text, "" while not connected. */
const char *wifi_hosted_ip(void);
/* SSID the station is configured for, "" when none is stored. */
const char *wifi_hosted_ssid(void);

#ifdef __cplusplus
}
#endif
